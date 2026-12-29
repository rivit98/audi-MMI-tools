# audi_stream_receiver

Android Auto on the MMI over USB. The Android app (`android/`, "Audi
streaming") is the Android Auto head unit for Android Auto on the same phone
([docs/android-auto.md §4.3](../../docs/android-auto.md)) and sends its
picture over Android Open Accessory (AOA) as H.264, decoded in hardware by
the DM642.

```
phone: android/ app  --USB (AOA bulk)-->  MMI: audi_stream_receiver  -->  screen + log
```

- **Run:** `audi_stream_receiver <sd_path>` — runs until the SD card is
  pulled or SIGTERM/INT/HUP, so it is always the last app of a run.
- **Output** (`var/`): `audi_stream_receiver.log` (previous run kept as `.prev.log`),
  `usb_slog_<time>.txt` at a failed handshake / removal / io-media error (up to 6),
  `usb_slog_periodic_<time>.txt` every 60 s while streaming. `<time>` is time since boot.
- **Build:**

  ```sh
  make sd            # every app on the card; start it from the runner's menu
  make test          # protocol, frame reassembly, live stream, camera tracker
  make apk           # android/out/audi_streaming.apk; make apk-test, make apk-install
  make aoa-host      # desk test: the PC plays the MMI (stop host adb first)
  ```

  The APK and the SD card must come from the same build.

## Using it

1. Install the APK, insert the SD card: the MMI says *Waiting for phone*.
2. Plug the phone in and accept "open Audi streaming": the bar turns green, *Connected*.
3. The app starts its Android Auto mode. Once, on the phone: Android Auto's
   developer settings → *Start head unit server*. The MMI shows Android Auto.
4. Back/Home, unplug/replug keep the stream going. Stop it in the app; pull
   the SD card to end the MMI side.

The picture is deinterlaced `WEAVE` (docs/phone-mirroring.md §7.4).

Test option `gap=<MiB>` (after `<sd_path>`, in the card's `apps.conf` line,
at most 1000): every stream's frame 0 starts that far into the file, the
bytes before it zeros inside `mdat`. It tells whether io-media's slowdown
~160–190 s into a stream comes from the read offset (with `gap=512` it is
slow from the start) or from time (it still starts that late in). 128 KB
slots already moved the onset past 512 MiB, which points to time. Streams start
again sooner (512 MiB fewer: ~8.2 min with 128 KB slots), so it is for one
test session only.

## How it works

- **USB:** io-usb with a wildcard filter, AOA handshake with any new device;
  the phone's `accessory_filter.xml` matches `mmi3g` / `audi_stream_receiver`.
  Non-Android devices, unplugging and transfer errors never end the app
  ([docs/usb-stack.md](../../docs/usb-stack.md)).
- **Protocol** (`proto.h` = `android/.../Proto.kt`): `type u8 | len u16 LE | payload`,
  max 2048 B. `HELLO`, `VIDEO_CAPS` (boxes, formats, limits), `VIDEO_START` +
  `VIDEO_DATA`, `VIDEO_ACKS` (one per frame; about once a second with the
  car's GPS fix appended, [common/cargps](../common/cargps/fix.h)), `VIDEO_STOP`, `H264_CONFIG`, `H264_STATUS`
  (`PLAYING`/`SYNC`/`REFUSED`/`CONFIG`), `STREAM_SETTINGS` (phone settings, logged only).
  **Retired, never reuse:** `0x02` TEXT, `0x03` ACK, `0x08` VIDEO_ACK, `0x0A` status bar,
  `0x0F`–`0x12` AUDIO_CAPS / CONFIG / DATA / STOP (the screen mirroring's phone audio),
  format 1 (JPEG) and 2 (PNG).
- **H.264** (`hwvideo.cpp`, `src/common/video/hw_stream.h`): 720×432 (or
  720×464 in the 1:1 mode) Baseline from the phone's MediaCodec → CS-MP4 stream served by our own resource manager
  at `/dev/audi_stream/live.mp4` → io-media → VCAP 0 input 1. 25 fps stream
  clock with skip-frame gap fill; a clock cap (> 500 ms ahead) and an io-media
  catch-up (> 5 frames behind) drop frames and resume from an IDR. Frames
  are capped at 128 KB; the frame slot S is the phone's frame size rounded
  to 4 KB, so 128 KB frames take exactly 2 of io-media's 64 KB reads. A
  stream declares at most 2 GiB (io-media's read offset is signed 32-bit)
  and restarts when that runs out: ~10.9 min with 128 KB slots. Up to 3 io-media errors per 60 s restart the stream,
  then `REFUSED`: the phone pauses and tries again later. Details:
  [docs/phone-mirroring.md §7.10–7.13](../../docs/phone-mirroring.md).
- **Rear camera:** [common/camera](../common/camera/README.md) follows the
  camera (the slog and its BAP session on ch4); while it is up the app writes nothing to VP1 and shows
  nothing, and retakes the screen 1 s after it ends
  ([docs/rear-camera.md §9](../../docs/rear-camera.md)).
- **Screen:** while no stream plays, a CPU-drawn status screen (`ui.cpp`):
  link state and what to do next. The stream's video replaces it.
- **Logging:** per-frame paths only count in RAM; `h264:` summaries every
  10 s.

## Log lines

| Line | What |
|---|---|
| `rx HELLO ... build <v>` | the phone app's version: check it first |
| `rx STREAM_SETTINGS` | the phone's settings (video size, fps, bit rate, frame size, …) |
| `cpu:` (10 s) | app and unit CPU, per thread, free RAM, heap; ` - HIGH` at ≥ 50 % own load |
| `h264: config:` | the stream's frame cap and size |
| `h264: 10.0 s:` | frames in, skips, io-media reads/waits/lead, `lag min/median/max`, reader behind, data rate |
| `h264: io-media pace:` (10 s) | frames/s io-media read against the stream's fps, reads/s, MB/s, read sizes, preads, seeks (`back` = backwards), turnaround (our answer → its next read, when nothing waits), catch-ups and frames they dropped, the reader's offset in MiB |
| `h264: io-media no longer waits at the live edge:` | once per stream: when its reads stop waiting for frames (s into the stream, frame, MiB into the file) |
| `h264: catch-up N:` | each catch-up, when its IDR is in: frames io-media was behind, frames dropped + refused waiting for the IDR, ms from the first dropped frame to the IDR |
| `h264: TEST: frame 0 at … MiB` | the `gap=<MiB>` test is on (see Using it) |
| `h264: stream ended` | totals: refused, bad, ahead of the clock, catch-up, evicted |
| `h264: at the error:` | on an io-media ERROR: last 32 reads, last 16 events, slog snapshot |
| `h264: tx H264_STATUS REFUSED (reason)` | why H.264 was refused |
| `camera:` / `videoctrl` | rear camera on/off, VCAP changes |

`lag` is MMI-side only (io-media's queue); the phone's decoder, GL copy, encoder and USB are not in it.
It comes from io-media's TIME position while that clock matches the stream. After a catch-up
(its clock runs on through the dropped stretch) it comes from io-media's read position minus
the frames io-media holds (learnt before), counted as `from the read position`.

## Results

![Android Auto mode on the MMI while driving](img/android-auto.jpg)

**Works**
- AOA end to end (Redmi Note 8 Pro); reconnects on its own.
- Android Auto at 25 fps in both picture modes: 720×432 (scaled) and
  720×464 (1:1). MMI lag median ~320 ms at 720×432, ~370–400 ms at 720×464;
  unit CPU ~45–50 %.
- Rear camera takes the screen and the stream comes back after it.
- io-media catch-up: when io-media reads over 12 frames behind, the frames
  in between are dropped, an IDR asked for, and the stream plays on. A
  frame over 64 KB raises the frame size to 128 KB with one restart.
  Small steps (over 5 behind on two looks 20 ms apart, then as many frames
  dropped as it was behind less one, the IDR asked for a frame before the
  last) with 128 KB slots: a catch-up every 10–18 s after the onset, 4–5
  frames dropped and the IDR in after ~200 ms each, not visible on screen.
  Lag median ~410 ms.
- Restart after an io-media error: the stream comes back by itself (but see
  below: its picture stayed hidden).

**Doesn't work / known**
- ~150–190 s into a stream io-media reads slower than 25 fps and falls
  behind: a catch-up every ~30 s (lag swings ~100–570 ms, a visible jump),
  at either picture size, at any phone frame rate (gap fill keeps the
  stream at 25) and at 2.5, 4 or 6 Mbit/s. With 132 KB slots it read
  516–518 reads of 64 KB per 10 s before (51.6/s needed) and 505–511 after,
  ~24.7 frames/s [confirmed, 17 streams of ~10.6 min]. With 128 KB slots
  (2 reads a frame) the onset came at 180–190 s, past 512 MiB, so the byte
  offset is not the trigger.
- io-media ends the stream by its own clock: catch-ups drop frames its
  clock still counts, so it reached the declared length with frames left
  (`INPUT_EOF`, `FINISHED`), stopped reading, and every later frame was
  refused as a catch-up: black until the phone stopped (twice, ~10.6 min
  into a stream). The 2 GiB "declared frames used" restart never fired.
- 4 and 6 Mbit/s look the same (docs/phone-mirroring.md §7.13): `VIDEO_CAPS`
  now caps the phone at 4 Mbit/s (`h264_max_kbit`).
- Without the 2 GiB cap the stream went black after ~10.6 min (io-media
  EIO at the read at 2 GiB).
- Frame-size growth restarts the graph.
- 256 KB frames made io-media fall behind and fail ~45 s in: hence the 128 KB cap.

**Built, not yet confirmed on the car**
- The picture after an io-media error restart: the restarted stream played,
  but its picture went on while the app's own screen was still closing, and
  the close showed the HMI's displayables over it (black until the user
  restarted). The picture now waits until the app's screen is closed
  (`hwvideo::screen_released`).
- The 2 GiB cap's planned restart (a short black gap every ~10.6 min with
  128 KB frames), now taken 3 s before io-media's clock reaches the
  declared length, or on its `INPUT_EOF` / `FINISHED`. Answer:
  `h264: io-media at ... s of ... s declared (near the end) ...: starting
  again`, then the picture back by itself.
