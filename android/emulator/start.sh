#!/bin/bash
# In the container: makes the virtual phone and runs the emulator, no window.
set -euo pipefail
export ANDROID_AVD_HOME=/avd
mkdir -p /avd
if [[ ! -d /avd/p.avd ]]; then
  echo no | "$ANDROID_HOME/cmdline-tools/latest/bin/avdmanager" create avd -n p \
    -k "system-images;android-34;google_apis;x86_64" -d pixel_5 -p /avd/p.avd
  cat >>/avd/p.avd/config.ini <<-X
		hw.ramSize=4096
		disk.dataPartition.size=6G
		hw.keyboard=yes
		hw.gps=yes
		hw.cpu.ncore=6
	X
fi
# -writable-system: setup.sh replaces the Android Auto stub
exec "$ANDROID_HOME/emulator/emulator" -avd p -no-window -no-audio -no-boot-anim -no-snapshot \
  -gpu swiftshader_indirect -accel on -no-metrics -writable-system
