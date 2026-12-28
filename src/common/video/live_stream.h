// live_stream.h - a live H.264 stream as a CS-MP4 (csmp4.h) in memory: the
// header, then frames as the sender pushes them. stream_server.h serves it
// to io-media; tests/test_live.cpp runs it on the build host (pure C++, the
// time is passed in).
//
// What push() does with a frame (one access unit, Annex-B):
//   - nothing before the first IDR: the decoder needs one to start
//   - AUDs dropped, the rest stored with 4-byte lengths, padded to S
//   - a frame too big for S is dropped; if it was a reference frame the
//     frames after it are dropped too, up to the next IDR (they refer to
//     it). The caller asks the sender for an IDR (sync_wanted()).
//   - in-band SPS/PPS different from the configured ones: refused, the
//     caller has to restart with the new config (a new header)
//
// Gap fill (fill()): io-media keeps ~9 frames queued and shows them only
// when more data comes, and skips them then (docs/phone-mirroring.md
// 7.10). So when the stream is two or more frames behind its frame clock
// (frame k due k/fps after the first) and nothing has been pushed for a
// frame period, fill() appends skip frames (h264.h): non-reference P
// frames that repeat the picture, up to one frame short of the clock. A
// sender on time is never filled, a slow one (15 fps) is made up to the
// stream's rate, and a pause is filled at the stream's rate. Skips never
// put the stream ahead of the clock, so they add no latency.
//
// Clock cap (Config::shed_ahead_ms, 0 = off): io-media plays exactly fps,
// so a sender faster than that (26 fps against 25), or a burst after a
// stall, puts the stream ahead of its frame clock and every frame after it
// plays that much later - the lag only grows. When the stream gets more
// than shed_ahead_ms ahead, the frames pushed are dropped (Push::Shed)
// until it is back on the clock, then an IDR is wanted (sync_wanted()) and
// the stream goes on from it. On screen: the picture plays the backlog,
// then jumps to the present.
//
// Catch-up (Config::catch_up_frames, 0 = off): the clock cap watches the
// sender; this watches io-media. When io-media reads slower than fps (too
// many bytes a second: every frame costs S), its read position slides back
// from the newest frame, and once it is past ring_frames it reads frames no
// longer kept (filler: an io-media error). The owner passes io-media's read
// position (reader_at()); more than catch_up_frames behind on two calls in
// a row (one burst of frames from the sender is not enough), the frames
// pushed are dropped (Push::CatchUp): as many as the reader was behind, less
// one. The IDR is asked for (sync_wanted()) one frame before that count, as
// it takes the sender about a frame to answer; frames up to it are refused
// (WaitIdr), and the stream goes on from it with the frame clock moved to it
// (fill() does not make up the gap). Every frame costs io-media the same S
// bytes, an IDR too, so small frequent catch-ups cost it nothing more than
// big rare ones. On screen: a short freeze (the frames dropped), then the
// present. Stats::last_catch_up says how each one went.
//
// Backlog hold (Config::hold_behind_frames, 0 = off): for a sender that
// waits for an ack per frame. io-media's backlog grows over ~2 s before a
// catch-up, so the owner asks hold_sender() before each ack and keeps it
// while io-media has that many whole frames unread: the sender slows down to
// io-media's pace, nothing is dropped and no IDR is needed. One hold lasts
// hold_max_ms at most, then one frame goes (the catch-up stays as the way
// out if io-media doesn't read on). fill() adds nothing while held or with
// that many frames unread, and the frame clock goes on from the next frame:
// skips are frames to read too. Needs reader_at() calls.
//
// Thread-safe: push() from the receiving thread, fill() and read() from the
// server's.
#ifndef COMMON_LIVE_STREAM_H
#define COMMON_LIVE_STREAM_H

#include "csmp4.h"
#include "h264.h"
#include "stream_source.h"

#include "types.h"
#include <mutex>
#include <string>
#include <vector>

namespace live {

struct Config {
	std::vector<u8> sps, pps;   // NAL units, header byte first, no start code
	unsigned fps = 25;
	bool ntsc = false;          // the rate is fps x 1000/1001 (30 -> 29.97): the
	                            // stream's timing, frame clock and gap fill
	u32 sample_size = 32768;    // S, every frame padded to it
	u32 declared = 0;           // frames in the header; 0 = as many as fit in 2 GiB
	bool fill = true;
	unsigned fill_after_ms = 0;      // nothing pushed for this long (0: one frame
	                                 // period) and 2+ frames behind: fill
	unsigned ring_frames = 128;      // frames kept for io-media to read (S each)
	unsigned shed_ahead_ms = 0;      // more ahead of the frame clock: drop up to
	                                 // it, then wait for an IDR (0: never)
	unsigned catch_up_frames = 0;    // io-media reads more frames behind the newest:
	                                 // drop that many, then wait for an IDR (0: never)
	unsigned hold_behind_frames = 0; // hold_sender(): io-media has this many whole
	                                 // frames unread (0: never)
	unsigned hold_max_ms = 500;      // one hold at most this long
	u32 data_gap = 0;                // bytes between the header and frame 0
	                                 // (csmp4::build_header; a test of high offsets)
	unsigned resync_ms = 0;          // frames refused waiting for an IDR this long:
	                                 // sync_wanted() again, and again (0: never).
	                                 // A lost or ignored request never stalls it.

	// ms per fps frames: 1000, or 1001 for ntsc
	unsigned unit_ms() const { return ntsc ? 1001 : 1000; }
	// When frame k is due after frame 0, in ms (rounded down)
	u64 frame_ms(u64 k) const { return fps ? k * unit_ms() / fps : 0; }
	// Frames due in ms (rounded down)
	u64 frames_in(u64 ms) const { return ms * fps / unit_ms(); }
	f64 rate() const { return fps * 1000.0 / unit_ms(); }
};

enum class Push {
	Ok,
	WaitIdr,          // dropped: no IDR yet (start, or after a dropped frame)
	TooBig,           // dropped: bigger than S
	Bad,              // dropped: no slice, unparsable, another PPS
	ConfigChanged,    // dropped: in-band SPS/PPS differ: restart with them
	Full,             // dropped: the declared frames are all used: restart
	Shed,             // dropped: the stream is too far ahead of its clock
	CatchUp,          // dropped: io-media reads too far behind, letting it catch up
	NotConfigured,
};
const char *push_name(Push p);

// Is io-media's play position within margin_ms of the declared length?
// io-media's position is its own clock, not the frame it reads: every
// catch-up drops frames the clock still counts, so it reaches the end (and
// ends the stream with INPUT_EOF / FINISHED) before all declared frames
// are pushed. The stream has to start again before that.
inline bool near_declared_end(i64 pos_ms, u32 declared, unsigned fps, unsigned margin_ms,
                              bool ntsc = false)
{
	if (pos_ms < 0 || declared == 0 || fps == 0)
		return false;
	i64 end_ms = (i64)((u64)declared * (ntsc ? 1001 : 1000) / fps);
	return pos_ms + (i64)margin_ms >= end_ms;
}

// Asking the sender for an IDR: at most once per every_ms, and a request
// that comes too soon waits for its turn instead of being dropped (a lost
// request left a restarted stream refusing every frame). Both apps feed it
// sync_wanted() and the start of each stream; Config::resync_ms asks again
// while the IDR does not come. Pure, no locking (one owner), now_ms may wrap.
class IdrRequest {
public:
	explicit IdrRequest(unsigned every_ms) : every_ms_(every_ms) {}

	// An IDR is wanted; why: a static string, for the log.
	void want(const char *why)
	{
		owed_ = true;
		why_ = why;
	}
	// true: ask now (why()). Then nothing until another want().
	bool due(unsigned now_ms)
	{
		if (!owed_ || (asked_ && now_ms - last_ms_ < every_ms_))
			return false;
		owed_ = false;
		asked_ = true;
		last_ms_ = now_ms;
		return true;
	}
	// A new stream: nothing owed, and its first request goes out at once.
	void reset() { owed_ = asked_ = false; }
	bool owed() const { return owed_; }
	const char *why() const { return why_; }

private:
	unsigned every_ms_;
	unsigned last_ms_ = 0;
	bool owed_ = false, asked_ = false;
	const char *why_ = "";
};

// Will the unit's io-media and DM642 take this stream? "" or why not:
// H.264 Baseline (profile 66), level 3.0 at most, at most 720x576
// (io-media refuses wider / taller, FUN_080d1760), frames only, 1..30 fps
// (more than 25 fps above 480 lines failed in hello6). With the unit's
// video path changed for 800 (common/v800/native800.h): max_w 800, and
// max_level 31 (io-media itself refuses only level_idc above 39; Android
// Auto sends 800x480 as Level 3.1).
std::string check_decodable(const h264::Sps &sps, unsigned fps, unsigned max_w = 720,
                            unsigned max_level = 30);

struct Stats {
	u32 frames = 0;        // in the stream (real + skips)
	u32 real = 0, idr = 0, skips = 0;
	u32 too_big = 0, wait_idr = 0, bad = 0, config_changed = 0;
	u32 evicted_reads = 0; // reads of frames no longer kept (got filler)
	u32 max_frame = 0;     // largest frame pushed (bytes, before padding)
	u32 gaps = 0;          // times fill() started filling
	u32 shed = 0;          // frames dropped ahead of the clock
	u32 sheds = 0;         // times the stream got too far ahead
	i64 ahead_ms_max = 0;   // furthest ahead of the clock a frame was pushed
	u32 catch_ups = 0;     // times io-media read too far behind
	u32 caught_up = 0;     // frames dropped while it caught up (not the WaitIdr ones)
	i64 behind_max = 0;    // furthest behind the newest frame io-media read
	struct CatchUp {
		i64 behind = 0;    // how far behind io-media read when it started
		i64 at_frame = 0;  // the frame io-media read then
		u32 dropped = 0;   // frames dropped as CatchUp
		u32 wait_idr = 0;  // then refused waiting for the IDR
		u64 ms = 0;        // from the first frame dropped to the IDR
	};
	CatchUp last_catch_up; // the newest finished one
	u32 catch_ups_done = 0; // finished (the IDR came)
	u32 resyncs = 0;       // IDR asked for again (Config::resync_ms)
	u32 holds = 0;         // hold_sender() started holding
	u32 hold_timeouts = 0; // of them, ended by hold_max_ms
	u64 hold_ms = 0;       // finished holds, together
};

class Stream : public StreamSource {
public:
	// Build the header; drops whatever was there. "" or what is wrong.
	std::string configure(const Config &c);
	const Config &config() const { return cfg_; }
	const h264::Sps &sps() const { return sps_; }
	bool skips_possible() const { return skip_ok_; }

	Push push(const u8 *annexb, usize n, u64 now_ms, std::string *why = nullptr);
	// Appends skip frames if a gap calls for it; returns how many.
	unsigned fill(u64 now_ms) override;
	// End of stream: reads past the last frame get EOF from now on.
	void finish() override;
	bool finished() const override;
	// An IDR is wanted from the sender (a frame was dropped); cleared by
	// the call.
	bool sync_wanted();
	// io-media has read up to byte served_end (the server's highest answered
	// offset): drives the catch-up. Any thread, e.g. the owner's poll.
	void reader_at(u64 served_end);
	bool catching_up() const;
	// Before acking a frame to a sender that waits for it: true = not yet,
	// io-media (read up to served_end, as in reader_at()) has too much
	// unread. Ask again until false, then ack.
	bool hold_sender(u64 served_end, u64 now_ms);
	// Whole frames pushed that io-media hasn't read, at served_end.
	i64 unread(u64 served_end) const;

	// ---- serving ----
	u64 data_off() const override { return data_off_; }
	u32 sample_size() const override { return cfg_.sample_size; }
	u32 declared() const override { return declared_; }
	u64 total() const override { return data_off_ + (u64)declared_ * cfg_.sample_size; }
	unsigned slots_per_s() const override { return cfg_.fps; }
	// Bytes [0, available()) exist now.
	u64 available() const override;
	u64 frames() const override;
	// ReadInfo (stream_source.h): what one read() served as filler instead
	// of frames; evicted = past ring_frames, ahead = not pushed yet (a far read).
	// Copy [off, off + n) into dst; n is clamped at total(). Bytes past
	// available() (a "far" read) come as filler frames. Returns the count.
	usize read(u64 off, u8 *dst, usize n, ReadInfo *info = nullptr) override;
	// When frame k was pushed (real or skip), or -1 if unknown / no longer kept.
	i64 push_ms(u64 k) const;
	// The frame io-media shows at its TIME position pos_ms, or -1. Its
	// clock runs on through anything not in the stream (a catch-up's
	// dropped stretch, a pause), so once that happened, or the position
	// maps to a frame io-media hasn't read yet, the frame comes from the
	// read position instead: the frame being read minus the frames
	// io-media holds before showing (measured while the position was
	// good, ~9 at first). *from_reader says which.
	i64 shown_frame(i64 pos_ms, bool *from_reader = nullptr);
	bool started() const;        // the first IDR is in
	u64 start_ms() const;   // when it came
	Stats stats() const;

private:
	void store(const std::vector<u8> &sample, u64 now_ms);
	i64 unread_locked(u64 served_end) const;
	void end_hold(u64 now_ms);
	void clock_to_now(u64 now_ms, bool reading);

	mutable std::mutex mu_;
	Config cfg_;
	h264::Sps sps_;
	h264::Pps pps_;
	bool skip_ok_ = false;
	std::vector<u8> header_;
	u64 data_off_ = 0;
	u32 declared_ = 0;

	std::vector<u8> ring_;          // ring_frames * S
	std::vector<i64> ring_ms_;
	u64 frames_ = 0;
	bool started_ = false, need_idr_ = false, finished_ = false, sync_ = false;
	u64 t0_ms_ = 0, last_push_ms_ = 0;
	bool filling_ = false, shedding_ = false;
	bool idr_waiting_ = false; // refusing WaitIdr since idr_wait_ms_ (or the last resync)
	u64 idr_wait_ms_ = 0;
	bool catching_ = false;    // io-media too far behind: dropping until the IDR after it caught up
	bool caught_ = false;      // enough dropped, the IDR asked for: waiting for it
	unsigned over_ = 0;        // reader_at() calls in a row over catch_up_frames behind
	u32 drop_target_ = 0;      // frames to drop in this catch-up
	u64 cu_t0_ms_ = 0;         // its first frame dropped
	Stats::CatchUp cu_;        // this catch-up so far
	bool holding_ = false;     // hold_sender() says wait, since hold_t0_ms_
	u64 hold_t0_ms_ = 0;
	bool hold_reading_ = false; // io-media had read frames when it started
	bool held_ended_ = false;  // a hold ended at hold_end_ms_, its next frame not here yet
	u64 hold_end_ms_ = 0;
	bool clock_moved_ = false; // a hold moved the frame clock: TIME no longer gives the frame
	u64 served_ = 0;           // io-media has read up to this byte (reader_at(), hold_sender())
	i64 reading_ = -1;         // the frame io-media reads (reader_at()), -1 = unknown
	f64 held_ = 9.0;           // frames io-media holds between reading and showing (smoothed)
	unsigned prev_ref_frame_num_ = 0, last_poc_lsb_ = 0;
	std::vector<u8> sample_, filler_;
	Stats st_;
};

} // namespace live

#endif
