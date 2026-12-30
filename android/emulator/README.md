# The phone app in an emulator

Real Android Auto and Google Maps with the Audi streaming app, in an Android 14
emulator in Docker. It retakes the screenshots of the
[user guide](../../docs/using-android-auto.md) and shows the app without a
phone. There is no USB, so the app stays at *Waiting for MMI*; for the link to
the MMI use `make aoa-host` with a real phone.

**Needed once:** Android Auto as an `.xapk` (18.2 works) in `apk/`. It is
Google's, so it is not in git. The PC needs `/dev/kvm`.

```sh
make emulator-shots    # in android/: starts the emulator if needed, pictures in emulator/shots/
make emulator-down     # removes the emulator; the next start sets it up again
```

Look at the pictures, then copy the changed ones to `docs/img/`.

To try something by hand: `make -C emulator adb ARGS="shell input tap 540 1200"`.
`uiautomator dump` can fail while the map moves: tap by coordinates then.

| File | What it does |
|---|---|
| `Dockerfile` | `mmi-android` + the emulator + an x86_64 Android 14 image with Google Maps (runs arm64 apps, no Google account needed) |
| `start.sh` | the virtual phone (1080×2340) |
| `setup.sh` | replaces the image's Android Auto stub with the real one |
| `shots.py` | goes through the guide's setup and takes the pictures |
