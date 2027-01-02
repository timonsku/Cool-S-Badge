# Cool-S-Badge

For Assembly check the docs folder.
TRIPPLE CHECK THE PRO MICRO ORIENTATION before soldering in place

Always update the firmware to the latest release. The [web UI](https://timonsku.github.io/Cool-S-Badge/) offers the upgrade by itself when a connected badge runs a different version, or force a development version if you want to use unreleased features.

If you want to flash via other means like serial or SWD you can grab the files on the [release page](https://github.com/timonsku/Cool-S-Badge/releases). A blank rev1 module first needs `cool-s-firmware-v0.12-merged.hex`, see [Large firmware for rev1](#large-firmware-for-rev1).

Web UI
----------------
https://timonsku.github.io/Cool-S-Badge/ manages GIF, PNG, Lua and Python files on the badge and updates the firmware over Bluetooth.
Needs Chrome or Edge (Windows, macOS, Android, ChromeOS) or Bluefy on iOS (https://apps.apple.com/us/app/bluefy-web-ble-browser/id1492822055).
Close the iPixel app first if you are still using that, the badge takes one connection at a time. The iPixel app should still work and supports for uploading images, gifs and drawing but the web app is at this point definitely recommended over the iPixel app.

On Android, Chrome's menu offers "Install app" (or "Add to Home screen"). The web UI then opens like an app, also without a network connection, and can still install the latest firmware release it last saw.

The badge switches through uploaded files with its lower buttons, see "Buttons" below.

The LEDs show the first 30 pixels of an image, row by row. PNGs over 1024 pixels or 16 KB are not shown. When a PNG or GIF larger than 30×1 is uploaded, the web UI asks whether to crop it to those first 30 pixels or scale the whole picture down to 30×1, and uploads that smaller file instead. Every frame of a GIF is shrunk the same way.

The Draw tab paints pictures and animations on a model of the badge. One frame uploads as a 30×1 PNG, more frames as a 30×1 GIF. The drawing is kept in the browser between visits. Clicking "Edit" on a PNG or GIF in the Media tab opens it here as the badge shows it, "Undo" brings back the drawing it replaced.

With "Live preview on badge", the badge shows the frame being drawn, and Play sends the animation to the badge, which plays it from RAM (up to 16 KB, about 300 frames) without saving anything. Only "Upload" writes to flash.

The Code tab is an editor for LED animation scripts in Lua, and on rev2 and the large rev1 firmware in Python, see "Lua scripts" and "Python scripts" below. Open an example, a script from the badge or a file, then "Upload and run" (Ctrl+S) shows it on the badge. If there are any errors after e they will be shown at the bottom of the editor. The Media tab's Lua and Python folders list the scripts on the badge, click "Edit" to open one in the editor.

The Console tab shows the Zephyr log.

The Recovery tab shows the badge's log over a USB cable and reinstalls the firmware through USB recovery, with a guide on how to enter it. It needs Web Serial support in your browser. These days that even works in Firefox.
No real option on mobile though.

"Download backup" saves every file on the badge as a .zip laid out as on its storage: `settings.cbor` (`settings.json` up to v0.7, which newer firmware ignores), `gif/`, `png/`, `lua/`, `py/` and anything else there is (hidden temporary files are left out). "Restore backup" writes such a .zip back, for example after the storage was erased. Files on the badge with other names are kept but you might want to delete old unused files to save storage.

A zip of the unpacked backup folder created on your computer also restores, there is nothing special about the zip archive. Restart the badge afterwards to load restored settings. Firmware older than v0.7 can only back up and restore the settings, `default.gif`, `default.png` and `default.lua` in the root, and the `gif` and `png` folders.

"Erase storage" formats the whole storage, settings included, as on a new badge. It offers to save a backup first. The badge restarts, erases the storage while starting and comes back with default settings and the script new badges start with, see "Nearby badges" below. Needs firmware v0.7+, and is refused while a firmware update is still on trial.

To run it locally: `python -m http.server -d web 8000` and open http://localhost:8000

Lua scripts
----------------
Firmware v0.7 and newer runs LED animations written in Lua. Scripts are plain `.lua` text files of up to 12 KB, kept in the `lua` folder (write and upload them in the web UI's Code tab). A minimal script:

```lua
function frame(t)              -- called 50 times a second, t is in seconds
  for i = 1, led.count do
    led.set(i, hsv(i / led.count - t * 0.2))
  end
end
```

The script reference is in [docs/LUA.md](docs/LUA.md), example scripts are in [web/examples](web/examples).
A script that fails shows every other LED red, the reason is logged on the USB console.

Python scripts
----------------
Rev2 badges and rev1 badges with the large firmware, from firmware newer than v0.12, also run LED animations written in Python (MicroPython), kept in the `py` folder. Scripts are `.py` text files of up to 96 KB on rev2 and 16 KB on rev1. On rev2 they can use I2C devices on the STEMMA QT connector. A minimal script:

```python
def frame(t):                  # called 50 times a second, t is in seconds
    for i in range(led.count):
        led[i] = hsv(i / led.count - t * 0.2)
```

The script reference is in [docs/PYTHON.md](docs/PYTHON.md). To write scripts without a badge, or for several badges with only one, use the [simulator](docs/SIMULATOR.md).

Nearby badges
----------------
Badges notice each other over Bluetooth, without pairing. This is called Cool Chaos Communication and works on rev2 and rev1 with the large firmware, from firmware newer than v0.14. Python scripts learn how many badges are in range and how close the closest one is, and they can send messages to each of them and answer, see [docs/PYTHON.md](docs/PYTHON.md#nearby-badges). [docs/CHAOS.md](docs/CHAOS.md) describes what goes over the air.

A Python script can also send itself to all badges in range with `share()`, such as `pass_it_on.py` from the Code tab's Open menu. They run it right away, whatever they were showing, unless they already run or have saved exactly the same script. It is only in the badge's memory and gone after a restart.

- To reject it, press the top two buttons together and let go at once. This works for 2 minutes after it arrived. The badge goes back to what it showed before. A script rejected twice is blocked and does not come back. The badge counts from its last restart.
- To keep it, hold the bottom two buttons for 3 seconds. It is saved to the py folder and becomes the default file.
- The bottom buttons switch to another file as usual. That does not count as rejecting it.

Anyone in range can send scripts, not just badges. "Receive scripts" in the web UI's Settings tab turns this off. Below it is the list of blocked scripts, where you can remove them or block a script file yourself.

New badges start with `py/cool_chaos.py`. It sends a white pulse from the middle of the S to both ends every 3 seconds. The first badge in range turns it pink and each further one extends the spectrum, until four make a rainbow that flows out from the middle without a gap. The closer the closest one is, the faster it goes, up to once a second. It is a normal script, so replace or delete it like any other file. The first picture, GIF or Lua script on the badge takes its place at the next start, or choose a default file. Badges that already have files or settings when they get this firmware don't get the script, it is in the Code tab's Open menu instead.

The badge advertises this without a name, so it does not add another device to the Bluetooth lists on phones. "Cool Chaos Communication" in the web UI's Settings tab turns it off.


OTA Firmware Update
----------------
Use the Firmware tab in the WebUI for updating you firmware.
Alternatively download Nordic Device Manager and select the zip file in the DFU/Image tab.
Takes about 30sec after upload before it comes back online.
https://www.nordicsemi.com/Products/Development-tools/nRF-Connect-Device-Manager

Applies to firmware newer than v0.6.
An update has to be allowed on the badge. When it breathes yellow, press each of the four buttons twice within 30 seconds.
  If it breathes yellow and you did not start an update, don't press anything, it will time out by itself.

While the firmware comes in, the LEDs fill up in blue along the chain with its progress (firmware v0.11 and newer).

The button presses restart the badge into its firmware loader, which then takes the upload. The previous firmware is overwritten, so there is no going back by itself. If an update breaks off, the badge comes back to the loader until it gets complete firmware. In Device Manager, send a reset with the firmware loader boot mode (1), confirm on the badge, then connect to `LED_BLE_UPDATE` and upload.

Rev1 badges with firmware up to v0.14 have two firmware slots instead, unless they were already moved to the large firmware. The web UI moves them with their next update, see [Large firmware for rev1](#large-firmware-for-rev1). [OTA.md](docs/OTA/OTA.md) is for these badges.

USB recovery works without any firmware running. On rev1 hold the top left button while plugging in power (e.g. without battery), on rev2 hold the "Boot" button on the back and press the Power Cycle button for 10+ sec to power-cycle the badge, then keep holding Boot for a few seconds. A restart without a power cycle does not enter it. This works with USB plugged in, and it works even when both the firmware and the Bluetooth firmware loader are broken. The web UI's Recovery tab then reinstalls the firmware, on rev1 the firmware loader, which takes the firmware over Bluetooth. It shows up as a USB serial port, so other tools that support SMP/mcumgr work as well. On rev2, image 0 is the firmware and image 2 the loader.

How to set colors
----------------
Use the new WebUI as described above, its by far the easiest way. Alternatively use the "iPixel Color" app in "DIY Drawing" mode to apply LED colors.
Brightness adjustment in Settings menu also works in the iPixel app as in the WebUI.
Colors persist through reboots if you pressed OK in the editor.
Animations are also supported. Both animation and static images can be loaded from the gallery view after creating them.

Click the big plus sign to find devices. They are called "LED_XXXXXXXX". With XXXXXXXX being the last four bytes of the MAC address.
If nothing changes when you draw you are probably disconnected, the app does not always automatically reconnect.

You can get the iPixel apps here but again at this point the WebUI is recommended over using their app. Originally the badge was made to reimplement the protocols their LED matrices use, the WebUI still makes use of that protocol so it stays compatible.

Android: https://play.google.com/store/apps/details?id=com.wifiled.ipixels&hl=en

iOS: https://apps.apple.com/us/app/ipixel-color/id1562961996


Turn On/Off
----------------
Hold the top two buttons for a second, until the LEDs go dark, then let go to turn off.
Press a button to turn it back on, on rev1 any except the top left one, on rev2 any of the four.
Plugging in USB does not turn it on (firmware newer than v0.12). The LEDs show for a second that it is charging, all blue on rev1 and the battery percentage on rev2, then it is off again. The buttons also turn it on while it is plugged in.
Firmware up to v0.6 used the bottom two buttons for this.

Buttons
----------------
Applies to firmware v0.10 and newer.

Bottom right / bottom left: next / previous file. The badge steps through all pictures in the png folder, then the GIFs in the gif folder, then the Lua scripts in the lua folder, then the Python scripts in the py folder (rev2 and large rev1 firmware), and round again.

Hold bottom right / bottom left: brighter / darker, slowly, until you let go (firmware v0.11 and newer). It stops just short of dark, and the new brightness is kept like one set in the web UI.

Top right / top left: buttons for the script that is running, see `input()` in [docs/LUA.md](docs/LUA.md) and [docs/PYTHON.md](docs/PYTHON.md). Scripts that don't use them ignore them.

The badge starts with its default file, which can be a picture, a GIF or a script. There is only one, and `settings.cbor` names it (`default_file`, a path such as `png/cat.png`). Without one, or when that file is gone, it starts with the first file it has, in the order above. New badges have only `py/cool_chaos.py`, see [Nearby badges](#nearby-badges). Files in the root, like default.png from older firmware, are not shown any more. Renaming or deleting the file through the web UI keeps the setting pointing at it or clears it.

Hold the bottom two for 3 seconds: the file that is showing becomes the default. The LEDs flash white to confirm. "Make default" in the web UI's Media tab does the same. A script received from another badge is saved first, see [Nearby badges](#nearby-badges).

Press the top two together and let go at once: the LEDs show the battery percentage for 3 seconds, all 30 LEDs from 95 % and fewer below, green from 60 %, yellow from 30 %, red below. All blue means USB power: the rev1 badge reads its battery from its supply voltage, so there is no reading while it is plugged in. The rev2 badge has a fuel gauge and shows its charge on USB as well. Holding them for a second turns the badge off instead. From firmware v0.11, pressing the bottom two together twice, like a double click, shows the battery as well. In the first 2 minutes after a script arrived from another badge, pressing the top two together rejects it instead. The web UI shows the battery next to the badge's name.

Hold all four for 10 seconds: restart into USB recovery (firmware newer than v0.12). Keep holding the top left button for a few more seconds after the red and blue blinking stops, otherwise the badge starts normally. On older firmware the badge only restarts, so hold the top left button while plugging in power instead. On rev2 hold the "Boot" button on the back for 10 seconds instead, which restarts into the Bluetooth firmware loader.

Live drawings and pictures from the iPixel app are saved as png/ipixel.png, GIFs as gif/ipixel.gif, and become the default. Firmware up to v0.6 kept drawings in default.dat, the first start on newer firmware converts that file.

Updating from v0.9 or older does not carry over what the badge started with, so choose its default file again.

Firmware v0.7 to v0.9: the top buttons step through the modes (picture, GIF, Lua script), the bottom buttons through the files of that mode. The web UI cannot choose what these versions start with.

Settings
-----------------

Set your name for the badge, this then also changes the BLE advertisement.

Brightness adjustment, this is kept accross reboots.

The rev2 badge charges with 500 mA. The fast charging setting raises that to 800 mA (firmware newer than v0.13), for batteries rated for it and USB ports or chargers that supply at least 1 A. Don't fast charge unattended, and don't leave the badge in a hot environment while charging with the stock battery, which is rated for 0.5C-1C, 800mA would be 0.8C for this battery.

The charging LED on the back can be turned off as well.

Cool Chaos Communication lets badges notice each other (firmware newer than v0.14), see [Nearby badges](#nearby-badges). Turned off, the badge neither sends nor listens. "Receive scripts" turns off only taking scripts from other badges. `settings.cbor` keeps the blocked scripts by name and SHA-256 (`blocked_scripts`).

Bootloader details
-----------------

The badge uses MCUboot for the bootloader. On rev1 and rev2 it has a Serial Recovery mode in case something goes horribly wrong which allows firmware download without the firmware running. MCUboot does not have the Bluetooth stack compiled in, so on rev1 badges with two firmware slots Bluetooth updates only work while the firmware runs normally.

Rev2 has only one firmware image and a separate Bluetooth firmware loader next to it (MCUboot's firmware loader mode, the loader is in [cool-s-firmware/fw_loader](cool-s-firmware/fw_loader)). Updates go through the loader. The badge restarts into it, it takes the new firmware and restarts into that. It also starts by itself when there is no working firmware.
This is mostly to save a ton of space as you otherwise need dual slot updates to have BLE FOTA.

It shows up as its own Bluetooth device, `LED_BLE_UPDATE`, with an address one above the badge's. The web UI asks to choose it once and finds it by itself from then on.

The LEDs breathe blue while it waits, faster while connected, fill up in blue along the chain with the upload, and turn green once it is complete.

Holding any face button for 3 seconds (the LEDs fill up in amber while you hold), or 5 minutes without a connection, restarts the badge into its firmware, if it has one. Neither works once an upload has begun until the new firmware is complete, the badge stays in the loader, also while the connection is lost (the progress then breathes), so the upload can resume.
An upload that gets no data for 2 minutes is given up, and the badge waits for a fresh one, which starts again from the beginning. The old firmware is partly overwritten by then, so the badge stays in the loader until new firmware is installed.

The loader can be updated as well. `*-rev2-loader.zip` (`dfu_fw_loader_installer.zip` from a build) is installed through the loader like firmware, puts the new loader in place and leaves the badge in it, so the firmware has to be installed again after it. The web UI does both by itself when a release has a newer loader but loader updates are rare and unlikely, don't update that unless something appears to have corrupted, in which case going through USB recovery is probably the better idea.

Large firmware for rev1
-----------------
The firmware for rev1, with room for 712 KB instead of the 413 KB of the old firmware with two slots. The two-slot firmware is deprecated, v0.14 is its last release and it gets no new features.

The large firmware gives up the second firmware slot and gets the same Bluetooth firmware loader as rev2, so updates go through `LED_BLE_UPDATE` and the previous firmware does not come back by itself. Files and settings stay.

The web UI moves rev1 badges to it with their next update, whichever version that is, and says so before it starts. Choosing `*-rev1-large.zip` in the Firmware Update tab does the same. It installs the loader first, asks for `LED_BLE_UPDATE` and then installs the firmware, about 2 minutes in total. If the web UI does not find the loader, install `*-rev1-loader.bin` first and the zip after it. If the switch breaks off, the badge either returns to its previous firmware when it restarts or waits in the loader for the rest.

To start the loader without working firmware, hold the bottom two buttons for 3 seconds while the badge starts. It also starts after the firmware failed to start three times.

USB recovery stays as on every rev1 badge. It is entered the same way, see [Buttons](#buttons), or without working firmware by holding the top left button while plugging in power. It can install `*-rev1-loader.bin`, or `cool-s-firmware-v0.14-dfu.zip` to go back to two slots. The large firmware itself does not fit through it and has to be installed over Bluetooth again after either.

A blank Pro Micro module needs `cool-s-firmware-v0.12-merged.hex` over SWD first. The web UI then moves it to the large firmware like any other rev1 badge. The files of v0.13 and v0.14 don't work for this, as they come with a newer MCUboot that the loader does not know.

The loader is in [cool-s-firmware/fw_loader](cool-s-firmware/fw_loader), and [field_boot.c](cool-s-firmware/fw_loader/src/field_boot.c) does what the MCUboot of shipped badges cannot. MCUboot starts the loader as if it was the firmware, and the loader checks the firmware behind it and starts that. The check covers the SHA-256 hash but not the signature. On a badge with an MCUboot it does not know, the loader restarts right away and the previous firmware comes back.

Development
-----------------
Targets nRF Connect SDK 3.4.3. One source tree builds for both badges, and the board target picks which.

MCUboot comes from the `mcuboot` submodule, a fork of Nordic's sdk-mcuboot. Its `[cool-s]` commits on top of the NCS release let rev2 keep USB serial recovery next to the Bluetooth firmware loader. Fetch it with `git submodule update --init mcuboot` and add `-DEXTRA_ZEPHYR_MODULES=<path to mcuboot>` to every build, which replaces the SDK's MCUboot. A build without it stops with an error.

| Badge | Board target | Build |
| --- | --- | --- |
| rev1, Pro Micro nRF52840 | `cool_s/nrf52840/loader` | `west build -b cool_s/nrf52840/loader cool-s-firmware -- -DBOARD_ROOT=<path to cool-s-firmware> -DEXTRA_ZEPHYR_MODULES=<path to mcuboot>` |
| rev2, nRF54LM20A + nPM1300 + LIS2DW12 | `cool_s_rev2/nrf54lm20a/cpuapp` | `west build -b cool_s_rev2/nrf54lm20a/cpuapp cool-s-firmware -- -DBOARD_ROOT=<path to cool-s-firmware> -DEXTRA_ZEPHYR_MODULES=<path to mcuboot>` |

Each badge is a board of its own in `cool-s-firmware/boards/` (`cool_s` and `cool_s_rev2`) with all its hardware in the board's devicetree, so builds need no overlay files. `cool_s/nrf52840` without `/loader` is the deprecated two-slot firmware, which is not built or released any more. A build set up with the older `DTC_OVERLAY_FILE=boards/cool-s.overlay` and `EXTRA_DTC_OVERLAY_FILE=app.overlay` needs those removed, the files are gone.
The console, shell and mcumgr share one USB serial port (older firmware showed two, one of them unused). On rev2, the logs of MCUboot and the firmware also go to the debug UART on J2 (TX P0.01, 115200 baud).
rev2-only hardware is behind Kconfig options that are on when the board's devicetree has the part: `CONFIG_BADGE_FUEL_GAUGE` and `CONFIG_BADGE_ACCEL` (see `cool-s-firmware/Kconfig`). Python scripts are behind `CONFIG_BADGE_PYTHON` and Cool Chaos Communication behind `CONFIG_BADGE_CHAOS_COMM`, both on for rev2 and the large rev1 firmware, as the two-slot rev1 firmware has no room for them.

The flash layout is in the devicetree, `boards/cool_s_rev2/cool_s_rev2_nrf54lm20a_cpuapp.dts` for rev2 and `boards/cool_s/cool_s_nrf52840_loader.dts` for rev1. Only the two-slot rev1 firmware uses the Partition Manager and `pm_static.yml`.
The rev1 build leaves MCUboot out of `west flash` and has no `merged.hex`, because badges have to keep the MCUboot they shipped with. It stops with an error if the bytes at 0x78ff0 would make that MCUboot start an update.
The two need their own builds, and the web UI reads which badge is connected and only installs its own firmware.

To build the firmware, fetch the Lua module first with `git submodule update --init --recursive cool-s-firmware/modules/lua_zephyr`, and MicroPython with `git submodule update --init --depth 1 cool-s-firmware/modules/micropython`. MicroPython's own submodules are not needed.

GitHub Actions builds the firmware for both badges for every commit. Each run's artifacts hold `dfu_application.zip` (Bluetooth/web UI update), `cool-s-rev1-large-firmware-*` for rev1 with `loader.bin` and `cool-s-rev2-firmware-*` for rev2 with `merged.hex` (SWD).
To release, bump `VERSION_MAJOR`/`VERSION_MINOR` in `cool-s-firmware/VERSION`, then publish a GitHub release tagged with that version, e.g. `v0.7`. The build attaches `cool-s-firmware-v0.7-rev1-large.zip` and `-rev1-loader.bin` (rev1), `-rev2.zip`, `-rev2-loader.zip` and `-rev2-merged.hex` (rev2) to it and the web UI then offers each badge its own. A tag that does not match the version fails the build.