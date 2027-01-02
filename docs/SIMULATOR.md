# Simulator

The simulator runs the badge's firmware as a program on your computer. It is meant for writing Python and Lua scripts
without a badge, and for scripts that need several of them. The LEDs are drawn in a window and the keyboard stands in
for the buttons.

It runs on Linux, and on Windows 11 and macOS in a small Linux of its own. You need Python 3.9 or newer and the
submodules of `cool-s-firmware`, see "Development" in the [README](../README.md). On macOS the commands below start with
`python3`.

```
python tools/sim.py setup
python tools/sim.py run web/examples/rainbow.py
```

`setup` takes a few minutes, and about 5 GB of disk space on Windows and macOS. Run it again when `run` says so, for
example after the firmware moved to a newer nRF Connect SDK. `python tools/sim.py remove` deletes all of it, including the
storage of the simulated badges. Packages that it installed on Linux stay.

- **Windows:** It creates the WSL distribution `cool-s-sim` and leaves your others alone. If it asks for a newer WSL, run
  `wsl --update`.
- **macOS:** Install [Lima](https://lima-vm.io) and [XQuartz](https://www.xquartz.org) first, with `brew install lima` and
  `brew install --cask xquartz`, then log out and in again. It creates the virtual machine `cool-s-sim`, which keeps
  running after the simulator ends. `limactl stop cool-s-sim` stops it until the next time.
- **Linux:** It installs packages with `apt-get` or `dnf`, among them 32 bit ones, and was tested on Ubuntu and Fedora.
  Arch does not work, as it has no 32 bit SDL2.
- **ARM computers:** On Macs with Apple silicon and ARM Linux with `apt-get`, the badges run in an emulator. An M1 runs
  four of them at full speed.

## Writing a script

`run` builds the firmware if it changed, then starts the script you name. Save the file in your editor and the badge runs
the new version right away. What the script prints and its errors appear in the terminal. Without a script, the badge
shows what it would show after a start, which is `cool_chaos.py` at first.

Click the window before using the keys.

| Key | Button |
| --- | --- |
| 1 | top left |
| 2 | top right |
| 3 | bottom left |
| 4 | bottom right |

They do the same as on the badge, also held or together. For example 3 and 4 switch files, and 1 and 2 together show the
battery. Holding 1 and 2 turns the badge off and closes its window. Ctrl+C in the terminal ends the simulator.

`--rev 1` simulates rev1 instead of rev2. Its scripts get less memory, so try them on both.

## Several badges

`--badges` sets their number. Each one has a window, and its number is in front of what it prints.

```
python tools/sim.py run --badges 3 web/examples/color_throw.py
```

They are in range of each other, so `nearby`, `send`, `receive` and `share()` work as described in
[PYTHON.md](PYTHON.md#nearby-badges). Press 1 or 2 in one window and the others light up. Messages usually take less than
a second and sometimes a few, more often with `--rev 1`. All badges are equally close, so `proximity` is always 1.

With several scripts, each one gets a badge. If there are more badges than scripts, the rest run the last one.

```
python tools/sim.py run web/examples/cool_chaos.py web/examples/boop.py
```

Each badge has its own storage and Bluetooth address, and keeps them for the next time. All badges have to start
together. When one restarts, because you held all four buttons for example, the others restart with it. When one is turned
off, the others keep running.

## With a Bluetooth adapter

By default simulated badges only reach each other. With `--bluetooth hci0` a single badge uses a Bluetooth adapter
instead and can talk to real badges and to the web UI.

```
python tools/sim.py run --bluetooth hci0 web/examples/color_throw.py
```

The adapter has to support extended advertising and LE Coded PHY, which badges use to find each other. Many adapters only support Bluetooth 4.0, at least Bluetooth 5.0 is needed so make sure the dongle supports that (there are some very cheap ones that can do 6.0+). An nRF52840 Dongle with the firmware below also works, or any other nRF devboard but you need to adjust the build target.

The simulator takes the whole adapter. On Linux turn it off first with
  `sudo btmgmt -i hci0 power off`.

**Windows:** WSL cannot use the adapter of Windows by itself. Install [usbipd-win](https://github.com/dorssel/usbipd-win), find the
  adapter with `usbipd list` and share it with `usbipd bind --busid <id>` in an administrator terminal. This is needed
  only once, from then on the simulator hands it over to WSL when it starts. Windows has no Bluetooth from that adapter
  until you run `usbipd detach --busid <id>` or WSL stops.

WSL's kernel has drivers for adapters from Intel, Realtek and Broadcom and for those that follow the standard, but not
  for MediaTek ones such as the AMD RZ616.

**macOS:** The Mac's own Bluetooth stays with macOS, so you need a USB adapter. Plug it in and the simulator hands it to
the virtual machine when it starts. The virtual machine restarts once to turn on USB. macOS gets the adapter back when you
unplug it or run `limactl stop cool-s-sim`. This needs the command `limactl usb`, which is planned for Lima 2.4 and not
released yet. It worked on an M1 with the nRF52840 Dongle and Lima built from its
[pull request](https://github.com/lima-vm/lima/pull/6063).

### Firmware for the nRF52840 Dongle

[tools/hci_dongle](../tools/hci_dongle) is Zephyr's `hci_usb` sample with the settings that badges need. It also fixes
the sample's USB transfers, without which the simulator does not see any badges. Build it in a terminal of the
nRF Connect SDK:

```
cd tools/hci_dongle
west build --no-sysbuild -b nrf52840dongle/nrf52840
nrfutil install nrf5sdk-tools
nrfutil nrf5sdk-tools pkg generate --hw-version 52 --sd-req 0x00 --application build/zephyr/zephyr.hex --application-version 1 dongle.zip
```

Press the RESET button of the dongle, its red LED starts to pulse. Then flash it with the serial number that
`nrfutil device list` shows for the "Open DFU Bootloader":

```
nrfutil device program --traits nordicDfu --serial-number <number> --firmware dongle.zip
```

## What is different from a badge

- Scripts run much faster. Try those that do a lot in each frame on a badge too.
- There is no accelerometer, as on rev1. `accel()` and `sound()` return `None`, and `motion` and `beat` are never called.
- There is no STEMMA QT connector, so no `machine.I2C`.
- The battery is always full.
- Firmware updates can be installed from the web UI, with the presses on the badge and the restart. The simulator only
  stores them though and keeps running what it was built from.
- The Recovery tab of the web UI needs the USB port of a badge.

## How it works

It is the normal firmware, built for Zephyr's simulated boards. The variants for the badge are in
[boards/cool_s_sim](../cool-s-firmware/boards/cool_s_sim) and the settings in
[sim.conf](../cool-s-firmware/sim.conf). The parts only the simulator has are in
[src/sim](../cool-s-firmware/src/sim). The LED strip is a driver that draws on Zephyr's SDL display. MCUboot does not run
in the simulator, so [bootloader_sim.c](../cool-s-firmware/src/sim/bootloader_sim.c) swaps the slots for an update
when it starts.

| | Board | Bluetooth |
| --- | --- | --- |
| rev2 | `nrf54lm20bsim/nrf54lm20a/cpuapp/cool_s` | [BabbleSim](https://babblesim.github.io) |
| rev1 | `nrf52_bsim/native/cool_s` | BabbleSim |
| `--bluetooth` | `native_sim/native/cool_s` | an adapter of the computer |

The BabbleSim boards simulate the radio and other peripherals of Nordic's chips, so Nordic's Bluetooth controller runs in
them as on the badge. Each badge is a program of its own, and another one simulates the radio waves between them.
BabbleSim slows them down to real time and has them take turns, so [sim.py](../tools/sim.py) keeps them on one processor
core, where that is fastest. Six badges that talk to each other still run at full speed on a recent computer.

Nordic provides the Bluetooth controller for BabbleSim only for 32 bit x86. On ARM computers the badges are therefore cross
compiled and run with QEMU, the rest runs without it.

Everything is kept in `~/cool-s-sim`, on Windows in the distribution's `/root/cool-s-sim` and on macOS in the home folder of
the virtual machine. The `build-*.log` files in there have the output of the last builds.
