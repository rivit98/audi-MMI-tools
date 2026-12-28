# Phone video on the MMI 3G+: hardware H.264

How a picture from an Android phone (Redmi Note 8 Pro) reaches this unit's
800×480 display: over an Android Open Accessory (AOA) bulk link to
`audi_stream_receiver`, as H.264 decoded by the unit's DM642 DSP. The
picture is Android Auto, run by the phone app's Android Auto mode
([android-auto.md](android-auto.md) §4.3).

Every claim is labelled:

- **[confirmed]**: read from the P1001 rev 51 binaries (Ghidra or disassembly,
  with an address where there is one) or measured on the car.
- **[inferred]**: follows from confirmed facts but hasn't been exercised.
- **[unverified]**: an estimate or assumption.

An HDMI→composite converter into the ADV7180 camera input is rejected and
not covered here.

---

## 1. Summary

The path is built and works on the car: `audi_stream_receiver`
(src/audi_stream_receiver/README.md) and the phone app in `android/`:

| Path | How | On the car |
|---|---|---|
| **H.264** | The phone encodes 720×432 (or 720×464) Baseline; the MMI serves it to `io-media-nvidia` as a live constant-sample-size MP4 (CS-MP4) through its own resource manager; the DM642 DSP decodes it onto VCAP 0 input 1 | 25 fps, sharp text, MMI lag ~300–400 ms, unit CPU ~45–50 % (§7.10–7.13) |

The phone runs the Android Auto session itself, takes Android Auto's
picture through its own decoder and a GL copy, and encodes the MMI's
stream ([android-auto.md](android-auto.md) §4.3).

What the H.264 path rests on:

- The DSP decodes H.264 Baseline up to 720×576, and the picture reaches the
  screen through VCAP 0 input 1 (§7.4, §7.5).
- io-media refuses anything wider than 720 or taller than 576 (§7.8); an
  800-wide picture can't be shown at all (§7.14).
- None of the streamable inputs start: fragmented MP4, H.264 in MPEG-PS,
  growing files (§7.5, §7.10).
- A CS-MP4 has a tiny header that can be written before the frames exist
  (§7.8). With a 32-bit `mdat` header (§7.9) it plays as a live stream
  served through blocking reads, at 25 fps with a steady lag and ~10 % CPU.
  Pauses are filled with skip frames (§7.11).

---

## 2. What the unit gives us

### 2.1 A hardware video decoder: TI DM642 DSP [confirmed]

- **Boot.** srv-starter runs `/sbin/NvElfLoader -f /etc/NvDspCodecs.elf`.
  NvElfLoader looks for a "TI DM642 DSP device" on PCI and loads the
  `.nvidia.dspcode` image into it.
- **Driver.** `devg-NVTS` provides `/dev/nvdsprm0` (`dm642_channel_alloc` /
  `_program` / `_free`).
- **Codecs.** `NvDspCodecs.elf` contains TI C64x codecs:
  - `IS_H264_BP_Dec_C64x` (plus `TSK_H264BP` and a `TSK_H264MP` task)
  - `IS_MPEG2_Dec_C64x`, `IS_MPEG4_Dec_C64x`, `DIVXVDEC`
  - `WMV9_MP_AP_DEC`
  - audio: AAC-LC, MP3, AC3, DTS, WMA, SBC
  - DTCP, for DVD video arriving over MOST
- **Host side.** `io-media-nvidia -c /etc/iom.cfg` (on efs-system) wraps the
  DSP as NVIDIA's "nMSDK" player (`CMediaVideoH264Dsp`, `CNvH264dec`). It opens
  `/dev/nvdsprm%d`, `/dev/nvminirm%d` and `/dev/shmem/NVshm-%04X`.
- **H.264 limits** (io-media strings at `0x0828fbdc`…`0x0828fd90`):
  - Only **Baseline profile** is accepted (or `constraint_set0`). The
    message says "Baseline profile H.264 bitstreams exceeding level 3 are
    not supported", but the code only refuses `level_idc > 39`
    (`0x080d33e0`), so 3.1 and 3.2 pass io-media [confirmed]. With
    `constraint_set3` set only `level_idc == 11` passes.
  - Main, High, Extended and the other profiles are each rejected with their
    own message.
  - Level 3 allows 1620 macroblocks per frame and 40 500 macroblocks per
    second.
- **Size.** io-media refuses width > 720 or height > 576, and more than
  25 fps above 480 lines (`FUN_080d1760`, §7.8). 800×480 H.264 does not
  play on the car (§7.5). Cropping the SPS to 720 does not help: an
  800-wide coded picture that says 720×480 passes io-media but stays black
  on screen ([android-auto.md](android-auto.md) §4.1) [confirmed].
  The real ceiling is the DSP: a decoder created for at most 720×576 that
  writes straight into the frames of a fixed 720×480 (or 720×576) BT.656
  video signal, with no scaler anywhere (§7.14).
- **Containers.** `iom.cfg` maps file extensions to parsers (full table in
  §7.8):

  | Extensions | Parser |
  |---|---|
  | mp4 / m4v / mov | `mp4_parser` |
  | avi / divx / xvid | `parser_avi` |
  | mpg / mpeg | `parser_mpgvfile` |
  | wmv / asf | `wma9_parser` |

  - io-media also has its own demuxers (`CDemuxMp4`, `CDemuxRaw`,
    `CDemuxMpgPs`); `.mp4` in the trackplayer goes through `CDemuxMp4`,
    not `mp4_parser` (§7.9).
  - io-media also has an MPEG-PS stream parser that resyncs on start codes
    (`CNvMpegPsParser`, "Failed resync!").
  - `mp4_parser.so` contains a full ISO-BMFF box-name table including the
    fragment boxes (`moof`, `traf`, `trun`, `tfhd`, `mvex`). The same table
    also lists image boxes (`iloc`, `pitm`), so it's a generic list.
    Fragmented MP4 does not play (§7.5).
  - The only URL scheme seen is `file://`.

### 2.2 How decoded video reaches the screen [confirmed on the car]

```
DM642 (decode) ──video port──> NV VCAP 0, input 1 ──> video layer ──> display
                                      ▲                    ▲
   dev-videoctrl: SET_SOURCE 1 + ENABLE + UPDATE on VP 1   │
         layermanagerV2: video displayable, flags 0x101 (gf_vcap_bind_to_layer)
```

- **Wiring.** `/etc/videoctrl-Audi3G.cfg`: VCAP 0 has two inputs, the
  ADV7180 (composite camera and RSE inputs, input 0) and the DSP's video
  port (input 1). VCAP 1 is fed by "Partial Decode" (possibly the GPU's
  MPEG-2 path, devg-NVMiniRM's `mpCreateDecoderObj` **[unverified]**).
  **On the car, DSP-decoded MPEG-2, MPEG-4 Part 2 and H.264 Baseline all
  show on VCAP 0 input 1; VCAP 1 shows nothing for any codec
  [confirmed]** (§7.4, §7.5).
- **io-media side.** io-media's render manager acquires a capture unit and a
  layer over IPC: "NEDL: Acquiring Capture Unit" and "Acquiring Layer with
  Width = %d, Height = %d" (`0x08296c78`…).
- **Layer manager side.** `layermanagerV2` has a `CVideoDisplayable` class.
  Its constructor (`FUN_08053238`) decodes the register flags:

  | Flag bit | Meaning |
  |---|---|
  | bit 0 | `LMGR_VIDEO`: this is a video displayable. Bit 0 is the "different displayable class" noted in the README. |
  | bit 8 | bind to VCAP 0 |
  | bit 9 | bind to VCAP 1 |

  Registering a displayable with flags `0x101` (VCAP 0) or `0x201`
  (VCAP 1) and showing it binds the capture unit to a layer, but the
  picture stays black until dev-videoctrl enables the capture (§7.3). With
  both, the decoder's output is on screen **[confirmed]**.
  Rendering calls `gf_vcap_set_output_dimensions(w, h)`, so VCAP can scale a
  smaller decoded picture up to the displayable's size.
- **Exclusivity.** io-media treats video as one global resource ("release
  internal_video lock (global video resource)"). Our graph and the HMI's
  video playback exclude each other.

### 2.3 Test clients for io-media already on the unit [confirmed]

efs-system ships QNX's io-media test tools, UCL-compressed in the "iwlyfmbp"
format. Inflate them with `tools/qnx_inflator.c`; it needs a one-line shim
that makes `lzo/minilzo.h` include `lzo/lzo1x.h`.

- **`testapp-file`:** `%C [options] URL...`
  - `-t` graph type, `-f` graph name, `-o` output device (default
    `/dev/snd/pcmPreferredp`, which **cannot be attached on this unit**:
    `iom_attach_output_to_graph: iom_errno=0x10001`, even with no URL. The
    unit's MME sends media to io-media **mixer inputs** instead. From
    the `outputdevices` table in efs-system's mme SQL:
    `mixer:DSPOUT_TDM1_51_SAD?delay=130` (`defaultoutput`),
    `mixer:DSPOUT_TDM2_20?delay=130`, `mixer:DSPOUT_TDM3_20?delay=130`, and
    `a2dp://dev/wms/headphone1|2?...` for BT. MMI3GApplication owns the
    `/dev/io-media/graphs/mixer/<pid>_0..2` graphs.)
  - `-s` play speed, `-n` notification interval, `-l` volume 0–100
    (undocumented; default 100, balance/fade 50)
  - Default graph type `trackplayer`. Attaches **one** output only, as
    audio (`iom_attach_output(graph, name, 1)`).
  - It enqueues URLs and logs io-media events (`INPUT_EOF`, `FINISHED`,
    `STATUS`, `TIME`).
  - It ignores SIGTERM, so stopping it means SIGKILL, and its buffered
    stdout is lost (§7.7).
- **`testapp-cmdline`:** an interactive client that also runs command files
  (`%C [options] [cmdfile]...`).
  - Options: `-t` graph type (default `trackplayer`), `-n` create a graph
    with that name, **`-a` attach to an existing graph by name**, `-o` audio
    output (default `snd:/dev/snd/pcmPreferredp`, which does not attach
    here, so pass `-O` for none), `-v` video output, `-e` don't read events,
    `-l` log file, `-c` control point.
  - Output types for `iom_attach_output`: 1 = audio, 2 = video. But
    io-media-nvidia's `nVAudio_attach_output` / `discplayer_attach_output`
    only know audio targets (`mixer:`, `a2dp:`, `file:`, `wms:`). Video
    is not an output: FileVideo hands it to the render manager inside
    io-media ("NEDL: Acquiring Capture Unit", "Acquiring Layer").
  - Commands, one per line: `AttachInput <url> <id>`, `Play`, `Stop`,
    `GetStatus`, **`GetTrackInfo`** (prints `, video ('<codec>', ...
    WxH)` or `, no video`), **`GetVideoInfo`** (`w=.. h=..`),
    `GetErrorInfo`, `GetTime`, `SetVolume`, `sleep <ms>`, `quit`, and
    others (`list`, `help`).

These let us test the decoder without writing any io-media client code.

### 2.4 Graphics paths for raw pixels

- **CPU writes to the VFB are slow [confirmed, roughly].** lmprobe's
  `fill_bars` (one 32-bit store per pixel, 800×480) takes about 150 ms.
  That's about 10 MB/s. The per-pixel divide in the loop accounts for only
  a fraction of it. This looks like uncached, word-at-a-time writes across
  PCI into GPU memory **[inferred]**. A full-screen CPU blit would therefore
  cap at about 6 fps.
- **GL path [confirmed exports].** `libGLES_CM.so.6` exports:
  - `glTexSubImage2D`
  - `glCompressedTexImage2D` / `glCompressedTexSubImage2D`
  - `glDrawTexiOES` (`GL_OES_draw_texture`: a screen-aligned blit with no
    vertex setup)

  The extensions include `GL_EXT_texture_compression_s3tc` and
  `GL_EXT_texture_compression_dxt1`. Upload goes through the NV driver, which
  can use DMA (`devg-NVMiniRM -d 11` is the DMA channel).
- **Measured (hello6 T3, details in [`gpu-results.md`](gpu-results.md))
  [confirmed]:** 800×480 RGBA upload **31 ms ≈ 50 MB/s** with `glFinish`,
  CPU RGB565→BGRA 11.9 ms/frame, LZ4 UI-frame decompress 8.8 ms.
  Back-to-back uploads froze the unit, so a client keeps one upload in
  flight.

### 2.5 USB

`io-usb -d ehci -d ohci`: the host controller supports high speed
**[confirmed]**. Bulk throughput through `libusbdi` on this CPU is
**[unverified]**; my guess is 5–20 MB/s. H.264 needs well under
1 MB/s, so this doesn't limit it.

---

## 3. Phone side

The phone app's Android Auto mode makes the picture
([android-auto.md](android-auto.md) §4.3): Android Auto's own H.264 is
decoded on the phone, its UI part copied 1:1 or scaled into the MMI's
picture by the GPU (`GlScaler.kt`) on a fixed frame clock, and encoded
again by `MediaCodec` (§7.12). Transport: the AOA bulk link with
`audi_stream_receiver`'s protocol.

Input to the phone is not built. The way that would need no root and no
adb: **AOA v2 HID**: the accessory registers a HID device with the phone
over control transfers (54 `REGISTER_HID`, 56 `SET_HID_REPORT_DESC`, 57
`SEND_HID_EVENT`), as scrcpy's OTG mode does; the MMI side reuses the
existing `usbd_setup_vendor` path (§5).

---

## 4. Options not taken

| Option | Why not |
|---|---|
| Mirroring the phone's screen (MediaProjection → VirtualDisplay → H.264) | Worked on the car: 720×432 at 25 fps, sharp text through a capture at k× the picture, box-filtered k:1 on the GPU [confirmed]. Replaced by Android Auto: a UI made for a car screen, landscape, with no consent dialog per session and no stop when the phone locks |
| Raw pixels (dirty tiles + LZ4, or DXT1 tiles) drawn with GL | GL upload ~50 MB/s with one upload in flight, so busy content (scrolling, maps) drops to ~15 fps; H.264 gives 25 fps at a fixed bandwidth with the SH4 mostly idle |
| Talking to the DSP driver directly (`/dev/nvdsprm0`, `/dev/nvminirm0`, `NVshm-*`) | Reverse engineering a private NVIDIA protocol with no symbols; only worth it to cut io-media's ~0.5 s lag |
| Software H.264 on the SH4 | Decoding keeps up: 800×480 Baseline at ~38 fps decode only, ~25 ms per P frame, ~54 ms per IDR (h264bsd) **[confirmed]**. Getting the picture on screen doesn't: CPU writes into the VFB and `gf_draw_blit2` from a RAM surface show it at ~5 fps (~155 ms of ~200 ms per picture in the draw) **[confirmed]**; `gf_draw_image` (BGRA, RGB565, planar I420) returns 0 and draws nothing **[confirmed]**; the first GL texture upload after those tests froze the whole unit (gpu-results.md §6). The test and the decoder were removed from the repo. H.264 through the DSP costs ~10% CPU |
| scrcpy over adb (the MMI as adb host) | Needs USB debugging always on, and its video still needs the DSP path |
| Android Auto receiver on the MMI | Stock, the 800-wide video can't be shown; with the unit set for 800 in RAM it plays at ~30 fps (android-auto.md §4.1). The phone relay (§1) needs no patches |

---

## 5. Input mapping (any option)

`/dev/ipc/ch8` already gives us main-knob detents (bytes 6 and 7) and button
presses **[confirmed]**. Send them to the phone as AOA v2 HID events:

| Knob | HID report |
|---|---|
| detent one way | key Tab, or D-pad Down |
| detent other way | Shift+Tab, or D-pad Up |
| press | Enter |
| BACK button | Esc (Android maps it to Back) |

Every button on ch8 is named (src/common/buttons/README.md); the touch pad bytes are not decoded yet.

---

## 6. Notes on the RE sources

- **Damaged io-media binary.** A copy of `io-media-nvidia` carved from an
  efs extraction has a corrupt section table, and its data segment sits
  0x1dc8 bytes past where its program headers say. Ghidra loads the code
  correctly, but the GOT, the dynamic table and string cross-references are
  wrong. Use `tools/f3swalk.py`, which extracts efs-system by following F3S
  extents: its io-media-nvidia has consistent program headers (md5
  `6b21d49a…`). All io-media addresses in this doc come from that copy.
- **Output devices.** MME fills its `outputdevices` table at runtime. The
  mixer names from §2.3 attach (§7.1); the default in `testapp-file`,
  `/dev/snd/pcmPreferredp`, does not.

---

## 7. Hardware video: tests and results

Two test apps on the car, both run outside the HMI:

- **hello6** (`src/hello6`, from the runner's menu, ~6 min, parked):
  plays clips from `media/mkclips.sh` through the unit's own
  `testapp-file`, and runs throughput benchmarks. Results: `hello6.log`
  (`RESULT` lines and a summary) and `hello6/`, in `var/` on the card.
- **hello9** ([src/hello9/README.md](../src/hello9/README.md)): its own
  io-media client and resource manager, for CS-MP4 files and live streams
  (§7.8, §7.10).

**hello6 T1: hardware decoder.** Clips of 22 s each (moving `testsrc2`
pattern with the clip's name and a frame counter; the audio track is
generated silence, `anullsrc`):

| # | Clip | Question |
|---|---|---|
| 1 | MPEG-2 720×576 in MPEG-PS | Control: the DVD player's format |
| 2 | MPEG-4 Part 2 640×480 in AVI | Control: another DSP decoder |
| 3 | H.264 BP L3 720×480 MP4 | H.264 inside every known limit |
| 4 | H.264 BP L3 800×480 MP4 | Does the width limit bite? |
| 5 | H.264 BP L3 720×336 MP4 | The letterbox size |
| 6 | Same, no audio track | Does the player need audio? |
| 7 | Same, fragmented MP4 | Streamable MP4 layout |
| 8 | H.264 + MP2 in MPEG-PS | The other streamable container |
| 9, 10 | Clips 7 and 8 written to the card at real-time rate while they play, after a 2 s head start (**T2: growing input**) | Does io-media read past the end of a growing file? |

Each plays through `testapp-file` (graph `trackplayer`, `-n 500` for
progress events every 500 ms, `-o mixer:DSPOUT_…`: the mixer outputs from
§2.3 are tried in turn until one attaches). While it plays, hello6 shows
only a video displayable (cid 41), first on VCAP 1 (`0x201`, VP 2 source
0), then on VCAP 0 input 1 (`0x101`, VP 1 source 1), 7 s each. Per clip it
records:
- io-media `TIME` events and the furthest position (playback progress)
- knob events per attempt (what the driver saw)
- register/show/videoctrl return codes
- a query of the playing graph through `testapp-cmdline -a hello6 -O -e`
  (`GetStatus`, `GetTrackInfo`, `GetVideoInfo`, `GetErrorInfo`) into
  `hello6/query_<k>.log`; RESULT lines carry `video=` and
  `video_info=WxH`
- per-thread CPU load (`hbhogs`) while decoding

`sloginfo` runs right after the video phase into
`hello6/slog_video.txt`, before the GPU phase.

**hello6 T3: throughput** (`bench.cpp`), before the videos:
- (a) CPU: memcpy, RGB565→BGRA conversion, LZ4 compress/decompress on
  UI-like, photo-like and random frames (`lz4mini.c`, verified against
  liblz4 by `make test`)
- (b) VFB: 32-bit stores, memcpy in, memcpy out
- (c) GL: `glTexSubImage2D` RGB565 / RGBA / BGRA and
  `glCompressedTexSubImage2D` DXT1 MB/s
- (d) GL: visible upload + draw + swap fps, for full RGB565 frames, a
  moving 120-line RGB565 band (tile-diff-like) and full DXT1 frames

Key numbers are in §2.4, the rest in [`gpu-results.md`](gpu-results.md).
AOA bulk receive throughput needs the phone, so it belongs in
`audi_stream_receiver`.

### 7.1 Audio output: the default device is refused

With the default output `/dev/snd/pcmPreferredp` (→ `pcmC0D0p`, `ent3`)
`testapp-file` exits at once with `iom_attach_output_to_graph:
iom_errno=0x10001`, for every clip and also with no URL at all. So it is
the output io-media refuses, not the clips, the containers or the
decoder. With `-o mixer:DSPOUT_TDM2_20?delay=130` every output attaches
(§2.3).

### 7.2 io-media takes the clips as video

The graph query shows io-media opened the clips as video: clip 1
`GetTrackInfo` = `video ('MPG ', 25Hz 720x576)`, `iom_get_video_info`
720×576; clips 2 and 3 the same at 640×480 and 720×480.

io-media-nvidia's trackplayer (`nVAudio`) sends a file it sees as video to
the DSP's `FileVideo` player ("This is a VIDEO source"). It falls back to
audio only on "Video is in use... reverting to audio only" (the global
video lock) or "Attempted video play FAILED, trying source as AUDIO...".

Playing to the end (TIME events, `INPUT_EOF`, `FINISHED`) does not mean a
picture is on screen: without capture enabled (§7.3) both VCAPs stay black
while the clips play.

### 7.3 Capture must be enabled through dev-videoctrl

From io-media-nvidia (the `tools/f3swalk.py` copy, §6), dev-videoctrl and
layermanagerV2:

```
layermanagerV2  CVideoDisplayable::renderLayer: gf_vcap_attach, gf_vcap_bind_to_layer,
                gf_vcap_set_output_dimensions, gf_vcap_update  (never gf_vcap_enable)
dev-videoctrl   /dev/videoctrl: DEVCTL_VP_SET_SOURCE / _ENABLE / _UPDATE
                -> gf_vcap_set_input_source / gf_vcap_enable / gf_vcap_update
devg-nv.so      nv_vcap_*  ->  libned nedvVideoUnitAcquire / LayerAcquire / Enable ...
                -> IPC "nMSDKIPC"
io-media        CNvmRenderManagerIpc: OnIpcCaptureEnable ("Layer must be connected
                before enabling capture"), "NEDL: Enabling Capture", LayerAcquire, ...
```

A capture unit only runs once someone enables it, and on the stock unit that
is the HMI (MMI3GApplication `CVideoControlInterface::setCapActivity`,
`DEVCTL_VP_ENABLE`) through dev-videoctrl. A video displayable on its own
binds the VCAP to the layer and shows black. dev-videoctrl's devctls
(io_devctl at `0x08042640`, P1001), class `_DCMD_MISC`, payload
`{int vp, int value}`, exactly 8 bytes:

| dcmd | name (HMI's log) | effect on VCAP VPs |
|---|---|---|
| `0x80080501` | `DEVCTL_VP_SET_SOURCE` | `gf_vcap_set_input_source(vcap, value)` |
| `0x8008050b` | `DEVCTL_VP_ENABLE` | value ≠ 0 `gf_vcap_enable`, 0 `gf_vcap_disable` |
| `0x80040507` | `DEVCTL_UPDATE` (4 bytes) | applies all pending values, then `gf_vcap_update` |
| `0x8008050c` | deinterlacing | `gf_vcap_set_flags`: 0 `BOB`, 1 `WEAVE`, 2 `ODD ONLY`; slog `VP<n>: mode changed to ...` |
| `0x80080500/02..05`, `0x8014_0509`, `0x800c050a` | standard, colour, viewport, input dimensions | (not used) |
| `0xc0080506` | `DEVCTL_VP_GET_STATUS` | |

Setters only store the value; nothing happens before UPDATE. A payload that
fails validation is **ignored with EOK**. Only the slog (`VP<n>: source
changed to <s>`, `VP<n>: vcap enabled`; dev-videoctrl runs with `-v`)
confirms. VP numbers follow `/etc/videoctrl-Audi3G.cfg`: VP 0 = ADV7180, VP 1
= VCAP 0 (input 0 = ADV7180, input 1 = DM642 video port), VP 2 = VCAP 1
(input 0 = Partial Decode). io-media runs with `NMSDK_DSP_PD=1`
(srv-starter environment), and its render manager is the server behind
VCAP 1, so VCAP 1 looked like the likely path for file video. **On the car
file video comes out on VCAP 0 input 1 (§7.4).**

### 7.4 The display path: VCAP 0 input 1

Clip 1 (MPEG-2 720×576 in MPEG-PS) through `testapp-file -o
mixer:DSPOUT_TDM2_20?delay=130`, with the video displayable (cid 41) shown
and capture enabled through `/dev/videoctrl`. Every devctl returns 0, and
dev-videoctrl confirms each one in the slog:

| attempt | slog | on screen |
|---|---|---|
| VCAP 1, flags `0x201`, VP 2 source 0 | `VP2: source changed to 0`, `VP2: vcap enabled` … `vcap disabled` | **black**. Every second or so, one thin grey line with a pink dot near the bottom edge |
| VCAP 0, flags `0x101`, VP 1 source 1 | `VP1: source changed to 1`, `VP1: vcap enabled` … `source changed to 0`, `vcap disabled` | **the moving test picture**, ~1.5 s after ENABLE until DISABLE |

What the picture shows:

- **Real time, smooth.** The burnt-in frame counter advances 25 per
  second, the clip's rate. io-media's TIME events agree.
- **Whole frame, 4:3, centred.** The 720×576 frame fills the panel's
  height and about 640 of its 800 columns, with black bars left and right.
  The displayable is registered at 800×480, so the aspect-preserving fit
  is done further down (io-media's render manager or the VCAP output
  dimensions). Which one, and whether it can be told to fill 800×480, is
  **[unverified]**. (720×336 and 720×432 H.264 are scaled to the panel's
  width, §7.10, §7.13.)
- **Correct colours**, readable small text (the timecode in the top-left
  corner of the clip).
- io-media logs no `NEDL:` lines at all, so dev-videoctrl's slog lines
  and the knob are the only signals on the unit.

The HMI's own sequence for VP 1 (slog at boot) also sets an input viewport
(x 6, width 708, height 480), input dimensions 720×480 and `WEAVE`
deinterlacing before enabling. None of these are needed for a correct
picture. Those devctls are available if a stream needs them (§7.3 table).
The receiver sets `WEAVE` by default (the HMI's own value from boot and
every camera session); the phone app's "Lines" setting, `deint=odd` or the
main knob switches it to `ODD ONLY` (audi_stream_receiver/README.md). `WEAVE` and `ODD ONLY` both give sharp, still
text on the phone's progressive picture [confirmed]. `WEAVE` keeps all 480
lines; both fields come from the same progressive frame, so there is no
combing. `ODD ONLY` keeps one field and doubles each line, so half the
vertical resolution [inferred]. `BOB` makes text flicker up and down
[confirmed]: it line-doubles each field in turn, and the two fields sit one
line apart; it is not offered.

**Conclusions**

1. **The display path for hardware-decoded video:** register a
   video displayable with `0x101`, show it, then on `/dev/videoctrl`
   `SET_SOURCE(1, 1)`, `ENABLE(1, 1)`, `UPDATE`. To stop: `ENABLE(1, 0)`,
   `SET_SOURCE(1, 0)`, `UPDATE`, unregister. The HMI picture comes back
   cleanly afterwards.
2. VCAP 1 ("Partial Decode") is not where io-media's file video goes. The
   grey line is what an enabled VCAP 1 shows with no source feeding it
   **[inferred]**.

### 7.5 What plays and what doesn't

All clips through `testapp-file -o mixer:DSPOUT_TDM2_20?delay=130`, each
shown on VCAP 1 and then on VCAP 0 input 1. Every register, show and
videoctrl call returns 0. "Seen" means the driver saw the moving picture
(knob clicks during that attempt). The result is the same on every
repeat:

| # | clip | io-media (query, TIME events) | VCAP 1 | VCAP 0 in 1 |
|---|---|---|---|---|
| 1 | MPEG-2 720×576, PS | `MPG` 25 Hz 720×576, plays to the end | black | **seen** |
| 2 | MPEG-4 Part 2 640×480, AVI | `AVI` 640×480, plays to the end | black | **seen** |
| 3 | H.264 BP L3 720×480, MP4 | `MP4` 720×480, plays to the end | black | **seen** |
| 4 | H.264 BP L3 800×480, MP4 | `GetTrackInfo` EIO, `iom_errno 0x80002`, 0 events | black | black |
| 5 | H.264 BP L3 720×336, MP4 | `MP4` 720×336, plays to the end | black | **seen** |
| 6 | same, no audio track | `MP4` 720×336, plays to the end | black | **seen** |
| 7 | same, fragmented MP4 | `0x80002`, 0 events | black | black |
| 8 | H.264 + MP2 in MPEG-PS | `0x80002`, 0 events | black | black |
| 9 | clip 7 growing on the card | `0x80002`, 0 events | black | black |
| 10 | clip 8 growing on the card | `0x80002`, 0 events | black | black |

The picture appears 1.5–4 s after capture is enabled.

- **H.264 Baseline plays on screen**: 720×480 and the 720×336 letterbox
  size, with and without an audio track (clips 5 and 6: an audio track
  makes no difference). That is the decode-and-display half of the H.264 path,
  done with the unit's own player and no RE. `GetTrackInfo` reports the
  clips' silent audio as `0ch 0Hz`, so these tests say nothing about clip
  audio.
- **Every failing clip fails the same way, at once**, before the first
  TIME event, so the player never gets as far as the decoder or the VCAP.
  `0x80002` itself is only a symptom (§7.7). The reasons: 800 wide is
  refused by io-media's size check (§7.8); fMP4 and PS-H.264 fail at
  open. Clips 9–10 are 7–8 growing, so they say nothing about growing
  input as such; a growing CS-MP4 fails too (§7.10).
- VCAP 1 stays black for every clip, so it plays no part in file
  playback.

### 7.6 CPU load during hardware decode

While the DSP decodes a clip from the SD card, the unit's CPU is 48–61 %
idle (`procnto Idle` in `hogs_<k>.txt`). The busiest threads are
`devb-sdc-hbfpga` (SD reads, ~15 %) and `devg-NVMiniRM` (~6 %); io-media
itself is under 1 %. So a stream decoded by the DSP doesn't compete with
the HMI for CPU. For a live stream see §7.10 (cost).

### 7.7 Reading the test results

- **TIME events only show that the graph's clock ran**, not that a picture
  is on screen (§7.2).
- **`0x80002` is a symptom.** `Error 80002: No metadata available` in the
  slog is io-media answering hello6's own `GetTrackInfo` query: the track
  never got opened, so it has no metadata. The failing tracks sit in
  `state=1` (playing ones show `state=4`).
- **Empty play logs are not "no output" results.** `testapp-file` ignores
  SIGTERM, dies by SIGKILL and loses its buffered stdout.
- **`ShowDisplayables` is a setter** (`ShowDisplayables <display>
  [cid...]`), not a query.
- **dev-videoctrl ignores a bad payload with EOK**; only its slog lines
  confirm a devctl (§7.3).
- **io-media logs no `NEDL:` lines** while playing file video (§7.4).

### 7.8 RE: why clips fail, and a container that should stream

Static analysis of the P1001 efs-system (rev 51), extracted whole with
`tools/f3swalk.py`: `sbin/io-media-nvidia` (uncompressed ELF, the clean
copy from §6), `lib/dll/mmedia/mp4_parser.so`, `etc/iom.cfg` and
`etc/NvDspCodecs.elf`. Decompiled with headless Ghidra 12 (IDA has no SH4
decompiler). The SH4 PIC idiom `(code *)(literal + pc)` was resolved to
call targets and GOT-relative strings by a post-processing script.

> **Note:** the `mp4_parser` analysis below turned out not to be the path
> io-media's trackplayer uses for `.mp4`: that is io-media's own
> `CDemuxMp4` (§7.9). The width limit and the CS-MP4 layout still hold.

**Parser choice is by file name.** `iom.cfg` maps URL patterns to parsers
(`strict = yes`):

| pattern | parser |
|---|---|
| `*.mp4 *.m4v *.mov *.mpeg4 *.m4a *.m4b` | `mp4_parser` (efs `.so`) |
| `*.mpg *.mpeg *.mp2` | `parser_mpgvfile` (built in) |
| `*.avi *.xvid *.divx` | `parser_avi` (built in) |
| `*.wmv *.wma *.asf` | `wma9_parser` (efs `.so`) |
| `*.mp3`, `*.aac`, `*.wav` | `mpega_parser`, `aac_parser`, `wav_parser` |

**800 wide (clip 4) is refused on purpose.** io-media-nvidia
`FUN_080d1760` (Ghidra address), before anything reaches the DSP:

```c
if (width > 720 || height > 576)  log "*** Unsupported video resolution", return 0x8000001a;
if (height > 480 && fps > 25.1)   log "*** Unsupported video frame rate", return 0x8000001a;
```

The DSP agrees: its H.264 decoder is created with a maximum of 720×576
and its video signal is 720 pixels wide (§7.14). **720×576 is the
ceiling.** For a landscape phone that means 720×336 letterboxed, or a
taller crop up to 720×576 (25 fps above 480 lines). The VCAP scales to the
panel (§7.4).

**Fragmented MP4 in `mp4_parser` adds no samples.** `mp4_parser` is
table-driven. One list holds the containers it descends into, including
`moov trak mdia minf stbl mvex moof traf`. A second table maps leaf boxes
to handlers: `mvhd tkhd mdhd hdlr elst stts stsc stco co64 stsz stz2 ctts
stss stsh`, the sample entries `avc1 mp4v mp4a ...` and the iTunes
metadata. It has **no handler for `trun`, `tfhd`, `mfhd` or `trex`**, so
fragments are walked and skipped. With fMP4's empty `moov` sample tables,
`validate_parsed_info` fails (`0x30`) and so does the parse. (Not
re-checked in `CDemuxMp4`; fMP4 fails at open either way.)

**What `mp4_parser` needs** (`validate_parsed_info`, per track): an `stts`
entry, an `stsc` entry, `stco` or `co64`, and `stsz` with a sample count
or a constant sample size, plus the track headers. `stss` (no `stss` = all
frames are sync) and `ctts` are optional. Box handlers:

- `stsz` with a non-zero constant `sample_size` reads **no per-sample
  table** (no malloc). The sample count limit is 16 M.
- `stco` reads `entry_count × 4` bytes, and `stts`/`stsc` read their
  entries (limit 4 M).
- The parser stops at `mdat` once `moov` is in (`parse_mp4file`), so `moov`
  must come first.
- Reads go through `vstream_*`, a buffer over io-media's file streamer
  (`read`/`lseek` on the URL) with **no file-length or offset checks**.

**The container that follows: constant-sample-size MP4 (CS-MP4).**

- **Header:** `ftyp` + `moov`, a few hundred bytes. `stts` is one entry
  (N frames × delta), `stsc` one entry (one chunk holds all N), `stco` one
  entry (the start of `mdat`'s payload), `stsz` = (S, N), and no `stss`.
  N can be hours' worth.
- **Data:** frame k lives at `mdat + k·S`. Each frame (length-prefixed
  NALs) is padded to S bytes with one filler NAL (type 12, `ff…ff 80`),
  which decoders discard.
- **Live:** the header is fixed before any frame exists, so a resource
  manager can serve `/dev/audi_stream/live.mp4`: header from memory, frame k's
  bytes when frame k has arrived over AOA, with reads blocking until then.
  The phone sends unpadded frames; the MMI pads. A frame larger than
  S − 6 is dropped and a sync frame requested.
- **Cost:** S × fps bytes/s pass through io-media and over PCI to the DSP,
  not over USB. With x264's VBV at 400 kbit the largest 720×336 frame was
  26 KB, so S = 28 KB (5.7 Mbit/s inside the unit). The phone encoder
  needs a frame-size cap (bitrate mode CBR, short VBV, or intra refresh)
  to keep S small.

`media/csmp4.py` writes this layout from an Annex-B stream. ffmpeg decodes
c9 cleanly (550/550 frames), and c10 is reported as 600 s with the first
550 frames present. On the car it plays once `mdat` has a 32-bit header
(§7.9, §7.10).

### 7.9 io-media's own MP4 demuxer: 32-bit box sizes only

A CS-MP4 written with a 64-bit `mdat` header (c9, c10g, live, stall in
hello9) fails ~40 ms after play: an ERROR event "Input/output error", no
TIME event, `iom_errno 0x80002` "No metadata available" for the query, a
black screen. A live server sees io-media open the stream three times and
read **64 KB at offset 0 once**, then nothing more. So the file is refused
while it is being opened, from its first 64 KB, before any frame reaches
the DSP. A plain MP4 (c5) plays through the same client.

**Cause (Ghidra, io-media-nvidia rev 51) [confirmed by simulation on the
clip files]:**

- **Who parses the file.** The trackplayer's `.mp4` input isn't parsed by
  `mp4_parser.so`. io-media has its own demuxers:
  - `CDemuxMp4`: vtable `0x82924a0`, built on an embedded copy of the ISO
    reference MP4 library.
  - `CDemuxRaw` and `CDemuxMpgPs`.
  - Its own extension table: `.mp4`, `.m4v`, `.264`, …

  The query's format string `'MP4 '` comes from io-media too. Where the
  graph picks `CDemuxMp4` over `iom.cfg`'s `mp4_parser` wasn't traced.
- **The open path.** `CDemuxMp4` → `FUN_08129e00` → `FUN_0812a260` →
  `FUN_08139220` (MP4OpenMovieFile, with a 10 MB header budget
  `0xa00000`) → `FUN_08225880` → `FUN_08225700` → **`FUN_08225a20`**,
  which walks the top-level boxes.
- **The walk reads 32-bit box sizes only.** It handles `size == 0` (to
  the end of the file) but has no branch for `size == 1` (the 64-bit
  largesize), and it fails if `pos + size > st_size`.
- **Why a 64-bit `mdat` fails** (c9):
  1. The walk takes `mdat` at 646 as a 1-byte box and moves to 647.
  2. At 647 it reads size 365, type `dat\0`, and moves to 1012, inside
     frame data.
  3. There it reads a 1.9 GB "size", which runs past the end of the file,
     so the walk returns -8.
  4. `FUN_0812a260` turns -8 into `0x80000018`, and the track never opens
     (hence "No metadata").

  The same walk passes c6 (ftyp, moov, free, mdat) and fails c9 and c10
  at 1012. Every read it makes falls inside the first 64 KB.
- **Other limits found in `CDemuxMp4`** [confirmed in code, not all
  paths traced]:
  - Everything except `mdat` is loaded into memory at open, so nothing
    may follow `mdat` in a live stream.
  - Header bytes plus sample tables must fit the 10 MB budget.
  - A constant `stsz` size builds no table. A per-sample table costs 4
    bytes per frame and fails at once above the budget.
  - Nothing requires `stss`, `edts`/`elst` or more than one chunk.
  - The SPS check uses `avcC`.
  - Sample reads use a growing buffer, so there is no per-sample cap.
  - A read error -4 re-checks the file size, which looks like
    growing-file support.

**What the container has to be:**

- `mdat` with an 8-byte (32-bit) header. A file of known length gets its
  exact size. An over-declared or growing file gets size 0 ("to the end of
  the file", which the walk resolves against `st_size`): a box that ends
  past the current file size is refused.
- A live server reports `st_size` = the declared total, so its `mdat`
  ends there.
- A live stream has to stay under 2 GiB, although the box sizes would
  allow 4 GB **[confirmed]**: io-media's read offset is a signed 32-bit
  number. The read at exactly 2 GiB arrives at offset
  0xffffffff80000000 and io-media posts an EIO error event (the picture
  goes black). With 132 KB frame slots that is ~10.6 min at 25 fps.
  The receiver declares at most 2 GiB and restarts the graph when the
  declared frames run out.
- **io-media's position is its own clock, not the frame it reads**
  [confirmed]: it advances with wall time through stretches the receiver
  dropped (catch-ups), and at the declared length (the `TIME` event's
  total, 635.48 s for 15887 frames of 132 KB) io-media posts `INPUT_EOF`
  and `FINISHED` and stops reading, without one read past the frames
  served. After 16 catch-ups (~10 frames each) it ended a stream with 151
  declared frames never pushed: the last picture froze, then black, and
  the "frames run out" restart never came. The receiver therefore restarts
  3 s before io-media's position reaches the declared length, or on
  `INPUT_EOF` / `FINISHED` (built, not yet confirmed on the car).
- hello9's header parser refuses what this walk refuses.
- io-media's first read asks for 64 KB at offset 0, which reaches ~2.3
  frames into `mdat`. Open needs only the ~650-byte header, so answering
  that read short (with what exists) instead of waiting would save about 3
  frames of start-up. How io-media takes a short read is untested.

### 7.10 Live H.264 streaming through io-media

hello9's tests, played through its own io-media client on VCAP 0 input 1
only. The test list: [src/hello9/README.md](../src/hello9/README.md).

| test | result |
|---|---|
| c5 (plain MP4) | Seen |
| **c9 (CS-MP4 file)** | **Seen**, 720×336. First TIME 567 ms (c5: 369) |
| c10g (CS-MP4 whose `moov` declares 10 min, growing on the card, 2 s head start) | Header opens ("0 of 600000 ms"), then EIO at 813 ms: io-media read past the written end. Black |
| **live (our resource manager, 30 s, frame k released at k/25 s)** | **Seen, 30 s, no errors.** 341 sequential 64 KB reads, all waited (avg 89, max 140 ms), read-ahead ≤ 107 ms. Lag 514–560 ms, steady |
| **stall (pauses 2 s at 8 s, 5 s at 16 s)** | **Seen, no errors, no unblocked reads.** Both pauses waited out; picture moved again after each |

**What this settles [confirmed on the car]:**

- **Live H.264 works without touching io-media.** The container is CS-MP4
  as built by `media/csmp4.py`: `ftyp`, `moov`, then a 32-bit `mdat`
  (size 0 for the live stream, with `st_size` = the declared total); one
  constant `stsz` size; every frame padded to S bytes with a filler NAL;
  `moov` declaring far more frames than exist. The DSP decodes the padded
  frames, and `CDemuxMp4` takes the over-declared header.
- **io-media reads like a simple sequential reader.** At start it opens
  the path three times (two probes, then the real one). After that it
  only reads 64 KB at a time, in order, with no `pread`s and no seeks, and
  never more than ~2.7 frames past what has been released. A read can
  wait at least 5 s without io-media giving up.
- **Latency added by io-media: 0.4–0.65 s, steady within a run.** The
  level differs between runs by ~200 ms, cause unknown. Two measures agree:
  - TIME positions trail the frame release by 514–560 ms over the whole
    30 s, with no drift (other runs: medians of 396 and 635 ms).
  - When starved, the picture stops ~9 frames (~0.35 s) behind the
    newest frame io-media has read (frozen on 190 with 198 served, on 391
    with 399 served). The rest is decode and display.
- **A pause in the stream freezes the picture, then playback skips and
  goes on.** The freeze lasts as long as the pause (2.0 s, 5.2 s). When
  frames come back, the picture **jumps ~10 frames** (190 → 202,
  391 → 401) and runs at 25 fps again. So gaps don't add latency, but the
  ~9 frames queued when the stream ran dry are never shown. io-media's
  clock runs on through a pause, so its TIME positions are no use for
  measuring after one.
- **Cost:** the unit's CPU (the MMI's own slog `CPU:` line) is 20–23 %
  during `live` against 12–13 % idle.
- **Growing files are out:** io-media reads ahead of the writer and gets
  EIO. Only a resource manager can make reads wait.

**Consequences for the design:**

1. **The stream must never go quiet.** If the phone stops sending when its
   screen is still, the last ~0.35 s of a change stays hidden until the
   next frame, and then it is skipped. The sender has to keep a steady
   frame rate: Android's `KEY_REPEAT_PREVIOUS_FRAME_AFTER` on the encoder,
   or the MMI inserting skip P-frames (all macroblocks skipped, a few
   bytes plus filler) whenever no frame has come for 1/25 s (§7.11).
2. **Frame size S is a hard cap.** Every frame, keyframes included, must
   fit S. The test clip used S = 28 KB at 1.5 Mbit/s. The encoder needs a
   strict per-frame cap (CBR, small VBV buffer; possibly intra refresh
   instead of IDR frames), and an oversized frame has to be dropped and a
   sync frame asked for. Bandwidth inside the unit is S × 25 per second,
   whatever the content (28 KB → 5.7 Mbit/s); the phone sends unpadded
   frames.
3. **The header comes from the phone.** The `avcC` in `moov` must carry
   the encoder's own SPS/PPS, and the size is fixed for the session. The
   phone sends its codec config first; the MMI builds the header
   (`src/common/csmp4`, §7.11) and only then starts the graph. A rotation
   or size change means a new header and a graph restart.
4. **Picture size:** at most 720 wide and 576 high, H.264 Baseline ≤ L3.
   VCAP scales to the displayable, so 720×432 (5:3, = 800×480) fills the
   screen.
5. **Session length:** the stream must stay under 2 GiB (§7.9):
   ~50 min at 28 KB × 25 fps, ~20.5 min at 68 KB, ~10.9 min at 128 KB,
   ~10.6 min at 132 KB.
   A longer session needs a graph restart (a short black gap) or a
   smaller S.

**Latency tuning doesn't help:** the queue isn't counted in bytes (frames
2× and 4× the size change the lag by −120 to +22 ms, not by half or more),
and a stream at 30 fps cuts only 31–58 ms (§7.12).

**Open questions:**

- **Robustness:** a session of 10+ minutes; the HMI starting its own
  media or video (MMI3GMedia owns the video lock); unplugging mid-stream; a graph restart.

### 7.11 The MMI side: shared stream code and gap fill

The receiver's use of this code plays the phone's stream on the car
(§7.13). **Gap fill works on the DSP:** in hello9's `gap` the picture
freezes on exactly the last frame before each pause and goes on with nothing
skipped, including POC type 2 with several non-reference skips in a row, and
in `slow` skips make a 15 fps sender up to 25 with a steady lag. Clumped
arrival (`burst`) doesn't show.

- **`src/common/video/`, C++ (Makefile group `VIDEO`):**
  - `h264`: Annex-B → NAL units and frames; SPS / PPS / slice header
    fields; **skip frames**: a non-reference P slice with every macroblock
    skipped (`mb_skip_run` = all), `frame_num` = the last reference + 1,
    so the encoder's own frames after it stay valid unchanged.
  - `csmp4`: the CS-MP4 header built on the MMI (a port of `csmp4.py`;
    `make test` checks it byte for byte against `csmp4.py`'s for the same
    clip), frame padding, the parser.
  - `live_stream`: the stream in memory (the header, a ring of the last
    128 frames), push (drops everything up to the first IDR, a too-big
    frame and, if it was a reference, the frames up to the next IDR;
    in-band SPS/PPS that differ from the config are refused), and **gap
    fill**: when the stream is 2+ frames behind its frame clock and
    nothing came for a frame period, skips are appended, up to one frame
    short of the clock, never past it. That answers consequence 1 of
    §7.10: a pause shows the last real frame and doesn't skip afterwards,
    and a sender slower than the stream's rate is made up to it.
  - `stream_server` (serving a `live_stream`), `player`, `vout`, and
    `hw_stream`, which ties them together.
- **On the host** (`make test`, `tests/check_live.py`): ffmpeg decodes a
  stream with a 600 ms gap filled by 14 skips without errors, as raw
  H.264 and as the MMI-built CS-MP4, and every skip is an exact copy of
  the frame before. The same simulated on the card's clip (`gap`
  schedule): frozen on frame 199 for 49 frames and on 399 for 125.
- **POC type:** x264 Baseline uses POC type 2, where two non-reference
  frames in a row are outside the spec. ffmpeg doesn't mind; whether the
  DSP does is what hello9's `gap` test answers. If it minds, the skips
  become reference frames and the following frames' `frame_num` is
  rewritten. The phone's encoder uses POC type 0 (§7.13), where skip
  frames carry their own POC LSB.
- **hello9** pushes a raw clip (c11) through `HwStream` the way the
  receiver pushes the phone's frames: `live`, `gap` (fill on), `slow`
  (15 fps), `burst` (5 frames every 200 ms), with `c5` as the control and
  `c9` / `stall` on request (src/hello9/README.md).
- **`audi_stream_receiver`** has the MMI side of the protocol and runs
  the stream on its own thread (`hwvideo.cpp`,
  src/audi_stream_receiver/README.md). It is a C++ app.
- **Protocol** (`proto.h` / `Proto.kt`): `H264_CONFIG` 0x0B (codec
  config: SPS/PPS, size, S), format 3 in `VIDEO_START`, `H264_STATUS`
  0x0C, H.264 limits in `VIDEO_CAPS`.

### 7.12 The phone side, latency and tuning tools

- **Phone (Audi streaming app, Android Auto mode, Android 10+):**
  `HwEncoder.kt` is MediaCodec with a Surface input at the mode's picture
  (720×432 scaled, or 720×464 copied 1:1). Baseline 3.0, CBR where
  offered, an IDR every 10 s at most (they are the big frames; the MMI asks
  for one when it needs it). The **Max fps slider** (1–25) sets the rate.
  The GPU step (`GlScaler.kt`) draws on a fixed clock (`FrameClock.kt`):
  exactly one frame per 1/fps, a still picture drawn again, the tick's time
  as the frame's. A rate above 25 would stay in the MMI's stream as lag:
  a sender at ~26 fps grew the lag by ~40 ms a second (0.5 s → 3.3 s in
  3 minutes) [confirmed]. The MMI caps that
  (`live_stream.h`, clock cap): a stream more than 500 ms ahead of its frame
  clock drops what comes until it is on time again, then goes on from an
  IDR it asks for; the picture jumps to the present once. The
  `H264_CONFIG` always says 25 fps, the MMI's clock: timing
  the stream at the slider's rate would make io-media's ~9-frame queue
  cost 9/fps seconds (1.8 s at 5 fps), while at 25 the MMI's skip frames
  make up the difference (hello9 `slow`). A lower rate doesn't lighten
  io-media's work: the skips keep it at 25 frames a second.
- **Frames are never lost silently** (the ones after would be garbage):
  they queue on the phone while acks are outstanding (up to 12 in
  flight); 25 queued = something is stuck, so the queue is dropped and an
  IDR asked for. A frame bigger than `frame_bytes` (64 KB at first) raises
  it (×2 or ×1.5 the frame, 16 KB steps, at most the MMI's 128 KB) with a
  new config - the MMI restarts its stream, ~1-2 s black, once. In-band
  SPS/PPS that differ from the codec config's become the config.
- **MMI** (`hwvideo.cpp`): keeps 8 MB of frames (16-128). The rear camera shares VCAP 0, so while it is up (known from
  dev-videoctrl's slog lines, docs/rear-camera.md §9.1) the app leaves VP1
  alone, and it retakes the screen after the camera ends. Otherwise
  `/dev/videoctrl` is touched only when the user starts or stops a stream:
  restarts (new config, stream full)
  keep the picture and swap only the graph; an io-media ERROR ends the
  stream without touching VCAP and starts it again from the same config
  (up to 3 per 60 s; one more and the phone is sent `REFUSED`): the
  stream came back by itself after an io-media error [confirmed]. After a
  `REFUSED` the phone tries H.264 again after 5 s, doubling up to 60 s
  [unverified: built, not yet run on the car].
- **Desk:** `make aoa-host` speaks H.264 like the MMI (limits, config,
  the same frame checks and statuses) and writes
  `build/aoa-host/stream.h264`.
- **Whole delay:** photograph the phone's preview next to the MMI while
  something moves (a stopwatch in Android Auto's media app, the map):
  the difference is the whole delay (decoder, GL copy, encoder, USB, MMI,
  io-media, DSP, display). Several photos; the camera's own exposure blurs
  the last digit.
- **Tuning (hello9):** `s56` / `s112` (frames padded 2× / 4×) and `f30`
  (stream at 30 fps) against `live`, from the `lag` in their RESULT lines.
  Lag the same with bigger frames = the queue is frames (bigger frames
  only cost io-media reading); lower = bytes. Against `live`, in two runs:
  `s56` −120 / −54 ms, `s112` +22 / −34 ms, `f30` −58 / −31 ms. Not bytes,
  so large frames are free; 30 fps isn't worth changing the stream clock for.

**Open:** the robustness list (§7.10).

### 7.13 Phone H.264 on the car

**On the car [confirmed]:** the phone's H.264 plays on the MMI, and works
well in use: 720×432 or 720×464 Baseline, POC type 0, sharp text.
- **Start:** after an `H264_CONFIG` the phone sends nothing until the MMI's
  `PLAYING`, then starts at an IDR: the first IDR is in 30–60 ms after
  `PLAYING`, with nothing refused. Frames sent before `PLAYING` would be
  refused (`the stream is starting`) and cost USB and acks for nothing.

- **Frame rate:** through the GPU step exactly the Max fps slider's rate
  (13.0, 15.0, 25.0 a second, steady for minutes); skip frames fill up to 25.
- **Lag (MMI side):** medians ~300–355 ms at 720×432 and ~370–400 ms at
  720×464 (~7 % more macroblocks), the first stream of a session included;
  the clock cap never fires. This `lag` starts when a frame reaches
  the MMI: the phone's decoder, GL copy, encoder, queue (up to 12 frames in
  flight plus 25 queued, ~1.5 s at 25 fps) and USB are not in it, so lag
  that grows or differs between the modes on the phone side needs the
  whole-delay photo (§7.12) to see.
- **io-media falls behind ~150–190 s after a stream starts** with 132 KB
  frames, at either picture size, at 15 or 25 fps from the phone and at
  2.5, 4 and 6 Mbit/s alike (the data rate changes nothing): its reads
  stop waiting, the reader drifts 6–10 frames behind, and the receiver
  catches up (drops to the newest, asks for an IDR) about every 30 s, the
  lag swinging ~100–570 ms; each catch-up shows as a visible jump. Before
  that it reads exactly 25 frames a second [confirmed, 6 streams]. It
  reads 64 KB at a time: 516–518 reads per 10 s before the onset (a 132 KB
  slot is 2.06 reads, 51.6 a second needed), 505–511 after, ~24.7 frames
  a second, unit CPU flat [confirmed, 17 streams of ~10.6 min]. The onset
  came close to 512 MiB into the stream (2^29 / 135168 bytes = 3972 frames
  = 159 s), but not at the offset: with 128 KB slots (2^29 bytes = 4096
  frames = 164 s) io-media still read exactly 50 reads a second, every
  frame waiting at the live edge, until 180–190 s (564–596 MiB), then
  24.5–25.0 frames a second [confirmed, 1 stream of ~7 min]. So the byte
  offset is not the trigger; a 32-bit 27 MHz counter's wrap (2^32 / 27 MHz
  = 159.07 s) fits that stream no better [inferred].
- **Small catch-ups don't show.** With 128 KB slots and catch-ups at over
  5 frames behind, the receiver caught up every 10–18 s after the onset,
  each time 4–5 frames dropped and the IDR in after 165–215 ms. Lag median
  ~400–460 ms (max ~600 ms), 24.6–25.1 fps, and nothing visible on screen
  during a 7 min drive [confirmed].
- **CPU:** the unit ~45–50 % during Android Auto (receiver 11–15 %).

**Restarts cost a short break in the picture.** An `H264_CONFIG` with other
contents restarts the graph. Keeping them rare [confirmed]:

- io-media reads every frame's padding too. At 256 KB frames (6.7 MB/s) its
  reads fall ~1 frame a second behind after ~20 s, run past the 8 MB ring
  and end in `ERROR event: Input/output error` ~45 s after the config; 128 KB
  frames keep up [confirmed, audi_stream_receiver README]. Frames are
  capped at 128 KB and the 8 Mbit/s rate is gone.
- IDRs go over 64 KB, so the phone grows the frame size to 128–160 KB. The
  size stays when its encoder restarts, so a later big IDR causes no restart.
- IDRs still pass 128 KB: at 720×464 they are 131–168 KB at every rate,
  2.5 Mbit/s included (CBR spends the rate on P frames, not on the IDR),
  and at 720×432 / 6 Mbit/s up to ~135 KB. The phone drops such an IDR,
  asks for a new one at once, and the next one fits: one lost frame (a
  ~40 ms hitch) per 10 s IDR interval [confirmed: phone log, "too big"
  rises by one per IDR].
- One config means one restart (`config_gate.h`). Copies of the config being
  set up are ignored, frames that come during a restart are dropped instead of
  each asking for the config, and setup then asks for an IDR. With a restart
  per copy, 18 of 30 streams in one session ended with 0 frames in, up to 6 in
  a row.
- A restart racing the player sometimes gives `player: ERROR event:
  Input/output error` (2 in 30 streams, 1 in 10) or `bad event size 1000`,
  and the next restart recovers.

**H.264 rate:** fixed at 4 Mbit/s (no setting). 4 is the most: the MMI sends
`h264_max_kbit` = 4000 in `VIDEO_CAPS` and the phone encodes at no more.
8 made IDRs of up to ~170 KB, over the MMI's 128 KB frames. 4 and 6 Mbit/s looked the same on the
screen [confirmed]. The encoder does use the rate (busy pictures average
~19 KB per frame at 4 and ~29 KB at 6; a still map drops to ~0.5 Mbit/s at
any rate), but 4 Mbit/s is already ~0.5 bit per pixel at 720×432×25, far
above what flat UI graphics need, so the picture is limited by the 720×432
size, the 720 → 800 VCAP stretch and the phone's downscale, not by the
bits [inferred]; 2.5 Mbit/s could blur text. Higher rates cost bigger IDRs, frames padded to 132 KB
(more MMI CPU) and a shorter stream before the 2 GiB restart (§7.9).

**Open questions:**

- Whether lag grows on the phone side over long sessions, and whether the
  1:1 mode's visible lag is on the phone (whole-delay photo, `adb logcat`).
- Why io-media falls behind ~160–190 s into a stream. Not the byte offset
  (128 KB slots passed 512 MiB first). At 30 fps the DSP's 29.97 Hz output
  fits the timing (§7.16); at 25 fps (PAL, exactly 25 Hz) the cause is
  still open.
- **Uneven motion** ("frames back and forth" while the map scrolls): three
  candidates, none measured yet [inferred]. (1) Android Auto renders 30 fps
  and the phone's 25 Hz frame clock keeps the newest frame on each tick,
  so every 6th frame is dropped: motion steps 1-1-1-1-2. (2) The DSP sends
  a 25 fps stream as a PAL signal (§7.14 point 4), the VCAP is set for
  720×480 NTSC and the panel refreshes at ~60 Hz, so frames are held for
  alternately 2 and 3 refreshes. (3) `WEAVE` pairs two fields; if they come
  from different decoded frames, moving edges comb and seem to jump back.
  A stream at 30 fps (NTSC table, no drop on the phone) removes (1) and
  (2); `ODD ONLY` instead of `WEAVE` removes (3) (the app's "Lines"
  setting or the receiver's main knob switches them during a stream;
  built, not yet compared on the car).
- Whether the video displayable can be shown 1:1 (720×432 centred, no
  VCAP resample) instead of scaled to 800×480.
- Whether a 720×480 anamorphic stream (§7.14) looks better than 720×432.

### 7.14 What limits the size, and what 800×480 would take

Static RE of io-media-nvidia and of the DSP image `/etc/NvDspCodecs.elf`
(efs-system). DSP addresses are C64x addresses (IDA `tms320c6`).

**The DSP image.** `.nvidia.dspcode` is a list of records `{u32 addr,
u32 size, bytes[size]}`, 87 of them, no padding. A few go to internal L2
(the reset vectors at 0); the rest to SDRAM 0x80000080–0x80a5f19c. `.text`
is at 0x80780000, `_c_int00` at 0x80a5a740, `main` at 0x8088ca6c
[confirmed]. NvElfLoader writes the records at their absolute addresses.
io-media-nvidia also carries an older C64x image in its `.data` (WMA, MP3,
AC3, MPEG-4, `vportdis.c`, `vmixer.c`; no H.264). Nothing references it
[confirmed]; the `vmixer.c` `width < 720` assert lives there.

**The chain, and the limit at each step:**

```
MP4 avc1 w×h ──> io-media check ──> DSP config ──> H.264 decoder ──> VP2 frame ──> BT.656 ──> VCAP 0 in 1 ──> layer
                 ≤ 720×576          {w,h,fps}      max 720×576        720 pitch     720×480i    708×480 → 800×480
```

1. **io-media** (`FUN_080d1760`, the `configure` slot of
   `CDspMediaVideoBase`, shared by every DSP video codec) refuses width >
   720 or height > 576 [confirmed]. Width and height come from the MP4
   `avc1` sample entry (`FUN_08139fa0`); io-media never parses the SPS
   dimensions [confirmed]. It then sends the DSP a 20-byte block, command
   0x4000 (`nvTiCodecConfigure`, `0x08156020`): width, height, fps×100,
   one unset word, a flag [confirmed]. No pitch, buffer count or TV
   standard comes from the host. A DSP answer of −10 comes back as
   `0x8000001a`, the same code as the size refusal.
2. **The decoder** (create at 0x808619c8) is set up with maxWidth 720
   (`MVK` at 0x80861b58) and maxHeight 576 (0x80861b44), output format
   4:2:2 planar. The other video codecs use the same constants
   [confirmed]. Its run-time parameters (`.const` 0x8093c55c, `{0x18, 0, 0,
   720, 0, 0}`) carry 720 as the output line pitch [inferred]. The decoder
   itself (Ittiam, wrapped by Ittiam's "CAL", function tables 0x809c4600 /
   0x809de500) sizes its buffers from maxWidth/maxHeight with no clamp
   (`algAlloc` 0x809bc994; reference frames (W+48)×(H+40), per-column
   arrays scale) [confirmed, `algAlloc` run in a C64x emulator]. Its SPS
   parser has its own limits: `pic_width_in_mbs` ≥ 46 is an error (`MVK
   0x2e` at 0x809c0300, error 0xB), more than 1620 macroblocks is an error
   (0x809c0328), and a coded size above the created maxWidth/maxHeight is
   error 0x2F (0x809c0498–0x809c0518) [confirmed]. Some maps are fixed at
   1620 entries (memset 0x654 at 0x809b48a0), so 1620 macroblocks is a hard
   ceiling [confirmed].
3. **No intermediate picture.** Each decode call (0x8086232c) points the
   decoder's output at the current video-port frame (Y/Cb/Cr at frame
   +0x34/+0x38/+0x3c) [confirmed]. **There is no scaler on the DSP:** no
   zoom code, and the video port's own scaler is off (it can only
   upscale ×2 anyway). The `width < 720` function in `NvMixer_Video.c`
   (0x8086073c, re-pitches a picture to 720 in place) has no callers
   [confirmed]: dead code.
4. **The video signal is a fixed TV standard.** The port is opened as
   `/VP2DISPLAY` and configured from one of two static TI `VPORTDIS_Params`
   tables in `.cinit` [confirmed]:

   | | NTSC (cinit 0x8096f908) | PAL (cinit 0x8096f9a8) |
   |---|---|---|
   | mode | BT.656 8-bit, syncs generated by the DSP | same |
   | frame | 858 × 525 | 864 × 625 |
   | picture per field | 720 × 240 | 720 × 288 |
   | horizontal blanking | 720–856 | 720–862 |
   | frame buffers | 6, pitch 720 (chroma 360), threshold 90 | same |

   VideoStart (0x8085fd3c) picks the table from the stream info: 25 fps (or
   more than 480 lines at 25 fps) gives PAL, 24 or 30 fps gives NTSC
   [confirmed in code; what the car's VCAP makes of a PAL signal is
   unverified]. Each frame is cleared to black at start with hard-coded
   720 / 360 / 480-or-576 (0x808602e4). The pixel clock comes in from
   outside (VP2CLK0), almost certainly 27 MHz [inferred].
5. **The VCAP** (the NV17/NV18 GPU's media port, programmed by
   devg-NVMiniRM) captures that signal. **For input 1 the capture size comes
   from io-media, not from `/dev/videoctrl`:** io-media's IPC handler
   (0x08119bc0) passes the videoctrl viewport, output size and PAL flag
   only for source 0 (the ADV7180) [confirmed, 0x08119d08–0x08119d86]. For
   the DSP input io-media sends devg-NVMiniRM a capture of 720 × 480 (576
   for PAL) as `SET_IMAGE_SIZE_IN` / `SIZE_OUT`; the literals at
   0x0818a190, 0x0818a26e and 0x0818ad20 are not where it comes from on
   the unit (hw-vid-research.md §3.4, §3.5) [confirmed]. So the HMI's
   viewport (x 6, width 708) applies to the camera only. Nothing along the chain (dev-videoctrl, libgf,
   io-display, devg-nv, libned, NVMiniRM) checks the width against a
   maximum [confirmed]. The port takes `SIZE_IN` width samples from each
   line (+0x4f0) and scales them to `SIZE_OUT` (`(w_in << 16) / w_out` in
   0x20046c, `mpStartImage_NV10` 0x080b3148) [confirmed in the binary].
   The port cannot upscale (the filter setup at
   0x080b3bb0 fails if output > input) [confirmed]; the layer scales to
   the panel.

So **every hardware-decoded picture is at most 720 pixels wide on the
wire**, and what the panel shows is those 720 columns stretched ×1.11.
800×480 cannot be shown pixel for pixel by patching io-media alone.

This also explains the cropped-SPS test (android-auto.md §4.1): io-media read 720×480
from `avc1` and configured the DSP for it, then the decoder's SPS parser
met a coded picture 50 macroblocks wide and raised errors 0xB (≥ 46
wide) and 0x2F (wider than created). The error handler resets the decoder
and nobody logs it, so no picture comes out [inferred].

**Anything larger than 720×576** (720p, 1080p) is out of reach on the DSP:
the decoder is sized for SD, Level 3 throughput is the DSP's budget, and
there is nothing to scale with. A bigger source has to be scaled before it
reaches the MMI, as the phone app does.

#### Best picture without patches: 720×480 anamorphic

Since the VCAP always stretches the 720-wide signal to the panel's 800,
the phone can send the 800×480 picture squeezed to 720×480 (width ×0.9
only, height 1:1). The MMI's stretch undoes the squeeze. Compared with
720×432 (×0.9 both ways) it keeps all 480 lines, and it fills the panel
[inferred; untested]. The capture is always 720×480 (NTSC) whatever the
stream's size (step 5 above), and the decoder writes its picture into the
top of the frame, so a 720×432 picture should sit above 48 black lines
rather than be stretched to 480 [inferred]. A 720×576 anamorphic stream at 25 fps is only
worth trying if the PAL signal really reaches the VCAP as 576 lines.

#### What 800×480 pixel for pixel would take

Four changes, all needed together:

1. **DSP image: an 800-wide NTSC signal.** The video-port size fields are
   12 bits, so 800 fits. Keep the 858-sample line (and so the 27 MHz clock
   and 29.97 Hz) with 800 active samples and 58 of blanking, room for
   EAV/SAV. In the NTSC table (record holding cinit 0x8096f908):
   - picture width per field 720 → 800 (both fields);
   - horizontal blanking start 720 → 800 (stop stays 856);
   - the vertical-blanking / sync x positions that sit at 720 / 360 / 736
     move to ≥ 800 / 400 / ~816, sync stop ≤ 856;
   - threshold 90 → 100 (pitch / 8; the driver asserts it divides the
     frame).
   The frame buffers' pitch follows the picture width
   (`(imgHSize+7)&~7`) [confirmed]. The mixer's frame pool must match:
   its pitch 720 / 360 at 0x80860324 / 0x80860330 → 800 / 400 (the same
   code clears the frames to black).
2. **DSP image: the decoder.** ELF file offsets, words checked against the
   unit's image:

   | DSP address | ELF offset | what | old → new |
   |---|---|---|---|
   | 0x80861b58 | 0x21f100 | maxWidth 720 → 800 | `0x0201682a` → `0x0201902a` |
   | 0x80861b44 | 0x21f0ec | maxHeight 576 → 480 | `0x0201202a` → `0x0200f02a` |
   | 0x809c0300 | 0x585ea | SPS width limit 46 → 51 macroblocks | `0x03001728` → `0x030019a8` |
   | 0x8093c568 | 0x13c945 | output pitch 720 → 800 | `0x000002d0` → `0x00000320` |

   800×480 is 1500 macroblocks, under the 1620 ceiling. The instance's
   internal-L2 use grows by ~0.5 KB (~70 KB of the 92 KB segment) and its
   SDRAM use shrinks [confirmed, emulated `algAlloc`]. The
   bitstream-buffer divisor (414720 = 720×576 at 0x80861f14) gives 1 for
   800×480 as for 720×576, so it can stay. The other codecs still write
   720-pitch pictures: with the patched image loaded, the HMI's own video
   playback would come out skewed. Load it only for our session, or patch
   their pitches too.
3. **io-media: the size check.** File offset 0x918ea `d0 02` (720) → `20 03`
   (800); 0x918ec `40 02` (576) can stay [confirmed bytes]. The stream
   must be **30 fps** (or 24) so the NTSC table is used; at 25 fps the PAL
   table would be picked. `avc1` must say 800×480.
4. **io-media: the capture width.** The 720 literal of the capture
   renderer the unit runs (file offset 0x139d86, `d0 02`) → 800 (`20 03`);
   hw-vid-research.md §3.5 has both renderers, and why a change in RAM
   after io-media started isn't enough. With input and output both 800
   the scale ratio is exactly 1. `/dev/videoctrl` input dimension and
   viewport do nothing for input 1.

How to get the patches onto a running unit (efs-system stays untouched):

- **io-media:** patching the running process through `/proc/<pid>/as`
  **doesn't work**. The file opens `O_RDWR` and the three width words
  read back 720 at 0x0818a190 / 0x0818a26e / 0x0818ad20 (the addresses are
  right), but the first `pwrite` fails with `ESRVRFAULT` ("Server fault on
  msg pass") and nothing changes [confirmed, hello10]. procnto's
  write handler only binds to the target's address space and copies the
  bytes in (openqnx `pathmgr/procfs.c`, `procfs_write`): it never makes a
  private copy of a page, so any page without `PROT_WRITE` faults, code
  pages included [inferred from the openqnx source; the unit's procnto is
  older]. Unlike Linux's `/proc/<pid>/mem` there is no copy-on-write for
  the writer. The only place procnto privatizes a shared code page is a
  software breakpoint (`DCMD_PROC_BREAK`, `memmgr_shared_to_private`), and
  only on SMP; it writes a trap instruction, not our bytes. Programs map
  their code `MAP_SHARED`, one copy for every process running the file
  (MMI3GApplication's text: flags `0x571` = SHARED FIXED ELF NOSYNCFILE
  r-x [confirmed]). io-media's width words sit in its text segment,
  mapped `0x01000571` = SHARED FIXED ELF NOSYNCFILE **SYSRAM** r-x: the
  code was loaded into RAM, not run in place from flash, and every process
  of that file shares the page [confirmed: hello10 `probe`, the same for
  hello10's own code]. All three words read 720 and every load
  instruction that uses one points at it [confirmed]. Patching the page in
  place would need its physical address for `mmap_device_memory`:
  `posix_mem_offset64` on our own mapping of the file returns the file
  offset (`0x14a190`) with no fd, not a physical address [confirmed], so
  that address is still unknown. io-media runs as
  `/sbin/io-media-nvidia -c /etc/iom.cfg` with the environment below
  [confirmed: `pidin arg` / `env`].

  **A patched copy instead** (static check, not tried): srv-starter starts
  io-media as `/sbin/io-media-nvidia -c /etc/iom.cfg` (process 21, a
  symlink to `/mnt/efs-system/sbin`), priority 10, partition `System`,
  environment `NV_DEMUX=6 NV_MEDIAVIDEO=1 NV_ENABLE_DYNAMIC_PRIORITIES=1
  NV_AVSYNC=7 NV_MEDIAAUDIO=6`, `NV_DISPLAY_PRIORITY=15
  NV_COMPOSITOR_PRIORITY=15` among the rest [confirmed: `pidin env`]. It has
  `OnTerminate IGNORE_ALL`, `MaxProcessRestarts 0`: nothing restarts it,
  so a copy can take `/dev/io-media` after the original is slain, and
  nothing brings the original back but us or a reboot. io-display and
  mmelauncher (the HMI's media engine) need `/dev/io-media` and hold
  connections to it; with `IGNORE_ALL` they are not restarted either, so
  the HMI's media playback (and possibly the DSP's audio paths) likely
  stays broken until a reboot [inferred]. A patched copy is the file with
  `d0 02` → `20 03` at file offset 0x139d86 (hw-vid-research.md §3.5), run from
  the card with the same arguments and environment.

  **Beside the original instead** [confirmed not to work]: the config's
  `global-options` `mountpoint` replaces `/dev/io-media` (option parsing
  at `0x080892b0`), and `-B` keeps io-media in the foreground (otherwise
  `procmgr_daemon`). io-media doesn't load the DSP: NvElfLoader does that
  once at boot, and io-media is a client of `devg-NVTS` (`/dev/nvdsprm0`).
  So a copy with its own mountpoint can run without slaying the original;
  It doesn't: the copy fails to open the DSP's zlib encoder (`8000000B`)
  and dies of SIGSEGV, so the DSP side serves one io-media only
  [inferred from hello10 `iomcopy`, src/hello10/README.md].
- **DSP:** NvElfLoader must load the patched image. Options: a procnto
  path-space link (`ln -sP <sd>/NvDspCodecs.elf /etc/NvDspCodecs.elf`)
  plus a DSP reload (io-media has crash recovery that runs NvElfLoader
  again [inferred]), or poking the few words into DSP SDRAM over the same
  PCI window NvElfLoader uses (RE NvElfLoader first; the DSP's L1/L2 caches
  may hold stale copies) [unverified]. Whether NvElfLoader checks the image
  is unknown.

**What is still open:**

- **Why the panel drops the 800 signal's left edge.** With the DSP
  patched and the capture records set to 800 in, all 800 columns reach
  the capture buffers sample for sample; the panel still shows them
  without the left ~12 columns and with a black band at the right. The
  loss is on the display side: hw-vid-research.md §3.2.
- What CAL does if the picture is wider than the output pitch (only
  matters if the pitch patch is left out).
- Internal-L2 headroom with other DSP tasks running, and whether
  NvElfLoader checks the image.

The decoder itself is no longer an unknown: with the four words above,
written in the running DSP, it decodes 800×480 at 30 fps
(hw-vid-research.md §3.2) [confirmed].

If the display side can't be fixed, 720×480 anamorphic is the best this
hardware does.

### 7.15 Related work: Android Auto on the BMW CIC

[bmw-cic-androidauto](https://github.com/josemalm32/bmw-cic-androidauto)
runs Android Auto on BMW's CIC head unit: QNX 6.3 on SH4, H.264 decoded by
a DM642 DSP, like this unit. Its findings are in `docs/HALLAZGOS.md` and
`docs/ARQUITECTURA.md` ("Notas de ingeniería inversa del DSP"), both in
Spanish. The hardware matches ours, but the software doesn't. The CIC talks
to the DSP itself through `dev-dspipc` (`/dev/dspipc/dm642.0`), and the
image is `dvd_dm642.bin`, a DVD-player firmware in TI boot-table format. Here the
image is `NvDspCodecs.elf`, loaded by NvElfLoader and used only through
io-media. Their file offsets don't apply here; what they found does.

**Late-frame skip counter.** In their firmware, after one frame reaches
the output late, the DSP works out how many frames it is behind and then
silently drops that many following frames (logged as "avSync: skip frame
at output, id=%d (%d frames to skip)", up to 39). A DVD always delivers
new frames; Android Auto sends one only when the screen changes, so the
picture froze until that many new frames had arrived. Their fix replaces
the counter's store (`stw A0,*A3`) with a NOP: a late frame is shown late
and the next ones normally [confirmed on their car]. This probably explains
the ~10-frame jump after a pause in §7.10 [inferred]: the frames queued
when the stream ran dry come out late, and the DSP skips that many.
`NvDspCodecs.elf` has no debug strings, only the task name `TSK_AVSYNC`,
so the counter would have to be found by disassembly. Loading a patched
image runs into the problem in §7.14: NvElfLoader loads the DSP once at
boot. The CIC firmware can reload: `dev-dspipc` keeps the image's file
name, a procnto path link (`pathmgr_symlink`, RAM only, gone after a
reboot) points that name at a patched copy, and devctl `DSPIPC_REBOOT`
(0x8004050c) reloads the DSP from it. NvElfLoader has no reload command
that we know of.

**Clock drift.** The DSP shows frames on its own clock, and the phone
delivers slightly faster: the lag grows by ~1 ms a second, about 1 s
after 20 minutes. Shifting the time stamps did not help. What works for
them:
- a 50 ms video lead (150 and 300 ms were worse);
- one "fresh start" 2.5 s into the session;
- a watchdog on the DSP's report of the time stamp on screen (message
  0xe7 type 1, 45 kHz, offset 20): if the lag stays above 350 ms for 2 s,
  resync, at most every 30 s; the IDR frame is requested once the DSP's
  queue is empty.

Lag then stays around 190 ms and never goes above ~350 ms. On this unit the
DSP's clock is real time and its output runs at 29.97 Hz for 30 fps
streams (§7.16). io-media keeps the DSP's messages to itself, so the
nearest stand-in for the watchdog is the TIME position io-media reports.

**Frames without a time stamp.** Their `avSyncShowFrame` shows a frame
whose time stamp is −1 straight away, with no lateness check ("Show Vid no
pts"). Their experimental `nopts` mode in `cicaalive` is built on that.

**Stream ring wrap.** The CIC feeds the H.264 stream through a 1 MiB ring.
A NAL unit that crosses the ring's end decodes badly: freezes, artefacts and
`AVP_EVENT_ERROR` every 1–2 minutes. Padding exactly to the ring's end was not
enough. If a frame ends in the last 60 KB, a filler NAL unit (type 12)
that runs 4 KB past the end fixes it. Whether io-media's path to the DSP
has the same weakness is unknown.

**800 px wide.** With their decoder patched to accept an 800-wide stream
(width check 720 → 800, SPS `pic_width_in_mbs` limit 46 → 51, the same
`mvk 0x2e` → `0x33` change as in §7.14), the screen shows only the left 720
columns. Their attempt to get the full 800 with more DSP patches gave line
noise. This agrees with §7.14: every DSP picture is at most 720 wide on
the wire.

### 7.16 The DSP's display timing (30 vs 29.97 fps)

Static RE of io-media-nvidia (SH4) and `NvDspCodecs.elf` (C64x, the
`.nvidia.dspcode` records laid out at their addresses, IDA `tms320c6`).
Confirmed in the binaries unless marked.

- **io-media tells 29.97 and 30 apart.** `FUN_080d0f60` (called by the
  configure slot 0x080d1760) turns the stream's frame rate (from the MP4
  timescale and sample duration) into the fps×100 that goes to the DSP:
  7.4–7.6 → 750, 9.9–10.1 → 1000, 14.9–15.1 → 1500, 23.9–24.1 → 2400,
  24.9–25.1 → 2500, 29.96–29.98 → 2997, 29.98–30.1 → 3000; other rates
  are refused ("Unsupported video frame rate").
- **The DSP's output runs at 29.97 frames a second for 29.97 and 30.**
  VideoStart (0x8085fd3c) picks the TV standard and a field period in
  90 kHz ticks: 30 → NTSC, 1501 ticks (59.94 fields a second); 25 → PAL,
  1800; 24 → NTSC, 1875; any other rate → NTSC, each frame queued
  (int)(30 / fps) times, field period 90000 / (2 × fps × that). 29.97 gives
  NTSC, 1501 and one copy, the same as 30. The only other difference: for
  30, a flag (0x808f3d30) turns on picture-structure handling (field and
  repeat flags, 0x80860c84) when word +0x84 of the codec object is 0x600; at
  other rates each frame is queued as its two fields. The NTSC signal
  itself is 858 × 525 samples at 27 MHz: 29.97 Hz.
- **The DSP's clock is real time.** The AV sync clock (0x80829648) adds
  90 ticks per millisecond of a DSP timer (times the speed); it does not
  count fields. io-media's `TIME` position follows it, which is why the
  MMI-side lag stays flat.
- **The display takes one frame per frame slot, not by time stamp.** For
  each frame slot the video mixer (0x80822384) asks the AV sync check
  (0x8082ab30) about the oldest decoded frame: shown at once if its time
  stamp is less than T ahead of the clock, kept (the last picture repeats)
  if T or more ahead, dropped if T or more behind (the next one is checked
  in the same slot). T is five field periods (0x8082a854: 7505 ticks =
  83 ms at 30 fps). A stream starts with the clock set to the first time
  stamp − T (0x8082a254), so the first frame sits at the early edge.

**So a 30.000 fps stream drifts against the output** [inferred from the
above]: frames come 30.000 times a second and leave 29.97 times, each one
shown 1 ms later against the clock per second of stream. From 83 ms early
to 83 ms late takes ~167 s; from then on one frame in 1001 is dropped late
(one every 33.4 s). Until then the extra frames (one per 33.4 s, five by
~167 s) wait in the DSP's display queue, and the video port has six frame
buffers. android_auto's catch-ups follow that clock: the first one
140–167 s into a stream, then one every 32–43 s (§7.13, android-auto.md
§4.1). How a full queue or a late drop turns into io-media not reading for
over 200 ms is not traced. audi_stream_receiver's 25 fps streams don't fit
this: PAL at 27 MHz is exactly 25 Hz, and the receiver's reads fall behind
steadily (~24.7 frames a second), not in single stalls.

Timing the stream at 29.97 (timescale 30000, sample duration 1001,
`live::Config::ntsc` in common/video/live_stream.h) does not stop the
catch-ups [confirmed: android_auto, 27 min, the first catch-up ~80 s into
each stream, then every 31–46 s]. The surplus is in how fast frames come,
not in their time stamps: Android Auto's phone sends 30.003 frames a
second against the DSP's 29.97, ~1.1 ms a second (one frame per ~30 s)
[confirmed: 10,843 frames in 361.4 s of full-rate windows, MMI clock].
At 29.97 the first catch-up comes after ~80 s, about three frames of
surplus, earlier than at 30.000 [inferred: frames on time no longer get
dropped late, they wait in the queue]. Holding the
phone's acks at the stream's 29.97 clock does not stop them either
[confirmed]; android_auto now holds them on io-media's own backlog
(android-auto.md §4.1).
