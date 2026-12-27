# Android Auto head unit (README.md): the car app, its host test, the desk
# tool (make aa-host) and the third-party sources they need.
APPS += android_auto

MBEDTLS_VER  := 3.6.7
MBEDTLS      := third_party/mbedtls-$(MBEDTLS_VER)
MBEDTLS_SHA  := a7e8bcbec0e6f761b4af24f25677626b35f762f68eef79c08677a363212d11f6
AASDK_REV    := 9bf6adf933665dee26532201719fac14a047ccf1
AA_CERT      := third_party/aasdk-cert
AA_CERT_SHA  := 85b5043a09b1ba9464f745e6917bdbaa2bc582fe48cb727a7787c1a832a773e4  headunit.crt\n9e837a172a1eef5b05cda9df9d086753639648a17f76c2c939bcbd094aa972f2  headunit.key
AA_PROTO     := third_party/aasdk-proto
AA_PROTO_SHA := 095c1088225c88032b1b29a415df13a0b12a87bf80e07747d872aaa4151501f4
AA_INC       := -Isrc/android_auto -Isrc/common/mbedtls -I$(MBEDTLS)/include '-DMBEDTLS_CONFIG_FILE="mmi_mbedtls_config.h"'
AA_CORE      := $(wildcard src/android_auto/*.h) src/android_auto/session.cpp src/android_auto/tls.cpp \
                src/android_auto/navstatus.cpp \
                src/common/usb_chunk.h src/common/pb.h

build/android_auto: $(call dir_src,android_auto) $(AA_CORE) $(call commonxx,aoa_host) $(CAMERA) \
    src/common/mono_cond.h $(BASE) $(SCREEN) $(CPUMON) $(VIDEO) $(V800) $(PROC) $(CARGPS) \
    build/mbedtls-sh4/libmbedtls.a $(AA_CERT)/.done
# the 720x480 video played at 25 fps around the 800 setup (native.h)
CLIPS_android_auto    := c13_h264_480.h264
LIBS_android_auto     := -Lbuild/mbedtls-sh4 -lmbedtls -lusbdi -lgf
CXXFLAGS_android_auto := $(AA_INC)

TESTS += test_android_auto
build/test_android_auto: tests/test_android_auto.cpp $(AA_CORE) $(call common,log) \
    build/mbedtls-host/libmbedtls.a $(AA_CERT)/.done
TESTFLAGS_test_android_auto := $(AA_INC)

$(MBEDTLS)/.done: src/common/mbedtls/utctime-offset.patch
	$(call fetch,https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-$(MBEDTLS_VER)/mbedtls-$(MBEDTLS_VER).tar.bz2,$(MBEDTLS_SHA),$(MBEDTLS),j)
	patch -p1 -d $(MBEDTLS) < $<
$(AA_CERT)/.done:
	mkdir -p $(AA_CERT)
	for f in headunit.crt headunit.key; do \
	    curl -fsSL -o $(AA_CERT)/$$f https://raw.githubusercontent.com/opencardev/aasdk/$(AASDK_REV)/cert/$$f || exit 1; \
	done
	cd $(AA_CERT) && printf '$(AA_CERT_SHA)\n' | sha256sum -c -
	touch $@
$(AA_PROTO)/.done:
	rm -rf $(AA_PROTO) && mkdir -p $(AA_PROTO)
	curl -fsSL -o $(AA_PROTO).part https://codeload.github.com/opencardev/aasdk/tar.gz/$(AASDK_REV)
	echo "$(AA_PROTO_SHA)  $(AA_PROTO).part" | sha256sum -c -
	tar -xzf $(AA_PROTO).part -C $(AA_PROTO) --strip-components=2 aasdk-$(AASDK_REV)/protobuf/aap_protobuf
	rm $(AA_PROTO).part && touch $@

# mbedTLS, one build per target, without net_sockets.c (no sockets)
MBEDTLS_BUILD = rm -rf $(@D) && mkdir -p $(@D) && $(RUN) sh -c 'cd $(@D) && \
    ls /src/$(MBEDTLS)/library/*.c | grep -v /net_sockets.c | \
    xargs -P8 -n1 $(1) -O2 -g -Wall -I/src/src/common/mbedtls -I/src/$(MBEDTLS)/include \
        "-DMBEDTLS_CONFIG_FILE=\"mmi_mbedtls_config.h\"" -c && $(2) rcs $(@F) *.o && rm *.o'
build/mbedtls-sh4/libmbedtls.a: $(MBEDTLS)/.done src/common/mbedtls/mmi_mbedtls_config.h
	$(call MBEDTLS_BUILD,shle-nto-gcc,sh4-linux-gnu-ar)
build/mbedtls-host/libmbedtls.a: $(MBEDTLS)/.done src/common/mbedtls/mmi_mbedtls_config.h
	$(call MBEDTLS_BUILD,gcc,ar)

# android/Makefile asks for these (the phone app's Android Auto mode)
aa-sources: $(MBEDTLS)/.done $(AA_CERT)/.done

# Desk test: this PC is the head unit for the phone (stop adb first).
# Video, audio and log go to build/aa-host/; AA_HOST_ARGS="" skips the live window.
AA_HOST_IMAGE := mmi-aa-host
AA_HOST_ARGS  ?= --play
build/.aa-host-image: tools/Dockerfile.aa-host
	docker build -q -t $(AA_HOST_IMAGE) -f $< tools
	mkdir -p build && touch $@
build/aa_host: src/android_auto/host/main.cpp $(AA_CORE) $(call common,log) src/common/mono_cond.h \
    build/mbedtls-host/libmbedtls.a $(AA_CERT)/.done build/.aa-host-image
	$(DOCKER) $(AA_HOST_IMAGE) g++ -O2 -g -Wall -Wextra -Isrc/common $(AA_INC) -o $@ \
	    -x c src/common/log.c -x none $(filter %.cpp,$^) -Lbuild/mbedtls-host -lmbedtls -lusb-1.0 -lpthread
aa-host: build/aa_host
	mkdir -p build/aa-host
	-xhost +si:localuser:root >/dev/null 2>&1
	docker run --rm -it --privileged -v /dev/bus/usb:/dev/bus/usb \
	    -e DISPLAY=$(DISPLAY) -v /tmp/.X11-unix:/tmp/.X11-unix -v $(CURDIR):/src -w /src $(AA_HOST_IMAGE) \
	    ./build/aa_host --out build/aa-host --cert $(AA_CERT) $(AA_HOST_ARGS)
