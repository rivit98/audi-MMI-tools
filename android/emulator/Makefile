# Real Android Auto + Google Maps + the Audi streaming app in an Android
# emulator in Docker: retakes the user guide's screenshots, or tries the app
# without the phone. Needs /dev/kvm and Android Auto's .xapk (README.md).
#
#   make shots   all of it: start, set up, take the pictures into shots/
#   make up      start the emulator and put Android Auto in, once
#   make adb ARGS="shell ..."     adb to the running emulator
#   make down    remove the emulator (nothing is kept) - the image stays
#
# From android/: `make emulator-shots`, `make emulator-down`.

IMAGE := mmi-android-emulator
NAME  := mmi-android-emulator
APK   := ../out/audi_streaming.apk
XAPK  := $(firstword $(wildcard apk/*.xapk))
EXEC   = docker exec $(NAME)

.PHONY: image up shots adb down
image:
	$(MAKE) -C .. image
	docker build -q -t $(IMAGE) .

up: image
	@test -n "$(XAPK)" || { echo "put Android Auto's .xapk into android/emulator/apk/ (README.md)"; exit 1; }
	@test -n "$$(docker ps -q -f name=^$(NAME)$$)" || \
	    docker run -d --name $(NAME) --device /dev/kvm --memory 8g -v $(CURDIR):/emu:ro $(IMAGE) bash /emu/start.sh
	$(EXEC) bash /emu/setup.sh "/emu/$(XAPK)"

shots:
	$(MAKE) -C ..
	@$(EXEC) test -e /tmp/ready 2>/dev/null || $(MAKE) up
	docker cp $(APK) $(NAME):/tmp/audi_streaming.apk
	mkdir -p shots
	$(EXEC) python3 /emu/shots.py /tmp/audi_streaming.apk /tmp/shots; rc=$$?; \
	    docker cp $(NAME):/tmp/shots/. shots/; exit $$rc

adb:
	$(EXEC) adb $(ARGS)

down:
	docker rm -f $(NAME)
