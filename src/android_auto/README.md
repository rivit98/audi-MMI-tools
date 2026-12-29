# android_auto

Android Auto head unit: a stock phone with Android Auto, plugged into the
car's USB port, connects and streams its projected screen, and the MMI
shows it: Android Auto's own 800×480 H.264, as it comes, through the DM642
with the unit's video path set for 800 in RAM
([docs/android-auto.md §4.1](../../docs/android-auto.md), "Native 800").
Before the video, and after it, the MMI shows a status page.

- **Run:** `android_auto <sd_path>` — runs until the SD card is pulled or
  SIGTERM/INT/HUP. The main knob does nothing in the app (the HMI gets it).
- **Needs** `clips/c13_h264_480.h264` (the switch video; `make sd` copies
  it) and `aa/headunit.crt` + `.key`.
- **Output:** `var/android_auto.log` (every protocol step; `stats:`,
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
  padded to 160 KB, bigger ones dropped); frames that arrive while
  it is being made are kept and go in first (Android Auto's first IDR
  follows its codec config at once). 2 s after the graph plays, the
  capture records take 800 samples a line (`SIZE_IN`, held once a second);
  io-media's picture rectangle is set (`Rect::Inset`,
  [native800.h](../common/v800/native800.h)). While the rear camera is up the
  stream goes on behind it, with `SIZE_IN` back at 720 and io-media's fit
  at auto for the camera; 1 s after it the picture is taken back
  (`camera::Takeover`), then 800 and the rectangle again. The switch
  videos wait for the camera to go. A frame is acked only when
  io-media has fewer than two frames unread and the stream is at most one
  frame (33 ms) ahead of its clock. When a frame had to be
  dropped, the phone is asked for an IDR (video focus native, then
  projected).
- **Location:** the car's GPS fix (ndr's `AllGps` through
  [common/cargps](../common/cargps/cargps.h)) goes to Android Auto as its
  location sensor, once a second while the fix is valid; the phone's GPS
  is never used.
- **Turn-by-turn:** offered as data (maneuver, road, lanes, distances, ETA);
  each message is logged as an `aa: nav` line ([navstatus.h](navstatus.h)):
  the first of each type with its bytes, then each change, the position at
  most every 5 s. The `stats:` line counts them (`N nav`).
- **Sound:** only Android Auto's system sounds are offered, so the phone
  plays music and navigation itself (its speaker, or Bluetooth to the car).
  The app counts and drops what comes.
- **Night mode:** from the car's GPS time (UTC, taken only with a fix, then
  carried on by the monotonic clock) and position: night from sunset + 15
  min to sunrise − 15 min, NOAA's approximation as in the phone app's
  `NightMode.kt` ([common/cargps/sun.h](../common/cargps/sun.h)); worked
  out every 10 s, sent on each change. Day until the first fix after the
  start.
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
- **TLS** ([tls.cpp](tls.cpp)): mbedTLS client with aasdk's certificate. Its
  only cipher is ChaCha20-Poly1305; AES isn't in the build. The SH-4A has no
  AES instructions, and AES-GCM in C works on tables, ChaCha20-Poly1305 on
  32-bit arithmetic only. At ~30 fps the session thread, which decrypts,
  takes ~12 % CPU with it and 24–27 % in the AES-128-GCM builds; the rest of
  the app is the same (~10 %). The builds differ in more than the cipher
  (mbedTLS configuration, ack holding), so the cipher's own share is
  [inferred].
  HMAC-DRBG (SHA-256) is seeded straight from cycle-counter jitter: the unit
  has no `/dev/random` or `/dev/urandom` (they are mixed in where they
  exist), and `mbedtls_entropy_func` fails with `-0x003c`. [utctime-offset.patch](../common/mbedtls/utctime-offset.patch)
  accepts the certificate's `-0700` dates.

## Results

**Works**
- Connects on the car (Redmi Note 8 Pro): all 7 channels open, TLS in
  ~300–390 ms, with ChaCha20-Poly1305 as the only cipher.
- Android Auto's 800×480 on screen (native 800) at ~30 fps, lag median
  ~345 ms (MMI side), ~410–430 ms while acks are held. CPU: app ~22 %, the unit ~63 %.
- The IDR request: the phone sends an IDR 0.7–1.0 s after it.
- No flicker: with acks held on io-media's backlog, 0 catch-ups in
  14.5 min over 3 streams, starts included, at most 4 frames behind.
  Holding them by the stream's clock alone left a blink every ~9–45 s
  (docs/android-auto.md §4.1).
- The restart every ~7 min (io-media's 2 GiB at 160 KB a frame): the
  picture comes back by itself after ~1 s of black.
- The AOA handshake right after the media launcher: first try, ~0.3–0.7 s
  after the insertion. After an unplug and replug the picture is back ~7 s
  after it was lost.
- The picture rectangle (12,0–889,480) shows the whole picture across the
  panel; the others tried are worse (docs/android-auto.md §4.1).
- The rear camera while the video runs: `SIZE_IN` 720 and auto fit for the
  camera, the picture taken back ~1 s after it; the camera looks normal.
- Night mode from the car's GPS time: Android Auto turns dark.
- Turn-by-turn: Google Maps sends the older `TURN_EVENT` /
  `DISTANCE_EVENT` messages (about one a second) with only the system sound
  sink offered; logged as `aa: nav ...`.
- Sound: Maps' spoken directions come from the phone;
  nothing reaches the app (`stats: ... audio 0/0/0 KB`).
- The car's GPS as Android Auto's location: asked for, one a second
  (log: `aa: first location sent`, the `locations` count in `stats:`); Maps shows the car in the right place (with the phone's own
  location setting on).

**Built, not yet on the car**
- Recovery from lost USB data, and opening the link again after a failed
  session.
- The end-of-run switch video: it never played before (the loop stopped on
  the quit flag at once). Nothing at the end of a run has been logged on the
  car yet; the card pull ends the log. To check it: pull the card, wait 10 s,
  then reverse; the camera must look normal. If it or the video stays broken,
  restart the MMI (MENU + main knob + top-right key).

**Doesn't work / open**
- The restart every ~7 min shows ~1 s of black: the IDR it asks for (video
  focus native, then projected) is a blank frame. Idea, not built: start
  again on the IDR the phone sends by itself every 1800 frames.
- Started right after audi_stream_receiver in the same power cycle (card
  pulled to end it), the app hung at its first io-media call: no picture.
- Stock, without the 800 setup, the DM642 shows nothing from an 800-wide coded picture.
- Ack pacing at a fixed 25 fps makes the phone queue frames (4–7 fps, growing lag).
- The first ~20 s are slow (phone side).
- Touch / knob input and sound output not done (the phone plays music and
  navigation itself).

Details: [docs/android-auto.md](../../docs/android-auto.md).
