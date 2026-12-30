# Audi streaming - Android sender for audi_stream_receiver - everything runs in the mmi-android image
# (docker/Dockerfile: JDK 17, Android SDK 35, Gradle, platform-tools).
#
#   make            build out/audi_streaming.apk
#   make test       Kotlin unit tests (protocol)
#   make install    adb install -r out/audi_streaming.apk  (phone on this PC's USB,
#                   USB debugging on; adb runs in the container - stop a host
#                   adb server first: `adb kill-server`)
#   make emulator-shots / emulator-down  the app with real Android Auto in an
#                   emulator: user guide screenshots (emulator/README.md)
#   make shell      interactive shell in the build container
#   make clean      remove build outputs (keeps the Gradle cache and the key)
#   make distclean  also remove the Gradle cache
#
# Gradle's caches live in .cache/ (mounted), so rebuilds are offline-fast.
# The container sees the parent directory (/src, this directory is
# /src/android): the Android Auto mode builds src/android_auto and
# mbedTLS from third_party/ with the NDK (app/src/main/cpp), and bundles
# aasdk's head unit certificate. Both fetched by the top Makefile.
# The APK is signed with a fixed key in keystore/ (made once), so reinstalls
# keep working after `make clean`.

IMAGE := mmi-android
APK   := out/audi_streaming.apk

RUN = mkdir -p .cache/home && docker run --rm -u $(shell id -u):$(shell id -g) \
      -e HOME=/src/android/.cache/home -e GRADLE_USER_HOME=/src/android/.cache/gradle \
      -v $(CURDIR)/..:/src -w /src/android $(IMAGE)

# adb needs the USB device nodes (root in the container); its key is kept in
# a docker volume so the phone's "allow USB debugging" prompt comes once.
ADB = docker run --rm --privileged -v /dev/bus/usb:/dev/bus/usb \
      -v mmi-android-adb:/root/.android -v $(CURDIR)/out:/out:ro $(IMAGE)

SRC := $(shell find app/src -type f) app/build.gradle.kts build.gradle.kts \
       settings.gradle.kts gradle.properties \
       $(wildcard ../src/android_auto/*.cpp ../src/android_auto/*.h ../src/common/pb.h \
                  ../src/common/log.c ../src/common/log.h ../src/common/types.h \
                  ../src/common/mbedtls/*.h)
# mbedTLS + the head unit certificate (the top Makefile's pinned downloads)
AA_SOURCES := ../third_party/mbedtls-3.6.7/.done ../third_party/aasdk-cert/.done

.PHONY: all image test install shell clean distclean aa-sources emulator-shots emulator-down
all: $(APK)

# Rebuilt when the Dockerfile changes (docker's own cache makes it cheap), or
# when docker no longer has the image (docker system prune) despite the stamp.
ifeq ($(shell docker image inspect -f ok $(IMAGE) 2>/dev/null),)
.PHONY: .cache/image.stamp
endif
.cache/image.stamp: docker/Dockerfile
	docker build -t $(IMAGE) docker
	mkdir -p .cache && touch $@
image: .cache/image.stamp

keystore/debug.keystore: | .cache/image.stamp
	mkdir -p keystore
	$(RUN) keytool -genkeypair -keystore keystore/debug.keystore -storepass android \
	    -alias androiddebugkey -keypass android -keyalg RSA -keysize 2048 -validity 10000 \
	    -dname "CN=Android Debug,O=Android,C=US"

$(AA_SOURCES):
	$(MAKE) -C .. aa-sources

$(APK): $(SRC) $(AA_SOURCES) keystore/debug.keystore .cache/image.stamp
	$(RUN) gradle --no-daemon -q assembleDebug
	mkdir -p out
	cp app/build/outputs/apk/debug/app-debug.apk $@
	@echo "built android/$@"

test: $(AA_SOURCES) .cache/image.stamp
	$(RUN) gradle --no-daemon -q testDebugUnitTest
	@echo "android unit tests passed"

install: $(APK)
	$(ADB) sh -c 'adb start-server >/dev/null && adb wait-for-usb-device && \
	    adb install -r /out/audi_streaming.apk; rc=$$?; adb kill-server; exit $$rc'

emulator-shots emulator-down:
	$(MAKE) -C emulator $(@:emulator-%=%)

shell: .cache/image.stamp
	docker run --rm -it -u $(shell id -u):$(shell id -g) \
	    -e HOME=/src/android/.cache/home -e GRADLE_USER_HOME=/src/android/.cache/gradle \
	    -v $(CURDIR)/..:/src -w /src/android $(IMAGE) bash

clean:
	rm -rf app/build build out .gradle

distclean: clean
	rm -rf .cache
