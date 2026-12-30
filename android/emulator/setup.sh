#!/bin/bash
# In the container: waits for the boot, then puts the real Android Auto ($1,
# an .xapk) in place of the system image's stub. The stub has another
# signature, so a plain install over it is refused: its files are replaced
# on the emulator's /product (the stub's are moved to its /data/local/tmp),
# and the same APKs installed again as an update, for arm64 (otherwise
# Android Auto doesn't find its native libraries).
set -euo pipefail
AA=com.google.android.projection.gearhead
D=/product/priv-app/AndroidAutoStubPrebuilt
SPLITS=(arm64_v8a en xxhdpi)
files=("${SPLITS[@]/#/config.}")
files=("${files[@]/%/.apk}")

boot() {
  adb wait-for-device
  until [[ "$(adb shell getprop sys.boot_completed 2>/dev/null | tr -d '\r')" == 1 ]]; do sleep 1; done
}
reboot() {
  adb reboot
  adb wait-for-disconnect
  boot
}
root() {
  until adb root; do sleep 1; done # refused for a moment after a boot
  sleep 2
  adb wait-for-device
  adb remount | tail -1
}

cd "$(mktemp -d)"
unzip -qo "$1" '*.apk'
unzip -qo config.arm64_v8a.apk 'lib/*' -d x

boot
# the emulator's Bluetooth crashes, and its dialog would cover the app
adb shell "settings put global hide_error_dialogs 1; svc bluetooth disable"
root
reboot # the first remount only takes effect after a reboot
root
adb shell "mkdir -p /data/local/tmp/stub && mv $D/* /data/local/tmp/stub/ && mkdir -p $D/lib/arm64"
adb push "$AA.apk" "$D/base.apk" >/dev/null
for c in "${SPLITS[@]}"; do adb push "config.$c.apk" "$D/split_config.$c.apk" >/dev/null; done
adb push x/lib/arm64-v8a/. "$D/lib/arm64/" >/dev/null
# a privileged app's permissions must be listed, or the system won't boot
{
  echo "<permissions><privapp-permissions package=\"$AA\">"
  "$ANDROID_HOME"/build-tools/35.0.0/aapt2 dump permissions "$AA.apk" |
    grep -oP "uses-permission: name='\K[^']+" | sort -u | sed 's/.*/<permission name="&"\/>/'
  echo '</privapp-permissions></permissions>'
} >privapp-aa.xml
adb push privapp-aa.xml /product/etc/permissions/ >/dev/null
adb shell "chmod -R a+rX $D; restorecon -R $D /product/etc/permissions"
reboot
until adb shell pm path android >/dev/null 2>&1; do sleep 1; done
adb install-multiple -r -g --abi arm64-v8a "$AA.apk" "${files[@]}"
adb shell dumpsys package "$AA" | grep versionName
touch /tmp/ready # for the Makefile
