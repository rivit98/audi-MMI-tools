// native.h - Android Auto's own H.264 on the screen, as the phone sends it:
// 800x480 Baseline at ~30 fps, no re-encoding. The unit's video path is set
// for 800 while the stream runs (common/v800/native800.h) and put back when
// the session ends; the stream itself is common/video/hw_stream.h. It runs
// its own thread ("hw").
//
//   session thread   config() (the codec config: SPS + PPS), frame(),
//                    may_ack() before each video ack, idr_wanted(),
//                    session_end()
//   main loop        active(): the video has the screen (close the status
//                    page), screen_released()
//
// Flow control instead of dropping frames: Android Auto sends an IDR only
// at the start and then rarely (~once a minute), so a dropped frame would
// freeze the picture until the next one. A frame is acked only when the
// stream is no more than kAheadMs ahead of its frame clock (29.97 fps), and
// the phone sends the next one only after the ack. Frames are still
// dropped where nothing else works (too big for the frame size, io-media
// fell behind): then an IDR is asked for (Session::request_idr()).
//
// Writes "video:" lines to the app's log.
#ifndef ANDROID_AUTO_NATIVE_H
#define ANDROID_AUTO_NATIVE_H

#include "native800.h"
#include "types.h"

#include <string>

namespace native {

struct Options {
	bool on = true;                     // video=800 (false: video=off, counted and dropped)
	v800::Rect rect = v800::Rect::Inset;
	bool size_in = true;                // capture 800 samples a line (sizein=1)
	u32 frame_kb = 160;                 // every frame padded to this; bigger ones dropped
	std::string sd_path;                // clips/ (the 25 fps switch video)
};

// "" or why the video stays off (no switch video on the card).
std::string start(const Options &o);
void shutdown();
// quit's hard path: the unit's video path back, nothing else.
void hard_revert();

void config(const u8 *annexb, usize n);
void frame(const u8 *annexb, usize n);
bool may_ack();
bool idr_wanted();
void session_end(const char *why);

bool active();
void screen_released(bool released);
// For the status page: "800x480 live, rect whole" etc.
std::string state();

} // namespace native

#endif
