# android_auto

Android Auto head unit: a stock phone with Android Auto, plugged into the
car's USB port, connects and streams its projected screen, and the MMI
shows it: Android Auto's own 800×480 H.264, as it comes, through the DM642
with the unit's video path set for 800 in RAM
([docs/android-auto.md §4.1](../../docs/android-auto.md), "Native 800").
Before the video, and after it, the MMI shows a status page.

- **Run:** `android_auto <sd_path> [audio=0|1|all] [video=800|off]
  [rect=full|inset|auto|whole] [sizein=0|1] [frame_kb=N] [fps=N] [gps=0|1]
  [night=auto|day|night] [nav=0|1] [tls=chacha|all]` — runs until the SD card is pulled or
  SIGTERM/INT/HUP.
  - `audio=`: by default only Android Auto's system sounds are offered, so
    the phone plays music and navigation itself (its speaker, or Bluetooth
    to the car). `all` also offers media and guidance, which then go silent
    (the app counts and drops all sound); `0` offers none.
  - `night=`: `auto` (default) from the car's GPS time and position, `day`
    or `night` fixed.
  - `nav=0`: don't offer Android Auto's turn-by-turn service. By default it
    is offered as data (maneuver, road, lanes, distances, ETA) and each
    message is logged as an `aa: nav` line ([navstatus.h](navstatus.h)):
    the first of each type with its bytes, then each change, the position
    at most every 5 s. The `stats:` line counts them (`N nav`).
  - `tls=`: `chacha` (default) offers only ChaCha20-Poly1305, `all` every
    suite of the build (the phone then picks AES-128-GCM).
  - `video=off`: the video is counted and dropped, nothing is patched.
  - `rect=`: io-media's picture rectangle (default `inset`; `full`, `auto`,
    `whole`). Destinations in [native800.h](../common/v800/native800.h).
    The main knob does nothing in the app (the HMI gets it).
  - `sizein=0`: the capture stays at 720 samples a line (default 800).
  - `frame_kb=N`: every frame padded to N KB, bigger ones dropped
    (default 160).
  - `fps=N` (`video=off` only): video acks at most N per second (default 0
    = at once). With the video on, the stream paces the acks.
- **Needs** `clips/c13_h264_480.h264` (the switch video; `make sd` copies
  it) and `aa/headunit.crt` + `.key`.
- **Output:** `var/android_auto.log` (every protocol step; `stats:`, `pace:`,
  `cpu:` and `video:` every 10 s; `v800:` for every change to the unit),
  USB slog snapshots.
- **Build:**

  ```sh
  make sd                        # app + aa/headunit.crt, .key on the card (runner menu)
  make test                      # session against a fake phone + protobuf check
  make aa-host                   # desk test: the PC is the head unit (saves + plays the video)
  make aa-host AA_HOST_ARGS="--play --location 50.0614,19.9366"   # + a fixed head unit position
  ```

  `--location LAT,LON` offers a location sensor and sends that position once
  a second (`--location-for S`: only for the first S seconds, as in a
  tunnel). Android Auto uses that position in place of the phone's GPS, and
  when it stops Maps shows "Searching for GPS" instead of falling back to the
  phone's (docs/android-auto.md, Sensors).

  The first build fetches mbedTLS 3.6.7 and aasdk's head unit certificate
  into `third_party/` (pinned SHA-256s).

## How it works

- **The unit set for 800** ([common/v800/native800.h](../common/v800/native800.h)),
  at start, before any phone: io-media's size check, ~5 s of a 720×480 video
  at 25 fps (io-media restarts its capture), the DSP's decoder, frame pool and
  NTSC table. At the end all of it goes back and a 720 video plays 2 s more
  (not shown). Steps and checks: [docs/hw-vid-research.md §3](../../docs/hw-vid-research.md).
- **Video** ([native.cpp](native.cpp)): each codec config starts an
  `HwStream` (30 fps timed at 29.97, the DSP's NTSC output rate; frames
  padded to `frame_kb`); frames that arrive while
  it is being made are kept and go in first (Android Auto's first IDR
  follows its codec config at once). 2 s after the graph plays, the
  capture records take 800 samples a line (`SIZE_IN`, held once a second);
  io-media's picture rectangle is set. While the rear camera is up the
  stream goes on behind it, with `SIZE_IN` back at 720 and io-media's fit
  at auto for the camera; 1 s after it the picture is taken back
  (`camera::Takeover`), then 800 and the rectangle again. The switch
  videos wait for the camera to go. A frame is acked only when the
  stream is at most one frame (33 ms) ahead of its clock. When a frame had to be
  dropped, the phone is asked for an IDR (video focus native, then
  projected).
- **Location:** the car's GPS fix (ndr's `AllGps` through
  [common/cargps](../common/cargps/cargps.h)) goes to Android Auto as its
  location sensor, once a second while the fix is valid; the phone's GPS
  is never used. `gps=0` offers no location.
- **Night mode:** from the car's GPS time (UTC, taken only with a fix, then
  carried on by the monotonic clock) and position: night from sunset + 15
  min to sunrise − 15 min, NOAA's approximation as in the phone app's
  `NightMode.kt` ([common/cargps/sun.h](../common/cargps/sun.h)); worked
  out every 10 s, sent on each change. Day until the first fix after the
  start. Built, not yet on the car.
- **USB:** the AOA host from audi_stream_receiver ([common/aoa_host.cpp](../common/aoa_host.cpp)),
  announcing itself as `Android` / `Android Auto`, so the phone starts Android Auto itself.
  The handshake starts as soon as the media launcher is done with the phone
  ([docs/usb-stack.md](../../docs/usb-stack.md)). When a session fails on a
  link that is still open, the app closes it and opens the link again: after
  500 ms, doubling to 30 s while no session gets any video, and at least
  2.5 s if the phone was sent a TLS alert.
- **Frames** ([frame.h](frame.h)) and **session** ([session.cpp](session.cpp)):
  version 1.1 → TLS 1.2 → service discovery → channels (input, sensors,
  800×480 H.264 video, the system sound sink) → video focus → acks and pings.
  Protobufs written by hand ([common/pb.h](../common/pb.h)) after aasdk's `.proto` files.
- **Lost USB data:** the USB host side can lose whole 512-byte packets of a
  bulk IN transfer when the unit is at 100 % CPU [confirmed: car logs of a
  fork of this app]. The session goes on instead of ending:
  - It starts when a record fails to authenticate, a frame header makes no
    sense, or a frame isn't complete within 500 ms.
  - mbedTLS's alert is undone, and the decoder looks for the next encrypted
    frame from the byte after the bad frame's first.
  - That frame is decrypted with the incoming sequence number moved on by
    0–16 records.
  - The video ack the phone waits for is sent and an IDR asked for: with at
    most one unacked frame, the phone would otherwise wait for ever.
  - After 6 frames that fail, or 3 s, the session fails and the link is
    opened again.
  - Encrypted frames that come before the TLS handshake ends are left over
    from the phone's previous session. They are dropped for up to 8 s.
  - Log: `aa: TLS decrypt fail`, `aa: back in step after lost USB data`;
    `session: closed` counts the recoveries.
- **TLS** ([tls.cpp](tls.cpp)): mbedTLS client with aasdk's certificate. Only
  ChaCha20-Poly1305 is offered: it needs no tables and only 32-bit adds,
  xors and rotates, so it should cost this CPU less than AES-GCM in plain C
  [inferred: not measured].
  CTR-DRBG is seeded straight from `/dev/urandom` + cycle-counter jitter
  (the unit has no `/dev/random`; `mbedtls_entropy_func` fails with
  `-0x003c`). [utctime-offset.patch](../common/mbedtls/utctime-offset.patch)
  accepts the certificate's `-0700` dates.

## Results

**Works**
- Connects on the car (Redmi Note 8 Pro): all 7 channels open, TLS in ~300–370 ms.
- Android Auto's 800×480 on screen (native 800) at ~30 fps, lag median
  ~345 ms (MMI side). CPU: app 30–40 %, the unit ~80 %.
- The IDR request: the phone sends an IDR 0.7–1.0 s after it.
- 160 KB frames at 30 fps: io-media 0–1 frames behind. Every start has a
  catch-up (io-media starts reading late).
- The restart every ~7 min (io-media's 2 GiB at 160 KB a frame): the
  picture comes back by itself within ~4 s.
- The picture rectangle: `inset` (12,0–889,480) shows the whole picture
  across the panel; `full` loses a few columns at the left, `auto` and
  `whole` leave a black band at the right.
- The rear camera while the video runs: `SIZE_IN` 720 and auto fit for the
  camera, the picture taken back ~1 s after it; the camera looks normal.
- Night mode from the car's GPS time: Android Auto turns dark.
- Turn-by-turn (`nav=1`): Google Maps sends the older `TURN_EVENT` /
  `DISTANCE_EVENT` messages (about one a second) with only the system sound
  sink offered; logged as `aa: nav ...`.
- Sound (default `audio=1`): Maps' spoken directions come from the phone;
  nothing reaches the app (`stats: ... audio 0/0/0 KB`).
- The car's GPS as Android Auto's location: asked for, one a second
  (log: `aa: first location sent`, the `locations` count in `stats:`); Maps shows the car in the right place (with the phone's own
  location setting on).

**Built, not yet on the car**
- ChaCha20-Poly1305 only: that the phone accepts it, and what it saves
  (`cpu:` lines; `tls=all` for comparison).
- Recovery from lost USB data, and opening the link again after a failed
  session.
- The AOA handshake right after the media launcher instead of 4 s after
  the insertion.
- Acks held at one frame (33 ms) ahead of the 29.97 fps clock instead of
  100 ms: the phone paced to the DSP's 29.97, so no catch-ups (no blinks)
  after a stream's start. The 29.97 fps timing alone left them
  (docs/android-auto.md §4.1).
- The end-of-run switch video: it never played before (the loop stopped on
  the quit flag at once). Nothing at the end of a run has been logged on the
  car yet; the card pull ends the log.

**Doesn't work / open**
- From ~80 s into each stream (~160 s when timed at 30.000), a catch-up
  every ~30–45 s, each a ~0.5 s black blink. The phone sends 30.003 fps,
  the DSP shows 29.97. Each blink: the IDR request (video focus native, then projected) makes
  the phone restart its video, and its first IDR is a blank frame.
- Started right after audi_stream_receiver in the same power cycle (card
  pulled to end it), the app hung at its first io-media call: no picture.
- Stock, without the 800 setup, the DM642 shows nothing from an 800-wide coded picture.
- Ack pacing at a fixed 25 fps makes the phone queue frames (4–7 fps, growing lag).
- The first ~20 s are slow (phone side).
- Touch / knob input and sound output not done (the phone plays music and
  navigation itself).

Details: [docs/android-auto.md](../../docs/android-auto.md).
