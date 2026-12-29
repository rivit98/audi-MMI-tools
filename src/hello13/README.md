# hello13

What would an 800×480 picture through the DSP take
([docs/hw-vid-research.md](../../docs/hw-vid-research.md))? Answered: it
works, and [android_auto](../android_auto/README.md) uses it
(`common/v800`). The tests stay as evidence. hello13 checks on the car, through the unit's own PCI server and
`mmap_device_memory`, the way NvElfLoader reaches the DSP. Nothing is
written to flash. Written in C++ ([docs/cpp-apps.md](../../docs/cpp-apps.md)).

| Test | What | Question |
|---|---|---|
| `ana` | nothing patched: the 800 ruler squeezed to 720×480 (anamorphic, `c13a_h264_480.h264`) at 30 fps for 20 s, io-media's own fit stretching it back | the detail an unpatched unit gives of an 800-wide source: the 8-pixel columns and the numbers on film, to compare with `w768` G and H |
| `w768` | io-media's size check and the DSP set for 800, a 25 fps kick, the 800 ruler clip for 46 s, destination 12,0–889,480 throughout. G: capture records 800 in / 720 out, src 0,0–720,480 (`fit`'s B). H: 800 in / 768 out (the widest line the stock 1536-byte buffer lines hold), src 0,0–768,480. I: the same capture, src 0,0–720,480. Auto, records back, then all back and 720 again | does io-media take a source past 720, and does its renderer show samples 720–767? Are the 8-pixel columns sharper under H than under G and `ana`? Does I cut the right 48 samples (src counts capture samples)? |
| `lag` | io-media and the DSP set for 800, the 800 ruler clip: 60 s with `SIZE_IN` 800 only from 20 to 40 s, then two 15 s streams with `SIZE_IN` from 3 s (as android_auto). Every 5 s: the window's lag min / median / max and the frames io-media has not read yet | does `SIZE_IN` add lag (it would move at 20 and 40 s)? Does a stream's start set it (~330 vs ~570 ms from the first frame), and is the extra in our ring (frames behind) or inside io-media and the DSP? |

These three run by default (about 6 minutes), and are answered too. Every
change is in RAM or in
io-media's renderer, put back at the end of its stream and on every exit
path (auto again, through a graph made for it if the stream is gone), and a
reboot undoes it in any case.

The older tests (results in [State](#state)) each run only when named (`hello13 <sd> cap800`) or with `all`:

| Test | What | Question |
|---|---|---|
| `fit` | the rectangle that puts all 800 columns on the panel. io-media's size check and the DSP set for 800 (as `full800`), a 25 fps kick, then the 800 ruler clip for 56 s with devg-NVMiniRM's `SIZE_IN` 800 (all 800 columns in the capture; src stays 0,0–720,480). Every 8 s a destination: A 0,0–889,480 (the panel's width: 889 × 720 / 800 = 800 columns, 1:1), B 12,0–889,480 (squeezed ~1.4 % past the hidden columns), C/D/E 12, 8 and 16 to x1 + 889 (1:1, moved right), F auto; `SIZE_IN` back. Then all back, and 720 again | how many columns does each edge lose under A (the ruler's 8-pixel columns, 1:1)? Are both stripes whole under B? Does io-media take x2 past 889 (C–E), and which x1 brings the green stripe in whole? |
| `zoom` | io-media's own picture rectangle (docs/hw-vid-research.md §3.6), set through the trackplayer graph's `SETVIDEOPROPERTIES` devctl. The 720 ruler clip at 30 fps: io-media's video status, then every 6 s a 2× zoom (src 180,120–540,360), the whole capture to the whole output (0,0–720,480 both), a quarter-size output (dst 0,0–360,240), auto. Then io-media's size check and the DSP set for 800 (as `full800`), a 25 fps kick and the 800 ruler clip for 56 s: status under auto, then every 8 s the whole capture to the whole output, the same with dst on an 800 grid, devg-NVMiniRM's `SIZE_IN` 800 (all 800 columns squeezed into the capture) with the whole-capture rectangle, auto, `SIZE_IN` back. Then all back, and 720 again | does the devctl move the picture at all? Is the 800 signal's lost left edge and black band io-media's automatic fit, and does a custom rectangle show the whole 800 picture? |
| `ovl` | the 720 ruler clip at 30 fps; then io-media's size check and the DSP set for 800 (as `full800`), a 25 fps kick and the 800 ruler clip. 4 s into each: four BAR0 pages read twice, 200 ms apart (the overlay PVIDEO 0x8000, the media port 0x200000, the CRTC 0x600000, the RAMDAC / flat panel 0x680000), and the words that are stable within each signal but differ between them logged. Then three more 800 runs, each after a kick, with the NTSC table's h-sync moved from 816..856 to 800..856, 832..856 and 816..840. Then all back, and 720 again | which register makes the panel drop the 800 signal's left ~12 columns and show a black band at the right? Does the loss follow the DSP's h-sync? |
| `dump720` | the 720 ruler clip (`c13r_h264_480.h264`) at 30 fps, nothing patched. The capture records step through 720 in / 720 out (as io-media set them), 800 / 720 at 7 s, 768 / 768 at 14 s, back at 21 s. 4 s into each step: the media port and the DSP's register blocks (EMIFA, PERCFG, VP0, VP1, VP2) and the capture buffers read from the GPU's memory. After the stream: DSP memory searched for the video-port frame descriptors, their Y planes read | what a capture buffer holds for the stock 720 signal, sample for sample; what the port writes past the 720 picture; where the DSP's frames are |
| `dump800` | io-media's size check and the DSP set for 800 as in `full800`, plus the NTSC table's default value black → magenta; the 800 ruler clip through the same steps, buffers and frames; then all back and 720 again | which samples does the 800 signal carry, and where is the panel's missing left edge lost? |
| `port720` | the 720×480 stream at 30 fps; 9 s in, devg-NVMiniRM's capture records get input width 800 (output stays 720), 15 s later 720 again | does the media port take 800 samples a line? |
| `port800` | io-media's size check and the DSP set for 800; the 800×480 stream at 30 fps; 10 s in the same record change, 16 s later back; then all back and 720 again | does the whole 800-wide picture reach the panel? |
| `gpu` | read only: the GPU's media-port registers 0x200400–0x2004ff (BAR0) | what io-media programs for the DSP's capture |
| `dsp` | read only: the DM642's VP2 registers (BAR1, 0x01cc0000); the memory window at the page devg-NVTS left; then, devg-NVTS paused, the code page, the four decoder words of the 800 patch and the live NTSC / PAL port tables, each compared with `/etc/NvDspCodecs.elf` | can an app read (and so patch) the DSP? which signal does the DSP send? |
| `page` | read only: the physical address of io-media-nvidia's capture-width page (file offset 0x14a000), from `mem_offset64` of our own mapping of the file; that one page read uncached and compared with the file | where is io-media's code page in physical RAM? |
| `fps` | a live 720×480 stream at 25, then at 30 frames a second, 30 s each; registers sampled at 12 s | does the DSP keep up at Level 3's maximum (40 500 macroblocks/s)? PAL at 25, NTSC at 30? |
| `cap800` | io-media's capture width set to 800 in its code (page 0x14a000) and in the running renderer's capture object (its heap, through `/proc`); 6 s at 25 fps so io-media restarts its capture, then the 720×480 stream at 30 fps for 25 s; all back to 720 and the stream again | does the media port take 800 (`+0x4f0` = 1600 bytes a line)? right edge black (stops at EAV) or picture slanted (counts pixels)? |
| `full800` | all four changes of docs/phone-mirroring.md §7.14: io-media's size check (page 0x91000) and capture width; after a 25 fps kick, the DSP's decoder words, frame-pool pitch and live NTSC port table written over PCI; the 800×480 stream at 30 fps for 30 s; all back, then 720 again | does an 800×480 picture reach the panel pixel for pixel? |

## How it works

- **PCI.** `pci_attach_device` with NvElfLoader's flags (`0xfd0021`:
  shared, search by vendor and device). The GPU (10de:017x/0180) at
  `PciBaseAddress[0] + CpuMemTranslation`, the DM642 (104c:9065) at
  `CpuBaseAddress[0]` (4 MB memory window) and `[1]` (the DSP's registers
  0x01800000–0x01ffffff), as NvElfLoader maps them [confirmed in the
  binary, 0x08044ad4 / 0x08045000]. `struct pci_dev_info` offsets in
  `pure.h`.
- **DSP memory.** The page register DSPP sits at BAR1 + 0x41fff8; the
  window shows DSP addresses `DSPP << 22` to `+ 4 MB` [confirmed in
  NvElfLoader 0x0804339c]. devg-NVTS writes DSPP before each of its own
  accesses and takes no lock other processes share [confirmed in
  devg-NVTS 0x08044c4c]. So `dsp` stops devg-NVTS (`SIGSTOP`) while it
  switches DSPP, puts DSPP back and resumes it (`SIGCONT`); the log says
  how long (`held` µs).
- **The port tables.** The image's `.cinit` records for the NTSC and PAL
  tables (data at 0x8096f908 / 0x8096f9a8) copy them to 0x808f3bb0 /
  0x808f3c4c at boot [confirmed in the image]. Their words name the values
  in the register dumps (`= ntsc+0x30`).
- **io-media's page.** hello13 maps the file's page `MAP_SHARED` itself;
  procnto keeps one copy of a file's code for every process, so
  `mem_offset64(addr, NOFD, ...)` gives the physical page io-media runs
  from [confirmed]. The address must lie in a `memory/ram` range of
  `pidin syspage=asinfo`, and the page, read uncached, must equal the
  file. Scanning all RAM instead (cached 1 MB `mmap_device_memory`
  mappings from 0x08000000) froze the unit, which then rebooted
  [confirmed]. The size check (page 0x91000) is written through an
  uncached mapping, 256 KB are read to push the old line out of the
  operand cache, and `/proc/<pid>/as` must read the new value back.
- **The stream.** `c13_h264_480.h264` (`make sd`): 720×480 Baseline
  Level 3.0, green stripe at the left edge, red at the right, an 80-pixel
  grid and a frame counter. `c13_h264_800.h264` is the same at 800×480
  (`level_idc` 30). The ruler clips `c13r_h264_480.h264` /
  `c13r_h264_800.h264` keep that picture down to line 359 and add three
  40-line bands: a luma ramp (Y 16 at column 0 to 235 at the last), white
  ticks every 50 columns with numbers every 100, and 8-pixel black / white
  columns. `c13a_h264_480.h264` is the 800 ruler scaled to 720×480
  (Lanczos), the anamorphic picture an unpatched unit can play. Fed
  through VIDEO's `HwStream` at 25 or 30 frames a second.
- **Capture buffers.** The media port writes each frame to a buffer in the
  GPU's memory at the record's offset (+0x440 = the one in use), the two
  fields interleaved: frame line *n* at offset *n* × 0x600 (pitch 0xc00 per
  field), 488 lines for NTSC, 0xb7000 bytes. The GPU's BAR1 (128 MB) shows
  that memory; hello13 maps a buffer uncached for one read. A 768-sample
  output (1536 bytes) fills the line exactly, so 768 / 768 is the widest
  1:1 capture the stock buffers hold.
- **DSP frames.** The frame-pool clear (0x808602e4) takes each frame from
  the port's channel (0x808611f8) and fills Y / Cb / Cr through the
  descriptor's +0x34 / +0x38 / +0x3c [confirmed in the image]. The
  descriptors are found on the car: 32 MB of SDRAM (heap above the image
  first) and the 256 KB L2, 16 KB per paged read, devg-NVTS stopped for
  each, 45 s at most. A match is three 8-aligned SDRAM addresses with Cb −
  Y = 256–512 KB and Cr − Cb half of it (4:2:2 planar).
- **Default value.** The NTSC table has default value on (+0x10 = 1) and
  default value 0x00808010 (+0x70: Y 0x10, Cb / Cr 0x80, black): what the
  port sends for active samples outside the picture. `dump800` sets it to
  0x00deca6a (magenta).
- **GPU register pages.** `ovl` maps one 4 KB page of BAR0 uncached per
  read. The overlay's register names (`BASE0` 0x8900 … `FORMAT1` 0x895c,
  `POINT_IN`, `DS_DX`, `POINT_OUT`, `SIZE_OUT`) are the NV10+ layout of
  xf86-video-nv and nouveau [inferred]; devg-NVMiniRM does use PVIDEO (its
  `NVRM: PVIDEO interrupt pending!` string) but holds no 0x89xx literal.
  A word that changes between a state's two reads is a counter or status
  and is left out of the diff.
- **h-sync.** NTSC table +0x58: start in bits 0–11, stop in 16–27. The
  image has 736..800 (720 picture), the 800 patch 816..856 [inferred from
  the table's layout]. The DSP takes the table at the PAL → NTSC switch,
  so each sweep value is written after a 25 fps kick (whose 720 picture
  may look skewed: the decoder is patched for 800).
- **devg-NVMiniRM's capture records.** One 0x30-byte record per capture
  buffer: +0x00 / +0x04 input width / height, +0x08 / +0x0c output, +0x14
  pitch; `mpStartImage_NV10` writes the media port from it
  (docs/hw-vid-research.md §3.4). hello13 lists devg-NVMiniRM's mappings
  (`DCMD_PROC_MAPINFO`, saved as `rm_maps.txt`), reads only its private
  writable RAM (no device memory) through `/proc/<pid>/as`, and takes the
  records that read 720 or 800 in, 720 out, the same 480 / 488 / 576
  lines in and out and the pitch the port shows (+0x448); more than 16
  matches and it writes nothing. Only the input width is written (720 →
  800), so the buffers and their length stay as they are. It is checked
  once a second while set (io-media may send `SIZE_IN` again) and put
  back to 720 15 s later.
- **DSP writes.** As the paged reads, with devg-NVTS stopped; every word
  is checked (old or new value) before any is written and read back
  after. VideoStart rebuilds the video port from the table on every
  stream, but the frame pool is cleared with the pool pitch × 576 lines
  for PAL: so `port800` writes the DSP only after its 25 fps kick, and
  puts it back before the next one.

## Reading the results

`var/hello13.log`, and in `var/hello13/`: `gpu_<state>.txt` (`ovl`: the
four BAR0 pages of `720`, `800`, `hs800`, `hs832`, `hs816s`, `after`; `*` =
changed between the two reads), `gpu_diff_<a>_<b>.txt` (every stable
difference), `regs_<tag>.txt` (one dump per sample: `dump720_native`,
`dump720_in800`, `dump720_in768`, `dump720_back`, the same for `dump800`,
plus `kick25`, `back25`, `after720`),
`vram_<tag>_<offset>.uyvy` + `vram_index.txt` (capture buffers),
`dspframe_<test>_<k>.y` + `dspframes_<test>.txt` (DSP Y planes),
`rm_maps.txt`, `pidin_*.txt`, `slog.txt`.

A capture buffer is 768 × 488 packed UYVY (only the first 720 or 768
pixels of a line are written):
`ffmpeg -f rawvideo -pix_fmt uyvy422 -s 768x488 -i vram_....uyvy out.png`.
A DSP Y plane is 8-bit luma, its pitch × 480 (or 576):
`ffmpeg -f rawvideo -pix_fmt gray -s 800x480 -i dspframe_....y out.png`.

| `fit` line | Meaning |
|---|---|
| `RESULT zoom fit800 3.0 s capture 800: SIZE_IN width 800: set` | the capture takes all 800 columns |
| `RESULT zoom fit800 6.0 s A full: src 0,0-720,480 -> dst 0,0-889,480: set` | step A went in (an errno instead: io-media refused the rectangle; C–E: x2 past 889 refused) |
| `RESULT zoom fit800 46.0 s F auto: auto: set`, `RESULT rm revert`, `RESULT dsp revert: back` | everything put back |

| Seen in `fit` (film) | Meaning |
|---|---|
| A: red stripe whole at the right edge, the first N 8-pixel columns missing at the left | 889 is the right x2; the panel hides N columns, so x1 ≈ N × 0.9 |
| B: both stripes whole, no band | 12,0–889,480 shows every column (squeezed ~1.4 %) |
| C–E: green stripe whole, red stripe cut by the same amount | the rectangle may pass the panel; the smallest x1 with the green stripe whole is the shift |
| C–E: picture squeezed instead of cut, or as A | io-media clamps x2 to 889 (or to its grid) |

| `zoom` line | Meaning |
|---|---|
| `zoom zoom800 2.5 s status: status 800x480, aspect 166/100; info ...` | io-media's video status (width, height, the aspect class it picked) and the 68 GETVIDEOINFO bytes as words, under auto |
| `RESULT zoom zoom800 8.0 s whole: src 0,0-720,480 -> dst 0,0-720,480: set` | the custom rectangle went in (an errno instead: the graph refused it) |
| `zoom zoom800 after whole: ...` | the status 1.5 s after the change |
| `RESULT zoom ... SIZE_IN width 800: set` | the capture takes all 800 columns (as `port800`) |
| `RESULT zoom restore ...: auto` | io-media's automatic fit is back (its renderer serves the HMI's video too) |

| `ovl` line | Meaning |
|---|---|
| `RESULT ovl 720 -> 800: N word(s) differ (PVIDEO a, PME b, PCRTC c, PRAMDAC d), L live` | how many registers the 800 signal changes, per page |
| `diff 720 -> 800: PVIDEO 0x008930 POINT_IN0: 0x... -> 0x... (lo A -> B, hi ...)` | one of them; a `POINT_IN` x of ~12 or a smaller `SIZE_IN` / `SIZE_OUT` names the crop |
| `RESULT hs800 h-sync 800..856: set` + `diff 800 -> hs800: ...` | a sweep step, and what the sync moved in the GPU |
| `RESULT ovl 720 -> after: 0 word(s) differ` | the GPU is as before the test |
| `RESULT h-sync back: 816..856`, `RESULT dsp revert: back` | the DSP put back |

| `dump` line | Meaning |
|---|---|
| `vram <tag> 0x...: ... line 200 (UYVY): lit A..B of W, left ..., right ...` | the buffer's picture line 200 (colour bars): first and last pixel brighter than black, and the lumas at both ends (green ~145, red ~81, black 16) |
| `RESULT <test> frames: N descriptor(s); ... devg-NVTS held max ...` | the DSP frame search |
| `dsp <test> Y 0x... -> dspframe_...: written; line 200: lit A..B of 800 ...` | the decoder's own line: does it hold columns 0..799? |
| `dsp EMIFA ...`, `cfg ...` in `regs_*.txt` | SDRAM configuration, PERCFG (which video ports are on) |
| `vp0` / `vp1` / `vp2b ... = 800 ntsc ...` | a video port's register holds a value we wrote: that port drives the signal |
| `RESULT <test> <step>: line N bytes (W wide), scale 0x..., buffer ...` | the media port at each step |

The older line tables (port720 / port800):

| Line | Meaning |
|---|---|
| `devg-NVMiniRM pid N: ... K record(s) with pitch 0xc00` + `record 0x...: in 720 x 488, out 720 x 488, ...` | the capture records found (one per capture buffer expected) |
| `RESULT rm 800: K of K record(s) set to 800 in` | written |
| `rm: ... back at 720 (io-media sent SIZE_IN again?)` | io-media rewrote them; hello13 sets them again |
| `RESULT <test> port: the port took the 800 (line 1600 bytes)` | the media port is programmed for 800 samples a line |
| `RESULT <test> port with 800 in: line 1600 bytes (800 wide), scale 0x80011c71` | the register values behind that |
| `RESULT rm revert: K record(s) back to 720`, `RESULT dsp revert: back`, `patch size check: back to 720` | everything put back |
| `restore: NOT everything is back` | restart the MMI |

| Seen in `port720` while set | Meaning |
|---|---|
| picture ~90 % wide, a dark strip at the right | the port counts 800 samples past the 720 picture into the blanking: it takes 800 |
| picture as before | the port stops at EAV, or the record change didn't reach it (`port` line) |
| slanted, torn, rolling | the port lost the line structure: the wider line breaks the capture |

| Seen in `port800` while set | Meaning |
|---|---|
| the whole picture, green left and red right edge, ~90 % detail | 800 wide reaches the panel (through a 720-wide buffer) |
| still cut at the right | the port stops at 720 whatever `SIZE_IN` says |
| skewed, torn, line noise | the 800-sample line doesn't fit what the port expects |

## Running

`hello13 <sd_path> [test,test,...]`, e.g. `hello13 /fs/sd0 dump800`.

## State

What the tests found [confirmed on the car; details in
docs/hw-vid-research.md §3]:

- `w768` (filmed): io-media takes a source past 720 (`src 0,0-768,480:
  set`), but it doesn't help. G (800 in / 720 out, src 720, as
  android_auto) shows the whole ruler to ~790 with its red right stripe.
  H (800 in / 768 out, src 768) ends near 750, without the red stripe,
  with a black band at the right. I (768 out, src 720) is zoomed: the
  picture fills the panel but ends near 750 (the "700" label cut at the
  edge), so the source counts capture samples. Sharpness G vs H vs `ana`
  could not be told from the film (about one camera pixel per panel
  pixel).
- `ana`: the 800 ruler squeezed to 720 plays at 30 fps (0 refused, lag
  median ~314 ms) and shows the whole ruler, both edge stripes included.
- `lag`: `SIZE_IN` adds no lag (`lag800` ~551–566 ms median in every 5 s
  window, before, during and after `SIZE_IN` 800 at 20–40 s). The extra
  ~200 ms is set at a stream's start and is not in our ring (io-media 0–2
  frames behind in every stream): `lag800b` ~538 ms, `lag800c`, started
  right after it with the same settings, ~338 ms. The slow streams
  (`lag800`, `lag800b`, `w768`, both kicks, both `back25`) each started
  after the status page; the fast ones (`lag800c`, both `after720`)
  right after another stream, except `ana` (~314 ms, after the status
  page, the first stream since boot) [inferred].
- `fit` (filmed): every rectangle went in, x2 up to 905 included. 0–889
  keeps the red stripe and loses the green; 12–889 shows both (the red at
  the panel's edge, blended with the cyan); shifted 1:1 by 8 / 12 / 16 the
  green comes in and the red goes; auto as before. 12,0–889,480 is the
  rectangle for all 800 columns, and the one android_auto uses.
- `zoom` (filmed): `SETVIDEOPROPERTIES` works: the 2× zoom and the
  quarter-size picture show as asked, auto restores the fit. The
  destination is scaled by 720 / the stream's width: for the 800 clip,
  0..800 covers only ~720 panel columns, and io-media's auto fit is the
  same, so the black band at the right is the fit. With `SIZE_IN` 800 the
  red stripe and the ruler's 700 show; with 720 they are cut. The left
  ~10 columns are lost wherever the destination starts at 0, the 720 clip
  too (with the whole rectangle), but not under the 720 clip's auto fit,
  which starts ~25 columns in: the panel's left edge hides them. All
  readbacks of `GETVIDEOSTATUS` / `GETVIDEOINFO` stay the same whatever
  the rectangle (only the auto flag word changes, 7 → 0x17 after an
  explicit auto). Everything back, 720 normal after it.
- `ovl`: the DSP's h-sync is not the knob. With it at 816..856, 800..856,
  832..856 and 816..840 the panel shows the same loss at the left and the
  same black band at the right (filmed); the 720 signal afterwards is
  whole. PVIDEO, PCRTC and PRAMDAC are the same word for word at 720 and
  800; only the media port's status words 0x200458–0x200460 differ, and
  they change within 200 ms. The PVIDEO page holds no capture buffer
  address: the picture isn't shown through the overlay. The 25 fps kick after the DSP's 800
  patch shows striped garbage (a 720 clip on an 800 pitch), as expected.
  Everything back afterwards (the pages equal the first 720 read).
- `dump720` / `dump800`: the patched DSP's frames are 800 wide with all
  800 columns, and the 800 signal reaches the capture buffers sample for
  sample: column 0 (the green stripe) at sample 0, the luma ramp exact at
  768 / 768, all 800 columns squeezed into 720 at 800 / 720. The magenta
  default value shows only in the lines below the picture, never at the
  sides. On the 720 signal with 800 in, the port writes 648 samples (720
  squeezed) and stops; the rest of the line keeps older frames. The panel
  still shows the 800 signal without its left ~12 columns and with a
  ~45-sample black band at the right, in every capture size, while the
  720 signal shows whole: the loss is after the capture buffer (io-media's
  fit and the panel's edge, `zoom` / `fit` above). The media port's registers are the same for both signals.
- `port720`: the capture records take input width 800 during a stream and
  the port follows at once: `+0x4f0` 0x5a0 → 0x640, `+0x46c` 0x80010000 →
  0x80011c71, and the horizontal filter words `+0x4b0`–`+0x4ec` fill in.
  The 720 picture shrinks to 90 % of the width; after its red edge come
  ~80 samples of older frames' content (cyan, then red). Back to 720 on time.
- `port800`: on the patched DSP's 800 signal the red right edge appears
  and the picture is squeezed, but a dark band of ~40 samples (~5 %) sits
  at the right and the green left stripe stays missing (measured from the
  film, ±3 %). Lag at 800×480 30 fps ~570 ms, at 720×480 30 fps ~330 ms.
- `gpu`: GPU 10de:0187; the media port dump names NTSC/PAL and the
  1440-byte line.
- `dsp`: the DSP's memory can be read over PCI with devg-NVTS stopped for
  under 1 ms; the decoder words and both port tables are as in the
  image. The VP2 dumps are noise (no size words).
- `page`: `mem_offset64` finds io-media's page (one match, uncached read
  equals the file).
- `fps`: 720×480 at 25 and at 30 fps, 30 s each: 0 refused, 0 skipped,
  lag median ~344 / ~325 ms.
- `cap800`: io-media's capture-width literal (page 0x14a000) and its
  renderer's capture configs (0x08363644) don't reach the media port: the
  literal patched to 800 changed nothing through a PAL→NTSC restart, and
  the renderer's +0x728 is never set on the unit (its configs hold 0 × 0
  / 1 × 1).
- `full800`: with io-media's size check, the four decoder words, the
  frame-pool pitch and 15 NTSC table words set for 800, the 800×480 clip
  plays at 30 fps for 30 s (0 refused, no error, lag median ~327 ms) and
  shows, but only source columns ~12 to ~726, stretched to the panel;
  the media port stays at 1440 bytes a line. Everything went back, and
  720 played normally after it.
