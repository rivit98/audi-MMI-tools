# Using Android Auto on the MMI

How to get Android Auto on the car's screen, step by step. You need no
programming for any of this, only the SD card files (see
[What you need](#what-you-need)).

**Before you start:**

- It is built for one version of the MMI: **MMI 3G+ with navigation, software
  `HN+R_EU_AU_P1001`**. On other versions it may not work. See
  [Tested car and software](../README.md#tested-car-and-software).
- Nothing is installed in the car. Everything runs from the SD card, and
  without the card the MMI is as before.
- Do the setup **parked**. Choose your route and music before you drive off.

## The two methods

Both show Android Auto on the car's screen, and both use a USB cable and the
same SD card. They differ in how the picture gets there:

- **Native**: the car plays Android Auto's own full-size picture. The MMI
  can't normally show a picture that wide, so the program changes ("patches")
  a few values in the MMI's memory while it runs.
- **Patchless**: an app on your phone makes the picture slightly smaller, a
  size the MMI can already show. Nothing in the MMI's programs is changed.

| | **Native** | **Patchless** |
|---|---|---|
| Name in the car's menu | `android_auto` | `audi_stream_receiver` |
| Install on the phone | nothing | the **Audi streaming** app |
| Setup on the phone | none | once, about 2 minutes |
| Picture | full screen, smoother (~30 pictures a second) | slightly smaller, less smooth (25 a second) |
| Touch control | **none yet** | on the phone: tap the copy of the car's screen |
| GPS | the car's | the car's, or the phone's when the car has none |
| Dark mode | by itself, after sunset | by itself, or fixed to day or night |
| Changes the MMI's running programs | yes, in memory only, until it ends or the MMI restarts | **no** |
| Known flaw | black for about a second, about every 7 minutes | now and then a tiny jump, hard to notice; black for a moment about every 10 minutes |

**Which one?**

- **Your MMI has the tested software version:** start with **Native**.
  There's nothing to set up on the phone.
- **Any other version:** try **Patchless** first. It is the safer way, but it
  may still not work.
- **You want to tap around in Android Auto, or Native shows no picture:** use
  **Patchless**.

Native checks each value before changing it, and stops if one isn't what it
expects. Neither method installs or saves anything in the MMI. If video or the
reversing camera misbehaves afterwards, [restart the MMI](#if-something-goes-wrong).

## What you need

- **An SD card**, 32 GB or smaller, formatted as **FAT32**.
- **A USB cable that carries data.** Some cables only charge.
- **An Android phone** with an up-to-date Android Auto. Only a Redmi Note 8
  Pro with Android 11 is tested. iPhones don't work.
- **The SD card files.** For Patchless, also the file
  `audi_streaming.apk`, made together with those card files.

> **There is no ready-made download yet.** The files have to be built from
> this project, which does take some technical skill
> ([Build and run](../README.md#build-and-run)). If that isn't you, ask
> someone to do it and give you the folder `build/sd` and, for Patchless,
> `android/out/audi_streaming.apk`.

## Prepare the SD card (once)

1. Copy **everything inside** the `sd` folder to the card, not the folder
   itself. When you open the card you should see `copie_scr.sh`, `run.sh`
   and folders such as `apps` and `bin`.
2. Optional, but it makes the menu in the car much shorter: in the card's
   `apps` folder, delete everything except `android_auto` and
   `audi_stream_receiver`. The rest are test programs.
3. Eject the card properly before you pull it out.

## Every time: start the menu in the car

1. Switch the MMI on and wait until it has **fully started**.
2. For sound through the car, connect the phone by Bluetooth and choose
   Bluetooth audio as the source in the MMI's media menu.
3. Put the card in **SD slot 1**. If it was already in, take it out and put
   it back: a card that is in when the MMI starts does nothing.
4. The **Test menu** appears. **Turn the main knob** to choose, **press it**
   to start.

Don't start anything called `hello...` or `lmprobe`. Those are tests, and
some of them can freeze the screen.

Now follow [Native](#native-android_auto) or
[Patchless](#patchless-audi_stream_receiver) below.

## Native (`android_auto`)

1. In the phone's settings, switch **Location** on. Android Auto stops
   working without it, even though it uses the car's GPS.
2. Choose `android_auto` in the menu and press the knob. A short test video
   plays for a few seconds, then a status page says *Android Auto: waiting
   for phone*.
3. **Unlock the phone** and plug it into the car's USB port.
4. If the phone asks something about Android Auto, accept it. If it asks what
   to use USB for, ignore the question.
5. Android Auto fills the screen. The first 20 seconds or so are slow.

You can't tap or turn anything in Android Auto itself yet: start the route
and the music **on the phone**.

About every 7 minutes the picture goes black for about a second and comes
back by itself. That is normal.

## Patchless (`audi_stream_receiver`)

### Set up the phone (once)

1. Copy `audi_streaming.apk` to the phone and open it. Android asks you to
   allow installing from this source: allow it.
2. Open **Audi streaming**. When it asks for **location**, choose **Precise**
   and **While using the app** (left picture). Keep the phone's Location
   switched on.
3. Tap **Open Android Auto settings**, near the bottom of the app (right
   picture).

   <img src="img/app-location.png" width="270" alt="Audi streaming asking for location: Precise is selected, with the buttons While using the app, Only this time and Don't allow">
   <img src="img/app-main.png" width="270" alt="The Audi streaming app before Android Auto runs: an empty space in the middle, the button Open Android Auto settings near the bottom">

4. Scroll to the bottom and tap **Version** about ten times (left picture),
   until the phone asks *Allow development settings?* Tap **OK**.
5. Open the menu (three dots, top right) and tap **Start head unit server**
   (right picture).

   <img src="img/aa-version.jpg" width="270" alt="The bottom of Android Auto's settings: Version is the last line">
   <img src="img/aa-menu.jpg" width="270" alt="Android Auto's menu, opened with the three dots: Help and feedback, Developer settings, Start head unit server, Quit developer mode">

6. If *Welcome to Android Auto* appears, tap **Continue** and allow what it
   asks for, notification access too. Android Auto doesn't start until that is
   done.
7. Go back to **Audi streaming**. Android Auto now shows in the middle of the
   app, even without the car. The setup is done.

   <img src="img/app-maps-day.jpg" width="270" alt="Google Maps in Android Auto inside the Audi streaming app, with the settings below it">

### In the car

1. Choose `audi_stream_receiver` in the menu and press the knob. The MMI says
   *Waiting for phone*.
2. Unlock the phone and plug it into the car's USB port.
3. When the phone asks to open **Audi streaming**, accept. The bar on the MMI
   turns green: *Connected*.
4. Android Auto appears on the MMI. The same picture is in the app on the
   phone: **tap it there** to use Android Auto.

You can use other apps or lock the phone while it runs. If the app says
*Waiting for Android Auto's head unit server on this phone*, do step 5 of the
phone setup again.

About every 10 minutes the picture may go black for a moment and come back
by itself.

### Settings worth knowing

The defaults are fine. Each setting has an **(i)** button that explains it.

| Setting | What it's for |
|---|---|
| **Video size** | `800x480 1:1` gives the sharpest text and a map across the whole screen |
| **UI size** | a smaller percentage shows more map, with smaller buttons (not with `800x480 1:1`) |
| **Night mode** | *Auto* uses sunset times for **Poland**. Elsewhere, choose *Day* or *Night* yourself |
| **Max fps** | leave it at 25 |

To change one, tap it and pick from the list. Left: choosing the **Video
size**. Right: **Night mode** set to *Night*.

<img src="img/app-video-size.jpg" width="270" alt="The Video size list open in the Audi streaming app: 1280x720 and 800x480 1:1">
<img src="img/app-maps-night.jpg" width="270" alt="The Audi streaming app with Night mode set to Night: Google Maps is dark">

The pictures were taken without a car, so the app says *Waiting for MMI*. In
the car it says *Connected to MMI*.

## Good to know

- **Sound comes from the phone**, not from the USB cable: from its own
  speaker, or through the car over Bluetooth. "Hey Google" can't use the
  car's microphone.
- **Reversing camera:** it takes over the screen when you reverse, and
  Android Auto comes back about a second later. This is a hobby project, so
  don't rely on the camera alone.
- **The MMI still reacts to its knob** behind Android Auto. Before you put
  the card in, leave the MMI on a screen where a stray turn does no harm.

## Stop

**Pull the SD card out.** The normal MMI screen comes back.

Then, still parked, put the car in reverse once and check that the camera
looks normal. If it doesn't, restart the MMI.

## If something goes wrong

**To restart the MMI**, hold **MENU + the main knob + the top-right button
next to the screen** together for about 3 seconds.

| Problem | Try this |
|---|---|
| No menu after putting the card in | Wait until the MMI has fully started, then take the card out and put it back. Check that it is FAT32 and that `copie_scr.sh` isn't inside a folder |
| "Waiting for phone" doesn't go away | Unlock the phone, unplug it and plug it back in. Try another cable |
| Patchless: *Phone connected, app not open* | Open **Audi streaming** on the phone |
| Patchless: *Connected*, but no Android Auto | Start the head unit server again (phone setup, step 5) |
| Native: no picture right after you used Patchless | Restart the MMI between the two |
| Native: never shows a picture | Your MMI software is probably a different version. Patchless may still work: it doesn't change the MMI's video programs |
| Maps has no position | Switch on Location on the phone. With Native, the car also needs a clear view of the sky: in tunnels and garages Maps searches for GPS |
| The screen is frozen | Pull the card and restart the MMI |

Still stuck? Copy the card's `var` folder to a computer **before the next
run** and send it with a description of what you saw. It holds the logs.
They can show where you drove (road names, for example), so send them
privately rather than posting them.
