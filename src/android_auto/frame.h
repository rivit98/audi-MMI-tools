// frame.h - the Android Auto Protocol (AAP) frame layer: what goes over the
// accessory's bulk pipes, both ways, once AOA is up.
//
//   frame = channel u8 | flags u8 | size u16 BE | [total u32 BE] | payload
//
//   flags  bit 0  FIRST   first frame of a message
//          bit 1  LAST    last frame of a message (FIRST|LAST = the whole
//                         message in one frame, "bulk")
//          bit 2  CONTROL a control message (CHANNEL_OPEN_*) on a service
//                         channel; channel 0's own messages don't set it
//          bit 3  ENCRYPTED  payload is TLS records
//   total  only on a FIRST frame that is not also LAST: the size of the
//          whole message (plaintext)
//   size   of this frame's payload as sent (ciphertext when encrypted)
//
// A message (after reassembly and decryption) is a 16-bit BE message id
// followed by a protobuf, or raw bytes for some (version, TLS, media).
// Each frame of a message is encrypted on its own; frames of different
// channels may interleave (the phone's video and audio do).
//
// Pure C++, no I/O: tests/test_android_auto.cpp.
#ifndef ANDROID_AUTO_FRAME_H
#define ANDROID_AUTO_FRAME_H

#include <cstddef>
#include "types.h"
#include <cstring>
#include <vector>

#include "usb_chunk.h"

namespace aap {

constexpr u8 kFirst = 1 << 0;
constexpr u8 kLast = 1 << 1;
constexpr u8 kBulk = kFirst | kLast;
constexpr u8 kControl = 1 << 2;
constexpr u8 kEncrypted = 1 << 3;

// Largest plaintext per frame the head unit sends (aasdk's
// cMaxFramePayloadSize); the phone uses the same.
constexpr usize kMaxFramePlain = 0x4000;
// Largest frame payload accepted from the phone: 16 KB of plaintext plus
// TLS record overhead, with room to spare.
constexpr usize kMaxFramePayload = 0x4000 + 2048;

struct Frame {
	u8        channel;
	u8        flags;
	u32       total;       // FIRST-only frames, else 0
	const u8 *payload;
	usize         size;
	// The bytes already received after this frame (the next frame's
	// header, if the stream is in step): for diagnostics only.
	const u8 *after = nullptr;
	usize     after_n = 0;
};

inline usize header_size(u8 flags)
{
	return (flags & kBulk) == kFirst ? 8 : 4;
}

// Whether p[0..n) starts like a frame from the phone: a channel below 16,
// no flag bits above kEncrypted, a size within kMaxFramePayload and, for
// an encrypted frame with its first payload bytes at hand, a TLS 1.2
// application-data record header (17 03 03). 1 = plausible, 0 = not,
// -1 = fewer than 4 bytes to judge by. For diagnostics after a decrypt
// failure: a plausible next frame means the failed one was damaged in
// place; an implausible one means bytes went missing and the stream
// slipped.
inline int plausible_header(const u8 *p, usize n)
{
	if (p == nullptr || n < 4)
		return -1;
	if (p[0] >= 16 || (p[1] & 0xf0) != 0)
		return 0;
	usize size = (usize)p[2] << 8 | p[3];
	if (size == 0 || size > kMaxFramePayload)
		return 0;
	usize hs = header_size(p[1]);
	if ((p[1] & kEncrypted) && n >= hs + 3 &&
	    !(p[hs] == 0x17 && p[hs + 1] == 0x03 && p[hs + 2] == 0x03))
		return 0;
	return 1;
}

// Whether p[0..n) starts a frame the phone sends after the TLS handshake:
// plausible_header() and also encrypted, holding exactly one TLS 1.2
// application-data record (its length = the frame's size - 5). Ciphertext
// matches this by chance about once in 2^40 positions, so it is what the
// decoder looks for to get back in step after bytes went missing.
// 1 = yes, 0 = no, -1 = too few bytes to judge.
inline int encrypted_frame_start(const u8 *p, usize n)
{
	if (n < 4)
		return -1;
	if (p[0] >= 16 || (p[1] & 0xf0) != 0 || !(p[1] & kEncrypted))
		return 0;
	usize size = (usize)p[2] << 8 | p[3];
	if (size < 5 + 16 || size > kMaxFramePayload)
		return 0;
	usize hs = header_size(p[1]);
	if (n < hs + 5)
		return -1;
	const u8 *r = p + hs;
	return r[0] == 0x17 && r[1] == 0x03 && r[2] == 0x03 &&
	       ((usize)r[3] << 8 | r[4]) == size - 5 ? 1 : 0;
}

// One frame: header + payload into out (appended).
inline void put_frame(std::vector<u8> &out, u8 channel, u8 flags, u32 total,
                      const u8 *payload, usize size)
{
	out.push_back(channel);
	out.push_back(flags);
	out.push_back((u8)(size >> 8));
	out.push_back((u8)size);
	if (header_size(flags) == 8) {
		out.push_back((u8)(total >> 24));
		out.push_back((u8)(total >> 16));
		out.push_back((u8)(total >> 8));
		out.push_back((u8)total);
	}
	out.insert(out.end(), payload, payload + size);
}

// Splits a byte stream (bulk IN reads, any boundaries) into frames.
class Decoder {
public:
	enum class Result { Ok, Bad };

	// Calls on_frame(const Frame &) for every complete frame in the bytes
	// so far. Bad: a frame larger than kMaxFramePayload (the stream is out
	// of step; the session drops the link).
	//
	// With set_resync_on_bad(true) a frame too large means bytes went
	// missing: instead of Bad, the decoder looks for the next encrypted
	// frame (resync) and take_slip() says so once.
	template <class F>
	Result feed(const u8 *p, usize n, F &&on_frame)
	{
		buf_.insert(buf_.end(), p, p + n);
		usize off = 0;
		Result r = Result::Ok;
		for (;;) {
			if (scanning_ && !scan(off))
				break;
			usize avail = buf_.size() - off;
			if (avail < 4)
				break;
			const u8 *h = buf_.data() + off;
			usize hs = header_size(h[1]);
			usize size = (usize)h[2] << 8 | h[3];
			if (size > kMaxFramePayload) {
				if (resync_on_bad_) {
					slipped_ = true;
					scanning_ = true;
					off++;
					skipped_++;
					continue;
				}
				r = Result::Bad;
				off = buf_.size();
				break;
			}
			if (avail < hs + size)
				break;
			Frame f;
			f.channel = h[0];
			f.flags = h[1];
			f.total = hs == 8 ? (u32)h[4] << 24 | (u32)h[5] << 16 |
			                    (u32)h[6] << 8 | h[7] : 0;
			f.payload = h + hs;
			f.size = size;
			f.after = h + hs + size;
			f.after_n = avail - hs - size;
			resync_req_ = false;
			on_frame(f);
			if (resync_req_) {
				// The frame was not what its header said: the next one
				// may start inside it.
				resync_req_ = false;
				scanning_ = true;
				off++;
				skipped_++;
				continue;
			}
			off += hs + size;
		}
		buf_.erase(buf_.begin(), buf_.begin() + (isize)off);
		return r;
	}
	// From on_frame: this frame is damaged (it did not decrypt). The
	// decoder looks for the next encrypted frame from the byte after its
	// first, not after its end.
	void resync() { resync_req_ = true; }
	void set_resync_on_bad(bool on) { resync_on_bad_ = on; }
	// Outside feed(): the frame at the front never completed (its end was
	// lost and the phone waits for our ack). Look for the next encrypted
	// frame inside what is there, on the next feed() (an empty one too).
	void skip_partial()
	{
		if (buf_.empty() || scanning_)
			return;
		buf_.erase(buf_.begin());
		skipped_++;
		scanning_ = true;
	}
	// True once after a frame too large made the decoder resync.
	bool take_slip()
	{
		bool s = slipped_;
		slipped_ = false;
		return s;
	}
	bool scanning() const { return scanning_; }
	// Bytes thrown away looking for a frame start, in all.
	u64 skipped() const { return skipped_; }
	void reset()
	{
		buf_.clear();
		scanning_ = resync_req_ = slipped_ = false;
	}
	usize pending() const { return buf_.size(); }

private:
	// Moves off to the next encrypted frame start. False: none yet (off
	// stays where one may start once more bytes come).
	bool scan(usize &off)
	{
		usize start = off;
		for (; off < buf_.size(); off++) {
			int m = encrypted_frame_start(buf_.data() + off, buf_.size() - off);
			if (m == 1) {
				skipped_ += off - start;
				scanning_ = false;
				return true;
			}
			if (m < 0)
				break;
		}
		skipped_ += off - start;
		return false;
	}

	std::vector<u8> buf_;
	bool            scanning_ = false;
	bool            resync_req_ = false;
	bool            resync_on_bad_ = false;
	bool            slipped_ = false;
	u64             skipped_ = 0;
};

// Reassembles the frames of each channel into messages (after decryption).
class Assembler {
public:
	enum class Result { Partial, Done, Bad };

	// plain = this frame's plaintext. Done: message(channel) holds the
	// whole message, until the next add() on that channel.
	Result add(u8 channel, u8 flags, const u8 *plain, usize n)
	{
		Chan &c = ch_[channel];
		if (flags & kFirst) {
			c.msg.clear();
			c.open = true;
		} else if (!c.open) {
			return Result::Bad;              // MIDDLE / LAST without a FIRST
		}
		if (c.msg.size() + n > kMaxMessage) {
			c.open = false;
			return Result::Bad;
		}
		c.msg.insert(c.msg.end(), plain, plain + n);
		if (flags & kLast) {
			c.open = false;
			return Result::Done;
		}
		return Result::Partial;
	}
	const std::vector<u8> &message(u8 channel) const { return ch_[channel].msg; }
	void reset()
	{
		for (Chan &c : ch_) {
			c.msg.clear();
			c.open = false;
		}
	}

	// A video frame at 800x480 stays far below this.
	static constexpr usize kMaxMessage = 4u << 20;

private:
	struct Chan {
		std::vector<u8> msg;
		bool                 open = false;
	};
	Chan ch_[256];
};

// Message id (16-bit BE) at the start of a message; false if too short.
inline bool message_id(const std::vector<u8> &m, u16 &id)
{
	if (m.size() < 2)
		return false;
	id = (u16)(m[0] << 8 | m[1]);
	return true;
}

} // namespace aap

#endif
