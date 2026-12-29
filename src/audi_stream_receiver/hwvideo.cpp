// hwvideo.cpp - see hwvideo.h. The stream itself (CS-MP4, resource
// manager, io-media graph, video displayable) is common/video/hw_stream.h, the
// code hello9 runs on the car with a clip instead of the phone.
#include "hwvideo.h"
#include "types.h"

#include "camera.h"
#include "takeover.h"
#include "config_gate.h"
#include "hw_stream.h"
#include "live_stream.h"
#include "rate_limit.h"
#include "vout.h"

extern "C" {
#include "cpumon.h"
#include "log.h"
}

#include "aoa.h"
#include "proto.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <atomic>
#include <climits>
#include <deque>
#include <memory>
#include <utility>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <unistd.h>

namespace {

constexpr const char *kPath = "/dev/audi_stream/live.mp4";
constexpr unsigned kTickMs = 20;
constexpr unsigned kWindowMs = 10000;   // an "h264:" summary line per window
constexpr unsigned kSyncEveryMs = 500;  // at most one SYNC per this (one wanted sooner waits)
constexpr unsigned kResyncMs = 500;     // still no IDR this long after refusing for one: SYNC again
constexpr unsigned kLogRefusals = 5;    // refused frames logged one by one
constexpr u32 kRingBytes = 8u << 20; // frames kept for io-media: 8 MB (>= 16 frames)
// more ahead of the frame clock than this: frames dropped up to it, then an
// IDR (live_stream.h, clock cap). A phone at 26 fps against the stream's 25
// took the lag from 0.5 s to 3.3 s in 3 minutes; this keeps it under ~1 s.
constexpr unsigned kShedAheadMs = 500;
// io-media reads more frames than this behind the newest: as many frames
// dropped, then an IDR (live_stream.h, catch-up). It reads slower than
// 25 fps when the frames are big (256 KB: ~24 fps, 1 frame/s behind, the
// 8 MB ring overrun in ~45 s, then an io-media error), and with 132 KB
// frames after ~3 minutes of a stream (~24.7 fps). Small steps: a ~0.2 s
// freeze every ~15 s shows less than ~0.5 s every ~30 s, and costs io-media
// no more. Its reads at the live edge vary by up to 2 frames. At most half
// the ring.
constexpr unsigned kCatchUpFrames = 5;
// warnings: each at most once per this, with a count of the ones held back
constexpr unsigned kWarnEveryMs = 10000;
constexpr i64 kLagWarnMs = 1000;    // lag median over this

// Per-window deltas: the counters at the window's start.
struct Window {
	u32 real = 0, skips = 0, refused = 0, sheds = 0, evicted = 0, idr = 0;
	u32 cu_done = 0;                     // catch-ups finished: one line each (hw thread)
	u32 win_cu = 0, win_dropped = 0;     // catch-ups / frames they dropped at the window's start
	unsigned reads = 0, waited = 0, far = 0, eof = 0, unblocked = 0;
	unsigned preads = 0, seeks = 0, backward = 0, turns = 0;
	u64 turn_ms = 0, served_end = 0, bytes = 0;
	bool waited_before = false;          // a window of this stream had waited reads
	bool edge_left = false;              // "no longer at the live edge" logged
	std::vector<i64> lags;
	unsigned lag_unknown = 0;            // TIME events for a frame no longer kept
	unsigned lag_read = 0;               // lags from io-media's read position, not its clock
};

RateLimit warn_waited(kWarnEveryMs), warn_evicted(kWarnEveryMs), warn_lag(kWarnEveryMs);
bool evicted_seen = false;              // hw thread: this stream had an evicted read
u32 data_gap = 0;                       // set_data_gap_mib(): frames start this far into the file

std::mutex mu;                          // everything below, but `hw` use by the hw thread
std::unique_ptr<HwStream> hw;           // set / taken under mu; polled by the hw thread
ConfigGate gate;                        // the newest config: running, being set up or pending
std::vector<u8> config_next;       // a new one for the hw thread
bool config_pending = false;
bool stop_pending = false;
std::string stop_why;
bool restart_pending = false;           // stream full: same config again
std::deque<std::pair<u8, const char *>> statuses;   // code, why (REFUSED)
live::IdrRequest sync_req(kSyncEveryMs); // SYNC = an IDR request
ErrorRestarts error_restarts;           // restarts after io-media errors
u32 refused_total = 0, refused_logged = 0;
u64 win_bytes = 0;                 // frames taken into the stream this window (before padding)
u32 win_max_bytes = 0;

std::atomic<bool> is_active{false};
std::atomic<bool> screen_free{false};   // the main loop's screen is closed
std::atomic<bool> quit{false};
std::thread thread;
bool thread_started = false;
unsigned graphs = 0;
unsigned kept_since = 0;                // hw thread: screen kept for a stream that may follow
bool video_held = false;                // hw thread: the picture left on for the next stream
constexpr unsigned kKeepScreenMs = 5000;
constexpr unsigned kEndMarginMs = 3000;  // restart this long before io-media's clock ends the stream
camera::Takeover takeover;              // hw thread: the rear camera took the picture

// How a stream ends. /dev/videoctrl (VCAP 0) is shared with the HMI's rear
// camera (docs/rear-camera.md §9): an app that sets VP1, or disables it, while
// the camera is up hides the camera from the driver. So the picture is
// switched only when the user starts / stops streaming and when the camera
// has gone (follow_camera) - never by a restart, never after an error. vout
// itself leaves VP1 alone while camera::active().
enum class End {
	Stop,        // the user's end (VIDEO_STOP, a picture, unplugged, app exit): picture off, VCAP restored
	Restart,     // another stream follows at once: picture and VCAP stay for it
	Error,       // io-media failed (the HMI may have taken VCAP 0): our displayable goes, VCAP untouched
};

// mu held. why: a static string, logged when it goes out (REFUSED, SYNC).
void queue_status(u8 code, const char *why = nullptr)
{
	if (statuses.size() < 16)
		statuses.emplace_back(code, why);
}

// mu held: queue the SYNC sync_req has due. true: queued (wake the sender).
bool queue_sync()
{
	if (!sync_req.due(log_ms()))
		return false;
	queue_status(proto::kH264Sync, sync_req.why());
	return true;
}

const char *status_name(u8 c)
{
	switch (c) {
	case proto::kH264Playing: return "PLAYING";
	case proto::kH264Sync: return "SYNC";
	case proto::kH264Refused: return "REFUSED";
	case proto::kH264ConfigWanted: return "CONFIG";
	}
	return "?";
}

void status(u8 code, const char *why = nullptr)
{
	{
		std::lock_guard<std::mutex> lock(mu);
		queue_status(code, why);
	}
	aoa::wake();
}

// "12.3 s", the ring's depth at the config's rate
f64 ring_s(const live::Config &c)
{
	return c.fps ? c.ring_frames / (f64)c.fps : 0.0;
}

// hw thread: give up a picture left on for a stream that didn't come.
void release_held_video(bool restore_vcap)
{
	if (!video_held)
		return;
	vout::hide(restore_vcap);
	video_held = false;
}

// hw thread: the config taken didn't give a stream, and no other is waiting.
void forget_config()
{
	std::lock_guard<std::mutex> lock(mu);
	if (!config_pending)
		gate.forget();
}

// hw thread: the HMI replaces our picture with the camera's and, when the camera
// ends, with its own, and doesn't bring anything back. The stream runs on
// meanwhile (the DSP doesn't care where its output goes), so the picture is
// right as soon as it is back on screen.
void follow_camera(bool have_picture)
{
	using Action = camera::Takeover::Action;
	bool was_taken = takeover.taken();
	Action a = takeover.tick(have_picture, camera::active(), camera::clear(), log_ms());
	if (takeover.taken() && !was_taken)
		log_msg("h264: the rear camera took the picture; the stream goes on");
	switch (a) {
	case Action::Retake:
		log_msg("h264: the rear camera has gone: the picture comes back");
		vout::retake(vout::Mode::Weave);
		break;
	case Action::ShowAgain:
		vout::show_again();
		break;
	case Action::GiveBack:
		log_msg("h264: the rear camera started as the picture came back: the camera goes first");
		vout::give_back();
		break;
	case Action::None:
		break;
	}
}

// hw thread: end the stream (if any) and log what it did.
void teardown(const char *why, End how = End::Stop)
{
	std::unique_ptr<HwStream> h;
	{
		std::lock_guard<std::mutex> lock(mu);
		h.swap(hw);                      // no more frames into it
	}
	if (how == End::Error)
		forget_config();
	if (!h) {
		if (how != End::Restart)
			release_held_video(how == End::Stop);
		return;
	}
	bool had_video = h->video_on();
	h->stop(how != End::Stop);
	if (how == End::Restart)
		video_held = had_video;
	else if (how == End::Error && had_video)
		vout::hide(false);
	live::Stats ls = h->stream().stats();
	StreamStats ss = h->server().stats();
	const PlayStats &ps = h->player().stats();
	log_msg("h264: stream ended (%s): %u frames in (%u IDR), %u skips in %u gaps, refused: %u "
	        "too big, %u waiting for an IDR, %u bad, %u SPS/PPS changed, %u ahead of the clock "
	        "(%u times, max %lld ms ahead), %u catching up (%u times, max %lld frames behind); "
	        "io-media: %u reads, %u "
	        "waited (max %u ms), %u unblocked, %u evicted, %u far, %u eof; ring %u frames = "
	        "%.1f s; %u TIME events, position %.1f s, %u errors%s%s",
	        why, ls.real, ls.idr, ls.skips, ls.gaps, ls.too_big, ls.wait_idr, ls.bad,
	        ls.config_changed, ls.shed, ls.sheds, (long long)ls.ahead_ms_max, ls.caught_up,
	        ls.catch_ups, (long long)ls.behind_max, ss.reads, ss.waited, ss.wait_ms_max, ss.unblocked,
	        ls.evicted_reads, ss.far, ss.eof, h->stream().config().ring_frames,
	        ring_s(h->stream().config()), ps.time_events,
	        ps.max_pos_ms < 0 ? 0.0 : ps.max_pos_ms / 1000.0, ps.error_events,
	        ps.error_events ? ": " : "", ps.first_error.c_str());
	if (how != End::Restart)
		is_active = false;
	else
		kept_since = log_ms();
}

// hw thread: a stream from an H264_CONFIG payload.
void setup(const std::vector<u8> &payload)
{
	auto parsed = proto::parse_h264_config(payload.data(), (unsigned)payload.size());
	if (!parsed) {
		log_msg("h264: H264_CONFIG malformed (%zu bytes): refused", payload.size());
		forget_config();
		release_held_video(true);
		is_active = false;
		status(proto::kH264Refused, "malformed H264_CONFIG");
		return;
	}
	const proto::H264Config &c = *parsed;
	HwOptions o;
	o.cfg.sps.assign(c.sps, c.sps + c.sps_len);
	o.cfg.pps.assign(c.pps, c.pps + c.pps_len);
	o.cfg.fps = c.fps;
	// io-media reads 64 KB at a time: a 128 KB frame size gives S = 128 KB,
	// 2 reads a frame (with the filler NAL's 6 bytes on top it was 132 KB,
	// 2.06 reads, 3% more). A frame between S - 5 and S - 1 bytes long
	// can't be padded and is refused (too big): it never happens in practice.
	u32 s = std::max<u32>(c.frame_bytes, 8192);
	o.cfg.sample_size = (s + 4095) / 4096 * 4096;
	o.cfg.data_gap = data_gap;
	o.cfg.declared = 0;                  // as many as fit in 2 GiB: ~50 min at 28 KB, ~10.6 min at 132 KB x 25 fps
	o.cfg.fill = true;
	o.cfg.ring_frames = std::min<u32>(128, std::max<u32>(16, kRingBytes / o.cfg.sample_size));
	o.cfg.shed_ahead_ms = kShedAheadMs;
	o.cfg.catch_up_frames = std::min<u32>(kCatchUpFrames, o.cfg.ring_frames / 2);
	o.cfg.resync_ms = kResyncMs;
	o.path = kPath;
	char g[48];
	std::snprintf(g, sizeof(g), "audi_stream_%d_%u", (int)getpid(), ++graphs);
	o.graph = g;
	o.video_on_already = video_held;
	o.vcap_mode = vout::Mode::Weave;
	o.may_show = [] { return screen_free.load(); };

	h264::Sps sps;
	std::string err = h264::parse_sps(o.cfg.sps.data(), o.cfg.sps.size(), sps);
	if (err.empty())
		err = live::check_decodable(sps, c.fps);
	if (err.empty() && c.frame_bytes > hwvideo::kMaxFrame)
		err = "frame_bytes " + std::to_string(c.frame_bytes) + " over " +
		      std::to_string(hwvideo::kMaxFrame);
	log_msg("h264: config: %u fps, frames up to %u bytes (padded to %u), SPS %u / PPS %u "
	        "bytes, %ux%u profile %u level %u POC type %u%s%s",
	        c.fps, (unsigned)c.frame_bytes, (unsigned)o.cfg.sample_size, c.sps_len, c.pps_len,
	        sps.width, sps.height, (unsigned)sps.profile, (unsigned)sps.level, sps.poc_type,
	        err.empty() ? "" : ": refused, ", err.c_str());
	if (!err.empty()) {
		forget_config();
		release_held_video(true);
		is_active = false;
		status(proto::kH264Refused, "config not decodable");
		return;
	}

	std::unique_ptr<HwStream> h(new HwStream());
	is_active = true;                       // the main loop closes its screen
	err = h->start(o);
	video_held = false;                  // h owns the picture now
	if (!err.empty()) {
		log_msg("h264: %s: refused", err.c_str());
		forget_config();
		h->stop();
		is_active = false;
		status(proto::kH264Refused, "stream setup failed");
		return;
	}
	u64 frame0_off = h->stream().data_off();
	u32 declared = h->stream().declared();
	{
		std::lock_guard<std::mutex> lock(mu);
		hw.swap(h);
		refused_logged = 0;
		queue_status(proto::kH264Playing);
		sync_req.reset();                 // start at an IDR
		sync_req.want("new stream");
		queue_sync();
	}
	aoa::wake();
	log_msg("h264: streaming at %s, graph %s; waiting for the first IDR", kPath, o.graph.c_str());
	log_msg("h264: ring %u frames = %.1f s (%u-byte frames = %.2f io-media reads of 64 KB, "
	        "%.1f reads/s at %u fps); catch-up over %u frames behind",
	        o.cfg.ring_frames, ring_s(o.cfg), (unsigned)o.cfg.sample_size,
	        o.cfg.sample_size / 65536.0, o.cfg.sample_size / 65536.0 * o.cfg.fps, o.cfg.fps,
	        o.cfg.catch_up_frames);
	if (data_gap)
		log_msg("h264: TEST: frame 0 at %.1f MiB into the file (data gap %u MiB), %u frames "
		        "declared", frame0_off / 1048576.0, (unsigned)(data_gap >> 20), declared);
	evicted_seen = false;
}

void log_window(HwStream &h, Window &w, unsigned ms)
{
	live::Stats ls = h.stream().stats();
	StreamStats ss = h.server().stats_window();
	std::vector<i64> lags;
	lags.swap(w.lags);
	std::sort(lags.begin(), lags.end());
	u32 refused, max_bytes;
	u64 bytes;
	{
		std::lock_guard<std::mutex> lock(mu);
		refused = refused_total;
		bytes = win_bytes;
		max_bytes = win_max_bytes;
		win_bytes = 0;
		win_max_bytes = 0;
	}
	const live::Config &c = h.stream().config();
	u32 frames = ls.real - w.real;
	bool any_lead = ss.lead_win_max != INT64_MIN;
	// how far io-media reads behind the newest frame (negative: ahead)
	i64 behind = ss.served_end <= h.stream().data_off() ? 0 :
		((i64)h.stream().available() - (i64)ss.served_end) / (i64)c.sample_size;
	unsigned reads = ss.reads - w.reads, waited = ss.waited - w.waited;
	u32 evicted = ls.evicted_reads - w.evicted;
	i64 p50 = lags.empty() ? 0 : lags[lags.size() / 2];
	log_msg("h264: %.1f s: %u frames (%.1f fps), %u skips, %u refused; io-media %u reads, %u "
	        "waited (max %u ms), lead %lld/%lld/%lld frames; lag %lld/%lld/%lld ms (%zu TIME, "
	        "%u from the read position, %u not kept), position %.1f s%s; evicted %u, far %u, eof %u, unblocked %u; reader "
	        "%lld frames behind, ring %u frames; data %llu kbit/s, frames avg %u / max %u KB, "
	        "%u IDR",
	        ms / 1000.0, frames, frames * 1000.0 / (ms ? ms : 1),
	        ls.skips - w.skips, refused - w.refused, reads, waited,
	        ss.wait_win_max, any_lead ? (long long)ss.lead_win_min : 0LL,
	        (long long)ss.lead_frames_last, any_lead ? (long long)ss.lead_win_max : 0LL,
	        lags.empty() ? 0LL : (long long)lags.front(), (long long)p50,
	        lags.empty() ? 0LL : (long long)lags.back(), lags.size(), w.lag_read, w.lag_unknown,
	        h.player().stats().max_pos_ms < 0 ? 0.0 : h.player().stats().max_pos_ms / 1000.0,
	        h.video_on() ? "" : ", picture not on yet", evicted, ss.far - w.far, ss.eof - w.eof,
	        ss.unblocked - w.unblocked, (long long)behind, c.ring_frames,
	        ms ? (unsigned long long)(bytes * 8 / ms) : 0ULL,
	        frames ? (unsigned)(bytes / frames / 1024) : 0u, (max_bytes + 1023) / 1024,
	        ls.idr - w.idr);

	unsigned now = log_ms(), held;
	// io-media normally waits for ~every 2nd read (it reads up to the live
	// edge); none at all after it did means it reads elsewhere - maybe
	// frames already gone from the ring (evicted, answered with filler)
	if (waited == 0 && reads > 0 && w.waited_before && h.playing() &&
	    warn_waited.allow(now, &held))
		log_msg("h264: WARNING io-media waited for none of %u reads in %.1f s (it did "
		        "before); %u evicted, reader %lld frames behind (%u more not logged)",
		        reads, ms / 1000.0, evicted, (long long)behind, held);
	if (p50 > kLagWarnMs && warn_lag.allow(now, &held))
		log_msg("h264: WARNING lag median %lld ms, over %lld ms (%u more not logged)",
		        (long long)p50, (long long)kLagWarnMs, held);

	// io-media's own pace: how fast it reads (frames/s against the stream's
	// fps), in what reads, and how long it takes between our answer and its
	// next read when nothing is held up. A whole window behind fps is what
	// the catch-ups make up for.
	f64 secs = ms ? ms / 1000.0 : 1.0;
	u64 read_bytes = ss.served_end > w.served_end ? ss.served_end - w.served_end : 0;
	unsigned turns = ss.turns - w.turns;
	u64 turn_ms = ss.turn_ms_sum - w.turn_ms;
	log_msg("h264: io-media pace: %.2f frames/s read of %u (%.1f reads/s, %.2f MB/s, reads "
	        "%u..%u bytes, %u preads, %u seeks / %u back); turnaround avg %.1f / max %u ms "
	        "(%u reads); catch-ups %u, %u frames dropped; reader at %.1f MiB",
	        read_bytes / (f64)c.sample_size / secs, c.fps, reads / secs,
	        (ss.bytes - w.bytes) / secs / 1e6, ss.read_win_min, ss.read_win_max,
	        ss.preads - w.preads, ss.seeks - w.seeks, ss.backward - w.backward,
	        turns ? (f64)turn_ms / turns : 0.0, ss.turn_win_max, turns,
	        ls.catch_ups - w.win_cu, ls.caught_up - w.win_dropped, ss.served_end / 1048576.0);
	// the moment io-media stops reading up to the live edge (its reads no
	// longer wait for frames): seen ~160 s into every 132 KB stream
	if (w.waited_before && !w.edge_left && reads > 0 && waited * 4 < reads) {
		w.edge_left = true;
		log_msg("h264: io-media no longer waits at the live edge: %.1f s into the stream, "
		        "reading frame %lld at %.1f MiB into the file (%u of %u reads waited)",
		        (now - h.stream().start_ms()) / 1000.0,
		        ss.served_end <= h.stream().data_off() ? 0LL :
		        (long long)((ss.served_end - h.stream().data_off()) / c.sample_size),
		        ss.served_end / 1048576.0, waited, reads);
	}
	if (waited > 0 && waited * 4 >= reads)
		w.waited_before = true;
	w.served_end = ss.served_end;
	w.bytes = ss.bytes;
	w.preads = ss.preads;
	w.seeks = ss.seeks;
	w.backward = ss.backward;
	w.turns = ss.turns;
	w.turn_ms = ss.turn_ms_sum;
	w.win_cu = ls.catch_ups;
	w.win_dropped = ls.caught_up;
	w.real = ls.real;
	w.skips = ls.skips;
	w.refused = refused;
	w.reads = ss.reads;
	w.waited = ss.waited;
	w.evicted = ls.evicted_reads;
	w.far = ss.far;
	w.eof = ss.eof;
	w.unblocked = ss.unblocked;
	w.idr = ls.idr;
	w.lag_unknown = 0;
	w.lag_read = 0;
}

// hw thread, io-media has reported an error: what led up to it, before the
// stream goes. ~50 lines (log.c fsyncs each, ~0.6 s): only on an error.
void dump_error(HwStream &h)
{
	std::vector<ReadRecord> reads = h.server().recent_reads();
	std::vector<PlayEvent> events = h.player().recent_events();
	StreamStats ss = h.server().stats();
	live::Stats ls = h.stream().stats();
	int self = -1, unit = -1;

	cpumon_now(&self, &unit, nullptr);
	log_msg("h264: at the error: %llu frames in, reader at byte %llu of %llu, %u reads "
	        "waiting, %u evicted, ring %u frames; cpu (last second) self %d%%, unit %d%%",
	        (unsigned long long)h.stream().frames(), (unsigned long long)ss.served_end,
	        (unsigned long long)h.stream().available(), ss.waiting_now, ls.evicted_reads,
	        h.stream().config().ring_frames, self, unit);
	log_msg("h264: the last %zu reads (at ms: #seq offset+bytes, frames, lead, answer):",
	        reads.size());
	for (const ReadRecord &r : reads) {
		char fill[64] = "";
		if (r.far)
			std::snprintf(fill, sizeof(fill), ", far: filler");
		else if (r.evicted || r.ahead)
			std::snprintf(fill, sizeof(fill), ", filler: %u evicted, %u not pushed", r.evicted,
			              r.ahead);
		if (r.answered)
			log_msg("h264:   %u: #%u %llu+%u, frames %lld..%lld, lead %lld, %u bytes after %u ms%s",
			        r.at_ms, r.seq, (unsigned long long)r.off, r.nbytes, (long long)r.first,
			        (long long)r.last, (long long)r.lead, r.served, r.waited_ms, fill);
		else
			log_msg("h264:   %u: #%u %llu+%u, frames %lld..%lld, lead %lld, still waiting%s",
			        r.at_ms, r.seq, (unsigned long long)r.off, r.nbytes, (long long)r.first,
			        (long long)r.last, (long long)r.lead, fill);
	}
	log_msg("h264: the last %zu io-media events:", events.size());
	for (const PlayEvent &e : events)
		log_msg("h264:   %u: %s", e.at_ms, Player::describe(e).c_str());
	aoa::slog_snapshot("io-media error");
}

void run()
{
	Window w;
	unsigned window_t0 = 0;
	bool was_playing = false;

	while (!quit) {
		std::vector<u8> next;
		bool have_next = false, do_stop = false, do_restart = false;
		std::string why;
		{
			std::lock_guard<std::mutex> lock(mu);
			if (stop_pending) {
				do_stop = true;
				why = stop_why;
				stop_pending = false;
			}
			if (config_pending) {
				next.swap(config_next);
				have_next = true;
				config_pending = false;
			}
			if (restart_pending && !have_next) {
				next = gate.current();
				do_restart = !next.empty();
			}
			restart_pending = false;
		}
		if (do_stop)
			teardown(why.c_str());
		if (have_next || do_restart) {
			teardown(have_next ? "new config" : "all declared frames used: starting again", End::Restart);
			setup(next);
			w = Window();
			window_t0 = log_ms();
			was_playing = false;
		}

		HwStream *h = hw.get();          // only this thread changes hw
		follow_camera(h != nullptr ? h->video_on() : video_held);
		if (h == nullptr && is_active && log_ms() - kept_since > kKeepScreenMs) {
			log_msg("h264: no new stream after %u s: the screen goes back", kKeepScreenMs / 1000);
			release_held_video(true);
			is_active = false;
		}
		if (h != nullptr) {
			std::string err = h->poll([&w, h](unsigned, i64 pos) {
				bool from_reader = false;
				i64 lag = h->lag_ms(pos, &from_reader);
				if (lag == INT64_MIN) {
					w.lag_unknown++;     // that frame left the ring: no lag for it
				} else if (w.lags.size() < 2000) {
					w.lags.push_back(lag);
					if (from_reader)
						w.lag_read++;
				}
			});
			if (!err.empty()) {
				log_msg("h264: %s", err.c_str());
				teardown("the graph would not play", End::Error);
				status(proto::kH264Refused, "the graph would not play");
				continue;
			}
			const PlayStats &ps = h->player().stats();
			if (ps.error_events > 0) {
				// io-media gave up on the stream: it fell behind past the
				// ring, or the HMI took the video (its media, the rear
				// camera). VCAP is left as it is (End::Error). The stream
				// starts again from the same config, the phone's frames
				// going on into it from the next IDR; errors too often
				// (ErrorRestarts) and the phone is told REFUSED.
				log_msg("h264: io-media error: %s", ps.first_error.c_str());
				dump_error(*h);
				std::vector<u8> again;
				bool other = false, restart = false;
				unsigned recent = 0;
				{
					std::lock_guard<std::mutex> lock(mu);
					other = config_pending || stop_pending;
					again = gate.current();
					restart = !other && !again.empty() && error_restarts.allow(log_ms());
					recent = error_restarts.recent();
				}
				teardown("io-media reported an error", End::Error);
				if (other)
					continue;            // a new config or a stop is next anyway
				if (!restart) {
					log_msg("h264: %u io-media errors in %u s: giving up on H.264 for now",
					        recent, ErrorRestarts::kWindowMs / 1000);
					status(proto::kH264Refused, "io-media error");
					continue;
				}
				log_msg("h264: starting the stream again after the io-media error (%u of %u "
				        "allowed in %u s)", recent, ErrorRestarts::kMax,
				        ErrorRestarts::kWindowMs / 1000);
				{
					std::lock_guard<std::mutex> lock(mu);
					gate.offer(again);   // the phone's copy of it changes nothing
				}
				setup(again);
				w = Window();
				window_t0 = log_ms();
				was_playing = false;
				continue;
			}
			if (h->playing() && !was_playing) {
				was_playing = true;
				log_msg("h264: first IDR in, graph playing");
			}
			// io-media's position is its own clock: catch-ups drop frames
			// it still counts, so it reaches the declared length (and ends
			// with INPUT_EOF / FINISHED, the picture frozen, then black)
			// before Push::Full. Start again a little before that.
			if (ps.input_eof || ps.finished ||
			    live::near_declared_end(ps.max_pos_ms, h->stream().declared(),
			                            h->stream().config().fps, kEndMarginMs)) {
				log_msg("h264: io-media at %.1f s of %.1f s declared (%s), %llu of %u frames "
				        "pushed: starting again",
				        ps.max_pos_ms / 1000.0,
				        h->stream().declared() / (f64)h->stream().config().fps,
				        ps.finished ? "finished" : ps.input_eof ? "input EOF" : "near the end",
				        (unsigned long long)h->stream().frames(), h->stream().declared());
				bool again = false;
				{
					std::lock_guard<std::mutex> lock(mu);
					again = !gate.current().empty();
					restart_pending = again;
				}
				if (!again)
					teardown("io-media ended the stream, no config to start again", End::Stop);
				continue;
			}
			live::Stats now = h->stream().stats();
			unsigned held;
			if (now.evicted_reads > 0 && !evicted_seen) {
				evicted_seen = true;
				if (warn_evicted.allow(log_ms(), &held))
					log_msg("h264: WARNING io-media read a frame no longer kept (more than %u "
					        "frames = %.1f s behind): it got filler (%u more not logged)",
					        h->stream().config().ring_frames, ring_s(h->stream().config()), held);
			}
			if (now.sheds != w.sheds) {
				w.sheds = now.sheds;
				log_msg("h264: over %u ms ahead of the frame clock (the phone sends faster than "
				        "%u fps, or caught up after a stall): dropping frames until on time",
				        kShedAheadMs, h->stream().config().fps);
			}
			h->stream().reader_at(h->server().stats().served_end);
			if (now.catch_ups_done != w.cu_done) {
				// one line per catch-up, when its IDR is in (~5 a minute at most)
				w.cu_done = now.catch_ups_done;
				const live::Stats::CatchUp &cu = now.last_catch_up;
				log_msg("h264: catch-up %u: io-media read %lld frames behind (frame %lld, "
				        "%.1f s into the stream): %u dropped + %u waiting for the IDR, "
				        "IDR in after %llu ms",
				        now.catch_ups_done, (long long)cu.behind, (long long)cu.at_frame,
				        (log_ms() - h->stream().start_ms()) / 1000.0, cu.dropped, cu.wait_idr,
				        (unsigned long long)cu.ms);
			}
			bool wake_tx = false;
			if (h->stream().sync_wanted()) {
				bool cu = h->stream().catching_up();
				if (!cu)   // a catch-up logs its own line
					log_msg("h264: frames were dropped: asking for an IDR");
				std::lock_guard<std::mutex> lock(mu);
				sync_req.want(cu ? "io-media fell behind" : "frames were dropped");
			}
			{
				std::lock_guard<std::mutex> lock(mu);
				wake_tx = queue_sync();   // also one that came too soon before
			}
			if (wake_tx)
				aoa::wake();
			for (const std::string &n : h->server().take_notes())
				if (n.find("unblocked") != std::string::npos || n.find("far read") != std::string::npos ||
				    n.find("opened") != std::string::npos)
					log_msg("h264: server: %s", n.c_str());
			if (log_ms() - window_t0 >= kWindowMs) {
				log_window(*h, w, log_ms() - window_t0);
				window_t0 = log_ms();
			}
		}
		usleep(kTickMs * 1000);
	}
	teardown("the app is stopping");
}

} // namespace

namespace hwvideo {

std::array<u8, proto::kVideoCapsLen> caps(unsigned screen_w, unsigned screen_h)
{
	std::array<u8, proto::kVideoCapsLen> a;
	u8 *out = a.data();

	proto::put_u16(out, screen_w);
	proto::put_u16(out + 2, screen_h);
	proto::put_u16(out + 4, screen_w / 2);
	proto::put_u16(out + 6, screen_h);
	proto::put_u32(out + 8, kMaxFrame);
	out[12] = 1u << (proto::kFmtH264 - 1);
	proto::put_u16(out + 13, kMaxW);
	proto::put_u16(out + 15, kMaxH);
	out[17] = kFps;
	proto::put_u32(out + 18, kMaxFrame);
	proto::put_u16(out + 22, kMaxKbit);
	return a;
}

void set_data_gap_mib(unsigned mib)
{
	data_gap = (u32)mib << 20;
}

void start()
{
	if (thread_started)
		return;
	quit = false;
	try {
		thread = std::thread(run);
		thread_started = true;
	} catch (const std::system_error &) {
		log_msg("h264: no thread: hardware video off");
	}
}

void shutdown()
{
	if (!thread_started)
		return;
	quit = true;
	thread.join();
	thread_started = false;
}

void config(const u8 *payload, unsigned n)
{
	std::vector<u8> p(payload, payload + n);
	{
		std::lock_guard<std::mutex> lock(mu);
		if (gate.offer(p)) {
			error_restarts.reset();      // a new stream from the phone
			config_next.swap(p);
			config_pending = true;
			return;
		}
		if (!hw || config_pending)
			return;                  // on its way: setup() says PLAYING
		queue_status(proto::kH264Playing);
	}
	log_msg("h264: H264_CONFIG again, the same: nothing to do");
	aoa::wake();
}

proto::PicStatus frame(const u8 *data, unsigned size)
{
	using proto::PicStatus;
	bool wake = false;
	PicStatus ack;
	std::string note;                    // logged after the lock: log.c fsyncs
	{
		std::lock_guard<std::mutex> lock(mu);
		if (!hw) {
			refused_total++;
			if (refused_logged++ < kLogRefusals)
				note = gate.taken() ? "the stream is starting" : "before any H264_CONFIG";
			if (gate.taken()) {
				// setup() asks for an IDR when it is done
				ack = PicStatus::Dropped;
			} else {
				if (gate.ask(log_ms())) {
					queue_status(proto::kH264ConfigWanted);
					wake = true;
				}
				ack = PicStatus::Bad;
			}
		} else {
			std::string why;
			live::Push p = hw->push(data, size, &why);
			ack = PicStatus::Shown;
			if (p == live::Push::Ok) {
				win_bytes += size;
				if (size > win_max_bytes)
					win_max_bytes = size;
			}
			if (p == live::Push::Shed || p == live::Push::CatchUp) {
				// logged once per time by the hw thread; the IDR is asked
				// for when the stream is back on its clock / io-media is back
				refused_total++;
				ack = PicStatus::Dropped;
			} else if (p != live::Push::Ok) {
				refused_total++;
				if (refused_logged++ < kLogRefusals)
					note = std::string(live::push_name(p)) + (why.empty() ? "" : ", ") + why;
				ack = p == live::Push::WaitIdr ? PicStatus::Dropped : PicStatus::Bad;
				// WaitIdr: SYNC again after kResyncMs (Config::resync_ms)
				if (p == live::Push::ConfigChanged) {
					if (gate.ask(log_ms())) {
						queue_status(proto::kH264ConfigWanted);
						wake = true;
					}
				} else if (p == live::Push::Full) {
					restart_pending = true;
				}
			}
		}
	}
	if (!note.empty())
		log_msg("h264: frame (%u bytes) refused: %s", size, note.c_str());
	if (wake)
		aoa::wake();
	return ack;
}

void stop(const char *why)
{
	std::lock_guard<std::mutex> lock(mu);
	if (!hw && !gate.taken())
		return;
	stop_pending = true;
	stop_why = why;
	config_pending = false;
	gate.forget();
}

bool status_pop(u8 *code)
{
	const char *why;
	{
		std::lock_guard<std::mutex> lock(mu);
		if (statuses.empty())
			return false;
		*code = statuses.front().first;
		why = statuses.front().second;
		statuses.pop_front();
	}
	if (why != nullptr)
		log_msg("h264: tx H264_STATUS %s (reason: %s)", status_name(*code), why);
	else
		log_msg("h264: tx H264_STATUS %s", status_name(*code));
	return true;
}

bool active()
{
	return is_active;
}

void screen_released(bool released)
{
	screen_free = released;
}

} // namespace hwvideo
