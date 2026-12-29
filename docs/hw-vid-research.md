# 800×480 at 30 fps on the MMI 3G+: can the hardware do it?

Every path that could put a full 800×480, 30 fps video picture on this
unit's panel (P1001, board E1 / rev 51), and how the one that works does
it: the DSP, io-media and the GPU driver's capture size changed in RAM.
[android_auto](../src/android_auto/README.md) uses it
(`src/common/v800`); [hello13](../src/hello13/README.md) is the test app
behind most of the measurements. The stock video path and the full byte
tables: [phone-mirroring.md](phone-mirroring.md) §7.

Labels as in phone-mirroring.md:

- **[confirmed]**: read from the P1001 rev 51 binaries or measured on the car.
- **[inferred]**: follows from confirmed facts but hasn't been exercised.
- **[unverified]**: an estimate or assumption.

### The binaries

All addresses and file offsets below refer to these copies from the P1001
firmware (rev 51). Like all firmware, they are not in git; the paths are
relative to `dev/rivit_app/`. IFS = the Makefile's `FW`,
`third_party/HN+R_EU_AU_P1001/extracted/MU9411/ifs-root/51/mnt/ifs-root/`.
EFS = `third_party/decomp/P1001_rev51/work/config_survey/efs/mnt/efs-system/`
(efs-system, unpacked with `tools/f3swalk.py`).

| Binary | Path | Size (bytes) | MD5 (first 12) |
|---|---|---|---|
| io-media-nvidia | EFS `sbin/io-media-nvidia` | 3 298 076 | `6b21d49a36c6` |
| NvDspCodecs.elf (DSP image) | EFS `etc/NvDspCodecs.elf` | 2 845 012 | `f369fad5cb42` |
| NvElfLoader | IFS `sbin/NvElfLoader` | 29 265 | `de05b5f6cd21` |
| devg-NVTS | IFS `usr/bin/devg-NVTS` | 46 442 | `86848e5cc060` |
| devg-NVMiniRM | IFS `usr/bin/devg-NVMiniRM` | 581 108 | `9f9a694eb270` |
| devg-nv.so | IFS `lib/dll/devg-nv.so` | 57 344 | `d511b3023b36` |
| layermanagerV2 | IFS `usr/bin/layermanagerV2` | 237 568 | `f9315c8c97c4` |
| dev-videoctrl | IFS `usr/bin/dev-videoctrl` | 57 344 | `ca21d578504c` |

On the unit io-media-nvidia runs as `/sbin/io-media-nvidia`, a link into
`/mnt/efs-system` (ifs-root `etc/system/efs_symlinks.cfg`), and
srv-starter loads the DSP image with `NvElfLoader -f /etc/NvDspCodecs.elf`
(`etc/mmi3g-srv-starter.cfg`); the file itself is in efs-system.
The emergency image (ifs-emg) has a different, smaller io-media-nvidia
(2 096 522 bytes), and none of the offsets here apply to it. Ghidra
dumps of io-media-nvidia, layermanagerV2 and dev-videoctrl are in
`third_party/decomp/P1001_rev51/` (its README).

---

## 1. Verdict

**Yes, with patches in RAM.** The stock unit stops at 720 wide. With the
DSP and io-media patched while they run, the DSP decodes and sends 800×480
at 30 fps; with the capture's input width at 800 and a picture rectangle of
12,0–889,480, all 800 columns fill the panel, both edges included
[confirmed]. The horizontal detail stays at ~720 columns, because the
capture buffer holds a 720-sample line (§3.2).

| Path | 800×480 @ 30 | Why |
|---|---|---|
| DSP H.264 through stock io-media | **No** [confirmed] | io-media refuses width > 720; the DSP decoder and its video signal are 720 wide; an SPS cropped to 720 stays black |
| **DSP H.264 with the DSP and io-media patched in RAM** | **Yes** [confirmed] | §3. The one way to show Android Auto's own 800×480 stream; android_auto uses it |
| 720×480 anamorphic at 30 fps, no patches | Plays [confirmed] | 720 columns stretched ×1.11 to 800, all 480 lines kept (§4). Needs a sender that squeezes the picture; not used by any app |
| Software H.264 on the SH4 + GL / 2D draw | **No** [confirmed] | Decode keeps up (~38 fps), getting pixels on screen doesn't (~5 fps; GL upload froze the unit) |
| GPU "Partial Decode" (VCAP 1) | **No** [confirmed for file playback] | Nothing ever showed on VCAP 1; probably the GPU's MPEG-2 helper, never driven directly |

---

## 2. Where the 720 comes from

Every hardware-decoded picture goes through this chain. Each step has its
own limit [confirmed unless marked]:

```
MP4 avc1 w×h ─> io-media check ─> DSP config ─> H.264 decoder ─> VP2 frame ─> BT.656 ─> VCAP 0 in 1 ─> layer ─> panel
                ≤ 720×576         {w,h,fps}     max 720×576      pitch 720     720×480i   capture 720    720 → 800
```

| Step | Binary | Limit | Where |
|---|---|---|---|
| Size check | `/sbin/io-media-nvidia` | width > 720 or height > 576 refused; > 25 fps refused above 480 lines | `FUN_080d1760`, file offset 0x918ea |
| Level check | io-media-nvidia | Baseline only; `level_idc` > 39 refused, so 3.1 passes | `0x080d33e0` |
| Decoder create | `/etc/NvDspCodecs.elf` (DSP) | maxWidth 720, maxHeight 576 | DSP 0x80861b58 / 0x80861b44 |
| SPS parser | NvDspCodecs.elf | `pic_width_in_mbs` ≥ 46 → error 0xB; > 1620 MBs → error; coded size > created size → error 0x2F | DSP 0x809c0300, 0x809c0328, 0x809c0498 |
| Output pitch | NvDspCodecs.elf | 720 | DSP 0x8093c568 |
| Video port | NvDspCodecs.elf | fixed TI `VPORTDIS_Params`: NTSC 858×525 (720×240 per field) or PAL 864×625 (720×288 per field), 6 frames pitch 720 | cinit 0x8096f908 / 0x8096f9a8 |
| Frame pool clear | NvDspCodecs.elf | pitch 720 / 360 hard-coded | DSP 0x80860324 / 0x80860330 |
| Capture of input 1 | io-media-nvidia, one of two renderers (§3.5) | literal width 720, height 480 (576 PAL); `/dev/videoctrl` sizes apply to the camera input only | the renderer the unit runs: file offset 0x139d86; the other one: 0x14a190, 0x14a26e, 0x14b600 |
| Media port | NV17/18 GPU, via `devg-NVMiniRM` | captures `SIZE_IN` width samples a line (720), scales them to `SIZE_OUT` (720); cannot upscale | +0x4f0, +0x46c; `mpStartImage_NV10` 0x080b3148 (§3.4) |
| Layer | `layermanagerV2` / `devg-nv.so` | scales the 720×480 capture to the 800×480 panel | — |

The DSP has **no scaler** anywhere: the decoder writes straight into the
video-port frame, the port's own scaler is off, and the only re-pitch
function (`NvMixer_Video.c`, 0x8086073c) is dead code [confirmed].

VideoStart (0x8085fd3c) rebuilds the video port on every stream: it
deletes the last channel and creates `/VP2DISPLAY` again (0x8081f2a4)
from the NTSC or PAL table, so a changed table takes effect at the next
stream. It then clears the six frames of the mixer's pool with the pool
pitch (0x80860324 / 0x80860330) × 480 or 576 lines [confirmed in the
code].

Video-port standard choice (VideoStart, 0x8085fd3c): **24 or 30 fps →
NTSC, 25 fps → PAL** [confirmed in code and on the car: the GPU's media
port is set for 488 lines at 30 fps and 576 lines at 25 fps, §3.4]. A
30 fps stream is therefore the natural fit for a 480-line picture.

---

## 3. 800×480 through the DSP: what it takes

### 3.1 The four changes (all needed together)

Details and the NTSC table fields: phone-mirroring.md §7.14.

| # | Where | Change | State |
|---|---|---|---|
| 1 | DSP image, NTSC `VPORTDIS_Params` + frame pool | picture width 720 → 800 per field, h-blank start 720 → 800 (stop stays 856), v-blank / sync x positions moved past 800, threshold 90 → 100; pool pitch 720/360 → 800/400 | 15 words written in the running DSP over PCI and put back; works [confirmed, hello13 `full800`] |
| 2 | DSP image, decoder | maxWidth 720 → 800, maxHeight 576 → 480, SPS limit 46 → 51 MBs, output pitch 720 → 800 (4 words, table in §7.14) | written in the running DSP over PCI and put back; the 800×480 stream decodes [confirmed, hello13 `full800`]. `algAlloc` in a C64x emulator: fits, internal L2 +0.5 KB [confirmed] |
| 3 | io-media, size check | file offset 0x918ea `d0 02` → `20 03` | patched in RAM (page 0x91000) and put back; the 800×480 stream is accepted [confirmed, hello13 `full800`] |
| 4 | the media port's capture width | devg-NVMiniRM's `SIZE_IN` record: width 720 → 800 (§3.4) | written during a stream through `/proc`; the port takes 800 samples a line at once and squeezes them into the stock 720-wide buffer, all 800 columns intact [confirmed, hello13 `port720` / `dump800`]. The picture then needs its own rectangle (§3.6). io-media's capture-width literals and its renderer's capture configs (§3.5) don't reach the port: patched to 800, nothing changed [confirmed, hello13 `cap800` / `full800`] |

The stream must be **30 fps** (or 24) so the NTSC table is used, with
`avc1` saying 800×480. 800×480 is 1500 macroblocks, under the decoder's
hard 1620 ceiling. The 858-sample NTSC line at 27 MHz has room for 800
active samples plus EAV/SAV (8) and blanking (50) [inferred].

Side effect: the other DSP codecs still write 720-pitch pictures, so the
HMI's own video playback (DVD over MOST, files) would come out skewed
while the patched image is loaded [inferred].

### 3.2 What the capture and the decoder do with 800

1. **Does the media port capture an 800-sample line?** Yes, sample for
   sample [confirmed, hello13 `port720` / `dump720` / `dump800`]. With
   the capture records' input width set to 800 during a stream (output
   720), the port follows within a second: `+0x4f0` 0x5a0 → 0x640,
   `+0x46c` 0x80010000 → 0x80011c71, and the horizontal filter words
   `+0x4b0`–`+0x4ec`, all 0x00800000 at 1:1, fill with filter taps. Put
   back, the port returns to 720.
   - What reaches the GPU, read back from the capture buffers (BAR1,
     UYVY) and the DSP's frames (over PCI): the patched DSP's frames are
     800 wide with all 800 columns. In the buffers, sample *n* is source
     column *n*: the 12-column green stripe at 0..11 and the luma ramp
     exact at 768 in / 768 out, all 800 columns (green and red edges)
     squeezed into 720 at 800 in / 720 out [confirmed, `dump800`].
   - The port writes only the active samples of a line. With the NTSC
     table's default value set to magenta, magenta shows only in the
     capture lines below the 480-line picture, never at the sides: the
     port's horizontal window is exactly the picture [confirmed,
     `dump800`]. On the stock 720 signal with 800 in, the port writes 648
     samples (720 squeezed) and stops; the rest of the buffer line keeps
     older frames, which is the cyan / red strip the panel shows there
     [confirmed, `dump720`].
   - **The picture's edges are lost after the capture**, in how io-media
     places the picture, not in the signal: the left ~10 columns are the
     panel's hidden edge and the black band at the right is io-media's fit
     (§3.6). A rectangle fixes both. The DSP's h-sync position (800..856,
     832..856, 816..840) changes nothing, and no PVIDEO, PCRTC or PRAMDAC
     register differs between a 720 and an 800 signal [confirmed, hello13
     `ovl`]: the video isn't shown through the GPU's overlay at all.
   - **The detail stays at ~720 columns.** 800 squeezed into the 720-sample
     capture gives 720, the same as the anamorphic stream of §4. The
     capture line has room for 768 samples 1:1 (1536 bytes), but that
     doesn't help: io-media takes source 0,0–768,480, and with the capture
     at 800 in / 768 out the picture ends near 750 with a black band at the
     right, while source 0,0–720,480 of that capture zooms in (the source
     counts capture samples) [confirmed, hello13 `w768`, film].
   - A pixel-for-pixel 800 also needs `SIZE_OUT` 800, capture buffers
     1600 bytes a line (stock 1536, pitch 0xc00 for two interleaved
     fields) and an 800-wide layer source.
   - Lag at 800×480, 30 fps: ~330 ms median, the same as 720×480 at 30
     fps (`full800`, `zoom`, `fit`) [confirmed]. Some streams lag ~570 ms
     instead (`port800`, `ovl`), and it is set at the stream's start, not
     by the 800: they lag that much from their first frame and stay there,
     the 720 kick at 25 fps before them too, and io-media's position 5 s in
     reads 250–500 ms less than in the ~330 ms streams, so io-media
     started its clock later [confirmed, hello13 logs]. `SIZE_IN` adds
     none (hello13 `lag`: ~558 ms before, during and after it), and the
     extra is not in our ring (io-media 0–2 frames behind in every
     stream): a stream started right after a ~540 ms one, with the same
     settings, lagged ~338 ms [confirmed]. The slow streams started after
     the status page, the fast ones right after another stream, with one
     exception (src/hello13/README.md, State) [inferred].
2. **Can the DSP decode 800×480 at 30 fps?** Yes [confirmed, hello13
   `full800`]: the patched DSP decoded the 800×480 Baseline clip at 30
   fps (45 000 macroblocks a second, above Level 3's 40 500) for 30 s,
   radio on: 0 refused, 0 skipped, no error event, lag min / median / max
   301 / 327 / 735 ms (the maximum is the start), no growth. 720×480 at
   30 fps (40 500 MB/s) gives the same ~325 ms.

The BMW CIC project, on the same DM642 but with different firmware,
patched its decoder to accept 800 wide: the screen showed only the left
720 columns, and further DSP patches for the full 800 gave line noise
(phone-mirroring.md §7.15). Our DSP patches give a clean picture.

### 3.3 Getting the patches onto the unit

The apps never touch flash, srv-starter or system binaries, so the patches
are written into the running programs' memory and put back at the end. Two
ways in work, the rest don't [confirmed unless marked]:

| Target | Tried / known | Result |
|---|---|---|
| io-media, in place via `/proc/<pid>/as` | `pwrite` to the width words | `ESRVRFAULT`: procnto never makes a private copy of a read-only page |
| **io-media, the RAM page directly: works** | code is `SHARED SYSRAM r-x` (RAM, not flash), one copy for every process; `posix_mem_offset64` returns only the file offset | reading all RAM through cached `mmap_device_memory` mappings, to find the page, freezes the unit, which reboots [confirmed]. `mem_offset64(addr, NOFD, ...)` of an own `MAP_SHARED` mapping of the file's page names the physical page io-media runs (0x14a000 → 0x5c94a000, read uncached it equals the file); words written through an uncached `mmap_device_memory` mapping are read back by `/proc/<pid>/as` at once; putting them back works, with no crash [confirmed, hello13 `page` / `cap800`] |
| A second, patched io-media beside the original | own `mountpoint`, `-B`, same env | dies at start: `Failed to open m_pNvmZlibEncoder` (8000000B), SIGSEGV; the DSP side serves one io-media |
| A patched io-media instead of the original | slay the original, start a copy from the card | not tried; srv-starter won't restart either one (`IGNORE_ALL`, `MaxProcessRestarts 0`), but io-display and mmelauncher keep dead connections, so the HMI's media likely stays broken until reboot [inferred] |
| **The DSP, its memory over PCI: works** | the DM642's window into its memory (§3.4) | words are read, written and put back while it runs; the patched decoder and video signal work from the next stream on [confirmed, hello13 `full800`] |
| A patched DSP image | NvElfLoader loads it once at boot, before anything on the SD card runs, so a path link can't redirect it [inferred] | not needed; no reload command known, and whether NvElfLoader checks the image is unknown |

### 3.4 Reaching the DSP and io-media in RAM

From NvElfLoader and devg-NVTS [confirmed in the binaries]:

- **The DM642 is PCI device 104c:9065.** NvElfLoader attaches it with
  `pci_attach_device` (flags `0xfd0021`: shared, search by vendor and
  device) and maps `CpuBaseAddress[0]` (a 4 MB window into DSP memory)
  and `CpuBaseAddress[1]` (the DSP's registers, 0x01800000–0x01ffffff)
  with `mmap_device_memory` (0x08044ad4). It finds the GPU the same way
  (0x0804540c), from a list of device ids (below).
- **The page register DSPP** is at BAR1 + 0x41fff8. Each access writes
  `(addr >> 22) & 0x3ff` there, then reads or writes `addr & 0x3fffff` in
  the window (NvElfLoader 0x0804339c, devg-NVTS 0x08044c4c).
- **devg-NVTS has no lock shared with other processes** around DSPP: its
  lock is a semaphore of its own (0x0804b5c8), and the shared `/dm642sem`
  only signals. Another process that moves DSPP must stop devg-NVTS
  (`SIGSTOP`) for that time and put DSPP back before it resumes. Doing so
  for a few reads holds devg-NVTS under 1 ms [confirmed, hello13 `dsp`].
- **The video port's tables** (NTSC and PAL, §2) are `.cinit` data: at
  boot they are copied to 0x808f3bb0 and 0x808f3c4c, the addresses their
  record headers name. VP2's register base 0x01cc0000 is in the DSP code
  (0x809472fc), so VP2 shows up in BAR1 at + 0x4c0000 and can be read
  with no paging at all.
- **The physical RAM** is 0x08000000–0x0fffffff, 0x40000000–0x47ffffff and
  0x50000000–0x5dbfffff (`pidin syspage=asinfo` on the car).
- **An app can read and write the running DSP's memory** [confirmed, hello13 `dsp`, `full800`]:
  the window, and pages reached by switching DSPP with devg-NVTS stopped
  (under 1 ms), match `/etc/NvDspCodecs.elf`. The decoder words of §3.1
  change 2 (maxWidth 720, maxHeight 576, the 46-macroblock SPS limit,
  output pitch 720) and both port tables at 0x808f3bb0 / 0x808f3c4c are
  as in the image. With no video playing, VP2 shows only +0x1e8 / +0x1ec
  = 0x0fff0001.
- **The GPU's device ids** in NvElfLoader's list (0x08046f6c) are 10de:
  0170–0173, 0178, 017a, 017c, 0180–0183, 0186, 0187 and 018a. The unit's
  GPU is **10de:0187**, bus 0 devfunc 0x08, BAR0 0xd7000000 (16 MB), BAR1
  0xd8000000 (128 MB) [confirmed, hello13 `gpu`].
- **The GPU's media port** (BAR0 + 0x200400) during playback
  [values confirmed, hello13 `gpu`/`fps`; meanings confirmed in
  devg-NVMiniRM, below]:

  | Register | 30 fps (NTSC) | 25 fps (PAL) | Meaning |
  |---|---|---|---|
  | +0x440 / +0x444 | changes | changes | the two capture buffers' addresses |
  | +0x448 / +0x44c | 0x00000c00 | 0x00000c00 | — (same in every dump) |
  | +0x450 / +0x454 | 0x000ab900 | 0x000ca800 | buffer length: 1440 × 488 / 1440 × 576 bytes |
  | +0x468 | 0x00000402 | 0x00000401 | 2 = NTSC, 1 = PAL |
  | +0x46c | 0x80010000 | 0x80010000 | scale 1.0 |
  | +0x4f0 | 0x000005a0 | 0x000005a0 | 1440 bytes a line = 720 pixels × 2 |

  With no video the port keeps the last stream's settings. +0x440 and
  +0x444 lie one 1536-byte line apart and +0x448 is 0xc00: the two fields
  interleave in one frame of pitch 1536.
- **devg-NVMiniRM programs the media port** [confirmed in the binary].
  io-media sends the NV class methods `SET_IMAGE_SIZE_IN`,
  `SET_IMAGE_SIZE_OUT` and `SET_IMAGE_PARMS` (handler 0x080ae890, cases
  2, 3 and 5), which fill one 0x30-byte record per capture buffer, at
  object + 0x180 + buffer × 0x30: +0x00 / +0x04 input width / height,
  +0x08 / +0x0c output width / height, +0x10 buffer offset, +0x14 pitch.
  Method 0x1f, `mpStartImage_NV10` (0x080b3148), writes the port from
  that record; it most likely runs for each buffer io-media queues, as
  the buffer handler 0x080af174 cycles them [inferred]:

  | Register | Value | Where |
  |---|---|---|
  | +0x440 / +0x444 | buffer address (+0x10 plus the DMA context's base) | 0x080b32fc / 0x080b33f0 |
  | +0x448 / +0x44c | pitch, +0x14 | 0x080b3364 / 0x080b3458 |
  | +0x450 / +0x454 | output width × 2 × output height | 0x080b338a / 0x080b347e |
  | +0x468 | `((out_h << 10) − 1) / (in_h − 1)`, vertical scale | 0x080b3568 |
  | +0x46c | `0x80000000 | (in_w << 16) / out_w`, horizontal scale | 0x080b364c |
  | +0x4f0 | input width × 2: the bytes taken from each line | 0x080b39a0 |

  It reprograms the scale words only when a size differs from the last
  one it wrote (object + 0x33c + 0x24 / + 0x28). So the port takes
  `SIZE_IN` width samples a line, and +0x468 = 0x402 means 488 lines in
  and out. The record is in devg-NVMiniRM's heap, writable through
  `/proc/<pid>/as` [confirmed, hello13 `port720`].
- **VP2's registers say nothing useful** [confirmed, hello13 `dsp`/`fps`]:
  read through BAR1 + 0x4c0000 they show a few scattered 1/2/3/7/0xf
  values that move between dumps, and none of the port table's size
  words. Either the DSP's video output isn't VP2, or these reads don't
  reach its registers [inferred].

So the DSP and io-media's code pages can both be read and written in
place on the car, with no reboot. The DSP's L1P/L2 caches could hold old
instruction words, so a word written over PCI would count only once its
line is reloaded [inferred]; in practice the patches work from the next
stream on [confirmed].

### 3.5 io-media's two capture renderers

io-media-nvidia makes its capture renderer once, as a process-wide object
(pointer at 0x08363644), in the base constructor 0x0809ee60
[confirmed in the binary]:

- `NMSDK_DSP_PD` unset or not `"0"`: `new` 0xa44 bytes, constructor
  0x08179840. Its width literal is at 0x08179d86 (file offset 0x139d86,
  page 0x139000).
- `NMSDK_DSP_PD` = `"0"`: `new` 0x724 bytes, constructor 0x0818b0e0
  (`CNvRenderNEDL_VIP`), literal at file offset 0x14b600. 0x0818a800 is
  a second copy of this constructor that nothing references (its literal
  is 0x14ad20).
- Both call 0x0818a100 (width literal 0x14a190); 0x0818a1c0 (0x14a26e)
  is called from elsewhere (0x0818232e, 0x081910e8).

srv-starter starts io-media with `NMSDK_DSP_PD=1` ("PartialDecode",
mmi3g-srv-starter.cfg), so **the unit runs the 0x08179840 renderer**
[confirmed in the config].

The renderer keeps three capture configs at +0x614, 0x5c bytes each,
filled by its constructor (0x0818a100). +0x728 points at the one in use;
only the standard handler 0x081822e0 sets it. On the car, the object at
0x08363644 never gets there: +0x728 stays 0xfffff8ce and the three
configs hold sizes 0 × 0, 1 × 1 and 0 × 0, before and after streams at
25 fps, 30 fps and 800×480 [confirmed, hello13 `cap800` / `full800`].
Whatever io-media sends devg-NVMiniRM as `SIZE_IN` (§3.4) doesn't come
from these configs, and patching io-media's capture-width literal
(0x14a26e) changed nothing either [confirmed]. Which code makes the
720 that reaches devg-NVMiniRM is not traced. In a config, +0x08 is the TV standard,
+0x18 / +0x1c the capture rectangle and +0x34 / +0x38 the capture size
[confirmed in the binary: 0x0818a100, 0x0818a1c0, 0x08182220]. The capture
start (0x08181f00 → 0x0817f240) makes six capture surfaces of +0x34 ×
+0x38. io-media's source/standard handler 0x081822e0 copies the width
literal (0x14a26e) into config 0 through 0x0818a1c0 and restarts the
capture **only when something changed**, e.g. the TV standard [confirmed
in the binary]. So a 30 fps stream after a 30 fps stream reuses the old
surfaces [confirmed in the binary]. A PAL stream (25 fps) between two
NTSC ones did not change the media port either [confirmed, hello13
`cap800`], so for the unit this path is a dead end.

### 3.6 How the capture reaches the panel

[confirmed in the binaries unless marked]

- **Layers are emulated.** `etc/system/config/nv.conf` says
  `dispidx=3,numlayers=8,videobind=6`: eight layers on a GPU whose one
  overlay is not used. devg-nv.so (io-display's driver) hands every
  `gf_layer_*` call to libned's layer emulator (`nedlEmulatorSpawn`,
  `nedlCompositeMapping` with a source and a destination rectangle,
  `nedlLayerBufferSet`), a thread that blits each layer's buffer into the
  scan-out. layermanagerV2 binds VCAP 0 to the video layer with source and
  destination 800×480 (rear-camera.md §5).
- **io-media is the video server.** The gf VCAP calls (`nedvVideoSelect`
  with a crop rectangle and size, `nedvVideoLayerAcquire`, enable /
  disable) are IPC messages to io-media's render manager
  (`RenderManagerIPC`: `CaptureUnitAcquire`, `VideoSelect`,
  `LayerAcquire`, …). io-media has its own NEDL code: it connects to the
  layer emulator, takes the video layer's buffers ("Layer connected,
  hClient = %X, hMemory", "Buffer %d Offset = %X, Pitch = %d, Width"), and
  its `NEDLDisplayThread` (in the renderer at 0x08179840, the one the unit
  runs, §3.5) renders the capture surfaces into them through an "NVMA
  Mixer" (deinterlace mode `NMSDK_DEINTERLACE_MODE` WEAVE / BOB / TOP).
- **The renderer fits the video itself.** 0x08186f80 takes the video's
  and the output's aspect ratios, a source and a destination rectangle,
  and returns them adjusted: a centred source crop (x += (w − w′) / 2,
  w −= 2 · that) and a narrower destination, the uncovered part filled
  by `RenderBlackBar` (0x081873a4 / 0x081873a8). Its constants include
  16:9 (1.778) and 8/9 (0.889, the 720×480 grid at 4:3). An 800-wide
  stream gets a different aspect than a 720 one, so a different crop
  [inferred].
- **A client can replace the fit.** The trackplayer graph's devctl
  `SETVIDEOPROPERTIES` (0x80340FA2, 52 bytes: flags, source x1 y1 x2 y2,
  destination x1 y1 x2 y2, four more words) reaches `set_video_properties`
  (0x0806a09c) and the render manager's `SetCustomVideoZoomRect`
  (0x081163c0). Flags bit 0 = auto (the renderer's own fit); otherwise
  the rectangles are used, on a 720×480 grid (720×576 for PAL) that the
  render manager scales to the real capture. `GETVIDEOSTATUS`
  (0x400C0FA1) returns width, height and the aspect class (2.35, 16:9,
  1.66, 4:3 or w/h, 0x08069dc0); `GETVIDEOINFO` (0x40440FA3) 68 bytes.
  The codes are in io-media's dcmd table at 0x08284560, next to the
  ones `common/iom.c` already uses. The renderer is one for every graph,
  so a custom rectangle must be set back to auto afterwards [inferred].
- **What the car shows** [confirmed, hello13 `zoom`, filmed; widths
  measured against the panel's lit area, ±2 %]:
  - The devctl works. The 2× zoom (source 180,120–540,360) and the quarter
    size (destination 0,0–360,240) show exactly as asked; auto brings the
    fit back. Android Auto's 800 stream under destination 0..720 showed the
    same scale: ~80 % of the panel's width, round icons ~0.82 as wide as
    tall [confirmed: photos, android_auto]. `GETVIDEOSTATUS` gives 720×480 aspect 4/3 and 800×480 aspect
    166/100.
  - **The destination is scaled by 720 / the stream's width.** For the 720
    clip, destination 0..720 covers 720 panel columns from the left edge
    (~80 black at the right). For the 800 clip, 0..720 covers ~645 and
    0..800 ~720. io-media's auto fit of the 800 clip equals 0..800: the
    picture on the left ~720 columns, ~80 black at the right. That is the
    800 signal's "black band". A full-width 800 picture needs destination
    x2 = 800 × 800 / 720 ≈ 889 [confirmed, `fit`, below].
  - **The source is the capture.** With `SIZE_IN` 720 the capture holds
    columns 0..719 of the 800 line (the ruler's 700 cut, no red stripe).
    With `SIZE_IN` 800 (800 squeezed into 720), source 0..720 holds all 800
    columns: the red stripe and the whole 700 on screen.
  - **The left ~10 columns are lost wherever the destination starts at 0**,
    the 720 clip too (source 0..720 to destination 0..720). Under the 720
    clip's auto fit the picture starts ~25 columns in (~750 wide) and the
    green stripe and the ruler's 0 show. So the loss is at the panel's left
    edge, not in the source: the first ~10 columns of the video layer don't
    show. A destination starting at x = 12 keeps them [confirmed, `fit`].
- **The rectangle for all 800 columns** [confirmed, hello13 `fit`, filmed,
  ~1 film pixel per panel column; the ruler's green stripe at the left,
  red at the right, 8 columns each]. `SIZE_IN` 800, source 0,0–720,480:

  | Destination | Green (left) | Red (right) |
  |---|---|---|
  | 0,0–889,480 (1:1) | lost | whole |
  | 12,0–889,480 (squeezed ~1.4 %) | whole | on screen, blended with the cyan next to it: at the panel's edge |
  | 8 / 12 / 16 to x1 + 889 (1:1, shifted) | partly / whole / whole | lost |
  | auto | whole | whole, ~80 columns black after it |

  io-media takes x2 past 889 (up to 905) without an error. So the panel
  shows destination columns from ~10 to ~889, and 12,0–889,480 is the one
  rectangle with both stripes. android_auto shows the same order on
  Android Auto's own picture (android-auto.md §4.1).

---

## 4. Without patches: 720×480 anamorphic at 30 fps

The VCAP always stretches the 720-wide capture to the panel's 800. If
a sender squeezes the 800×480 picture horizontally to 720×480 (×0.9
width, height 1:1), the stretch undoes it. An 800 ruler squeezed this way
plays at 30 fps and shows whole [confirmed, hello13 `ana`]. No app uses it
yet; for the phone relay it would mean:

- all 480 lines (720×432 loses 48), the panel filled, round circles;
- 30 fps picks the NTSC table, which matches the 720×480 capture: no
  PAL-on-NTSC conversion, and Android Auto's 30 fps needs no frame drop on
  the phone. Two of the three candidate causes of the relay's uneven
  motion go away (phone-mirroring.md §7.13);
- IDRs grow ~11 % (check them against the receiver's 128 KB frame cap).

Horizontal detail is 90 % of native, as with the patched 800 path (§3.2).

What could break: the NTSC frame rate is 29.97 Hz, so a 30.000 fps
stream runs one frame per 33.4 s ahead of the DSP's output; after ~167 s
the DSP drops one late frame that often (phone-mirroring.md §7.16). A
29.97 fps time stamp alone doesn't avoid it: the phone still sends
30.003 frames a second; android_auto paces it with its acks
(phone-mirroring.md §7.16).

---

## 5. Paths ruled out

- **Software H.264 on the SH4** [confirmed]: decoding 800×480 Baseline
  runs at ~38 fps (~25 ms per P frame, ~54 ms per IDR, h264bsd). Display
  is the wall: CPU writes into the VFB and `gf_draw_blit2` give ~5 fps
  (~155 ms of draw per picture); `gf_draw_image` (BGRA, RGB565, I420)
  returns 0 and draws nothing; the first GL texture upload in that
  process froze the whole unit. Even the best case (GL upload 31 ms RGBA
  / ~15 ms RGB565, one upload in flight, plus CPU colour conversion and
  decode) is over ~50 ms per frame with the CPU full, below 20 fps and
  starving the HMI [inferred]. The test was removed from the repo.
- **Raw pixels (dirty tiles + LZ4 / DXT1) through GL** [confirmed]:
  upload ~50 MB/s with one upload in flight; full-screen motion drops to
  ~15 fps.
- **VCAP 1 "Partial Decode"** [confirmed for file playback]: black for
  every codec. Probably the GPU's MPEG-2 IDCT/MC helper
  (`mpCreateDecoderObj` in devg-NVMiniRM) [unverified]; driving it
  directly would mean a private NVIDIA API and an MPEG-2 encoder on the
  phone.
- **Anything above 720×576** (720p, 1080p): the decoder is sized for SD
  and nothing on the chain scales down. A bigger source must be scaled
  before it reaches the MMI.
- **Android Auto straight to the MMI on stock software**
  (`src/android_auto`): AA's smallest video is 800×480, so it is blocked
  by the same 720 limit. With the RAM patches of §3 it plays on the car
  (android-auto.md §4.1).

---

## 6. What is left

- **The phone relay at 720×480 anamorphic, 30 fps** (§4): all 480 lines and
  no 30 → 25 fps drop, with no patches. Phone side only.
- **Pixel for pixel 800** needs `SIZE_OUT` 800, capture buffers of 1600
  bytes a line (io-media allocates them: a further patch) and an 800-wide
  layer source. It would raise the horizontal detail from ~720 to 800
  columns.
- **The HMI's own video** would come out skewed while the DSP is patched
  (§3.1) [inferred]. android_auto keeps the patches in for its whole run.
