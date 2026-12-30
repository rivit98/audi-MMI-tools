#!/usr/bin/env python3
"""Walk through the user guide's phone setup and take its pictures.

Runs in the container. usage: shots.py audi_streaming.apk OUTDIR

The phone app is installed fresh each time; Android Auto keeps its state, so
its first-run prompts only come up once per emulator.
Things to tap are found by their text; one that doesn't come up ends the run
with the screen saved as fail.png.
"""

import io
import os
import re
import subprocess
import sys
import time
import xml.etree.ElementTree as ET

from PIL import Image

APP = "mmi3g.audistreaming"
AA = "com.google.android.projection.gearhead"
MAPS = "com.google.android.apps.maps"
LISTENER = (
    AA
    + "/com.google.android.gearhead.notifications.SharedNotificationListenerManager$ListenerService"
)
LON, LAT = "21.0122", "52.2297"
APK, OUT = sys.argv[1:3]


def adb(*a):
    """Run adb; its stdout."""
    return subprocess.run(["adb", *a], capture_output=True, check=False).stdout


def sh(cmd):
    """Run a command on the phone; its output."""
    return adb("shell", cmd).decode(errors="replace")


def screen():
    """The screen now."""
    return Image.open(io.BytesIO(adb("exec-out", "screencap", "-p"))).convert("RGB")


def shot(name):
    """Half size, without the status bar, as the guide shows them."""
    i = screen()
    i = i.resize((540, i.height * 540 // i.width), Image.LANCZOS).crop((0, 68, 540, 1135))
    i.save(f"{OUT}/{name}", quality=90)
    print("shot", name, flush=True)


def nodes():
    """[(text, x, y)] on the screen; [] while it is animating."""
    sh("uiautomator dump /sdcard/u.xml")
    try:
        root = ET.fromstring(adb("exec-out", "cat /sdcard/u.xml; echo > /sdcard/u.xml"))
    except ET.ParseError:
        return []
    out = []
    for n in root.iter("node"):
        x0, y0, x1, y1 = map(int, re.findall(r"-?\d+", n.get("bounds")))
        for t in (n.get("text"), n.get("content-desc")):
            if t:
                out.append((t, (x0 + x1) // 2, (y0 + y1) // 2))
    return out


def find(pattern, timeout=20.0):
    """Where the text is on the screen, or None."""
    end = time.monotonic() + timeout
    while True:
        for t, x, y in nodes():
            if re.fullmatch(pattern, t, re.IGNORECASE):
                return x, y
        if time.monotonic() > end:
            return None


def need(pattern, timeout=20.0):
    """Like find, but its absence ends the run."""
    p = find(pattern, timeout)
    if not p:
        screen().save(f"{OUT}/fail.png")
        sys.exit(f"not on the screen: {pattern}")
    return p


def tap(p, wait=1.0):
    """Tap a place, then wait (seconds)."""
    sh(f"input tap {p[0]} {p[1]}")
    time.sleep(wait)


def start_app():
    """Bring the phone app to the front."""
    sh(f"am start -n {APP}/.MainActivity")


def prepare():
    """A quiet phone in Warsaw, and the app installed fresh."""
    os.makedirs(OUT, exist_ok=True)
    demo = "am broadcast -a com.android.systemui.demo -e command"
    sh(
        "for s in window_animation transition_animation animator_duration; do "
        "settings put global ${s}_scale 0; done; "
        "settings put global sysui_demo_allowed 1; settings put system screen_off_timeout 1800000; "
        f"{demo} enter; {demo} clock -e hhmm 1000; {demo} notifications -e visible false; "
        f"{demo} battery -e level 100 -e plugged false"
    )
    adb("emu", "geo", "fix", LON, LAT)
    # noon: Night mode's Auto must be day in the pictures
    adb("root")
    time.sleep(2)
    adb("wait-for-device")
    sh("settings put global auto_time 0; date -u $(date +%m%d)1100")
    # not `pm clear`: Android Auto then can't start a session until a reboot
    sh(f"am force-stop {AA}; pm uninstall {APP}")
    sh(
        f"for p in $(dumpsys package {AA} | grep -oE 'android.permission.[A-Z_]+' | sort -u); do "
        f"pm grant {AA} $p 2>/dev/null; done; "
        f"for p in FINE COARSE; do pm grant {MAPS} android.permission.ACCESS_${{p}}_LOCATION; done"
    )
    print(
        subprocess.run(
            ["adb", "install", APK], capture_output=True, text=True, check=False
        ).stdout.strip()
    )


def app_before():
    """The app before Android Auto runs; where its button and two settings are."""
    start_app()
    allow = need("While using the app")
    shot("app-location.png")
    tap(allow, 3)
    rows = need("Open Android Auto settings"), need("Video size"), need("Night mode")
    shot("app-main.png")
    return rows


def android_auto(settings):
    """Developer mode and the head unit server, in Android Auto's settings."""
    tap(settings, 4)
    for _ in range(4):
        sh("input swipe 540 2000 540 400 150")
    time.sleep(1)
    version = need("Version")
    shot("aa-version.jpg")
    x, y = version
    sh(f"for i in 1 2 3 4 5 6 7 8 9 10; do input tap {x} {y}; done")
    allow = find("OK", 5)  # only the first time
    if allow:
        tap(allow)
    tap(need("More options"))
    server = need("Start head unit server")
    shot("aa-menu.jpg")
    # the app connects within 2 s, in the background: in front it would hide
    # Android Auto's welcome screen (only the first time)
    tap(server, 5)
    welcome = find("Continue", 15)
    if welcome:
        sh(f"cmd notification allow_listener '{LISTENER}'")
        tap(welcome, 5)
    start_app()


def app_running(video_size, night_mode):
    """Android Auto in the app."""
    # No text to wait for: the map is video. The settings' places are known
    # from before.
    time.sleep(25)
    adb("emu", "geo", "fix", LON, LAT)
    tap((64, 908), 8)  # Android Auto's Maps button: the map alone
    shot("app-maps-day.jpg")
    tap((540, video_size[1]), 2)
    shot("app-video-size.jpg")
    sh("input keyevent BACK")
    time.sleep(2)
    tap((540, night_mode[1]))
    tap((347, night_mode[1] + 298), 12)  # "Night" in the popup, which the dump leaves out
    shot("app-maps-night.jpg")


def main():
    """Every picture of the phone setup, in the guide's order."""
    prepare()
    settings, video_size, night_mode = app_before()
    android_auto(settings)
    app_running(video_size, night_mode)


main()
