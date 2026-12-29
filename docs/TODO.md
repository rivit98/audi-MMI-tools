# TODO

Only what is still open: the unticked [goals](../README.md#goals) and smaller
things. Finished things go to the docs and app READMEs.

# Check on the next car run

**audi_stream_receiver + phone app: which GPS the relay uses**
- Allow location when the app asks. App log:
  `AA mode: location from the car's GPS (N satellites)`. Does Maps show the
  car where it is?
- Lock the phone (the stream stops, no more car fixes):
  `location from the phone's GPS (the car's fix is N s old)` after ~3 s, and
  back to the car when the stream is back?
- Afterwards connect the phone over USB and pull the app log
  (`Android/data/mmi3g.audistreaming/files/audi_streaming.log`). It also
  answers the "Searching for GPS" seen in the relay although the MMI sent
  valid car fixes.

**cluster**
- Confirm cid 19 = main map (a show list without 19 should hide the map).

# Problems to fix

**android_auto**
- ~1 s of black at the planned restart every ~7 min: the requested IDR is a
  blank frame. Idea: start the new stream on the IDR the phone sends by
  itself every 1800 frames; ask for one only as the fallback.

**audi_stream_receiver**
- io-media falls behind ~200 s into a 25 fps stream, then a catch-up every
  ~16 s (~0.2 s each, hardly seen). Low priority. Try: hold the phone's
  frames on io-media's backlog as android_auto does, or a 24 fps option.
- IDRs over 128 KB (720x464: 131-168 KB at any rate): one dropped frame per
  10 s IDR interval. Try MediaCodec intra refresh (KEY_INTRA_REFRESH_PERIOD)
  on the MTK encoder, or a longer IDR interval.

# Features

**Knob and buttons**
- MMI knob / buttons as Android Auto rotary + D-pad keys, in android_auto and
  in the relay (new AOA message MMI -> phone, then INPUT_REPORT). The relay
  needs it before "Map buttons" off is usable if the preview's taps stop.
- While one of our apps is on screen, the knob and buttons must not also
  drive the HMI hidden under it (navigation, radio, menus, volume knob).
- A key combination from Android Auto back to the stock MMI.

**Night mode from the car's lights**
- Dark when the headlights come on, in a tunnel too, as the car's own map
  does. For now it goes by the time of day. The stock map's signal is ch4
  `DA 01` / `0x0C0D` byte 0, non-zero = night (vehicle-data.md §5.2).

**Sound** (for now the phone plays everything itself)
- Android Auto's music through the car's speakers, over USB (AA's media
  channel is PCM 48 kHz):
  as a live `sbc:` input (replaces the radio) or through the
  /dev/wms/player1 stand-in (bt-audio-path.md §5; it can report 48 kHz,
  `sbc:` can't).
- Directions over the radio, the radio quieter while they speak, as with the
  car's own navigation (platform-notes §9 "Mixing over the radio").
  Raw HBDSI from a native app breaks MMI3GApplication; the remaining safe
  route is a small Java/OSGi piece in the HMI calling
  `DSIAudioManagement.requestConnection(0x74)` / `releaseConnection(0x74)`
  (LC_SRCNAVTTSANN_SNKAMPANN2) while our app plays 22050 Hz mono on QSA
  `navi`. First research how to load Java code into the HMI
  (AppDevelopment.jar / the toolkit's DSI notes), then test: open, pings on
  navi, release, radio on.
- Phone calls through the car's speakers.
- Microphone: "Hey Google" and phone calls through the car's microphone.

**Video**
- Native 800x480 in the receiver, as in android_auto (patches + SIZE_IN +
  custom rect, all put back on exit), phone sends 800x480.
- If that fails: 720x480 anamorphic instead of 720x432 (hw-vid-research §4),
  phone side only: encoder 720x480, GlScaler / GlBox / AaGeometry with
  separate x and y scales, touch mapping; IDRs ~11% bigger (128 KB cap). Car
  test: film the same screen at 720x432 and 720x480: are circles round, is
  small text sharper, does 720x432 sit above 48 black lines (§7.13 vs §7.14
  of phone-mirroring contradict)?
- True 800 columns of detail: bigger capture buffers, another io-media patch
  (hw-vid-research §6).
- UI size in "800x480 1:1": it always asks for 140 dpi because its margins
  (10 / 16) and the 70 px rail were measured there. Measure the rail and the
  map card at lower dpi on the desk (`aa_host`), then compute the margins
  from the dpi in `AaGeometry`.

**Next turn on the instrument cluster** (map-and-cluster.md §5)
- Show Android Auto's next turn (turn left etc.), distance and road name
  between the dials, as the car's own navigation does. The data already
  reaches android_auto from Google Maps; showing it is what is missing.
- First step: an OSGi bundle that logs DSIDataDisplayDDP2 DisplayStatus / versionInfo /
  supported frames, then one setText to an idle frame.

**Integrated with the stock MMI**
- No SD card required. For now everything runs from the card.

# Research, low priority

- `TSK_H264MP` in NvDspCodecs.elf: a real Main profile decoder (CABAC,
  B-frames: better picture per bit)? Static RE only; io-media refuses Main
  profile, so using it needs an io-media patch.
- dev-videoctrl's colour / standard / viewport devctls (phone-mirroring
  §7.3): brightness / contrast for the phone picture? Viewport likely does
  nothing.
- PAL: 720x576 at 25 fps makes the DSP send a PAL signal; does the VCAP take
  576 lines? Only if anamorphic 720x480 fails.

# Side ideas

- Claude access to the MMI in real time
- Car simulator (QEMU?)
- Python / MicroPython?
- Time zone from the GPS data
- Hijack the Java process's file descriptors to overwrite what goes through
  the `/dev/ipc/ch*` channels
