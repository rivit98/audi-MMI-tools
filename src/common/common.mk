# src/common, linked per group (docs/native-apps.md §4), and its host tests.

common   = $(foreach f,$(1),src/common/$(f).c src/common/$(f).h)
commonxx = $(foreach f,$(1),src/common/$(f).cpp src/common/$(f).h)
dir_src  = $(wildcard src/$(1)/*.c src/$(1)/*.cpp src/$(1)/*.h)

BASE     := $(call common,log lmgr lmstate) $(call dir_src,common/quit) $(call dir_src,common/ipc)
TEXT     := $(call common,text) build/gen/font_big.h build/gen/font_small.h
SCREEN   := $(call common,screen vfbcopy) $(TEXT)
GL       := $(call common,gfx hud)
PROC     := $(call common,proc)
CPUMON   := $(call common,cpumon cpustat)
IOM      := $(call common,iom)
HBDSI    := $(call common,hbdsi hbdsi_wire)
UI       := $(call commonxx,ui)
SBCPARSE := $(call commonxx,sbc)
CAMERA   := $(call dir_src,common/camera)
VIDEO    := $(call dir_src,common/video) $(CAMERA) $(IOM)
BUTTONS  := $(call dir_src,common/buttons) src/common/mono_cond.h
# the 800-wide video path's hardware access (needs PROC)
V800     := $(call dir_src,common/v800)
# the car's GPS from ndr (needs CPUMON)
CARGPS   := $(call dir_src,common/cargps) src/common/mono_cond.h

build/gen/font_big.h:   FONT := Uni2-TerminusBold32x16
build/gen/font_mid.h:   FONT := Uni2-TerminusBold24x12
build/gen/font_small.h: FONT := Uni2-TerminusBold16
build/gen/font_%.h: sdk/mkfont.py
	mkdir -p build/gen
	$(RUN) python3 -I sdk/mkfont.py sdk/fonts/$(FONT).psf.gz font_$* $@

# BlueZ's SBC codec (LGPL-2.1): the reference for our SBC parser's test.
SBC_VER := 2.0
SBC     := third_party/sbc-$(SBC_VER)
SBC_SHA := 8f12368e1dbbf55e14536520473cfb338c84b392939cc9b64298360fd4a07992
$(SBC)/.done:
	$(call fetch,https://www.kernel.org/pub/linux/bluetooth/sbc-$(SBC_VER).tar.xz,$(SBC_SHA),$(SBC),J)
build/sbc-host/libsbc.a: $(SBC)/.done
	rm -rf $(@D) && mkdir -p $(@D)
	$(RUN) sh -c 'cd $(@D) && gcc -O1 -g -w -fsanitize=address,undefined -c /src/$(SBC)/sbc/sbc*.c && ar rcs $(@F) *.o && rm *.o'

TESTS += test_cpustat test_text test_vfbcopy test_lmstate test_hbdsi test_quit test_buttons \
         test_camera test_rate_limit test_sbc test_cargps test_aoa_plan
build/test_cpustat:    tests/test_cpustat.c $(call common,cpustat)
build/test_text:       tests/test_text.c $(call common,text)
build/test_vfbcopy:    tests/test_vfbcopy.c $(call common,vfbcopy)
build/test_lmstate:    tests/test_lmstate.c $(call common,lmstate)
build/test_hbdsi:      tests/test_hbdsi.c $(call common,hbdsi_wire)
build/test_quit:       tests/test_quit.cpp $(call common,log) $(call dir_src,common/quit) $(call dir_src,common/ipc)
TESTLIBS_test_quit := -lpthread
build/test_buttons:    tests/test_buttons.cpp $(BUTTONS) $(call common,log) $(call dir_src,common/ipc)
build/test_camera:     tests/test_camera.cpp $(addprefix src/common/camera/,vcap.h bap.h state.h takeover.h ipc4.cpp ipc4.h)
build/test_rate_limit: tests/test_rate_limit.cpp src/common/rate_limit.h
build/test_aoa_plan:   tests/test_aoa_plan.cpp src/common/aoa_plan.h
build/test_cargps:     tests/test_cargps.cpp src/common/cargps/fix.h src/common/cargps/sun.h
build/test_sbc:        tests/test_sbc.cpp $(call commonxx,sbc) build/sbc-host/libsbc.a
TESTFLAGS_test_sbc := -I$(SBC)
