# CLAUDE.md

Native C / C++20 apps for one Audi MMI 3G+ head unit (QNX 6.3.2, SH7785
SH-4A, single core, little endian), plus an Android sender app. There is no
QNX SDK: Debian's SH4 GCC 16 links against stubs made from the unit's own
libraries. Start with [README.md](README.md), which is the app index, and
[docs/native-apps.md](docs/native-apps.md), the developer guide with every
platform rule. The target unit: MMI 3G+ 9411, firmware HN+R_EU_AU_P1001,
board E1 (the firmware tree's `51` directory, the Makefile's `FW`).

## Commands (everything runs in Docker, never with host tools)

```sh
make sdk                         # once: mmi-sdk image (toolchain + sysroot from the firmware)
make                             # cross-compile all apps into build/
make test                        # host unit tests (ASan/UBSan), incl. protobuf + live-stream checks
make sd                          # build/sd/ for the car: every app in apps/, run.sh starts the runner (menu)
tools/sync_sd.sh /media/$USER/CARD       # rsync build/sd/ to the mounted card (host; changes only, clears var/ after asking)
make addr APP=x ADDR="0x804..."  # crash address -> function, file:line (apps are ET_EXEC, unstripped)
make apk / apk-test / apk-install        # Android sender (android/Makefile, adb in a container)
make aoa-host                    # desk: the PC plays the MMI for the phone app (stop host adb first)
make aa-host                     # desk: the PC plays the Android Auto head unit
make shell                       # shell in the SDK container
```

A new toolchain gets its own image and a Makefile next to its sources, and the
parent Makefile only delegates (`$(MAKE) -C android`). Never fall back to host
gradle, adb or gcc.

## Layout

- `src/<app>/`: one app's own logic + `README.md` (what it does, how to run it, state on the car).
- `src/common/`: shared code linked **by group** (`BASE`, `SCREEN`, `VIDEO`, ...; table in
  native-apps.md §4, defined in `src/common/common.mk`). Each app's `src/<app>/app.mk`
  names its groups and declares its host tests.
- Each app builds with **one compiler command** over all its sources (C files compiled as C,
  the rest as C++), so `build/` has no `.o` files. That is expected.
- `tests/`: host tests of the pure parts (protocol, parsing, stream planning, camera tracker).
  Put logic that doesn't touch car APIs in pure files/headers and test it here first.
- `sd/`: `run.sh` (ksh: copies `bin/` to `/tmp`, starts the runner), `apps.conf` (name|timeout|args|text).
- `android/`: the "Audi streaming" phone app (Kotlin, package `mmi3g.audistreaming`).
- `tools/`: desk tools (`aoa_host.py`, `ch5dump.py`, `sync_sd.sh`, Ghidra helpers).
- Inputs that are not in git: the extracted firmware and openqnx source (the Makefile's `FW`,
  `FWEFS`, `OQ`), and mbedTLS + aasdk's certificate, which the Makefile fetches with pinned
  SHA-256s. Car logs and the user's working notes are kept outside git too. Never commit
  them, and never refer to them from committed files.

## Platform rules that bite (details in native-apps.md §6–7, cpp-apps.md)

- **Divide by zero is a fatal SIGFPE**, float too (`x/0.0f` is not inf). Guard every denominator.
- No `fork()` in threaded code (`spawnvp` via `proc.c`), no signal handlers (`sigwait` thread,
  `src/common/quit/`), no TLS (`thread_local`: the build fails), no `<math.h>` in the sysroot
  (`src/common/qnx/math.h`).
- C++: static libstdc++ from GCC 16, LL/SC atomics are the default. Never add `-m4` or another
  `-matomic-model`: gUSA loses updates. QNX `std::mutex` needs the SDK's init/destroy fix
  (sync objects reused at the same address).
- `sdk/qnx-elf-fix.py` runs after every link and **deletes** a binary that has TLS or IFUNC.
- 64-bit types are 4-byte aligned (QNX 6.3.2 ABI).
- SD writes are slow (~12 ms per fsync'ed log line). Keep `log_msg` out of per-frame paths:
  count in RAM and log one summary per window (`audi_stream_receiver/hwvideo.cpp`'s
  `h264: 10.0 s:` lines).
- Use `CLOCK_MONOTONIC` (`log_ms()`). The wall clock is 1970 after every cold boot, so file
  dates and slog timestamps in car logs mean nothing.
- **Give the screen back on every exit path.** Displayables outlive the process.
- **Never hide the rear camera.** While `camera::active()` (src/common/camera: the HMI owns
  VCAP 0 per dev-videoctrl's `/dev/slog` lines, or the camera's BAP session on ch4 ~1 s
  earlier), write nothing to VP1 and show nothing. Retake the screen 1 s after the camera goes
  off (docs/rear-camera.md §9.1). Never open a `/dev/ipc/chN` for reading yourself:
  `ipc_subscribe` (src/common/ipc, one reader per channel), or `camera::subscribe_ch4` for telegrams.
- Hardware video: DM642 H.264 Baseline, on the stock unit up to 720 wide (800 is refused; an
  800-wide picture with its SPS cropped to 720 stays black, phone-mirroring.md §7.14), only
  through a CS-MP4 stream served by our own resource manager. android_auto shows 800×480 by
  patching the DSP and io-media in RAM (`src/common/v800`, hw-vid-research.md §3) and puts it
  all back on exit. io-media queues ~9 frames, so keep the frame rate steady
  (docs/phone-mirroring.md §7.10–7.13).
- Nothing touches flash, `srv-starter` or system binaries. Everything runs from the card.

## Conventions

- **Never use the user's nickname** in identifiers, strings, paths, package ids, log names or
  docs. Only exceptions: the repo's own directory name, and the copyright line (LICENSE, the
  README's License section). Neutral identities: run dir `/tmp/mmi_apps`, AOA manufacturer `mmi3g`, packages `mmi3g.*`, run log `var/run.log`.
- Types: **always** `src/common/types.h` (`u8`..`u64`, `i8`..`i64`, `usize`, `isize`, `f32`,
  `f64`), `#include "types.h"` in every file that uses them. Never `uint8_t`..`int64_t`,
  `size_t`/`ssize_t`/`uintptr_t`/`ptrdiff_t`, `float`/`double`, `unsigned char`, `signed char`,
  `short`, `long long`, `unsigned long`. Only exceptions: printf casts `(long long)x` /
  `(unsigned long long)x` / `(unsigned long)x` for `%lld`/`%llu`/`%lu`, third-party code,
  `sdk/`, and lines marked `types-ok`. `make test` runs `tools/check_types.sh`, which fails on
  anything else.
- Header guards = directory + file (`COMMON_LOG_H`, `HELLO5_PULSE_H`), never a bare `X_H`.
- New app (C++; C files are fine): `src/<app>/` + README, `app.mk`, `sd/apps.conf` line,
  host tests (native-apps.md §4 "Adding an app").
- **Commit every finished piece of work automatically**, without asking, so progress is easy
  to track: one commit per logical step (a fix, a feature, a docs update after a car run).
  Run `make test` (and `make apk-test` for android/) first when code changed. Stage only
  the files that step touched (`git add <paths>`, never `git add -A`), so unrelated changes
  in the tree stay out. Message: a short imperative subject (`android_auto: seed the DRBG from
  the jitter source`) and a body with the why. Never push and never rewrite history unless
  asked.

## Docs style

- Docs state findings as **timeless facts**: "A doesn't work (why); B works". No dates, no run
  history, no references to car-log folders or anything else outside git. "Built, not yet confirmed on the
  car" is fine as a status.
- Label claims **[confirmed]** (measured on the car), **[inferred]** or **[unverified]**, and
  name the measurement or binary address behind each one. android-auto.md uses its own labels
  (`[repo]`, `[recalled]`, `[source]`, `[estimate]`).
- No duplication between .md files. README.md is a short index pointing to `src/<app>/README.md`
  and `docs/`. Each fact lives in one place.
- Plain, short sentences. Write units and numbers out (`~300 ms`, `720×432`).

## Analysing a car run

The user copies the card's `var/` folder and points at it. Typical files:

| File | What it is |
|---|---|
| `run.log` | run.sh: start, the runner's exit code (`mkdir /tmp` errors are harmless) |
| `runner.log` | the runner: menu, keys, each app's start and verdict |
| `<app>.log` | the app's log; `[N ms]` = monotonic ms since the app started |
| `<app>_out.log` | stdout/stderr (usually identical to `<app>.log`) |
| `usb_slog_<time>.txt` | slog snapshot taken at each USB removal (not at the end of the run); `<time>` = MMI clock, i.e. time since boot (1970-01-01) |
| `usb_slog_periodic_<time>.txt` | slog snapshot every 60 s while streaming |
| `<app>_slog.txt`, `summary.txt` | written by the runner after each app (not for one still running when the card is pulled) |
| `*.h264` | saved video (check with ffprobe/ffmpeg) |

How to read a run:

- A log that stops with no quit/stop line means the card was pulled or the power went off.
  That isn't a crash. Crashes leave `*.core*` in `var/` and a `run fault` line in slog.
- First check the phone APK version: the `rx HELLO ... build <version>` line. An old APK on the
  phone has invalidated phone-side results before.
- audi_stream_receiver H.264: read the `h264: config:` lines (frame cap), the
  `h264: 10.0 s:` windows (fps, skips, `lag min/median/max`), `stream ended` totals (refused,
  bad, ahead of the clock), and `camera:` / `videoctrl` lines. `lag` is MMI-side only: the
  phone's decoder, encoder, queue and USB are not in it.
- android_auto: the `aa:` phase lines, `stats:` (fps, kbit/s, rtt), `cpu:`, the
  `video: 10.0 s:` windows (fps, lag, catch-ups, holds for io-media), `video: IDR` lines (a
  ~1.1 KB IDR is a blank frame) and `v800:` (every change to the unit).
- Combine the logs with the user's own observations (what they saw on screen). Then fold the
  results into the docs as facts, update the app READMEs' state and the README table, update
  the user's test list, and commit.

## Working with the user

- Every car test costs the user a trip to the car, so batch the tests. Give each one a precise
  test list (what to do, which log line answers it), and build + host-test everything first.
- The phone is a Redmi Note 8 Pro (MIUI 12.5, Android 11). Phone-side behaviour often differs
  from AOSP. `adb logcat` is the best source
  for phone-side problems.
- Reverse engineering: the unit's binaries are in the firmware tree the Makefile's `FW` points
  to (rev `51`). IDA / Ghidra MCP tools are available; native-apps.md §16 has the workflow.
