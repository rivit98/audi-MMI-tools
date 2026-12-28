# Native apps for my MMI 3G+ (README.md). Each app's rules: src/<app>/app.mk;
# the shared groups: src/common/common.mk.
#
#   make sdk             build the mmi-sdk Docker image (toolchain + QNX sysroot)
#   make                 cross-compile all apps into build/
#   make sd              build/sd/ for the card (copy with tools/sync_sd.sh <card>)
#   make test            host unit tests in the SDK container
#   make check APP=x     ELF header and deps of build/x
#   make addr APP=x ADDR="0x8043270 ..."   crash address -> function, file:line
#   make clips           test videos into build/clips/ (make sd does it when needed)
#   make gusa-scan       gUSA atomic sequences left in the built apps
#   make apk / apk-test / apk-install      Android sender (android/Makefile)
#   make aoa-host        desk test: this PC plays the MMI for the phone app
#   make aoa-host-test   its tests
#   make aa-host         desk test: this PC is the Android Auto head unit
#   make shell           shell in the SDK container

REPO  := $(abspath $(CURDIR)/../..)
OQ    := $(CURDIR)/third_party/openqnx/trunk
FW    := $(CURDIR)/third_party/HN+R_EU_AU_P1001/extracted/MU9411/ifs-root/51
FWEFS := $(CURDIR)/third_party/HN+R_EU_AU_P1001/extracted/MU9411/efs-system/51
IMAGE := mmi-sdk
APP   ?= hello2

# Device libraries we link against (stubbed in the image)
FWLIBS := $(FW)/proc/boot/libc.so.2 \
          $(addprefix $(FW)/mnt/ifs-root/usr/lib/,libm.so.2 libgf.so.1 libEGL.so.6 libGLES_CM.so.6 libasound.so.2) \
          $(FWEFS)/lib/libusbdi.so.2

DOCKER    = docker run --rm -u $(shell id -u):$(shell id -g) -v $(CURDIR):/src -w /src
RUN      := $(DOCKER) -v $(REPO)/builder:/toolkit-builder:ro -v $(REPO)/core:/toolkit-core:ro $(IMAGE)
MEDIA_RUN = $(DOCKER) mmi-media

# fetch,<url>,<sha256>,<dir>,<tar flag>: a pinned tarball unpacked into third_party/
fetch = rm -rf $(3) && mkdir -p third_party && curl -fsSL -o $(3).part $(1) && \
        echo "$(2)  $(3).part" | sha256sum -c - && tar -x$(4)f $(3).part -C third_party && \
        rm $(3).part && touch $(3)/.done

# C++ apps with GCC 16's static libstdc++ (sdk/include-c++/README.md). C files
# are compiled as C in the same command. -Wno-ignored-attributes: QNX's
# _Uint8t/_Uint32t carry __aligned__, which g++ reports on every use.
CFLAGS   := -O2 -g -Wall -Isrc/common -Isrc/common/camera -Isrc/common/video -Isrc/common/quit \
            -Isrc/common/ipc -Isrc/common/qnx -Isrc/common/v800 -Isrc/common/cargps -Ibuild/gen
CXXFLAGS := $(CFLAGS) -D_Static_assert=static_assert -Wno-ignored-attributes

APPS  :=
TESTS :=
include src/common/common.mk $(sort $(wildcard src/*/app.mk))

.PHONY: all sdk check sd addr shell clean test clips gusa-scan aa-sources aa-host \
        apk apk-test apk-install aoa-host aoa-host-test
.DEFAULT_GOAL := all
all: $(addprefix build/,$(APPS))

sdk:
	rm -rf build/fwlibs && mkdir -p build/fwlibs && cp $(FWLIBS) build/fwlibs/
	docker build -t $(IMAGE) \
	    --build-context qnx-libc-public=$(OQ)/lib/c/public \
	    --build-context qnx-sys-public=$(OQ)/services/system/public \
	    --build-context qnx-crt-sh=$(OQ)/lib/c/startup/sh \
	    --build-context fwlibs=build/fwlibs \
	    .

# g++'s -x c applies to the next file only, so each .c file gets its own.
$(addprefix build/,$(APPS)):
	mkdir -p build
	$(RUN) shle-nto-g++ $(CXXFLAGS) $(CXXFLAGS_$(@F)) -o $@ \
	    $(foreach f,$(filter %.c,$^),-x c $(f)) $(if $(filter %.c,$^),-x none) $(filter %.cpp,$^) $(filter %.o,$^) $(LIBS_$(@F))

check: build/$(APP)
	$(RUN) sh -c 'file build/$(APP); sh4-linux-gnu-readelf -h -l -d build/$(APP) | grep -E "Type:|Entry|interpreter|LOAD|NEEDED|HASH|FLAGS|Flags"'

# The apps are ET_EXEC at a fixed base: slog/core addresses map straight to build/x.
addr: build/$(APP)
	$(RUN) sh4-linux-gnu-addr2line -f -i -p -e build/$(APP) $(ADDR)

# The card: the runner in bin/, every other app in apps/, plus what the apps
# declare in their app.mk: CLIPS_<app> (build/clips/ -> clips/), FWTOOLS_<app>
# (the unit's efs tools -> bin/), FILES_<app> (-> card root). cp -p keeps
# times, so tools/sync_sd.sh copies only what changed.
SD_MENU    := $(filter-out runner,$(APPS))
per_app     = $(sort $(foreach a,$(APPS),$($(1)_$(a))))
SD_CLIPS   := $(call per_app,CLIPS)
SD_FWTOOLS := $(wildcard $(addprefix $(FWEFS)/bin/,$(call per_app,FWTOOLS)))
SD_FILES   := $(call per_app,FILES)
sd: $(addprefix build/,$(APPS)) $(SD_FILES) $(if $(SD_CLIPS),build/clips/.done)
	rm -rf build/sd && mkdir -p build/sd/bin build/sd/apps build/sd/var
	cp -p build/runner $(SD_FWTOOLS) build/sd/bin/
	cp -p $(addprefix build/,$(SD_MENU)) build/sd/apps/
	cp -p sd/apps.conf sd/run.sh $(SD_FILES) build/sd/
	$(if $(SD_CLIPS),mkdir -p build/sd/clips && cp -p $(addprefix build/clips/,$(SD_CLIPS)) build/sd/clips/)
	mkdir -p build/sd/aa && cp -p $(AA_CERT)/headunit.crt $(AA_CERT)/headunit.key build/sd/aa/
	$(RUN) python3 -I /toolkit-builder/encoder.py encode /toolkit-core/copie_scr_plain.sh build/sd/copie_scr.sh
	@echo "SD card layout ready in build/sd/: tools/sync_sd.sh <card mount point>"
	@echo "  apps: $(SD_MENU)"
	@echo "  clips: $(or $(SD_CLIPS),none)"
	@echo "  unit tools: $(or $(notdir $(SD_FWTOOLS)),none)"
	@du -sh build/sd | sed 's/\t.*/ on the card/; s/^/  /'

build/.media-image: media/Dockerfile
	docker build -t mmi-media media
	mkdir -p build && touch $@
build/clips/.done: media/mkclips.sh media/csmp4.py media/csav.py build/.media-image
	rm -rf build/clips && mkdir -p build/clips
	$(MEDIA_RUN) bash media/mkclips.sh build/clips
	touch $@
clips: build/clips/.done

# Host tests: ASan/UBSan, include dirs = the directories of the listed headers.
# -x none only after C files: GCC 16's g++ leaves libstdc++ out of the link
# when -x none is followed by a single .cpp.
# test_live and test_android_auto are also checked against ffmpeg and Google's
# protobuf (tests/check_live.py, tests/check_aa_proto.py).
TESTBIN := $(addprefix build/,$(TESTS))
$(TESTBIN): tests/check.h
	mkdir -p build
	$(RUN) g++ -O1 -g -Wall -Wextra -fsanitize=address,undefined -Isrc/common \
	    $(addprefix -I,$(sort $(patsubst %/,%,$(dir $(filter %.h,$^))))) $(TESTFLAGS_$(@F)) -o $@ \
	    $(foreach f,$(filter %.c,$^),-x c $(f)) $(if $(filter %.c,$^),-x none) $(filter %.cpp,$^) $(filter %.a,$^) $(TESTLIBS_$(@F))

AA_PROTO_RUN = $(DOCKER) -e UV_CACHE_DIR=/tmp/uv mmi-aa-proto uv run --no-project python -I tests/check_aa_proto.py
build/.aa-proto-image: tests/aa_proto/Dockerfile tests/aa_proto/requirements.txt
	docker build -q -t mmi-aa-proto tests/aa_proto
	mkdir -p build && touch $@
test: $(TESTBIN) build/.media-image build/.aa-proto-image $(AA_PROTO)/.done
	$(RUN) bash tools/check_types.sh
	rm -rf build/test_live.d && mkdir -p build/test_live.d
	$(MEDIA_RUN) python3 -I tests/check_live.py prepare build/test_live.d
	rm -rf build/test_aa_proto.d && mkdir -p build/test_aa_proto.d/hu
	$(AA_PROTO_RUN) prepare build/test_aa_proto.d $(AA_PROTO)
	@for t in $(TESTBIN); do $(RUN) ./$$t || exit 1; done
	$(RUN) ./build/test_android_auto --pb build/test_aa_proto.d
	$(MEDIA_RUN) python3 -I tests/check_live.py check build/test_live.d
	$(AA_PROTO_RUN) check build/test_aa_proto.d $(AA_PROTO)

# Only libstdc++.a / libgcc_eh.a and hello8's gusa.cpp should show.
gusa-scan: $(addprefix build/,$(APPS))
	@$(RUN) sh -c 'for a in $(APPS); do \
	    n=$$(sh4-linux-gnu-objdump -d --no-show-raw-insn build/$$a | awk -f tools/gusa-scan.awk | wc -l); \
	    echo "$$a: $$n gUSA sequence(s)"; \
	    sh4-linux-gnu-objdump -d --no-show-raw-insn build/$$a | awk -f tools/gusa-scan.awk | \
	        sort | uniq -c | sed "s/^/    /"; \
	done' | c++filt

apk:
	$(MAKE) -C android
apk-test:
	$(MAKE) -C android test
apk-install:
	$(MAKE) -C android install

# tools/aoa_host.py plays the MMI over the PC's USB (stop adb first); the
# window goes through X11, xhost lets the container's root in.
aoa-host:
	docker build -q -t mmi-aoa-host -f tools/Dockerfile.aoa-host tools
	mkdir -p build/aoa-host
	-xhost +si:localuser:root >/dev/null 2>&1
	docker run --rm -it --privileged -v /dev/bus/usb:/dev/bus/usb \
	    -e DISPLAY=$(DISPLAY) -v /tmp/.X11-unix:/tmp/.X11-unix -v /etc/localtime:/etc/localtime:ro \
	    -v $(CURDIR)/build/aoa-host:/out mmi-aoa-host --save /out
aoa-host-test:
	docker build -q -t mmi-aoa-host -f tools/Dockerfile.aoa-host tools
	docker run --rm -e SDL_VIDEODRIVER=dummy -e PYTHONPATH=/tools -e PYTHONDONTWRITEBYTECODE=1 \
	    -v $(CURDIR)/tools:/tools:ro -v $(CURDIR)/src/audi_stream_receiver:/receiver:ro \
	    -w /tools --entrypoint uv mmi-aoa-host run --no-project \
	    --with pyusb==1.3.1 --with av==19.0.2 --with pygame==2.6.1 --with pytest==9.2.0 \
	    pytest -q -p no:cacheprovider tests/test_aoa_host.py tests/test_aoa_screen.py tests/test_aoa_sim.py

shell:
	docker run --rm -it -u $(shell id -u):$(shell id -g) -v $(CURDIR):/src -w /src $(IMAGE) bash

clean:
	rm -rf build
