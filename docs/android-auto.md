# Android Auto on the MMI 3G+ (P1001, rev 51)

How Android Auto gets onto the MMI: the protocol, what the unit can and
can't do with it, and the two ways that work. Setting it up as a user:
[using-android-auto.md](using-android-auto.md).

**Evidence labels.** *[repo]* = measured or read on this unit and recorded in
this repo. *[recalled]* = protocol knowledge from the open-source projects
listed in section 6, **not checked against their source**.
*[search]* = read from the repos' GitHub pages. *[source]* = read in a
project's source (section 6.1). *[estimate]* = guess, no measurement.

## 1. Verdict

**Android Auto works on the MMI**, in two ways [repo]:

| | Direct: [android_auto](../src/android_auto/README.md) | Relay: the "Audi streaming" phone app + [audi_stream_receiver](../src/audi_stream_receiver/README.md) |
|---|---|---|
| Head unit is | the MMI | the phone app, on the same phone |
| Video | Android Auto's own 800x480 at ~30 fps | re-encoded by the phone, 720x432 or 720x464 at 25 fps |
| Needs on the unit | the video path patched for 800 in RAM (section 4.1) | nothing |
| Touch | none | on the phone |

The protocol side is ordinary work: the current Android Auto app accepts
aasdk's certificate and protocol 1.1. The hard limit was the video: the
stock unit shows nothing wider than 720 (section 4.1). Sound stays on the
phone (section 4.2). What is left: section 5.

## 2. How wired Android Auto works [recalled]

1. **AOA.** The phone is the USB device, the head unit (HU) is the host. The HU
   runs the AOA handshake (GET_PROTOCOL, SEND_STRING x6, START) with model
   "Android Auto". The phone re-enumerates as 18d1:2d00/2d01 with one bulk IN
   and one bulk OUT endpoint.
2. **Framing.** Everything after that is channel-multiplexed frames on the two
   bulk pipes: channel id, flags (first / middle / last fragment, encrypted,
   control), length (plus total length on a first fragment).
3. **Control channel (0).** Version request/response, then a TLS 1.2 handshake
   tunnelled through control frames (HU = TLS client, with a HU certificate),
   then auth-complete. Afterwards most channels are encrypted, video included.
4. **Service discovery.** The phone asks, the HU answers with a protobuf list:

| Service | Content |
|---|---|
| Video sink | H.264 Annex-B. HU advertises codec (Baseline is available), resolution, fps. Phone paces itself on HU acks. |
| Media audio | 48 kHz stereo 16-bit PCM |
| Guidance / system audio | 16 kHz mono PCM |
| Mic source | Voice assistant. Optional. |
| Input source | Touchscreen, D-pad keycodes, rotary, touchpad. |
| Sensors | Driving status, night mode (minimum); GPS optional. |
| Bluetooth, nav status, media metadata | Optional |

5. **Runtime.** The phone renders and encodes the UI. The HU decodes, plays
   audio, sends input, answers pings and audio/video focus requests, acks
   every video frame.

## 3. What the MMI needs

| Piece | State | Notes |
|---|---|---|
| AOA transport | **Built** | `common/aoa_host.cpp`: audi_stream_receiver's AOA host as a byte pipe, with the Android Auto strings (manufacturer `Android`, model `Android Auto`). High speed: 512-byte bulk endpoints ([usb-stack.md](usb-stack.md)) [repo]. |
| Frame layer, control channel | **Built** | C++ (`frame.h`, `session.cpp`), host-tested against a fake phone. |
| TLS 1.2 client | **Built** | mbedTLS 3.6 compiled for the unit (no TLS library on it [repo]). The unit has no `/dev/random` or `/dev/urandom`: entropy from cycle-counter jitter. Handshake 300–390 ms on the SH-4 [repo]. Only ChaCha20-Poly1305 is built in, and the phone accepts it; with AES suites offered too it picks `ECDHE-RSA-AES-128-GCM-SHA256`, which costs more CPU ([README](../src/android_auto/README.md)). |
| HU certificate + key | Fetched at build time | aasdk's `cert/headunit.crt` (issued by "Google Automotive Link" to JVC Kenwood, valid to 2045) + key, not in the repo. Its dates carry a `-0700` offset mbedTLS refuses without a one-line patch. The current app accepts it (section 7). |
| Protobuf messages | **Built** | Written and read by hand (`src/common/pb.h`), about 30 messages; no generator. |
| Input | **Not built** on the MMI | The MMI has no touchscreen, so it would be rotary + D-pad key events. Knob detents and presses are decoded from `/dev/ipc/ch8` [repo]; every button is named (src/common/buttons/README.md); the knob has no push directions on ch8. Declaring no touch screen gives the non-touch layout (focus ring; Maps swaps zoom / recenter for knob ± zoom and pan buttons, none go away), seen on the desk; the app declares a touch screen. |
| Sensors | **Built** | Driving status fixed at unrestricted (parked). Night mode from `Session::set_night()`, sent again on every change. The phone app's relay mode sets it from the phone's clock: night from sunset + 15 min to sunrise − 15 min for central Poland, or fixed Day / Night (`NightMode.kt`, its "Night mode" setting). The car app uses the same rule with the car's GPS time and position (`common/cargps/sun.h`; the time is taken only with a fix, then carried on by the monotonic clock; day until the first fix; `night=day|night` fixes it). Works on the car, both apps: Android Auto switches to its dark theme. Location (`SENSOR_LOCATION`): the car app sends the car's GPS fix (ndr's `AllGps`, `common/cargps`, docs/vehicle-data.md §4.1) once a second while it is valid (status 0, 2D or 3D fix), never the phone's; with no fix it sends nothing. The phone app's relay mode gets the car's fix from the receiver (appended to `VIDEO_ACKS`, `proto.h`) and sends it while valid and at most 3 s old, else the phone's own GPS (at most 5 s old, `LocationChooser.kt`). Accuracy = HDOP × 5 m, at least 5 m [estimate]; bearing only above 1 km/h (ndr's heading is 0 parked); no timestamp (the MMI has no wall clock). On the car Android Auto asks for it and gets one a second [repo]. The head unit's positions do not stand in for the phone's location services: with the phone's location setting off, Android Auto reports no location and stops working on the MMI, car app running [repo]. With it on, Maps shows the car at the right place [repo]. With the phone's location on and its own GPS working, Android Auto uses the head unit's positions in place of the phone's: on the desk (`aa_host --location`, a fixed point far from the phone) Maps put the dot exactly on that point and stayed there [repo]. When they stop (`--location-for 60`, as in a tunnel) it does not fall back to the phone's GPS: Maps shows "Searching for GPS" [repo]. |
| Turn-by-turn data | **Works** (old messages) | NavigationStatusService (aasdk's `aap_protobuf/service/navigationstatus`) offered with type ENUM: the phone sends the route as data, for a cluster: status, the steps (maneuver of 42 kinds with roundabout exit number and angle, road, lanes with the ones to take, spoken cue), the destinations, distance and time to the next step and to each destination (ETA, ready display strings and units), the current road; older phones send a turn event (with an optional picture) and a distance event instead. Type IMAGE asks for the turn arrow as a picture of a given size instead. The car app logs every message (`src/android_auto/navstatus.h`) [repo]. Google Maps on the Redmi Note 8 Pro sends it with only the system sound sink offered, as the older messages: one STATUS ACTIVE, a TURN_EVENT per maneuver (road or instruction text, side, maneuver kind, roundabout exit number and angle) and a DISTANCE_EVENT about once a second (metres, seconds, the rounded distance Maps shows) [repo: a 27 min drive, 30 turn and 887 distance events]. The way to the cluster: docs/map-and-cluster.md §4–5. |
| Video | **Works** | Stock, 800 wide is blocked. The car app plays Android Auto's 800x480 as it comes, with the unit's video path set for 800 in RAM (section 4.1, "Native 800"). The phone app's Android Auto mode re-encodes on the phone instead (section 4.3). |
| Audio | **Left on the phone** | Both apps offer only the system sound sink, so Android Auto plays music and navigation on the phone (its speaker, or Bluetooth to the car); Maps' spoken directions come from there too [repo]. Offered media and guidance sinks take that sound, and the car app can only drop it (navigation prompts arrived on the guidance channel and went silent) [repo]. Section 4.2. |

## 4. The two hard parts, and the relay

### 4.1 Video

**How AA video works.** The head unit only decodes. In service discovery
it offers video configurations (800x480, 1280x720 or 1920x1080; 30 or
60 fps; margins, density). The phone renders the car UI (maps, media,
launcher) into a virtual display of that size, encodes it as H.264
Baseline, and sends the codec config (SPS/PPS) and then the frames on the
video channel. The head unit acks each frame (the acks pace the phone, up
to `max_unacked` in flight), shows the picture full screen, and sends
touch, knob and button events back on the input channel.

**The stock limit: 720 wide.** Both ways feed H.264 frames through
`src/common/video` to the DM642, which plays a live CS-MP4 stream on screen
([phone-mirroring.md](phone-mirroring.md) §7.10) [repo]. What differs is who
controls the encoder:

| | Phone app (H.264) | Android Auto |
|---|---|---|
| Encoder settings | ours: 720 wide, 25 fps, Baseline | the phone's, from the offered list only: **800x480 minimum** |
| Width | 720: plays [repo] | 800, stock: **io-media refuses width > 720 or height > 576** (`FUN_080d1760`), and the DSP decoder and its video signal are 720 wide (phone-mirroring §7.14) [repo]; cropped to 720 in the SPS it stays black [repo] |
| Level | ≤ 3 | 800x480 at 30 fps is 45 000 MB/s, above level 3's 40 500; io-media only refuses `level_idc` > 39, so 3.1 passes the host (phone-mirroring §2.1) [repo] |
| Frame rate | 25 | 30 or 60; 30 is allowed at 480 lines |
| Pacing | `VIDEO_ACKS`, one per frame | the protocol's media acks, held on io-media's backlog (below) |

**Margin + SPS crop: does not work [repo].** Offering 800x480 with
`width_margin = 80` and rewriting the SPS with `frame_cropping` of 80 px on
the right makes the stream say 720x480, which passes io-media's check. On
the car a cropped 800x480 clip plays without an error (TIME events at 1x,
nothing in the system log), but **the screen stays black**, at 720x480,
720x416 and 15 fps alike (hello10). The decoder, created for at most 720
wide, meets a 50-macroblock-wide picture whatever the SPS says
(phone-mirroring §7.14) [inferred].

**Software decode: too slow to show.** Decode alone runs at ~38 fps, but the
picture reaches the screen at ~5 fps at best (phone-mirroring §4) [repo].

**Native 800: the car app plays Android Auto's own stream** [repo: works
on the car]. With the DSP and io-media patched in RAM, the DM642
decodes 800x480 Baseline at 30 fps and all 800 columns reach the capture
(hw-vid-research.md §3.2). The car app ([src/android_auto](../src/android_auto/README.md),
`common/v800`) sets the unit up for 800 when it starts and puts everything
back when it ends, and hands every frame to `HwStream` unchanged. What
Android Auto's stream needs on top of the phone app's:

- **IDRs are rare** [repo: the desk recording, 2544 frames]: one at the
  start (right after the codec config, ~1 ms apart) and the next ~1800
  frames later. A dropped frame freezes the picture until the next IDR.
  So the setup (with its 25 fps switch video, hw-vid-research.md §3.2)
  runs before any phone comes, the frames that arrive while the stream is
  being made are kept and go in first, and nothing is dropped for pacing.
- **Flow control by acks.** The phone sends the next frame only after the
  ack (`max_unacked` 1). A frame is acked only when io-media has fewer than
  two whole frames unread (`Config::hold_behind_frames`, one hold 500 ms at
  most) and the stream is no more than one frame (33 ms) ahead of its
  29.97 fps clock (`Config::video_ack_by_host`).
- **Asking for an IDR**, when a frame had to be dropped (too big, io-media
  fell behind, a new stream): video focus native, then projected again,
  both unsolicited (`Session::request_idr()`). The phone answers with a
  video STOP, START and codec config, and the IDR comes 0.7–1.0 s after the
  request [repo: on the car, 5 requests, 5 IDRs].
- **Frame size.** Frames average ~5 KB, but an IDR of a busy screen was
  157 KB, and one was 219 KB [repo]: every frame is padded to 160 KB
  (`kFrameKb`, native.cpp), ~4.9 MB/s for io-media at 30 fps, which it
  keeps up with. A bigger frame is dropped and an IDR asked for.
- **The picture's width.** io-media scales the destination by 720 / 800,
  so the obvious rectangle leaves a black band at the right. The app uses
  destination 12,0–889,480 (`Rect::Inset`), which shows the whole picture
  across the panel; 0,0–889,480 loses a few columns at the panel's hidden
  left edge [repo]. Why: hw-vid-research.md §3.6.
- **The rear camera** shares the capture (rear-camera.md §9). While it is up,
  the app leaves `SIZE_IN` at the camera's 720 and io-media's fit at auto;
  1 s after it, the picture is taken back as audi_stream_receiver does
  (rear-camera.md §9.1), then 800 and the rectangle again. A switch video
  (start and end of the app) waits for the camera to go: it changes the TV
  standard, which restarts the shared capture. Works on the car: the camera
  looks normal and Android Auto is back after it [repo]. Without it the
  camera showed a garbage band on the right (rear-camera.md §9).
- **On the car** [repo: Redmi Note 8 Pro]:
  - 800x480 Baseline L3.1 at 28–30 fps on screen. Lag (MMI side) ~345 ms,
    ~410–430 ms in the stretches where acks are held; it doesn't grow.
  - When little changes on screen, the phone sends only 11–24 frames a
    second; the gap fill keeps the stream at 30.
  - The stream starts again every ~7 min: 160 KB frames fill io-media's
    2 GiB in 13107 frames, and io-media's clock reaches that length first.
    The picture is black for ~1 s, because the IDR the app asks for is a
    blank frame (below). Not built: starting again on the IDR the
    phone sends by itself every 1800 frames, which has a real picture.
  - A request too soon after the last one waits and goes out later
    (`live::IdrRequest`, shared with audi_stream_receiver), and a stream
    still refusing frames for an IDR asks again every 2.5 s
    (`live::Config::resync_ms`).
  - Started in the same power cycle right after audi_stream_receiver had
    been stopped by pulling the card, the app hung at its first io-media
    call: no `player: graph` line, no picture [repo: one run]. The other
    order works. Why io-media didn't answer is open.

**Why acks are held on io-media's backlog.** The phone sends 30.003 fps
[repo: 10,843 frames in 361.4 s, MMI clock], the DSP shows 29.97, and at
times io-media reads a little slower still. The surplus piles up until
io-media is 5 frames behind and the stream has to catch up: frames are
dropped and an IDR asked for. Each catch-up shows as a ~0.5 s black blink
however few frames it drops, because the request makes the phone stop and
start its video, and the first IDR after that is a ~1.1 KB blank frame
[repo: every requested IDR was 1144 bytes]. What doesn't remove them, and
what does:

| Tried | Result [repo] |
|---|---|
| Time the stream at 29.97 fps (30000/1001) | a catch-up every 31–46 s. What fills the DSP is how fast frames come, not their time stamps |
| Hold acks by the stream's clock, 100 ms ahead | catch-ups go on |
| The same, 33 ms ahead | 684 catch-ups in 131 min, median 8.6 s apart. Each catch-up moves that clock to the present, so it sees no surplus |
| **Hold acks while io-media has two or more whole frames unread** (`live::Stream::hold_sender`) | **0 catch-ups in 14.5 min over 3 streams, starts included; at most 4 frames behind, no hold ran into its 500 ms limit** |

io-media doesn't stop at once: it has 0–1 frames unread until ~2 s before
a catch-up, then 2, 3, 4 up to the limit [repo: ~700 samples], so the hold
slows the phone down in time. The gap fill adds nothing meanwhile, as skip
frames are frames to read too. At a stream's start, where io-media reads
~1 s late, it holds the phone the same way. The clock hold (33 ms) stays as
a second limit.

### 4.2 Audio

**Live sound from an app works, but it replaces the radio** [repo]:
io-media plays a live SBC stream from an app's own resource manager through
its `sbc:` input on `mixer:DSPOUT_TDM1_20_SAD`
([bt-audio-path.md](bt-audio-path.md) §5). That output is audible, follows
the car's volume knob, and mutes the radio and Bluetooth music while it
plays (platform-notes.md §9). A stand-in at `/dev/wms/player1` can feed the
HMI's own Bluetooth player instead.

Mixing over a lowered radio, as the navigation voice does, needs the
amplifier's announcement connection, which the Java HMI opens
(`DSIAudioManagement.requestConnection`). No app of ours can do that yet
(platform-notes.md §9). Until then the sound stays on the phone.

The microphone (voice assistant) is not investigated; no mic service is
offered.

### 4.3 Phone relay: the phone app's Android Auto mode

The stock DM642 can't show what Android Auto sends, but it shows what the
phone app sends. So the "Audi streaming" app on the phone acts as the head
unit for Android Auto on the **same phone** ("self mode", as open-headunit
and Headunit Reloaded do), and sends the MMI the picture as its own H.264
stream.

```
Android Auto (phone)  --TCP 127.0.0.1:5277-->  AaService (same phone)
   session: src/android_auto through JNI (aa_jni.cpp, NDK, mbedTLS)
   1280x720 H.264 --> MediaCodec decoder --> GlScaler: rail cut off, -> 720x432, Max fps (<= 25)
                                               |--> phone preview (touch input back to AA)
                                               '--> MediaCodec encoder 720x432 --> MmiH264
   --> AOA --> audi_stream_receiver --> DM642 (unchanged)
```

**How it works [source; works on the car].** Android Auto 17.4 and newer
start a projection to a third-party app only through its developer "head
unit server": in Android Auto's settings, developer mode (tap Version),
then menu, Start head unit server; it listens on 127.0.0.1:5277
(open-headunit's `SelfLauncherV17_4.kt`). The app connects there and runs
the same session code as the car app (`src/android_auto`, built with the
NDK). Differences from the car app:

- **Margins: the UI area is centred unless `ui_config` is sent** [repo, desk,
  `aa_host --margins`]. With `width_margin` 80 / `height_margin` 48 alone,
  Android Auto lays out its UI, bottom bar included, in 720x432 and centres
  it (40 px black left and right, 24 px top and bottom); a top-left 1:1
  crop cuts its right edge off. With VideoConfiguration field 11 `ui_config
  { margins { bottom 48, right 80 } }` as well (as bmw-cic-androidauto
  does), the same 720x432 sits in the top-left corner and the right 80
  columns and bottom 48 lines stay black. Margins 80 / 0 give a 720x480 UI
  with the bar at the bottom. So a 1:1 crop of the top-left 720x432 or
  720x480 needs no scaling. `pixel_aspect_ratio_e4` (field 8) 11111 and
  9000 change nothing: round icons stay 50x50 px.
- **Bar or rail follows the UI area's shape** [repo, desk, 800x480 at dpi
  140, `ui_config`]. UI areas of 790x464 (1.70:1) and wider get a 70 px rail
  on the left (80 dp; its width doesn't change with the area); 790x480
  (1.65:1) and 720x480 get the bottom bar. With margins 10 / 16 the map card
  is exactly 720x464 at x 70-789, y 0-463: a 1:1 crop of it gives the MMI a
  full-width map with no bar, rail or scaling, 464 of the 480 lines the MMI
  shows.
- **"800x480 1:1" video size** (the second entry of the app's Video size
  list): margins 10 / 16 + `ui_config`, the
  map card at x 70 copied with nearest sampling into a 720x464 H.264
  picture (`AaGeometry`). Works on the car at 25 fps [repo]: the MMI's lag
  is ~60 ms higher than at 720x432 (medians ~370-400 against ~320 ms); the
  lag seen on screen was larger, so the rest is on the phone [estimate].
- **1280x720 video size, the default: 16:9 without the rail.** Plain
  800x480 is not offered (its bar would take part of the MMI's picture),
  neither is 1920x1080 (not needed for a 720x432 picture). At 800x480 Android Auto
  draws its bar at the bottom [repo, desk]. At 1280x720 and 1920x1080 it
  draws it as a rail on the left instead, 59 of 720 columns of the scaled
  picture at both sizes = ~80 dp at 210 / 315 dpi [repo, desk; dpi raised
  with the height so the layout stays the size of 800x480's]. The app
  leaves the rail out (105 / 158 px) and scales the rest (1175x720 /
  1762x1080) to fill 720x432: ~2% wider than its shape, unnoticeable, and
  the UI is the same size on the MMI as at 800x480. The shrink (0.61 /
  0.41) averages 2x2 bilinear taps over each output pixel's footprint
  (`GlBox.scaledTaps`) so thin text isn't skipped. The phone's preview
  shows the whole frame, rail included: home, apps and mic are tapped
  there until the MMI's knob drives them. A new size ends the session
  (bye-bye) and the app reconnects.
- **UI size setting: lower density for smaller buttons.** Android Auto lays
  its UI out in dp from the density sent in the video config (field 5), so
  a lower dpi fits more layout into the same pixels: smaller buttons and
  text, more map. The app's "UI size" list (100% default, 90, 80, 70, 60%)
  multiplies the dpi of every video size (800x480 at 80% = 112 dpi, 1280x720
  at 80% = 168 dpi) [repo]. The rail is computed as 80 dp at the asked dpi
  and stays within the 3% stretch [inferred, not measured below 140 dpi
  at 800x480 / 210 dpi at 1280x720]. "800x480 1:1" ignores it: its margins
  and 70 px rail were measured at 140 dpi. 80 % and 60 % in "800x480 1:1"
  looked the same as 100 % on the car, as expected: the app asked for 140
  dpi each time (`AA mode: asking for 800x480 1:1 video at 140 dpi (UI
  80%)`) [repo: phone log]. At 1280x720 it works on the car: lower
  percentages give smaller buttons and text [repo]. The lowest dpi Android
  Auto accepts: [unverified].
- **Frame rate and stream settings.** Android Auto sends up to 30 fps; the
  GPU's frame clock draws exactly "Max fps" a second into the encoder (at
  most 25, the MMI's stream rate) and drops the rest. No ack pacing
  (`fps=0`): the acks go at once. "Max fps", "Night mode" and
  "Keep screen on" are the app's stream settings; the H.264 rate is fixed
  at 4 Mbit/s (docs/phone-mirroring.md §7.13). A
  new frame rate gets a new encoder that the GPU draws into
  (`GlScaler.retarget`); the decoder keeps running, so Android Auto never
  notices, and only the MMI restarts its stream.
- **Audio.** Only the system-sound sink is advertised (open-headunit's Self
  Mode does the same), so music and navigation stay on the phone and reach
  the car over Bluetooth like any phone sound. System sounds play through
  the phone's speaker path (`AaAudio`).
- **Input.** The phone's preview takes touches, which go to Android Auto as
  touch events (`Session::touch`), mapped back to the video's pixels.
- **The only mode.** The app opens on its Android Auto page and starts the
  mode; Start / Stop switch it. The MMI side is audi_stream_receiver.

**On the car [repo]:** a steady 25 fps in sessions of up to ~1 h 45 min,
also with the phone locked and its screen off; MMI-side lag 300–430 ms, MMI CPU
~40–60 %; the rear camera takes the screen and gives it back. After ~190 s
of a stream io-media falls behind by 4–6 frames every ~11–30 s and the
receiver catches up (hardly visible, as the phone app answers with a real
IDR), and every ~11 min the stream starts again (phone-mirroring §7.9,
§7.13). The latency end to end (Android Auto's encoder, the phone's decoder
and encoder, then the MMI) is not measured.

**Ideas for later:**

- **The MMI's knob and buttons.** Knob detents and presses are decoded from
  `/dev/ipc/ch8` [repo]. A new AOA message (MMI to phone) could carry them,
  and the phone would send Android Auto rotary and D-pad key events (the
  session already advertises the keycodes). The phone then stays in the
  pocket.
- **Older Android Auto (17.3 and earlier):** open-headunit's legacy route
  starts Android Auto's `WirelessStartupActivity` with host 127.0.0.1 and
  port 5288 and listens there. Not built: the user's phone needs only the
  17.4 route.
- **Start the head unit server without the menu.** Not possible from a
  third-party app on 17.4+ as far as open-headunit knows; the app opens
  Android Auto's settings to make it two taps.
- **No fallback:** if self mode fails, there is nothing else: Android
  Auto's own phone-screen UI is gone (Google removed it), and the app has
  no screen mirroring (phone-mirroring §4).

## 5. What is left

- **Input from the MMI's knob and buttons** as Android Auto rotary and
  D-pad key events (sections 4.3 and 6.1). The HMI reacts to them too
  (src/common/buttons/README.md).
- **Sound on the MMI, mixed over the radio** (section 4.2), and the
  microphone.
- **The black second every ~7 min** of the car app (section 4.1).
- **Turn-by-turn on the instrument cluster:** the data arrives (section 3,
  "Turn-by-turn data"); the way there is
  [map-and-cluster.md](map-and-cluster.md) §4–5.

## 6. Existing implementations

The only C head unit is the 2015 original of headunit, bound to Android
(JNI). Everything else is C++ (or Kotlin/Rust), and all of it is **GPLv3 or
AGPL-3.0**.

| Project | Role | Language / licence | Use for us |
|---|---|---|---|
| [opencardev/aasdk](https://github.com/opencardev/aasdk) | Maintained HU protocol library: USB/AOAP, TLS, framing, one service per channel. Deps: Boost, libusb, OpenSSL, protobuf. | C++, GPLv3 | **Reference** for the state machine. |
| [f1xpl/aasdk](https://github.com/f1xpl/aasdk), [f1xpl/openauto](https://github.com/f1xpl/openauto) | Original (2018, frozen) | C++, GPLv3 | Smaller, easier to read than the forks, but older protocol. |
| [opencardev/openauto](https://github.com/opencardev/openauto) | HU application on aasdk + Qt (Crankshaft). | C++, GPLv3 | Shows service configuration. |
| [mrmees/open-android-auto](https://github.com/mrmees/open-android-auto) | 248 `.proto` files, message and channel docs, session lifecycle, rotary/touchpad input docs, decompiled-firmware notes. Reverse-engineered from AA APK 16.1-17.3. | Protos + docs, GPLv3 | Protocol reference, newer than aasdk's protos. |
| [average-web-dev/aasdk](https://github.com/average-web-dev/aasdk) | OpenHU's aasdk fork | C++, GPLv3 | Alternative fork. |
| [mikereidis/headunit](https://github.com/mikereidis/headunit) | The original Android HU app (2015, frozen): AAP in C (`jni/hu_aap.c`, `hu_ssl.c` on OpenSSL, `hu_usb.c` on libusb), UI in Java | C + Java, AGPL-3.0 | The only C implementation, but old protocol, hand-coded byte arrays, JNI-bound. Reference only (6.1). |
| [andreknieriem/open-headunit](https://github.com/andreknieriem/open-headunit) (headunit-revived) | Maintained fork of headunit: HU on Android, wired + wireless, current AA (17.4+) | Kotlin + protobuf-java, AGPL-3.0 | Not runnable on QNX; **best record of current phone behaviour** (6.1). |
| [openDsh/openauto](https://github.com/openDsh/openauto) | openauto fork on aasdk + Qt (Dash) | C++, GPLv3 | Service and input handling (6.1); old aasdk protos. |
| [tomasz-grobelny/AACS](https://github.com/tomasz-grobelny/AACS), [uglyoldbob/android-auto](https://github.com/uglyoldbob/android-auto), [prototux/AARE](https://github.com/prototux/AARE) | **Phone-side** implementations (the other end of the wire) | C++ / Rust / Kotlin | Useful as a protocol cross-check, and for a desk test that needs no real AA app. |

**Licensing consequence.** Anything derived from aasdk or its `.proto` files
inherits GPLv3. A from-scratch C implementation that only follows the wire
format is a design choice; check the toolkit's own licence before copying
code or generated files into it.

**What android_auto took.** No code: its session, frames and protobuf are
written from the wire format (C++, `src/android_auto`, `src/common/pb.h`),
mbedTLS supplies the crypto. aasdk is used as a reference and, in the host
tests only, through its `.proto` files (`tests/check_aa_proto.py`) and its
head unit certificate.

### 6.1 What the head unit projects teach [source]

Copies of headunit, open-headunit and openDsh/openauto are kept in
`third_party/` (gitignored) for reading. None of their code is reusable on
the MMI (licence, language, dependencies); these facts are:

- **Version status.** Phones answer VERSION_RESPONSE with statuses other
  than 0 on sessions that work; only -1 (STATUS_NO_COMPATIBLE_VERSION)
  refuses, and TLS must be tried on anything else (open-headunit
  `AapVersionNegotiation.kt`). The phone picks the minor version; a
  VersionResponseOptions protobuf may follow the status. open-headunit asks
  for 1.2 and sends the request up to 3 times on USB
  (`HandshakeMessagePolicy.kt`). android_auto refuses only on -1.
- **A second head unit certificate.** open-headunit's `res/raw/cert` +
  `privkey`: "Google-Android-Reference", issued by Google Automotive Link,
  valid 2014-2044, plain `Z` dates (no mbedTLS patch needed). The fallback
  if the phone refuses aasdk's JVC Kenwood one.
- **Flow control.** open-headunit announces `max_unacked` 12 for video and
  30 per audio sink at setup (`UplinkStallMonitor.kt`); android_auto
  announces 1, which ties the frame rate to the ack round trip. A head unit
  whose acks stall loses video and audio together while control traffic
  continues.
- **Pings.** open-headunit only answers the phone's pings and sends none.
- **Video config.** open-headunit also sets `pixel_aspect_ratio_e4` and the
  margins, and offers a second, smaller resolution: a phone that refuses
  the first walks the list (`ServiceDiscoveryResponse.kt`).
- **Rotary input.** A knob detent is an InputReport with
  `relative_event {keycode 65536 (ROTARY_CONTROLLER), delta ±1}`; a button
  is `key_event {keycode, down, metastate 0}`, press and release
  (openauto `InputService.cpp`). The MMI's decoded knob and buttons
  (src/common/buttons) map onto this.
- **Wireless without Bluetooth.** Android Auto's developer setting "Start
  headunit server" makes the phone listen on TCP 5277; the HU connects and
  speaks the same AAP stream (headunit `hu_tcp.c`, open-headunit
  "Headunit Server"). The MMI has a WLAN access point (`uap0`), so this is
  a route without the USB cable; android_auto's session takes plain bytes
  and would need only a socket transport. Android Auto 17.4+ blocks the
  older wireless triggers, not this one.
- **Debugging.** `headunit/jni/hu_aad.c` and open-headunit `AapDump.kt`
  decode traffic for logs; open-headunit's `LinkGapMonitor.kt`,
  `UplinkStallMonitor.kt` and `ProjectionWatchdogPolicy.kt` describe
  real-world stalls (phone stops sending, acks stuck, video never asked for
  again).

## 7. Open questions

- **HU certificate.** aasdk's README calls its certificate public and "not
  a secret"; it is a JVC Kenwood head unit certificate issued by Google's
  automotive CA, used by every open-source head unit. Its legal status is
  unclear, so it is downloaded at build time and never committed. The
  current Android Auto app accepts it, on the desk and on the car [repo].
- **Protocol drift.** The app is closed and updated often (open-android-auto
  tracks GAL up to 6.0 [search]). Pin a phone/app version for development.
- **Power.** Whether the MMI's USB port charges the phone faster than
  Android Auto drains it is not checked.
- **Driving restrictions.** A fixed "unrestricted" driving status is
  accepted, driving included [repo].
- **Location.** Once the head unit offers a location sensor, Android Auto
  takes its position from it alone; when the positions stop (a tunnel: the
  car's raw fix has no dead reckoning) Maps searches for GPS and does not use
  the phone's (Sensors above).
