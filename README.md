# Native C/C++ apps for the MMI 3G+

**Jump to:** [User guide](docs/using-android-auto.md) ·
[Demo](#demo) · [Goals](#goals) · [Tested car](#tested-car-and-software) ·
[Build and run](#build-and-run) · [Apps](#apps) · [Phone app](android/) ·
[Developer guide](docs/native-apps.md) · [All docs](#docs) ·
[To do](docs/TODO.md)

Plain C and C++20 programs for the Audi MMI 3G+ (QNX 6.3.2, Renesas SH7785 /
SH-4A, little endian), cross-compiled with Debian's stock SH4 GCC 16 inside
Docker. No QNX SDK: the toolchain links against stubs generated from the
unit's own libraries. Everything runs from the SD card: nothing is written
to flash, and every patch to the unit lives in RAM and is put back on exit.

The main aim is **wired Android Auto on the stock head unit**, with no extra
hardware. The other apps are the probes that found out what the platform
can do. How it works, how to write an app and every platform rule:
[docs/native-apps.md](docs/native-apps.md).

**Just want to use it?** Once you have the SD card files, no technical
knowledge is needed: **[Using Android Auto on the MMI](docs/using-android-auto.md)**.
There are two ways to show the picture:

- **Native** (`android_auto`): full screen at ~30 fps, nothing to install on
  the phone. It changes a few values in the MMI's memory while it runs, so it
  depends on the exact MMI software version. No touch control yet.
- **Patchless** (`audi_stream_receiver`): changes nothing in the MMI's
  programs, so it is the safer one to try on other versions. It needs an app
  on the phone, which is also the touch screen; the picture is slightly
  smaller, at 25 fps.

## Demo

Android Auto from a stock phone on the car's own screen: Google Maps at
800×480 and ~30 fps through the MMI's video decoder, driving on the car's
GPS. Click the picture for 14 s of driving (H.264, no sound):

[![Android Auto on the MMI 3G+ while driving: Google Maps with lane guidance at an expressway exit (click for the video)](docs/img/aa-drive-poster.jpg)](docs/img/aa-drive.mp4)

<p>
  <img src="docs/img/aa-dash.jpg" width="49%" alt="Android Auto navigation on the MMI 3G+ screen in the dashboard, instrument cluster on the left">
  <img src="docs/img/aa-screen.jpg" width="49%" alt="Close-up of the MMI screen: Google Maps turn-by-turn, the Android Auto rail at the bottom">
</p>

## Goals

Android Auto from an ordinary phone, plugged into the car's USB port, on
the car's own screen. No extra hardware, and nothing in the car is changed
for good: pull the SD card and the MMI is stock again.

- [x] **The phone connects** to the car by cable and Android Auto starts by
  itself.
- [x] **Full-screen, smooth picture:** the phone's screen fills the whole
  display, as smooth as a normal video.
  - [x] no flicker.
  - [ ] no second of black every 7 minutes or so.
- [x] **Reversing camera comes first:** it always shows when reversing,
  and Android Auto comes back by itself a second later.
- [x] **The car's own GPS:** Google Maps uses the car's antenna, not the
  phone's.
- [x] **Night mode by the time of day:** the screen turns dark after sunset
  and light after sunrise, wherever you are.
- [ ] **Night mode from the car's lights:** dark when the headlights come
  on, in a tunnel too, as the car's own map does.
- [ ] **Sound through the car's speakers:** music, directions and calls.
  For now the phone plays them itself (its speaker, or Bluetooth).
  - [x] the MMI can play live sound sent by our app.
  - [ ] Android Auto's music played that way.
  - [ ] directions over the radio, the radio quieter while they speak, as
    with the car's own navigation.
- [ ] **Microphone:** "Hey Google" and phone calls through the car's
  microphone.
- [ ] **Control with the car's knob and buttons**, so you don't have to
  reach for the phone.
  - [ ] the keys go to Android Auto only: the MMI hidden behind it doesn't
    react to them.
  - [ ] a key combination that goes back to the stock MMI.
- [ ] **Next turn on the instrument cluster**, between the dials, as with
  the car's own navigation.
  - [x] the turn, distance and road name reach the MMI from Google Maps.
  - [ ] shown on the cluster.
- [ ] **Integrated with the stock MMI**, so no SD card is required. For now
  everything runs from the card.

How each part works, and what's still open: [android_auto](src/android_auto/README.md)
and [docs/android-auto.md](docs/android-auto.md).

The goals above are for the native method. The patchless one is the phone
relay ([audi_stream_receiver](src/audi_stream_receiver/README.md) + the phone
app in [android/](android/)): the phone runs Android Auto itself and sends its
picture to the MMI.

## Tested car and software

Everything here is built for and tested on one car:

| | |
|---|---|
| Car | Audi A6 (C7) |
| Head unit | MMI 3G+ with navigation (part 9411), no rear-seat screens |
| MMI software | `HN+R_EU_AU_P1001` (Europe), MU software version 1072 |
| Board | hardware revision E1 |
| Phone | Redmi Note 8 Pro, Android 11 |

**It may not work on other cars or other MMI software.** The full-width
picture needs a few values changed inside the MMI's own video programs
while they run (in memory only). Where those values sit was found by
taking apart this exact software version. Another software version, or
another board revision with its own build of those programs, can have them
elsewhere. The apps are also built against this version's own system
libraries.

Before changing anything, the app checks that every value is exactly what
it expects. If one doesn't match, it stops, puts back anything it already
changed and says so in its log on the card. Then there is no Android Auto
picture (the MMI can't show the full-width picture without the changes),
but nothing breaks: pull the card and the MMI is as before.

The car's own signals (reversing camera, lights, GPS) come as messages from
the car. Their layout can differ between models and equipment.

Getting it to run on another unit means checking those places against that
unit's software: [docs/hw-vid-research.md](docs/hw-vid-research.md) lists
each change and how it was found.

## Build and run

```sh
make sdk                        # once: the mmi-sdk Docker image (toolchain + QNX sysroot)
make sd                         # build every app + lay out build/sd/ (all apps in apps/)
make test                       # host unit tests
tools/sync_sd.sh /media/$USER/CARD   # copy build/sd/ to the card
```

`tools/sync_sd.sh` copies the **contents** of `build/sd/` to the root of
a FAT32 card with rsync: only what changed (`make sd` keeps file times),
files gone from `build/sd/` are deleted, the card's `var/` is left alone.
It refuses a path that isn't the root of a mounted FAT file system.

Boot the MMI fully and insert the card in SD slot 1: the
[runner](src/runner/README.md)'s menu comes up, the main knob chooses an
app and its press runs it. Any binary copied into `apps/` on the card shows
up in the menu. Everything a run writes (logs, recordings) comes back in
`var/` on the card, so copying that one folder gets all of it. If the
screen freezes, reboot the MMI: hold **MENU + rotary knob + top-right soft
key**. Details: [docs/native-apps.md §4–5](docs/native-apps.md#4-build-system).

## Apps

Each app lives in `src/<app>/` with a README (what it verifies, what works
and what doesn't). Shared code is in [src/common/](src/common/): among it
the knob and button library ([buttons](src/common/buttons/README.md)), the
rear camera library ([camera](src/common/camera/README.md)) and the car's
GPS ([cargps](src/common/cargps/cargps.h)). Each app's timeout and
arguments: [sd/apps.conf](sd/apps.conf).

### Main apps

| App | What it is |
|---|---|
| [android_auto](src/android_auto/README.md) | Android Auto head unit: AOA, TLS, services; the phone's own 800×480 video through the DM642 at ~30 fps, the car's GPS, night mode, turn-by-turn data |
| [audi_stream_receiver](src/audi_stream_receiver/README.md) | phone relay: Android Auto decoded on the phone, sent over USB (AOA) as 720×432 hardware H.264; phone app in [android/](android/) ([docs/android-auto.md](docs/android-auto.md) §4.3) |
| [runner](src/runner/README.md) | test menu: lists every binary in the card's `apps/` by file name, newest first; the main knob chooses, its press runs it (run.sh starts it) |

### Probes

| App | What it is |
|---|---|
| [hello](src/hello/README.md) | toolchain smoke test: writes `hello.txt` |
| [lmprobe](src/lmprobe/README.md) | layer manager without GL: colour bars straight into the VFB |
| [hello2](src/hello2/README.md) | OpenGL ES bring-up, full EGL/GL diagnostics |
| [hello3](src/hello3/README.md) | GPU canvas, fill-rate benchmark |
| [hello4](src/hello4/README.md) | 3D pipeline probes, scenes, triangle-rate benchmark |
| [hello5](src/hello5/README.md) | sound from an app through io-media; step `p`: the MMI processes' channels; step `d` (HBDSI nav voice channel) disabled, it breaks MMI3GApplication |
| [hello6](src/hello6/README.md) | phone-mirroring checks: benchmarks, DM642 video decode |
| [hello7](src/hello7/README.md) | ch8 input tester: steering wheel and touch pad (every pad mode, set by writing the HMI's command), one step at a time; free mode decodes everything |
| [hello8](src/hello8/README.md) | C++ runtime and standard library checks |
| [hello9](src/hello9/README.md) | live H.264 stream through the DSP |
| [hello10](src/hello10/README.md) | 800×480 video: io-media capture-width probe, a second io-media |
| [hello11](src/hello11/README.md) | read only: rear-camera, light (night map) and light-sensor / dimming signals on `/dev/ipc/ch4`, `/dev/ipc/ch5`, ndr and slog |
| [hello12](src/hello12/README.md) | live SBC audio through io-media's Bluetooth reader (DSP decode, own resource manager); a stand-in for the Bluetooth stack's `/dev/wms/player1` |
| [hello13](src/hello13/README.md) | 800×480 through the DSP: the DM642 and io-media patched in RAM, the GPU driver's capture width set to 800 |
| [hello14](src/hello14/README.md) | read only: the car's own GPS through ndr's `/dev/ndr/name/sensor/GPS/` nodes |

## Verified on the car

Tested on the unit in [Tested car and software](#tested-car-and-software):

- **Toolchain:** GCC 16 `-O2` C binaries and C++20 with a static libstdc++
  load and run; SH-4A LL/SC atomics (GCC's gUSA default loses updates under
  QNX).
- **Screen:** CPU drawing through the layer manager; OpenGL ES-CM 1.0 2D
  and 3D (all 9 pipeline probes pass). Heavy geometry or queued texture
  uploads can freeze the whole unit.
- **Video:** the DM642 DSP decodes MPEG-2, MPEG-4 and H.264 Baseline up to
  720×576 onto the screen, including a live stream served by the app's own
  resource manager (0.4–0.65 s lag). Skip frames keep it moving when the
  sender pauses. With the DSP and io-media patched in RAM it shows
  800×480 at 30 fps.
- **Sound:** one audible output (`mixer:DSPOUT_TDM1_20_SAD`); it replaces
  the radio while playing and follows the volume knob. A live SBC stream
  plays through io-media's Bluetooth reader. Mixing over the radio is not
  solved.
- **Input:** knob and button messages decoded; the HMI still acts on them.
- **USB:** Android Open Accessory link to a phone; Android Auto itself, and
  the phone relay as hardware H.264 (~25 fps, sharp text).
- **Car data:** GPS position, time, speed and heading from ndr; rear camera
  state from slog or BAP; light and dimming signals on ch4
  ([docs/vehicle-data.md](docs/vehicle-data.md)).

What is built but not yet confirmed is listed in each app's README.

## Docs

| Doc | For |
|---|---|
| [using-android-auto.md](docs/using-android-auto.md) | **user guide**, no technical knowledge needed: the native and patchless methods, step by step, with screenshots |
| [native-apps.md](docs/native-apps.md) | developer guide: toolchain, build, running, every subsystem. Developers start here |
| [platform-notes.md](docs/platform-notes.md) | every confirmed platform fact, with its source |
| [gpu-results.md](docs/gpu-results.md) | GL measurements, budgets, the freezes |
| [cpp-apps.md](docs/cpp-apps.md) · [sdk/include-c++](sdk/include-c++/README.md) | C++ rules · how the C++ runtime is put together |
| [qnx-sh-fpu-div0.md](docs/qnx-sh-fpu-div0.md) | why a divide by zero is a fatal SIGFPE |
| [usb-stack.md](docs/usb-stack.md) | io-usb / libusbdi behaviour, AOA |
| [android-auto.md](docs/android-auto.md) | Android Auto on the unit: protocol, native 800 video, the phone relay, sensors |
| [phone-mirroring.md](docs/phone-mirroring.md) | phone video as hardware H.264: decoder, display path, live stream, options and results |
| [hw-vid-research.md](docs/hw-vid-research.md) | 800×480 at 30 fps: every video path, its blocker, the RAM patches that make 800 work |
| [rear-camera.md](docs/rear-camera.md) | how the HMI shows the rear camera; what apps must not do |
| [bt-audio-path.md](docs/bt-audio-path.md) | how Bluetooth music reaches the speakers (BT stack, `/dev/wms`, io-media's `a2dp_player`); feeding that path from an app |
| [hbdsi.md](docs/hbdsi.md) | how the unit's processes call each other's services (servicebroker, HBDSI messages, SGAudioManagement) |
| [vehicle-data.md](docs/vehicle-data.md) | what the unit reads from the car's buses |
| [map-and-cluster.md](docs/map-and-cluster.md) | how the navigation map is drawn; how the cluster display is fed (DDP2, KOMO) |
| [power-onoff.md](docs/power-onoff.md) | who reboots / powers off the unit |
| [wifi-station-sd.md](docs/wifi-station-sd.md) | phone hotspot station on demand from the runner: telnet shell, file upload over inetd |

## License

[MIT](LICENSE), © 2026 [rivit98](https://github.com/rivit98). Use it, change
it and share it, commercially too; every copy must keep the copyright notice
and the license text.

Not covered by it:

- the Terminus font in `sdk/fonts/`: [SIL Open Font License](sdk/fonts/OFL.txt).
- what the build fetches: mbedTLS (Apache-2.0 or GPL-2.0-or-later; our patch
  to it in `src/common/mbedtls/` is under the same terms), aasdk's head unit
  certificate (GPL-3.0 project), and BlueZ's SBC codec (LGPL-2.1, host tests
  only).
- the car's firmware and QNX: not in this repo, and they belong to their
  owners.
