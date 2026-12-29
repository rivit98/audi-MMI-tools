# TODO

Only what is still open: the unticked [goals](../README.md#goals) and smaller
things. Finished things go to the docs and app READMEs.

Sorted by area. Each item is marked:
**check** = confirm on the next car run; **fix** = works, but with a
known fault; **new** = not built; **research** = find out first;
**(low)** = low priority.

# 1. android_auto (the car app)

- **fix** ~1 s of black at the planned restart every ~7 min: the requested IDR
  is a blank frame. Idea: start the new stream on the IDR the phone sends by
  itself every 1800 frames; ask for one only as the fallback.
- **new (low)** True 800 columns of detail: bigger capture buffers, another
  io-media patch (hw-vid-research §6).

# 2. Phone relay (audi_stream_receiver + phone app)

## GPS

- **check** Which GPS the relay uses:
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

## Smoothness

- **fix (low)** io-media falls behind ~200 s into a 25 fps stream, then a
  catch-up every ~16 s (~0.2 s each, hardly seen). Try: hold the phone's
  frames on io-media's backlog as android_auto does, or a 24 fps option.
- **fix** IDRs over 128 KB (720x464: 131-168 KB at any rate): one dropped
  frame per 10 s IDR interval. Try MediaCodec intra refresh
  (KEY_INTRA_REFRESH_PERIOD) on the MTK encoder, or a longer IDR interval.

## Picture size

In this order; each step only if the one before fails:

1. **new** Native 800x480, as in android_auto (patches + SIZE_IN + custom
   rect, all put back on exit); the phone sends 800x480.
2. **new** 720x480 anamorphic instead of 720x432 (hw-vid-research §4), phone
   side only: encoder 720x480, GlScaler / GlBox / AaGeometry with separate x
   and y scales, touch mapping; IDRs ~11% bigger (128 KB cap). Car test: film
   the same screen at 720x432 and 720x480: are circles round, is small text
   sharper, does 720x432 sit above 48 black lines (§7.13 vs §7.14 of
   phone-mirroring contradict)?
3. **research (low)** PAL: 720x576 at 25 fps makes the DSP send a PAL signal;
   does the VCAP take 576 lines?

Separate from these:

- **new** UI size in "800x480 1:1": it always asks for 140 dpi because its
  margins (10 / 16) and the 70 px rail were measured there. Measure the rail
  and the map card at lower dpi on the desk (`aa_host`), then compute the
  margins from the dpi in `AaGeometry`.

# 3. Android Auto features (both apps)

## Knob and buttons

- **new** MMI knob / buttons as Android Auto rotary + D-pad keys, in
  android_auto and in the relay (new AOA message MMI -> phone, then
  INPUT_REPORT). The relay needs it before "Map buttons" off is usable if the
  preview's taps stop.
- **new** While one of our apps is on screen, the knob and buttons must not
  also drive the HMI hidden under it (navigation, radio, menus, volume knob).
- **new** A key combination from Android Auto back to the stock MMI.

## Sound and microphone

For now the phone plays everything itself.

- **new** Music through the car's speakers, over USB (AA's media channel is
  PCM 48 kHz): as a live `sbc:` input (replaces the radio) or through the
  /dev/wms/player1 stand-in (bt-audio-path.md §5; it can report 48 kHz,
  `sbc:` can't).
- **new** Directions over the radio, the radio quieter while they speak, as
  with the car's own navigation (platform-notes §9 "Mixing over the radio").
  Raw HBDSI from a native app breaks MMI3GApplication; the remaining safe
  route is Java in the HMI (section 4) calling
  `DSIAudioManagement.requestConnection(0x74)` / `releaseConnection(0x74)`
  (LC_SRCNAVTTSANN_SNKAMPANN2) while our app plays 22050 Hz mono on QSA
  `navi`. Test: open, pings on navi, release, radio on.
- **new** Phone calls through the car's speakers.
- **new** Microphone: "Hey Google" and phone calls through the car's
  microphone.

## Night mode from the car's lights

- **new** Dark when the headlights come on, in a tunnel too, as the car's own
  map does. For now it goes by the time of day. The stock map's signal is ch4
  `DA 01` / `0x0C0D` byte 0, non-zero = night (vehicle-data.md §5.2).

# 4. Integration with the stock MMI

- **research** How to load Java code into the HMI (AppDevelopment.jar / the
  toolkit's DSI notes). The cluster and directions over the radio both need it.
- **research** Hijack the Java process's file descriptors to overwrite what
  goes through the `/dev/ipc/ch*` channels.
- **new** No SD card required. For now everything runs from the card.

## Instrument cluster (map-and-cluster.md §5)

- **new** Show Android Auto's next turn (turn left etc.), distance and road
  name between the dials, as the car's own navigation does. The data already
  reaches android_auto from Google Maps; showing it is what is missing. First
  step: an OSGi bundle that logs DSIDataDisplayDDP2 DisplayStatus /
  versionInfo / supported frames, then one setText to an idle frame.
- **check** cid 19 = main map (a show list without 19 should hide the map).

# 5. Tools and ideas

- Claude access to the MMI in real time
- Car simulator (QEMU?)
- Python / MicroPython?
- Time zone from the GPS data
