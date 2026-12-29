// hwvideo.h - the phone's H.264 stream on the screen through the unit's
// DM642 decoder (common/video/hw_stream.h; protocol: proto.h H264_CONFIG, format
// kFmtH264, H264_STATUS). It runs its own thread ("hw"), which starts,
// polls and stops the stream.
//
//   usbd thread   hwvideo::config() (H264_CONFIG), hwvideo::frame() (a
//                 complete frame), hwvideo::stop() (VIDEO_STOP, link down)
//   manager       hwvideo::status_pop() -> H264_STATUS frames
//   main loop     hwvideo::active(): while true the screen belongs to the
//                 video; close the CPU-drawn screen, open it again after
//
// Writes "h264:" lines to the app's log: the config, the stream's start
// and end, refused frames, and every 10 s frames in / skips / io-media's
// reads and lag.
#ifndef AUDI_STREAM_HWVIDEO_H
#define AUDI_STREAM_HWVIDEO_H

#include <array>
#include "types.h"

#include "proto.h"
#include "vout.h"

namespace hwvideo {

// The limits announced in VIDEO_CAPS (docs/phone-mirroring.md 7.10).
constexpr unsigned kMaxW = 720;
constexpr unsigned kMaxH = 576;
constexpr unsigned kFps = 25;
// Every frame is padded to the phone's frame size, and io-media reads it all:
// 256 KB frames (6.7 MB/s) are more than it reads in time, 128 KB ones keep up.
constexpr u32 kMaxFrame = 128u * 1024;
// The highest H.264 rate the phone may use: 6 Mbit/s looks no better than 4
// on the screen and only costs bigger IDRs.
constexpr unsigned kMaxKbit = 4000;

// VIDEO_CAPS payload: the screen as the landscape box, its left half as the
// portrait box (both kept on the wire, unused by the H.264 stream), only the
// H.264 format bit and the limits above.
std::array<u8, proto::kVideoCapsLen> caps(unsigned screen_w, unsigned screen_h);

// A test of io-media at high read offsets (before start()): every stream's
// frame 0 that many MiB into the file (at most 1000); fewer frames fit
// before 2 GiB, so the streams start again sooner. 0 = off.
void set_data_gap_mib(unsigned mib);
void start();
void shutdown();

void config(const u8 *payload, unsigned n);
// One frame (Annex-B). Returns how it went, for VIDEO_ACKS.
proto::PicStatus frame(const u8 *data, unsigned size);
void stop(const char *why);

// Manager thread: next H264_STATUS code, true if there was one.
bool status_pop(u8 *code);
// Main loop: the video has (or is about to have) the screen.
bool active();
// Main loop: its own screen is closed (true) or up (false). The picture goes
// on only while it is closed: closing it later shows the HMI's displayables,
// which would cover the picture (a restart after an io-media error raced
// the main loop's screen this way).
void screen_released(bool released);

} // namespace hwvideo

#endif
