# mmi-android-emulator: the mmi-android image + the Android emulator and an
# Android 14 x86_64 image with Google Maps, which also runs arm64 apps.
# Used by android/emulator/Makefile.
FROM mmi-android

RUN apt-get update \
 && apt-get install -y --no-install-recommends curl python3 python3-pil \
        libpulse0 libgl1 libnss3 libxcomposite1 libxcursor1 libxi6 libxtst6 \
        libasound2 libxkbcommon0 libxkbfile1 libx11-xcb1 libxcb-cursor0 \
        libxdamage1 libdbus-1-3 libsm6 libice6 \
 && rm -rf /var/lib/apt/lists/*

RUN yes | $ANDROID_HOME/cmdline-tools/latest/bin/sdkmanager --install \
        emulator "system-images;android-34;google_apis;x86_64" > /dev/null
