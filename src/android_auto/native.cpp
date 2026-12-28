// native.cpp - see native.h.
#include "native.h"
#include "types.h"

#include "camera.h"
#include "h264.h"
#include "hw_stream.h"
#include "live_stream.h"
#include "csmp4.h"
#include "native800.h"
#include "takeover.h"
#include "vout.h"

extern "C" {
#include "log.h"
}

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <unistd.h>

namespace native {
namespace {

constexpr const char *kPath = "/dev/android_auto/live.mp4";
// 720x480 Baseline (hello13's): played at 25 fps before the DSP is set for
// 800 and after it is back, so io-media restarts its capture (native800.h)
constexpr const char *kSwitchClip = "c13_h264_480.h264";
// Android Auto's 30 fps, timed at 29.97 (30000/1001): the DSP shows 30 fps
// streams as NTSC, 29.97 frames a second, so a stream at 30.000 gains a
// frame every 33.4 s on its display and io-media falls behind after ~167 s
// (docs/phone-mirroring.md §7.16). The phone is paced to it by the acks.
constexpr unsigned kFps = 30;
constexpr bool kNtsc = true;
constexpr unsigned kSwitchMs = 4000;         // the 25 fps video, after the picture is on
constexpr unsigned kStartMs = 1000;          // play -> picture on
// Acks are held while the stream is further ahead of its clock than one
// frame. The phone sends 30.003 fps against the DSP's 29.97, ~1.1 ms a
// second; the DSP's queue takes ~3 frames of that (the first catch-up ~80 s
// into a stream), so 100 ms only held acks once it was already full, and
// each catch-up moves the clock back to the present.
constexpr unsigned kAheadMs = 33;
constexpr u32 kFrameKb = 160;                // every frame padded to this; bigger ones dropped
constexpr unsigned kIdrEveryMs = 3000;       // IDR requests at most this often
constexpr unsigned kResyncMs = 2500;         // still no IDR this long after refusing for one: ask again
constexpr unsigned kSizeInAfterMs = 2000;    // SIZE_IN this long after the graph plays
constexpr unsigned kHoldEveryMs = 1000;
constexpr unsigned kWindowMs = 10000;
constexpr unsigned kEndMarginMs = 3000;      // restart this long before io-media's clock ends the stream
// Acks are also held while io-media has this many whole frames unread: 0-1 is
// normal, more comes only in the ~2 s before a catch-up, and each catch-up is
// a black blink (the phone's requested IDR is a blank frame).
constexpr unsigned kHoldBehindFrames = 2;
constexpr unsigned kCatchUpFrames = 5;       // hwvideo.cpp's value
constexpr u32 kRingBytes = 8u << 20;
constexpr unsigned kLogRefusals = 5;
constexpr unsigned kMaxRestarts = 5;         // io-media errors in a row before giving up
constexpr usize kEarlyMax = 32;              // frames kept while the stream is being made
constexpr unsigned kCameraWaitMs = 60000;    // a switch video waits this long for the rear camera to go

struct Clip {
	std::vector<u8> data;
	std::vector<h264::Range> frames;
	std::vector<u8> sps, pps;
	u32 sample_size = 0;
};

bool enabled = false;                       // start() went well (set before any video comes)
Clip clip;
v800::Native nat;

std::mutex mu;                              // everything below, but `hw` use by the hw thread
std::unique_ptr<HwStream> hw;
std::vector<u8> sps_cur, pps_cur;           // the newest codec config
bool config_pending = false;
bool restart_pending = false;               // the same config again (io-media error / end)
bool making = false;                        // the hw thread is making a stream: frames kept
bool end_pending = false;
std::string end_why;
std::vector<std::vector<u8>> early;         // frames that came before the stream was made
u32 refused = 0, refused_logged = 0, too_big = 0, idrs_in = 0, frames_in = 0;
live::Push last_refusal = live::Push::Ok;   // the newest refusal logged
u32 biggest = 0;
unsigned idr_asked_ms = 0;                  // the last IDR request, for "IDR in after"
unsigned held_since = 0;                    // acks held since (0: not now)
u64 held_ms = 0;
u32 held_times = 0;

std::atomic<bool> is_active{false}, screen_free{false}, quit{false}, want_idr{false};
std::atomic<bool> patched{false};
std::thread thread;
bool thread_started = false;
unsigned graphs = 0;
live::IdrRequest idr_req(kIdrEveryMs);       // hw thread only
bool video_held = false;                    // hw thread: the picture left on for the next stream
std::string status_line = "waiting for video";

std::string graph_name(const char *what)
{
	char g[48];
	std::snprintf(g, sizeof(g), "aa_%s_%d_%u", what, (int)getpid(), ++graphs);
	return g;
}

void set_status(const std::string &s)
{
	std::lock_guard<std::mutex> lock(mu);
	status_line = s;
}

// hw thread: ask the phone for the IDR idr_req has due, if any (at most
// every kIdrEveryMs; one wanted sooner waits for its turn).
void ask_idr()
{
	unsigned now = log_ms();
	if (!idr_req.due(now))
		return;
	{
		std::lock_guard<std::mutex> lock(mu);
		idr_asked_ms = now;
	}
	want_idr = true;
	log_msg("video: IDR wanted (%s)", idr_req.why());
}

std::string load_clip(const std::string &path)
{
	FILE *f = std::fopen(path.c_str(), "rb");
	if (f == nullptr)
		return path + ": " + std::strerror(errno);
	u8 buf[65536];
	usize n;
	while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
		clip.data.insert(clip.data.end(), buf, buf + n);
	std::fclose(f);
	clip.frames = h264::split_access_units(clip.data.data(), clip.data.size());
	usize big = 0;
	for (const h264::Range &r : clip.frames) {
		usize bytes = 0;
		for (const h264::Nal &nal : h264::split_annexb(clip.data.data() + r.begin, r.end - r.begin)) {
			if (nal.type() == h264::kSps && clip.sps.empty())
				clip.sps.assign(nal.p, nal.p + nal.n);
			if (nal.type() == h264::kPps && clip.pps.empty())
				clip.pps.assign(nal.p, nal.p + nal.n);
			if (nal.type() != h264::kAud)
				bytes += 4 + nal.n;
		}
		big = std::max(big, bytes);
	}
	if (clip.sps.empty() || clip.pps.empty() || clip.frames.empty())
		return path + ": no SPS/PPS or no frames";
	clip.sample_size = (u32)((big + csmp4::kFillerMin + 4095) / 4096 * 4096);
	return "";
}

// hw thread: the switch video at 25 fps for ms after the picture is on
// (show) or after the graph plays (!show: the picture isn't needed, the
// capture restarts all the same [inferred]). keep: the picture stays for
// the stream after it.
std::string play_switch(const char *what, unsigned ms, bool keep, bool show = true)
{
	// The switch video changes the TV standard, and io-media restarts the
	// capture that the HMI's rear camera shares: not while it is up.
	bool at_end = quit.load();              // the app is stopping: it still has to play
	unsigned tw = log_ms();
	bool waited = false;
	while (!camera::clear() && log_ms() - tw < kCameraWaitMs && (at_end || !quit)) {
		waited = true;
		usleep(100 * 1000);
	}
	if (!camera::clear()) {
		log_msg("video: %s: skipped, the rear camera is up (waited %u ms)", what, log_ms() - tw);
		return "the rear camera is up";
	}
	if (waited)
		log_msg("video: %s: waited %u ms for the rear camera to go", what, log_ms() - tw);
	HwOptions o;
	o.cfg.sps = clip.sps;
	o.cfg.pps = clip.pps;
	o.cfg.fps = 25;
	o.cfg.sample_size = clip.sample_size;
	o.cfg.declared = 600 * 25;
	o.cfg.ring_frames = std::min<u32>(128, std::max<u32>(16, kRingBytes / o.cfg.sample_size));
	o.cfg.fill = true;
	o.path = kPath;
	o.graph = graph_name("switch");
	o.video_after_ms = kStartMs;
	o.video_on_already = video_held;
	o.show_video = show;
	o.vcap_mode = vout::Mode::Weave;
	o.may_show = [] { return screen_free.load(); };
	HwStream h;
	std::string err = h.start(o);
	video_held = false;
	unsigned t0 = log_ms();
	u64 next = 0;
	while (err.empty() && (at_end || !quit)) {
		u64 due = (u64)(log_ms() - t0) * 25 / 1000 + 1;
		for (; next < due; next++) {
			const h264::Range &r = clip.frames[next % clip.frames.size()];
			h.push(clip.data.data() + r.begin, r.end - r.begin);
		}
		err = h.poll();
		if (show && h.playing() && h.video_on() && log_ms() - h.video_ms() >= ms)
			break;
		if (!show && h.playing() && log_ms() - h.play_ms() >= kStartMs + ms)
			break;
		if (!h.playing() && log_ms() - t0 > 10000)
			err = "no graph after 10 s";
		else if (log_ms() - t0 > 20000)
			err = "the picture did not come on in 20 s";
		usleep(20 * 1000);
	}
	bool on = h.video_on();
	h.stop(keep);
	video_held = keep && on;
	log_msg("video: %s (720x480 at 25 fps, %u ms): %s", what, log_ms() - t0, err.empty() ? "done" : err.c_str());
	return err;
}

// hw thread: the unit's video path for 800, before the first 800 stream.
std::string patch_on()
{
	set_status("setting the unit up for 800");
	std::string err = nat.prepare();
	if (err.empty())
		err = nat.iom_on();
	if (err.empty())
		err = play_switch("switch before 800", kSwitchMs, true);
	if (err.empty())
		err = nat.dsp_on();
	patched = true;
	if (!err.empty()) {
		log_msg("video: FAIL setting up 800: %s; everything back", err.c_str());
		nat.revert();
		patched = false;
	}
	return err;
}

// hw thread: back to 720 for the HMI.
void patch_off()
{
	if (!patched.exchange(false))
		return;
	nat.revert();
	play_switch("switch back to 720", 2000, false, false);
	video_held = false;
}

// hw thread: the stream (if any) ends. keep: the picture stays for the next.
void end_stream(const char *why, bool keep)
{
	std::unique_ptr<HwStream> h;
	{
		std::lock_guard<std::mutex> lock(mu);
		h.swap(hw);
	}
	if (!h)
		return;
	bool on = h->video_on();
	h->stop(keep);
	video_held = keep && on;
	live::Stats ls = h->stream().stats();
	const PlayStats &ps = h->player().stats();
	log_msg("video: stream ended (%s): %u frames in (%u IDR), %u skips, refused %u too big / %u "
	        "waiting for an IDR / %u bad, %u catch-ups (%u frames), %u IDR asked again, %u holds for "
	        "io-media (%llu ms, %u timed out); io-media "
	        "%u TIME events, position %.1f s, %u errors%s%s",
	        why, ls.real, ls.idr, ls.skips, ls.too_big, ls.wait_idr, ls.bad, ls.catch_ups, ls.caught_up,
	        ls.resyncs, ls.holds, (unsigned long long)ls.hold_ms, ls.hold_timeouts,
	        ps.time_events, ps.max_pos_ms < 0 ? 0.0 : ps.max_pos_ms / 1000.0, ps.error_events,
	        ps.error_events ? ": " : "", ps.first_error.c_str());
}

// hw thread: the stream off, the status page back; the unit stays set for
// 800 (until the app ends: patch_off()).
void end_video(const char *why)
{
	end_stream(why, false);
	if (video_held) {
		vout::hide(true);
		video_held = false;
	}
	{
		std::lock_guard<std::mutex> lock(mu);
		early.clear();
	}
	is_active = false;
	set_status(std::string(patched ? "set for 800, " : "") + "no video (" + why + ")");
}

// hw thread: a stream from the newest codec config. false: none started.
bool start_stream(const std::vector<u8> &sps_nal, const std::vector<u8> &pps_nal)
{
	h264::Sps sps;
	std::string err = h264::parse_sps(sps_nal.data(), sps_nal.size(), sps);
	bool wide = err.empty() && sps.width > 720;
	if (err.empty())
		err = live::check_decodable(sps, kFps, 800, 31);
	log_msg("video: codec config %ux%u profile %u level %u, frames padded to %u KB%s%s", sps.width,
	        sps.height, (unsigned)sps.profile, (unsigned)sps.level, (unsigned)kFrameKb,
	        err.empty() ? "" : ": not playable, ", err.c_str());
	if (!err.empty())
		return false;
	if (wide && !patched) {
		log_msg("video: %ux%u, but the unit is not set for 800: not played", sps.width, sps.height);
		return false;
	}
	is_active = true;                       // the main loop closes its screen
	HwOptions o;
	o.cfg.sps = sps_nal;
	o.cfg.pps = pps_nal;
	o.cfg.fps = kFps;
	o.cfg.ntsc = kNtsc;
	o.cfg.sample_size = kFrameKb * 1024;
	o.cfg.declared = 0;                     // as many as fit in 2 GiB
	o.cfg.fill = true;
	o.cfg.ring_frames = std::min<u32>(128, std::max<u32>(16, kRingBytes / o.cfg.sample_size));
	o.cfg.catch_up_frames = std::min<u32>(kCatchUpFrames, o.cfg.ring_frames / 2);
	o.cfg.hold_behind_frames = kHoldBehindFrames;
	o.cfg.resync_ms = kResyncMs;
	o.path = kPath;
	o.graph = graph_name("live");
	o.video_after_ms = kStartMs;
	o.video_on_already = video_held;
	o.vcap_mode = vout::Mode::Weave;
	o.may_show = [] { return screen_free.load(); };
	std::unique_ptr<HwStream> h(new HwStream());
	err = h->start(o);
	video_held = false;
	if (!err.empty()) {
		log_msg("video: FAIL stream: %s", err.c_str());
		h->stop();
		end_video("the stream would not start");
		return false;
	}
	// the phone's IDR comes right after its codec config, before the
	// stream was there: the frames kept meanwhile go in first
	usize n_early = 0;
	bool idr_in = false;
	{
		std::lock_guard<std::mutex> lock(mu);
		for (const std::vector<u8> &f : early)
			if (h->push(f.data(), f.size()) == live::Push::Ok)
				n_early++;
		early.clear();
		idr_in = h->stream().started();
		hw.swap(h);
		refused_logged = 0;
		last_refusal = live::Push::Ok;
		status_line = std::to_string(sps.width) + "x" + std::to_string(sps.height) +
		              (idr_in ? " starting" : " waiting for an IDR");
	}
	log_msg("video: streaming at %s, graph %s, ring %u frames; %zu early frame(s) in%s", kPath,
	        o.graph.c_str(), o.cfg.ring_frames, n_early, idr_in ? "" : ", waiting for an IDR");
	idr_req.reset();
	if (!idr_in) {
		idr_req.want("new stream");
		ask_idr();
	}
	return true;
}

struct Window {
	unsigned t0 = 0;
	u32 real = 0, skips = 0, refused = 0, idr = 0, frames_in = 0;
	u64 held_ms = 0;
	u32 held_times = 0;
	u32 holds = 0, hold_timeouts = 0, catch_ups = 0;   // the stream's own
	i64 behind_max = 0;
	std::vector<i64> lags;
};

void log_window(HwStream &h, Window &w)
{
	unsigned ms = log_ms() - w.t0;
	live::Stats ls = h.stream().stats();
	StreamStats ss = h.server().stats();
	u32 ref, in, big;
	u64 hms;
	u32 htimes;
	{
		std::lock_guard<std::mutex> lock(mu);
		ref = refused;
		in = frames_in;
		big = biggest;
		biggest = 0;
		hms = held_ms;
		htimes = held_times;
	}
	std::sort(w.lags.begin(), w.lags.end());
	i64 behind = h.stream().unread(ss.served_end);
	u32 real = ls.real - w.real;
	log_msg("video: %.1f s: %u frames from the phone, %u in the stream (%.1f fps, %u IDR), %u skips, "
	        "%u refused, biggest %u KB; acks held %u times, %llu ms (%u for io-media, "
	        "%u timed out); lag %lld/%lld/%lld ms; io-media %lld frames behind (max %lld), %u catch-ups, position %.1f s",
	        ms / 1000.0, in - w.frames_in, real, real * 1000.0 / (ms ? ms : 1), ls.idr - w.idr,
	        ls.skips - w.skips, ref - w.refused, (big + 1023) / 1024, htimes - w.held_times,
	        (unsigned long long)(hms - w.held_ms), ls.holds - w.holds,
	        ls.hold_timeouts - w.hold_timeouts, w.lags.empty() ? 0LL : (long long)w.lags.front(),
	        w.lags.empty() ? 0LL : (long long)w.lags[w.lags.size() / 2],
	        w.lags.empty() ? 0LL : (long long)w.lags.back(), (long long)behind,
	        (long long)std::max(w.behind_max, behind), ls.catch_ups - w.catch_ups,
	        h.player().stats().max_pos_ms < 0 ? 0.0 : h.player().stats().max_pos_ms / 1000.0);
	w = Window();
	w.t0 = log_ms();
	w.real = ls.real;
	w.skips = ls.skips;
	w.refused = ref;
	w.idr = ls.idr;
	w.frames_in = in;
	w.held_ms = hms;
	w.held_times = htimes;
	w.holds = ls.holds;
	w.hold_timeouts = ls.hold_timeouts;
	w.catch_ups = ls.catch_ups;
}

void run()
{
	// The unit set for 800 before any phone comes: the phone's first IDR
	// follows its codec config at once, and the next one only ~a minute
	// later, so there is no time for the switch video then.
	is_active = true;
	if (patch_on().empty())
		set_status("set for 800, waiting for the phone's video");
	else
		set_status("the unit could not be set for 800 (see the log): 720 only");
	end_stream("set up", false);
	if (video_held) {
		vout::hide(true);
		video_held = false;
	}
	is_active = false;

	Window w;
	unsigned play_seen = 0, last_hold = 0, restarts = 0;
	bool size_in_done = false, playing_logged = false;
	u32 resyncs_seen = 0;
	std::optional<v800::Rect> rect_set;     // on this stream's graph, none yet
	// The rear camera: the HMI shows it through the same capture and puts
	// its own screen back afterwards, never ours (docs/rear-camera.md §9).
	camera::Takeover takeover;
	bool cam_up = false;

	while (!quit) {
		bool do_end = false, do_config = false, do_restart = false;
		std::string why;
		std::vector<u8> sps, pps;
		{
			std::lock_guard<std::mutex> lock(mu);
			if (end_pending) {
				do_end = true;
				why = end_why;
				end_pending = false;
				config_pending = restart_pending = false;
			}
			if (config_pending || restart_pending) {
				do_config = config_pending;
				do_restart = !config_pending;
				sps = sps_cur;
				pps = pps_cur;
				config_pending = restart_pending = false;
				making = true;
			}
		}
		if (do_end)
			end_video(why.c_str());
		if (do_config || do_restart) {
			resyncs_seen = 0;
			end_stream(do_config ? "new codec config" : "starting again", true);
			if (do_config)
				restarts = 0;
			bool ok = start_stream(sps, pps);
			{
				std::lock_guard<std::mutex> lock(mu);
				making = false;
				early.clear();
			}
			if (ok) {
				w = Window();
				w.t0 = log_ms();
				{
					// the run's counters go on: the window starts from them
					std::lock_guard<std::mutex> lock(mu);
					w.frames_in = frames_in;
					w.refused = refused;
					w.held_ms = held_ms;
					w.held_times = held_times;
				}
				play_seen = 0;
				size_in_done = playing_logged = false;
				rect_set.reset();
			}
		}

		HwStream *h = hw.get();               // only this thread changes hw
		if (camera::active() && !cam_up) {
			// ~1 s before the HMI takes VCAP 0 (BAP): the capture records and
			// io-media's fit as the camera expects them
			cam_up = true;
			log_msg("video: the rear camera is up: the stream goes on behind it");
			nat.pause_size_in();
			if (h != nullptr && h->playing() && patched && rect_set != v800::Rect::Auto)
				nat.set_rect(&h->player(), v800::Rect::Auto);
			rect_set = v800::Rect::Auto;
		}
		using Action = camera::Takeover::Action;
		switch (takeover.tick(h != nullptr && h->video_on(), camera::active(), camera::clear(), log_ms())) {
		case Action::Retake:
			log_msg("video: the rear camera has gone: the picture comes back");
			vout::retake(vout::Mode::Weave);
			break;
		case Action::ShowAgain:
			vout::show_again();
			break;
		case Action::GiveBack:
			log_msg("video: the rear camera started as the picture came back: the camera goes first");
			vout::give_back();
			break;
		case Action::None:
			break;
		}
		if (cam_up && camera::clear() && !takeover.taken()) {
			cam_up = false;
			nat.resume_size_in();
			rect_set.reset();                // ours again
		}
		if (h == nullptr) {
			usleep(20 * 1000);
			continue;
		}
		std::string err = h->poll([&w, h](unsigned, i64 pos) {
			i64 lag = h->lag_ms(pos);
			if (lag != INT64_MIN && w.lags.size() < 2000)
				w.lags.push_back(lag);
		});
		const PlayStats &ps = h->player().stats();
		bool again = false;
		if (!err.empty() || ps.error_events > 0) {
			log_msg("video: io-media: %s", err.empty() ? ps.first_error.c_str() : err.c_str());
			again = true;
		} else if (ps.input_eof || ps.finished ||
		           live::near_declared_end(ps.max_pos_ms, h->stream().declared(), kFps, kEndMarginMs,
		                                   kNtsc)) {
			log_msg("video: io-media at %.1f s of the stream's declared length: starting again",
			        ps.max_pos_ms / 1000.0);
			restarts = 0;
			again = true;
		}
		if (again) {
			std::lock_guard<std::mutex> lock(mu);
			if (config_pending || end_pending)
				continue;                    // a new config or the end is next anyway
			if (!sps_cur.empty() && restarts++ < kMaxRestarts) {
				restart_pending = true;
			} else {
				end_pending = true;
				end_why = sps_cur.empty() ? "io-media ended the stream" : "io-media failed again and again";
			}
			continue;
		}
		if (h->playing() && play_seen == 0) {
			play_seen = log_ms();
			log_msg("video: first IDR in, graph playing");
		}
		if (h->video_on() && !playing_logged) {
			playing_logged = true;
			set_status(patched ? "800 native" : "live");
		}
		if (h->playing() && patched && !cam_up && rect_set != v800::Rect::Inset) {
			rect_set = v800::Rect::Inset;
			nat.set_rect(&h->player(), v800::Rect::Inset);
		}
		if (patched && !size_in_done && !cam_up && play_seen != 0 &&
		    log_ms() - play_seen >= kSizeInAfterMs) {
			size_in_done = true;
			nat.size_in_on();
			last_hold = log_ms();
		}
		if (size_in_done && log_ms() - last_hold >= kHoldEveryMs) {
			last_hold = log_ms();
			nat.hold();
		}
		u64 served = h->server().stats().served_end;
		h->stream().reader_at(served);
		w.behind_max = std::max(w.behind_max, h->stream().unread(served));
		if (h->stream().sync_wanted()) {
			u32 rs = h->stream().stats().resyncs;
			idr_req.want(h->stream().catching_up() ? "io-media fell behind" :
			             rs != resyncs_seen        ? "none came, asking again" :
			                                         "a frame was dropped");
			resyncs_seen = rs;
		}
		ask_idr();
		if (log_ms() - w.t0 >= kWindowMs) {
			log_window(*h, w);
			if (play_seen != 0 && log_ms() - play_seen > 60000)
				restarts = 0;                // it played a minute: errors are not "in a row"
		}
		usleep(20 * 1000);
	}
	end_video("the app is stopping");
	patch_off();
}

std::vector<u8> nal_of(const u8 *p, usize n, u8 type)
{
	for (const h264::Nal &nal : h264::split_annexb(p, n))
		if (nal.type() == type)
			return std::vector<u8>(nal.p, nal.p + nal.n);
	return {};
}

} // namespace

std::string start(const std::string &sd_path)
{
	std::string err = load_clip(sd_path + "/clips/" + kSwitchClip);
	if (!err.empty())
		return err;
	log_msg("video: native 800, frames up to %u KB; switch video %u frames", (unsigned)kFrameKb,
	        (unsigned)clip.frames.size());
	quit = false;
	try {
		thread = std::thread(run);
		thread_started = true;
	} catch (const std::system_error &) {
		return "no thread";
	}
	enabled = true;
	return "";
}

void shutdown()
{
	if (!thread_started)
		return;
	quit = true;
	thread.join();
	thread_started = false;
}

void hard_revert()
{
	nat.revert();
}

void config(const u8 *p, usize n)
{
	if (!enabled)
		return;
	std::vector<u8> sps = nal_of(p, n, h264::kSps), pps = nal_of(p, n, h264::kPps);
	if (sps.empty() || pps.empty()) {
		log_msg("video: codec config without SPS / PPS (%zu bytes): ignored", n);
		return;
	}
	std::lock_guard<std::mutex> lock(mu);
	if (sps == sps_cur && pps == pps_cur && (hw || config_pending))
		return;                              // the same: the stream goes on
	sps_cur = sps;
	pps_cur = pps;
	config_pending = true;
}

void frame(const u8 *p, usize n)
{
	if (!enabled)
		return;
	bool idr = false;
	for (const h264::Nal &nal : h264::split_annexb(p, n))
		if (nal.type() == h264::kIdr)
			idr = true;
	std::string note;
	{
		std::lock_guard<std::mutex> lock(mu);
		frames_in++;
		if (n > biggest)
			biggest = (u32)n;
		if (idr) {
			idrs_in++;
			char b[96];
			if (idr_asked_ms != 0)
				std::snprintf(b, sizeof(b), "IDR %u (%zu bytes) %u ms after the request", idrs_in, n,
				              log_ms() - idr_asked_ms);
			else
				std::snprintf(b, sizeof(b), "IDR %u (%zu bytes), not asked for", idrs_in, n);
			note = b;
			idr_asked_ms = 0;
		}
		if (!hw && (config_pending || making)) {
			if (early.size() < kEarlyMax)
				early.emplace_back(p, p + n);
		} else if (hw) {
			std::string why;
			live::Push r = hw->push(p, n, &why);
			if (r != live::Push::Ok) {
				refused++;
				if (r == live::Push::TooBig)
					too_big++;
				// the first few, and each change of reason
				if (refused_logged++ < kLogRefusals || r == live::Push::TooBig || r != last_refusal) {
					last_refusal = r;
					std::string s = std::string("frame (") + std::to_string(n) + " bytes) refused: " +
					                live::push_name(r) + (why.empty() ? "" : ", ") + why;
					note = note.empty() ? s : note + "; " + s;
				}
			}
		}
	}
	if (!note.empty())
		log_msg("video: %s", note.c_str());
}

bool may_ack()
{
	if (!enabled)
		return true;
	std::lock_guard<std::mutex> lock(mu);
	bool ok = hw || !(config_pending || making);   // the stream is being made: the next frame can wait
	if (hw && hw->stream().started() && hw->stream().frames() > 0) {
		const live::Stream &s = hw->stream();
		i64 clock = (i64)log_ms() - (i64)s.start_ms();
		i64 at = (i64)s.config().frame_ms(s.frames() - 1);
		ok = !hw->stream().hold_sender(hw->server().stats().served_end, log_ms()) &&
		     at - clock <= (i64)kAheadMs;
	}
	unsigned now = log_ms();
	if (!ok && held_since == 0) {
		held_since = now ? now : 1;
		held_times++;
	} else if (ok && held_since != 0) {
		held_ms += now - held_since;
		held_since = 0;
	}
	return ok;
}

bool idr_wanted()
{
	return want_idr.exchange(false);
}

void session_end(const char *why)
{
	if (!enabled)
		return;
	std::lock_guard<std::mutex> lock(mu);
	end_pending = true;
	end_why = why;
	sps_cur.clear();
	pps_cur.clear();
}

bool active()
{
	return is_active;
}

void screen_released(bool released)
{
	screen_free = released;
}

std::string state()
{
	if (!enabled)
		return "off";
	std::lock_guard<std::mutex> lock(mu);
	return status_line;
}

} // namespace native
