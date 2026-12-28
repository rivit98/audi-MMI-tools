// live_stream.cpp - see live_stream.h.
#include "live_stream.h"
#include "types.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace live {

namespace {

// After a hold the sender's next frame takes a round trip and its own frame
// period: no gap fill for this long.
constexpr unsigned kAfterHoldMs = 100;

bool same(const h264::Nal &nal, const std::vector<u8> &v)
{
	return nal.n == v.size() && std::memcmp(nal.p, v.data(), nal.n) == 0;
}

} // namespace

const char *push_name(Push p)
{
	switch (p) {
	case Push::Ok: return "ok";
	case Push::WaitIdr: return "waiting for an IDR";
	case Push::TooBig: return "too big";
	case Push::Bad: return "bad";
	case Push::ConfigChanged: return "SPS/PPS changed";
	case Push::Full: return "stream full";
	case Push::Shed: return "ahead of the clock";
	case Push::CatchUp: return "io-media catching up";
	case Push::NotConfigured: return "not configured";
	}
	return "?";
}

std::string check_decodable(const h264::Sps &s, unsigned fps, unsigned max_w, unsigned max_level)
{
	if (s.profile != 66)
		return "profile " + std::to_string(s.profile) + ", not Baseline (66)";
	if (s.level > max_level)
		return "level " + std::to_string(s.level / 10) + "." + std::to_string(s.level % 10) +
		       ", above " + std::to_string(max_level / 10) + "." + std::to_string(max_level % 10);
	if (s.width > max_w || s.height > 576)
		return std::to_string(s.width) + "x" + std::to_string(s.height) +
		       ": io-media takes at most " + std::to_string(max_w) + "x576";
	if (!s.frame_mbs_only)
		return "interlaced (field) coding";
	if (fps == 0 || fps > 30)
		return std::to_string(fps) + " fps: 1..30 only";
	if (fps > 25 && s.height > 480)
		return "more than 25 fps above 480 lines";
	return "";
}

std::string Stream::configure(const Config &c)
{
	std::lock_guard<std::mutex> lock(mu_);

	header_.clear();
	ring_.clear();
	ring_ms_.clear();
	frames_ = 0;
	started_ = need_idr_ = finished_ = sync_ = filling_ = shedding_ = false;
	idr_waiting_ = false;
	idr_wait_ms_ = 0;
	catching_ = caught_ = false;
	over_ = 0;
	drop_target_ = 0;
	cu_t0_ms_ = 0;
	cu_ = Stats::CatchUp();
	holding_ = hold_reading_ = held_ended_ = clock_moved_ = false;
	hold_t0_ms_ = hold_end_ms_ = 0;
	served_ = 0;
	t0_ms_ = last_push_ms_ = 0;
	prev_ref_frame_num_ = last_poc_lsb_ = 0;
	st_ = Stats();
	declared_ = 0;
	data_off_ = 0;

	cfg_ = c;
	if (cfg_.ring_frames < 8)
		cfg_.ring_frames = 8;
	std::string err = h264::parse_sps(c.sps.data(), c.sps.size(), sps_);
	if (err.empty())
		err = h264::parse_pps(c.pps.data(), c.pps.size(), pps_);
	if (!err.empty())
		return err;
	if (pps_.sps_id != sps_.id)
		return "the PPS refers to another SPS";
	if (c.sample_size < 4096 || c.sample_size > 1024 * 1024)
		return "sample size must be 4 KB..1 MB";
	skip_ok_ = h264::skip_supported(sps_, pps_).empty();

	if (c.data_gap > csmp4::kMaxStreamBytes / 2)
		return "data gap over 1 GiB";
	u32 most = csmp4::max_frames(c.sample_size, 4096 + c.data_gap);
	declared_ = c.declared == 0 || c.declared > most ? most : c.declared;
	err = csmp4::build_header(c.sps, c.pps, c.fps, c.sample_size, declared_, header_, false,
	                          c.data_gap, c.ntsc);
	if (!err.empty()) {
		declared_ = 0;
		return err;
	}
	data_off_ = header_.size() + c.data_gap;
	ring_.assign((usize)cfg_.ring_frames * c.sample_size, 0);
	ring_ms_.assign(cfg_.ring_frames, -1);
	csmp4::filler_sample(c.sample_size, filler_);
	return "";
}

void Stream::store(const std::vector<u8> &sample, u64 now_ms)
{
	usize slot = (usize)(frames_ % cfg_.ring_frames);
	std::memcpy(ring_.data() + slot * cfg_.sample_size, sample.data(), cfg_.sample_size);
	ring_ms_[slot] = (i64)now_ms;
	frames_++;
	st_.frames = (u32)frames_;
}

Push Stream::push(const u8 *annexb, usize n, u64 now_ms, std::string *why)
{
	std::lock_guard<std::mutex> lock(mu_);
	auto fail = [&](Push p, const std::string &w) {
		if (why != nullptr)
			*why = w;
		return p;
	};

	if (header_.empty())
		return fail(Push::NotConfigured, "no config");
	if (finished_)
		return fail(Push::Full, "the stream has ended");
	if (frames_ >= declared_)
		return fail(Push::Full, "all declared frames used");

	std::vector<h264::Nal> nals = h264::split_annexb(annexb, n);
	const h264::Nal *first = nullptr;
	bool ref = false;
	for (const h264::Nal &nal : nals) {
		u8 t = nal.type();
		if ((t == h264::kSps && !same(nal, cfg_.sps)) || (t == h264::kPps && !same(nal, cfg_.pps))) {
			st_.config_changed++;
			return fail(Push::ConfigChanged, t == h264::kSps ? "in-band SPS differs"
			                                                 : "in-band PPS differs");
		}
		if ((t == h264::kSlice || t == h264::kIdr) && first == nullptr)
			first = &nal;
		if ((t == h264::kSlice || t == h264::kIdr) && nal.ref_idc() != 0)
			ref = true;
	}
	if (first == nullptr) {
		st_.bad++;
		return fail(Push::Bad, "no slice in the frame");
	}
	// io-media too far behind: drop the frames it is behind, asking for the
	// IDR a frame before the last of them
	if (catching_ && !caught_) {
		if (cu_t0_ms_ == 0)
			cu_t0_ms_ = now_ms;
		cu_.dropped++;
		st_.caught_up++;
		if (cu_.dropped + 1 >= drop_target_) {
			caught_ = true;
			sync_ = true;
		}
		return fail(Push::CatchUp, "io-media reads too far behind");
	}
	h264::Slice s;
	std::string err = h264::parse_slice(first->p, first->n, sps_, pps_, s);
	if (!err.empty()) {
		st_.bad++;
		return fail(Push::Bad, err);
	}
	// ahead of the frame clock (frame k due k / rate after the first): drop
	// until it is back on it, then go on from an IDR
	if (started_ && cfg_.shed_ahead_ms != 0) {
		i64 ahead = (i64)cfg_.frame_ms(frames_) - (i64)(now_ms - t0_ms_);
		if (!shedding_ && ahead > (i64)cfg_.shed_ahead_ms) {
			shedding_ = true;
			st_.sheds++;
		}
		if (shedding_) {
			if (ahead > 0) {
				st_.shed++;
				need_idr_ = true;
				return fail(Push::Shed, std::to_string(ahead) + " ms ahead");
			}
			shedding_ = false;
			sync_ = true;
		}
	}
	if ((!started_ || need_idr_) && !s.idr()) {
		st_.wait_idr++;
		if (catching_) {
			cu_.wait_idr++;
			if (cu_t0_ms_ == 0)
				cu_t0_ms_ = now_ms;
		}
		// the request for it may have been lost (or ignored): ask again
		if (cfg_.resync_ms != 0) {
			if (!idr_waiting_) {
				idr_waiting_ = true;
				idr_wait_ms_ = now_ms;
			} else if (now_ms - idr_wait_ms_ >= cfg_.resync_ms) {
				idr_wait_ms_ = now_ms;
				sync_ = true;
				st_.resyncs++;
			}
		}
		return fail(Push::WaitIdr, started_ ? "after dropped frames" : "before the first");
	}

	std::vector<std::pair<const u8 *, usize>> parts;
	usize bytes = 0;
	for (const h264::Nal &nal : nals) {
		parts.emplace_back(nal.p, nal.n);
		if (nal.type() != h264::kAud)
			bytes += 4 + nal.n;
	}
	if (bytes > st_.max_frame)
		st_.max_frame = (u32)bytes;
	err = csmp4::make_sample_nals(parts, cfg_.sample_size, sample_);
	if (!err.empty()) {
		st_.too_big++;
		if (ref || s.idr()) {
			need_idr_ = true;
			sync_ = true;
		}
		return fail(Push::TooBig, err);
	}

	if (!started_) {
		started_ = true;
		t0_ms_ = now_ms;
	}
	if (catching_ && s.idr()) {
		// the frame clock goes on from this IDR: the dropped stretch is
		// not filled with skips (more bytes for io-media)
		u64 at = cfg_.frame_ms(frames_);
		if (now_ms >= at)
			t0_ms_ = now_ms - at;
		catching_ = caught_ = false;
		cu_.ms = cu_t0_ms_ == 0 || now_ms < cu_t0_ms_ ? 0 : now_ms - cu_t0_ms_;
		st_.last_catch_up = cu_;
		st_.catch_ups_done++;
	}
	if (held_ended_) {
		held_ended_ = false;
		clock_to_now(now_ms, hold_reading_);
	}
	need_idr_ = false;
	idr_waiting_ = false;
	if (started_) {
		i64 ahead = (i64)cfg_.frame_ms(frames_) - (i64)(now_ms - t0_ms_);
		if (ahead > st_.ahead_ms_max)
			st_.ahead_ms_max = ahead;
	}
	if (ref)
		prev_ref_frame_num_ = s.frame_num;
	last_poc_lsb_ = s.poc_lsb;
	store(sample_, now_ms);
	last_push_ms_ = now_ms;
	filling_ = false;
	st_.real++;
	if (s.idr())
		st_.idr++;
	return Push::Ok;
}

unsigned Stream::fill(u64 now_ms)
{
	std::lock_guard<std::mutex> lock(mu_);
	unsigned added = 0;

	if (!cfg_.fill || !skip_ok_ || !started_ || need_idr_ || finished_ || header_.empty())
		return 0;
	// a hold nobody asks about any more (the sender went) ends by itself
	if (holding_ && now_ms - hold_t0_ms_ < cfg_.hold_max_ms)
		return 0;
	if (holding_)
		end_hold(now_ms);
	if (held_ended_) {
		if (now_ms - hold_end_ms_ < kAfterHoldMs)
			return 0;
		held_ended_ = false;            // the sender has nothing new: fill from here
		clock_to_now(now_ms, hold_reading_);
	}
	// skips are frames to read too: none while io-media has enough unread
	if (cfg_.hold_behind_frames != 0 && unread_locked(served_) >= (i64)cfg_.hold_behind_frames) {
		clock_to_now(now_ms, served_ > data_off_);
		return 0;
	}
	unsigned idle = cfg_.fill_after_ms ? cfg_.fill_after_ms : cfg_.unit_ms() / cfg_.fps;
	if (now_ms < last_push_ms_ + idle)
		return 0;
	// frames due by now on the frame clock (frame k at k / rate after the
	// first); fill up to one short of it, never past
	u64 due = cfg_.frames_in(now_ms - t0_ms_) + 1;
	while (frames_ + 1 < due && frames_ < declared_) {
		unsigned max_fn = 1u << sps_.log2_max_frame_num;
		unsigned max_poc = 1u << sps_.log2_max_poc_lsb;
		last_poc_lsb_ = (last_poc_lsb_ + 1) % max_poc;
		std::vector<u8> nal =
			h264::skip_slice(sps_, pps_, (prev_ref_frame_num_ + 1) % max_fn, last_poc_lsb_);
		std::vector<std::pair<const u8 *, usize>> parts{{nal.data(), nal.size()}};
		if (!csmp4::make_sample_nals(parts, cfg_.sample_size, sample_).empty())
			break;
		if (!filling_) {
			filling_ = true;
			st_.gaps++;
		}
		store(sample_, now_ms);
		last_push_ms_ = now_ms;
		st_.skips++;
		added++;
	}
	return added;
}

void Stream::finish()
{
	std::lock_guard<std::mutex> lock(mu_);
	finished_ = true;
}

bool Stream::finished() const
{
	std::lock_guard<std::mutex> lock(mu_);
	return finished_;
}

bool Stream::sync_wanted()
{
	std::lock_guard<std::mutex> lock(mu_);
	bool s = sync_;
	sync_ = false;
	return s;
}

void Stream::reader_at(u64 served_end)
{
	std::lock_guard<std::mutex> lock(mu_);
	served_ = std::max(served_, served_end);
	if (!started_ || served_end <= data_off_)
		return;
	i64 reading = (i64)((served_end - data_off_) / cfg_.sample_size);
	reading_ = reading;
	if (cfg_.catch_up_frames == 0)
		return;
	i64 behind = (i64)frames_ - reading;
	if (behind > st_.behind_max)
		st_.behind_max = behind;
	if (catching_)
		return;
	if (behind <= (i64)cfg_.catch_up_frames) {
		over_ = 0;
		return;
	}
	if (++over_ < 2)
		return;                          // maybe a burst from the sender: look again
	over_ = 0;
	catching_ = true;
	need_idr_ = true;                    // no gap fill, and an IDR to go on from
	drop_target_ = behind > 1 ? (u32)(behind - 1) : 1;
	cu_ = Stats::CatchUp();
	cu_.behind = behind;
	cu_.at_frame = reading;
	cu_t0_ms_ = 0;
	caught_ = drop_target_ <= 1;         // nothing to drop: the IDR at once
	if (caught_)
		sync_ = true;
	st_.catch_ups++;
}

i64 Stream::unread_locked(u64 served_end) const
{
	if (cfg_.sample_size == 0)
		return 0;
	u64 end = data_off_ + frames_ * cfg_.sample_size;
	u64 at = std::max(served_end, data_off_);
	return at >= end ? 0 : (i64)((end - at) / cfg_.sample_size);
}

i64 Stream::unread(u64 served_end) const
{
	std::lock_guard<std::mutex> lock(mu_);
	return unread_locked(served_end);
}

// The next frame is due now, if the clock had it due earlier. reading:
// io-media's own clock runs already, so it no longer matches the frames.
void Stream::clock_to_now(u64 now_ms, bool reading)
{
	u64 at = cfg_.frame_ms(frames_);
	if (now_ms <= t0_ms_ + at)
		return;
	t0_ms_ = now_ms - at;
	if (reading)
		clock_moved_ = true;
}

void Stream::end_hold(u64 now_ms)
{
	if (!holding_)
		return;
	holding_ = false;
	held_ended_ = true;
	hold_end_ms_ = now_ms;
	st_.hold_ms += now_ms - hold_t0_ms_;
}

bool Stream::hold_sender(u64 served_end, u64 now_ms)
{
	std::lock_guard<std::mutex> lock(mu_);
	served_ = std::max(served_, served_end);
	// dropping frames or waiting for an IDR: they have to come
	if (cfg_.hold_behind_frames == 0 || !started_ || catching_ || need_idr_ || finished_ ||
	    unread_locked(served_end) < (i64)cfg_.hold_behind_frames) {
		end_hold(now_ms);
		return false;
	}
	if (!holding_) {
		holding_ = true;
		hold_t0_ms_ = now_ms;
		hold_reading_ = served_end > data_off_;
		st_.holds++;
	} else if (now_ms - hold_t0_ms_ >= cfg_.hold_max_ms) {
		st_.hold_timeouts++;
		end_hold(now_ms);
		return false;
	}
	return true;
}

bool Stream::catching_up() const
{
	std::lock_guard<std::mutex> lock(mu_);
	return catching_;
}

u64 Stream::available() const
{
	std::lock_guard<std::mutex> lock(mu_);
	if (header_.empty())
		return 0;
	return data_off_ + frames_ * cfg_.sample_size;
}

u64 Stream::frames() const
{
	std::lock_guard<std::mutex> lock(mu_);
	return frames_;
}

usize Stream::read(u64 off, u8 *dst, usize n, ReadInfo *info)
{
	std::lock_guard<std::mutex> lock(mu_);
	const u64 end_all = data_off_ + (u64)declared_ * cfg_.sample_size;

	if (header_.empty() || off >= end_all)
		return 0;
	if (off + n > end_all)
		n = (usize)(end_all - off);
	usize done = 0;
	while (done < n) {
		u64 at = off + done;
		usize len;
		if (at < header_.size()) {
			len = std::min<usize>(n - done, (usize)(header_.size() - at));
			std::memcpy(dst + done, header_.data() + at, len);
		} else if (at < data_off_) {
			len = std::min<usize>(n - done, (usize)(data_off_ - at));   // the data gap
			std::memset(dst + done, 0, len);
		} else {
			u64 k = (at - data_off_) / cfg_.sample_size;
			u32 j = (u32)((at - data_off_) % cfg_.sample_size);
			len = std::min<usize>(n - done, cfg_.sample_size - j);
			const u8 *src;
			if (k >= frames_) {
				src = filler_.data();                 // far read
				if (info != nullptr)
					info->ahead++;
			} else if (k + cfg_.ring_frames < frames_) {
				src = filler_.data();                 // no longer kept
				st_.evicted_reads++;
				if (info != nullptr)
					info->evicted++;
			} else {
				src = ring_.data() + (usize)(k % cfg_.ring_frames) * cfg_.sample_size;
			}
			std::memcpy(dst + done, src + j, len);
		}
		done += len;
	}
	return n;
}

i64 Stream::push_ms(u64 k) const
{
	std::lock_guard<std::mutex> lock(mu_);
	if (k >= frames_ || k + cfg_.ring_frames < frames_ || ring_ms_.empty())
		return -1;
	return ring_ms_[(usize)(k % cfg_.ring_frames)];
}

i64 Stream::shown_frame(i64 pos_ms, bool *from_reader)
{
	std::lock_guard<std::mutex> lock(mu_);
	if (from_reader != nullptr)
		*from_reader = false;
	if (pos_ms < 0)
		return -1;
	i64 k = (i64)cfg_.frames_in((u64)pos_ms);
	if (reading_ < 0)
		return k;                       // no read position: the clock only
	if (st_.catch_ups == 0 && !clock_moved_ && k < reading_) {
		// a good position: how many frames io-media holds, smoothed
		held_ = 0.75 * held_ + 0.25 * (f64)(reading_ - k);
		return k;
	}
	if (from_reader != nullptr)
		*from_reader = true;
	i64 held = (i64)(held_ + 0.5);
	return reading_ > held ? reading_ - held : 0;
}

bool Stream::started() const
{
	std::lock_guard<std::mutex> lock(mu_);
	return started_;
}

u64 Stream::start_ms() const
{
	std::lock_guard<std::mutex> lock(mu_);
	return t0_ms_;
}

Stats Stream::stats() const
{
	std::lock_guard<std::mutex> lock(mu_);
	return st_;
}

} // namespace live
