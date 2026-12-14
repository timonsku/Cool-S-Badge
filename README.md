# Cool-S-Badge

For Assembly check the docs folder.
TRIPPLE CHECK THE PRO MICRO ORIENTATION before soldering in place

Always update the firmware to the latest release. The [web UI](https://timonsku.github.io/Cool-S-Badge/) offers the upgrade by itself when a connected badge runs a different version, or force a development version if you want to use unreleased features.

If you want to flash via other means like serial or SWD you can grab the latest release DFU zip and hex file on the [release page](https://github.com/timonsku/Cool-S-Badge/releases).

The badge uses MCUboot for the bootloader. It has a Serial Recovery mode in case something goes horribly wrong which allows firmware download without the firmware running. Bluetooth updates are only working if the firmware is running normally as MCUboot does not have the Bluetooth stack compiled in.

Web UI
----------------
https://timonsku.github.io/Cool-S-Badge/ manages GIF, PNG and Lua files on the badge and updates the firmware over Bluetooth.
Needs Chrome or Edge (Windows, macOS, Android, ChromeOS) or Bluefy on iOS (https://apps.apple.com/us/app/bluefy-web-ble-browser/id1492822055).
Close the iPixel app first if you are still using that, the badge takes one connection at a time. The iPixel app should still work and supports for uploading images, gifs and drawing but the web app is at this point definitely recommended over the iPixel app.

On Android, Chrome's menu offers "Install app" (or "Add to Home screen"). The web UI then opens like an app, also without a network connection, and can still install the latest firmware release it last saw.

The badge switches through uploaded files with its lower buttons, see "Buttons" below.

The LEDs show the first 30 pixels of an image, row by row. PNGs over 1024 pixels or 16 KB are not shown. When a PNG or GIF larger than 30×1 is uploaded, the web UI asks whether to crop it to those first 30 pixels or scale the whole picture down to 30×1, and uploads that smaller file instead. Every frame of a GIF is shrunk the same way.

The Draw tab paints pictures and animations on a model of the badge. One frame uploads as a 30×1 PNG, more frames as a 30×1 GIF. The drawing is kept in the browser between visits. Clicking "Edit" on a PNG or GIF in the Media tab opens it here as the badge shows it, "Undo" brings back the drawing it replaced.

With "Live preview on badge", the badge shows the frame being drawn, and Play sends the animation to the badge, which plays it from RAM (up to 16 KB, about 300 frames) without saving anything. Only "Upload" writes to flash.

The Code tab is an editor for LED animation scripts in Lua, see "Lua scripts" below. Open an example, a script from the badge or a file, then "Upload and run" (Ctrl+S) shows it on the badge. If there are any errors after e they will be shown at the bottom of the editor. The Media tab's Lua folder lists the scripts on the badge, click "Edit" to open one in the editor.

The Console tab shows the Zephyr log.

"Download backup" saves every file on the badge as a .zip laid out as on its storage: `settings.cbor` (`settings.json` up to v0.7, which newer firmware ignores), `default.gif`, `default.png`, `default.lua`, `gif/`, `png/`, `lua/` and anything else there is (hidden temporary files are left out). "Restore backup" writes such a .zip back, for example after the storage was erased. Files on the badge with other names are kept but you might want to delete old unused files to save storage.

A zip of the unpacked backup folder created on your computer also restores, there is nothing special about the zip archive. Restart the badge afterwards to load restored settings. Firmware older than v0.7 can only back up and restore the files named above in the root and in the `gif` and `png` folders.

"Erase storage" formats the whole storage, settings included, as on a new badge. It offers to save a backup first. The badge restarts, erases the storage while starting and comes back with default settings. Needs firmware v0.7+, and is refused while a firmware update is still on trial.

To run it locally: `python -m http.server -d web 8000` and open http://localhost:8000

Lua scripts
----------------
Firmware v0.7 and newer runs LED animations written in Lua. Scripts are plain `.lua` text files of up to 12 KB, kept in the `lua` folder (write and upload them in the web UI's Code tab) or as `default.lua`. A minimal script:

```lua
function frame(t)              -- called 50 times a second, t is in seconds
  for i = 1, led.count do
    led.set(i, hsv(i / led.count - t * 0.2))
  end
end
```

The script reference is in [docs/LUA.md](docs/LUA.md), example scripts are in [web/examples](web/examples).
A script that fails shows every other LED red, the reason is logged on the USB console.


OTA Firmware Update
----------------
Use the Firmware tab in the WebUI for updating you firmware.
Alternatively download Nordic Device Manager and select the zip file in the DFU/Image tab.
Takes about 30sec after upload before it comes back online.
https://www.nordicsemi.com/Products/Development-tools/nRF-Connect-Device-Manager

Step by step instructions for flashing with Device Manager can be found in [OTA.md](docs/OTA/OTA.md)

Applies to firmware newer than v0.6.
- An update has to be allowed on the badge. When it breathes yellow, press each of the four buttons twice within 30 seconds.
  If it breathes yellow and you did not start an update, don't press anything, it will time out by itself.
- While the firmware comes in, the LEDs fill up in blue along the chain with its progress (firmware v0.11 and newer).
- New firmware confirms itself after running properly for 30 seconds. If it crashes or hangs before that, the previous firmware comes back by itself. Switching the badge off during those 30 seconds also brings the previous one back.
- In Device Manager use "Test and Confirm". "Confirm only" makes an update permanent before it has ever run.
- USB recovery stays available: hold the top left button while the badge resets.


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
Press any button except the top left one to turn back on.
Firmware up to v0.6 used the bottom two buttons for this.

Buttons
----------------
Applies to firmware v0.10 and newer.
- Bottom right / bottom left: next / previous file. The badge steps through all pictures in the png folder, then the GIFs in the gif folder, then the Lua scripts in the lua folder, and round again.
- Hold bottom right / bottom left: brighter / darker, slowly, until you let go (firmware v0.11 and newer). It stops just short of dark, and the new brightness is kept like one set in the web UI.
- Top right / top left: buttons for the Lua script that is running, see `input()` in [docs/LUA.md](docs/LUA.md). Scripts that don't use them ignore them.
- The badge starts with its one default file: the file `settings.cbor` names (`default_file`, a path such as `png/cat.png`). Without one, or when that file is gone, it starts with the first file it has, in the order above. Files in the root, like default.png from older firmware, are not shown any more. Renaming or deleting the file through the web UI keeps the setting pointing at it or clears it.
- Hold the bottom two for 3 seconds: the file that is showing becomes the default. The LEDs flash white to confirm. "Make default" in the web UI's Media tab does the same.
- Press the top two together and let go at once: the LEDs show the battery percentage for 3 seconds, all 30 LEDs from 95 % and fewer below, green from 60 %, yellow from 30 %, red below. All blue means USB power: the badge reads its battery from its supply voltage, so there is no reading while it is plugged in. Holding them for a second turns the badge off instead. From firmware v0.11, pressing the bottom two together twice, like a double click, shows the battery as well. The web UI shows the battery next to the badge's name.
- Hold all four for 10 seconds: restart into USB recovery.
- Live drawings and pictures from the iPixel app are saved as png/ipixel.png, GIFs as gif/ipixel.gif, and become the default. Firmware up to v0.6 kept drawings in default.dat, the first start on newer firmware converts that file.
- Updating from v0.9 or older: the default of the mode the badge started in becomes its default file, unless that was a file in the root.

Firmware v0.7 to v0.9: the top buttons step through the modes (picture, GIF, Lua script), the bottom buttons through the files of that mode. Each mode has its own default (`default_png`, `default_gif`, `default_lua` in `settings.cbor`, else default.png and so on in the root), and the Settings tab picks the mode the badge starts in.

Development
-----------------
Targets nRF Connect 3.1.1

To build the firmware, fetch the Lua module first: `git submodule update --init --recursive`

GitHub Actions builds the firmware for every commit. Each run's artifact holds `merged.hex` (SWD) and `dfu_application.zip` (Bluetooth/web UI update).
To release, bump `VERSION_MAJOR`/`VERSION_MINOR` in `cool-s-firmware/VERSION`, then publish a GitHub release tagged with that version, e.g. `v0.7`. The build attaches `cool-s-firmware-v0.7-dfu.zip` and `-merged.hex` to it and the web UI then offers it. A tag that does not match the version fails the build.