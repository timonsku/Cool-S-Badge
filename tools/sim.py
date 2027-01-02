#!/usr/bin/env python3
"""
Sets up, builds and runs the badge simulator, see docs/SIMULATOR.md.

On Windows it does so in a WSL distribution of its own and on macOS in a virtual machine
of Lima, which "setup" creates and "remove" deletes again. On Linux it uses packages of
the system.

    python tools/sim.py setup
    python tools/sim.py run web/examples/rainbow.py
"""

import argparse
import json
import os
import platform
import plistlib
import queue
import random
import re
import shlex
import shutil
import signal
import socket
import struct
import subprocess
import sys
import threading
import time
from pathlib import Path, PurePosixPath, PureWindowsPath

REPO = Path(__file__).resolve().parent.parent
APP = REPO / "cool-s-firmware"
# Nordic's Bluetooth controller for BabbleSim is only available for 32 bit x86
ARM = platform.machine() in ("aarch64", "arm64")

# the WSL distribution or virtual machine
DISTRO = "cool-s-sim"
WSL_IMAGE = "Ubuntu-26.04"
LIMA_IMAGE = "template:ubuntu-26.04"

# Arch has no 32 bit SDL2
PACKAGES = {
    "apt-get": """ccache cmake device-tree-compiler g++-multilib gcc-multilib git gperf kmod
        libcap2-bin libsdl2-dev:i386 make ninja-build pkg-config python3-venv xauth""",
    "dnf": """ccache cmake dtc gcc-c++ git glibc-devel.i686 gperf kmod libatomic.i686
        libcap libstdc++-devel.i686 make ninja-build pkgconf python3 sdl2-compat-devel.i686""",
}
ARM_PACKAGES = {
    "apt-get": """ccache cmake device-tree-compiler g++ g++-i686-linux-gnu gcc gcc-i686-linux-gnu
        git gperf kmod libcap2-bin libsdl2-dev:i386 make ninja-build pkg-config python3-venv
        qemu-user-binfmt xauth""",
}
# without it, most Bluetooth adapters with a chip from Realtek do not work
ADAPTER_FIRMWARE = "linux-firmware-realtek"
# of the nRF Connect SDK, all of them would be several gigabytes
SDK_PROJECTS = """zephyr nrfxlib hal_nordic littlefs mbedtls mcuboot oberon-psa-crypto
    tf-psa-crypto zcbor nrf_hw_models bsim babblesim_base babblesim_ext_2G4_phy_v1
    babblesim_ext_2G4_libPhyComv1 babblesim_ext_2G4_channel_NtNcable
    babblesim_ext_2G4_modem_magic babblesim_ext_libCryptov1""".split()

BOARDS = {1: "nrf52_bsim/native/cool_s", 2: "nrf54lm20bsim/nrf54lm20a/cpuapp/cool_s"}
# the one that uses a Bluetooth adapter of the computer
ADAPTER_BOARD = "native_sim/native/cool_s"
HOME = Path(os.environ.get("COOL_S_SIM_HOME", Path.home() / "cool-s-sim"))
VENV = HOME / "venv"
# what BabbleSim is compiled with on ARM
ARM_TOOLS = HOME / "arm-tools"
SDK = HOME / "ncs"
BABBLESIM = SDK / "tools/bsim"
# what setup() has installed
STAMP = HOME / "installed"

# exit code of a badge that restarts, also in src/sim/sim.c
RESTART = 75
# dB, so near that proximity is 1
ATTENUATION = 40
# how often the simulation waits for the real time, in microseconds
REAL_TIME_STEP = 10000


def sdk_version():
    workflow = (REPO / ".github/workflows/firmware.yml").read_text(encoding="utf-8")
    return re.search(r"NCS_VERSION: (\S+)", workflow)[1]


def call(*command, **options):
    print("+", *command, flush=True)
    subprocess.run([str(part) for part in command], check=True, **options)


# ---- Linux ----

def as_root(*command):
    call(*([] if os.geteuid() == 0 else ["sudo"]), *command)


def package_manager():
    supported = ARM_PACKAGES if ARM else PACKAGES
    for name, packages in supported.items():
        if shutil.which(name):
            return name, packages.split()
    sys.exit(f"The simulator needs a Linux with {' or '.join(supported)}")


def install_packages():
    name, packages = package_manager()
    if name == "apt-get":
        as_root("dpkg", "--add-architecture", "i386")
        if ARM:
            add_i386_source()
        as_root("apt-get", "update", "-q")
        as_root("env", "DEBIAN_FRONTEND=noninteractive", "apt-get", "install", "-q", "-y",
                "--no-install-recommends", *packages)
    else:
        as_root("dnf", "install", "-q", "-y", "--setopt=install_weak_deps=False", *packages)


def add_i386_source():
    """Ubuntu has its ARM packages on a server without those for x86"""
    system = platform.freedesktop_os_release()
    if system["ID"] != "ubuntu":
        return
    release = system["VERSION_CODENAME"]
    source = HOME / f"{DISTRO}.sources"
    source.write_text(f"""Types: deb
URIs: http://archive.ubuntu.com/ubuntu
Suites: {release} {release}-updates {release}-security
Components: main universe
Architectures: i386
Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg
""")
    as_root("install", "-m", "644", source, "/etc/apt/sources.list.d")


def write_arm_tools():
    """BabbleSim compiles some of its parts with gcc -m32, which only exists on x86"""
    tools = {
        "gcc": 'case " $* " in\n*" -m32 "*) exec /usr/bin/i686-linux-gnu-gcc "$@" ;;\nesac\n'
               'exec /usr/bin/gcc "$@"',
        # for the configure script of its OpenSSL
        "setarch": 'shift\nexec "$@"',
        "uname": '[ "$*" = -m ] && echo i686 || exec /usr/bin/uname "$@"',
    }
    ARM_TOOLS.mkdir(exist_ok=True)
    for name, script in tools.items():
        (ARM_TOOLS / name).write_text(f"#!/bin/sh\n{script}\n")
        (ARM_TOOLS / name).chmod(0o755)


def build_babblesim():
    variables = environment()
    arguments = []
    if ARM:
        write_arm_tools()
        variables["PATH"] = f"{ARM_TOOLS}:{variables['PATH']}"
        arguments = ["CC=gcc"]
    call("make", "-s", f"-j{os.cpu_count()}", *arguments, "everything", cwd=BABBLESIM,
         env=variables)


def wanted():
    return "\n".join([sdk_version(), *package_manager()[1], *SDK_PROJECTS])


def environment():
    return {
        **os.environ,
        "PATH": f"{VENV / 'bin'}:{os.environ['PATH']}",
        "ZEPHYR_BASE": str(SDK / "zephyr"),
        "ZEPHYR_TOOLCHAIN_VARIANT": "cross-compile" if ARM else "host",
        "CROSS_COMPILE": "/usr/bin/i686-linux-gnu-" if ARM else "",
        "BSIM_OUT_PATH": str(BABBLESIM),
        "BSIM_COMPONENTS_PATH": str(BABBLESIM / "components"),
        "BSIM_BUILD_FAIL_ASAP": "1",
        # those of 32 bit libraries on Debian and Fedora
        "PKG_CONFIG_LIBDIR": "/usr/lib/i386-linux-gnu/pkgconfig:/usr/lib/pkgconfig:"
                             "/usr/share/pkgconfig",
    }


def west(*arguments, **options):
    call(VENV / "bin/west", *arguments, env=environment(), **options)


def setup(args):
    version = sdk_version()
    HOME.mkdir(parents=True, exist_ok=True)
    STAMP.unlink(missing_ok=True)
    install_packages()

    if not (VENV / "bin/west").exists():
        call("python3", "-m", "venv", VENV)
        call(VENV / "bin/pip", "install", "-q", "west")
    if not (SDK / ".west").exists():
        shutil.rmtree(SDK, ignore_errors=True)
        call(VENV / "bin/west", "init", "-m", "https://github.com/nrfconnect/sdk-nrf",
             "--mr", version, "-o=--depth=1", SDK)
    else:
        call("git", "-C", SDK / "nrf", "fetch", "--depth=1", "origin", "tag", version)
        call("git", "-C", SDK / "nrf", "checkout", "-q", version)
    only = ",".join(["-.*", *(f"+{project}" for project in SDK_PROJECTS)])
    west("config", "manifest.project-filter", "--", only, cwd=SDK)
    west("config", "manifest.group-filter", "--", "+babblesim", cwd=SDK)
    west("update", "--narrow", "-o=--depth=1", cwd=SDK)
    call(VENV / "bin/pip", "install", "-q", "-r", SDK / "zephyr/scripts/requirements-base.txt")
    build_babblesim()

    for folder in HOME.glob("build*"):
        if folder.is_dir():
            shutil.rmtree(folder)
    STAMP.write_text(wanted())
    print("The simulator is set up.")


def check_setup():
    if not STAMP.exists() or STAMP.read_text() != wanted():
        sys.exit("The simulator is not set up for this version, run tools/sim.py setup")


def lock(name, flags=0):
    import fcntl  # Linux only

    file = os.open(HOME / f"{name}.lock", os.O_CREAT | os.O_RDWR)
    fcntl.flock(file, fcntl.LOCK_EX | flags)
    return file


def claim(badge):
    """Two simulators would ruin the storage they share. Held until the program ends."""
    import fcntl

    try:
        os.set_inheritable(lock(badge, fcntl.LOCK_NB), True)
    except BlockingIOError:
        sys.exit(f"The badge {badge} is in use, end the other simulation first")


def build(name, board):
    folder = HOME / f"build-{name}"
    log = HOME / f"build-{name}.log"
    building = lock("build")
    if not (folder / "build.ninja").exists():
        # a failed configuration leaves wrong answers in the cache
        shutil.rmtree(folder, ignore_errors=True)
    print("Building, see", log, flush=True)
    with open(log, "w") as out:
        try:
            west("build", "--no-sysbuild", "-b", board, "-d", folder, APP,
                 "--", f"-DBOARD_ROOT={APP}", "-DEXTRA_CONF_FILE=sim.conf",
                 *(["-DNATIVE_TARGET_HOST=x86_64"] if ARM else []),
                 cwd=APP, stdout=out, stderr=out)
        except subprocess.CalledProcessError:
            out.flush()
            sys.exit("".join(log.read_text().splitlines(keepends=True)[-40:]) + "The build failed")
    os.close(building)
    return folder / "zephyr/zephyr.exe"


def adapter_ready(name):
    """False while Linux does not have it or still loads its firmware"""
    import fcntl

    # struct hci_dev_info of Linux, with its flags at 16
    info = bytearray(struct.pack("H98x", int(name.removeprefix("hci"))))
    with socket.socket(socket.AF_BLUETOOTH, socket.SOCK_RAW, socket.BTPROTO_HCI) as hci:
        try:
            fcntl.ioctl(hci, 0x800448D3, info)  # HCIGETDEVINFO
        except OSError:
            return False
    return not info[16] & 1 << 1  # HCI_INIT


def wait_for_adapter(name):
    if not Path("/sys/class/bluetooth", name).exists():
        # WSL does not load it by itself
        as_root("modprobe", "btusb")
    for _ in range(20):
        # also gives it time to start with the firmware
        time.sleep(0.5)
        if adapter_ready(name):
            return
    sys.exit(f"Linux has no Bluetooth adapter {name}, see docs/SIMULATOR.md")


def run_with_adapter(args):
    """One badge, which reaches whatever the adapter does"""
    claim(args.bluetooth)
    command = [build("adapter", ADAPTER_BOARD)]
    wait_for_adapter(args.bluetooth)
    if ARM:
        # Linux ignores the capabilities of emulated programs
        emulator = HOME / "qemu-i386"
        emulator.unlink(missing_ok=True)
        shutil.copy(shutil.which("qemu-i386"), emulator)
        command.insert(0, emulator)
    if os.geteuid() != 0:
        as_root("setcap", "cap_net_admin+ep", command[0])
    command += [f"--flash={HOME / args.bluetooth}.bin", f"--bt-dev={args.bluetooth}",
                "--seed-random"]
    if args.script:
        command.append(f"--script={args.script[0]}")
    while subprocess.run(command).returncode == RESTART:
        pass


def start(command, **options):
    return subprocess.Popen([str(part) for part in command], stdin=subprocess.DEVNULL, **options)


def watch(number, badge, label, ended):
    for line in badge.stdout:
        # BabbleSim puts the device and its time in front
        print(label + re.sub(r"^d_\d+: (@[\d:.]+ +)?", "", line.rstrip("\n")), flush=True)
    ended.put((number, badge.wait()))


def simulate(program, badges, scripts):
    """Runs all badges until they are off. True if one wants to restart."""
    simulation = f"cool-s-{os.getpid()}"
    count = len(badges)
    ended = queue.Queue()
    devices = [
        # the radio waves
        start(["./bs_2G4_phy_v1", f"-s={simulation}", f"-D={count + 1}", "-nodump",
               "-argschannel", f"-at={ATTENUATION}"], cwd=BABBLESIM / "bin"),
        # keeps it from running faster than the real time
        start([BABBLESIM / "bin/bs_device_handbrake", f"-s={simulation}", f"-d={count}",
               f"-pp={REAL_TIME_STEP}"]),
    ]
    try:
        for i, (badge, script) in enumerate(zip(badges, scripts)):
            command = [program, f"-s={simulation}", f"-d={i}", "-disconnect_on_exit=1",
                       f"-rs={random.getrandbits(31)}", f"-flash={HOME / badge}.bin",
                       f"-number={i + 1}"]
            if script:
                command.append(f"-script={script}")
            devices.append(start(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                 text=True, errors="replace"))
            label = f"{i + 1}: " if count > 1 else ""
            threading.Thread(target=watch, args=(i + 1, devices[-1], label, ended),
                             daemon=True).start()
        for left in reversed(range(count)):
            number, code = ended.get()
            if code == RESTART:
                print(f"Badge {number} restarts" + (", with all others" if left else ""))
                return True
        return False
    finally:
        # the badges first, they would complain about the missing radio
        for device in reversed(devices):
            device.kill()
        for device in devices:
            device.wait()
        import pwd  # Linux only

        user = pwd.getpwuid(os.geteuid()).pw_name
        shutil.rmtree(f"/tmp/bs_{user}/{simulation}", ignore_errors=True)


def run_simulation(args):
    scripts = args.script or [None]
    # the last script is for the remaining badges
    scripts += scripts[-1:] * (args.badges - len(scripts))
    badges = [f"rev{args.rev}-{i + 1}" for i in range(len(scripts))]
    for badge in badges:
        claim(badge)
    program = build(f"rev{args.rev}", BOARDS[args.rev])
    # badges run by turns, and waking up another core takes longer than that
    os.sched_setaffinity(0, {random.choice(list(os.sched_getaffinity(0)))})
    while simulate(program, badges, scripts):
        pass


def run(args):
    check_setup()
    # as with Ctrl+C, for example when the terminal is closed
    for number in (signal.SIGTERM, signal.SIGHUP):
        signal.signal(number, signal.default_int_handler)
    if "SSH_CONNECTION" in os.environ:
        # XQuartz has no OpenGL for programs in the virtual machine
        os.environ["SDL_FRAMEBUFFER_ACCELERATION"] = "0"
    if args.bluetooth:
        run_with_adapter(args)
    else:
        run_simulation(args)


def remove(args):
    shutil.rmtree(HOME)


# ---- Windows ----

def linux_path(path):
    path = PureWindowsPath(Path(path).resolve())
    if not re.fullmatch("[A-Za-z]:", path.drive):
        sys.exit(f"{path} is not on a drive that WSL can reach")
    return "/".join(["/mnt", path.drive[0].lower(), *path.parts[1:]])


def wsl(*arguments, **options):
    return subprocess.run(["wsl.exe", *arguments], env={**os.environ, "WSL_UTF8": "1"}, **options)


def distro_exists():
    names = wsl("--list", "--quiet", capture_output=True, text=True).stdout
    return DISTRO in names.split()


def in_distro(*arguments):
    # as root, there is nobody else in there
    script = linux_path(__file__)
    sys.exit(wsl("-d", DISTRO, "-u", "root", "--", "python3", script, *arguments).returncode)


# WSL's kernel does not look into distributions and cannot decompress the files
SHARE_FIRMWARE = f"""set -e
path=/sys/module/firmware_class/parameters/path
if [ -z "$(cat $path)" ]; then
    dpkg -s {ADAPTER_FIRMWARE} zstd > /dev/null 2>&1 || {{
        apt-get update -q
        apt-get install -q -y --no-install-recommends {ADAPTER_FIRMWARE} zstd
    }} < /dev/null
    mkdir -p /mnt/wsl/{DISTRO}/rtl_bt
    zstd -dqf --output-dir-flat /mnt/wsl/{DISTRO}/rtl_bt /usr/lib/firmware/rtl_bt/*.zst
    printf /mnt/wsl/{DISTRO} > $path
fi
modprobe btusb
"""


def attach_adapters():
    """Hands WSL the Bluetooth adapters that are shared with usbipd"""
    # terminals from before its installation do not find it
    usbipd = shutil.which("usbipd") or Path(os.environ["ProgramFiles"], "usbipd-win/usbipd.exe")
    if not Path(usbipd).exists():
        return
    state = subprocess.run([usbipd, "state"], check=True, capture_output=True, encoding="utf-8")
    for device in json.loads(state.stdout)["Devices"]:
        if (device["BusId"] and device["PersistedGuid"] and not device["ClientIPAddress"]
                and "Bluetooth" in device["Description"]):
            # it also only attaches to a running distribution
            wsl("-d", DISTRO, "-u", "root", "--", "sh", input=SHARE_FIRMWARE.encode())
            subprocess.run([usbipd, "attach", "--wsl", DISTRO, "--busid", device["BusId"]])


def main_windows(args):
    if args.command == "remove":
        sys.exit(wsl("--unregister", DISTRO).returncode)
    if not distro_exists():
        if args.command != "setup":
            sys.exit("The simulator is not set up, run tools/sim.py setup")
        print(f"Creating the WSL distribution {DISTRO}", flush=True)
        if wsl("--install", WSL_IMAGE, "--name", DISTRO, "--no-launch").returncode:
            sys.exit("WSL could not create it, an old WSL needs 'wsl --update'")
    if args.command == "setup":
        in_distro("setup")
    arguments = ["run", "--rev", str(args.rev), "--badges", str(args.badges)]
    if args.bluetooth:
        arguments += ["--bluetooth", args.bluetooth]
        attach_adapters()
    in_distro(*arguments, *map(linux_path, args.script))


# ---- macOS ----

def lima(*arguments, **options):
    return subprocess.run(["limactl", *arguments], check=True, **options)


def virtual_machine():
    """Its state, or None"""
    machines = lima("list", "--json", capture_output=True, text=True).stdout
    for machine in map(json.loads, machines.splitlines()):
        if machine["name"] == DISTRO:
            return machine
    return None


def in_machine(command, stdin=subprocess.DEVNULL):
    lima("shell", "--workdir", "/", DISTRO, "sh", "-c", command, stdin=stdin)


def send(script, copy):
    """The machine can keep showing the old content of files in shared folders"""
    folder = shlex.quote(copy.parent.as_posix())
    with open(script, "rb") as file:
        in_machine(f"mkdir -p {folder} && cat > {folder}/new && "
                   f"mv {folder}/new {shlex.quote(copy.as_posix())}", stdin=file)


def start_machine():
    machine = virtual_machine()
    if machine["status"] != "Running":
        lima("start", "--tty=false", DISTRO)
    return machine


def bluetooth_ids():
    """Vendor and product of the Bluetooth adapters in the USB ports of the Mac"""
    interfaces = subprocess.run(["ioreg", "-a", "-r", "-d1", "-c", "IOUSBHostInterface"],
                                check=True, capture_output=True).stdout
    for interface in plistlib.loads(interfaces) if interfaces else []:
        kind = [interface.get(f"bInterface{part}") for part in ("Class", "SubClass", "Protocol")]
        # older Macs have their own there, which is from Apple
        if kind == [0xe0, 1, 1] and interface["idVendor"] != 0x05ac:
            yield f"{interface['idVendor']:04x}", f"{interface['idProduct']:04x}"


def attach_adapters_mac():
    """Hands the machine all Bluetooth adapters except the one of the Mac"""
    usb = subprocess.run(["limactl", "usb", "list", "--json"], capture_output=True, text=True)
    if usb.returncode:
        sys.exit(f"{usb.stderr}Bluetooth adapters need Lima 2.4 or newer")
    machine = virtual_machine()
    if not machine["config"].get("usb", {}).get("enabled"):
        if machine["status"] == "Running":
            lima("stop", DISTRO)
        lima("edit", "--tty=false", "--set=.usb.enabled = true", DISTRO)
    start_machine()
    in_machine(f"dpkg -s {ADAPTER_FIRMWARE} > /dev/null 2>&1 || {{ sudo apt-get update -q && "
               f"sudo apt-get install -q -y --no-install-recommends {ADAPTER_FIRMWARE}; }}")
    adapters = set(bluetooth_ids())
    for device in map(json.loads, usb.stdout.splitlines()):
        if not device["attachedTo"] and (device["vendorID"], device["productID"]) in adapters:
            lima("usb", "attach", DISTRO, device["busid"])


def run_in_machine(*arguments, scripts=()):
    machine = start_machine()
    # the same for the firmware
    in_machine("echo 3 | sudo tee /proc/sys/vm/drop_caches > /dev/null")
    folder = PurePosixPath(f"/tmp/cool-s-{os.getpid()}")
    copies = {script: folder / str(i) / script.name for i, script in enumerate(scripts)}
    changed = {script: script.stat().st_mtime for script in scripts}
    for script, copy in copies.items():
        send(script, copy)
    # Lima's own connection would keep the display it was started with
    session = subprocess.Popen([
        "ssh", "-F", Path(machine["dir"], "ssh.config"), "-o", "ControlPath=none", "-q", "-Y",
        "-tt", f"lima-{DISTRO}",
        shlex.join(["python3", *map(str, [Path(__file__).resolve(), *arguments,
                                          *(copies[script] for script in scripts)])])])
    while session.poll() is None:
        time.sleep(0.2)
        for script, copy in copies.items():
            try:
                now = script.stat().st_mtime
                if now != changed[script]:
                    send(script, copy)
                    changed[script] = now
            except FileNotFoundError:
                # an editor is replacing it
                pass
    in_machine(f"rm -rf {folder}")
    sys.exit(session.returncode)


def main_mac(args):
    if not shutil.which("limactl"):
        sys.exit("Install Lima first, 'brew install lima'")
    if args.command == "remove":
        lima("delete", "--force", DISTRO)
        return
    if not virtual_machine():
        if args.command != "setup":
            sys.exit("The simulator is not set up, run tools/sim.py setup")
        print(f"Creating the virtual machine {DISTRO}", flush=True)
        # the repository gets the same path in there
        lima("create", "--tty=false", f"--name={DISTRO}", "--containerd=none",
             "--mount-only", str(REPO), LIMA_IMAGE)
    if args.command == "setup":
        run_in_machine("setup")
    if not os.environ.get("DISPLAY"):
        sys.exit("Install XQuartz first, 'brew install --cask xquartz', then log out and in again")
    arguments = ["run", "--rev", args.rev, "--badges", args.badges]
    if args.bluetooth:
        arguments += ["--bluetooth", args.bluetooth]
        attach_adapters_mac()
    run_in_machine(*arguments, scripts=args.script)


def main():
    parser = argparse.ArgumentParser(description="Simulator of the badge")
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("setup", help="install or update everything it needs")
    commands.add_parser("remove", help="delete all of that again, with the simulated badges")
    options = commands.add_parser("run", help="build and start it")
    options.add_argument("script", nargs="*", type=Path,
                         help="Python or Lua script to run, again whenever it changes. "
                         "With several, each one gets a badge.")
    options.add_argument("--badges", type=int, default=1, metavar="N",
                         help="number of badges, further ones run the last script too")
    options.add_argument("--rev", type=int, choices=BOARDS, default=2,
                         help="revision of the badges, default 2")
    options.add_argument("--bluetooth", metavar="hciN", help="one badge with this Bluetooth "
                         "adapter, otherwise badges only reach each other")
    args = parser.parse_args()
    if args.command == "run" and not re.fullmatch(r"hci\d+", args.bluetooth or "hci0"):
        parser.error("adapters are called hci0, hci1 and so on")
    if args.command != "remove" and not all(
            (APP / "modules" / module).is_file()
            for module in ("micropython/py/py.cmake", "lua_zephyr/lua/lua.h")):
        sys.exit("Fetch the submodules of cool-s-firmware first, see \"Development\" in README.md")
    if args.command == "run":
        for script in args.script:
            if not script.is_file():
                sys.exit(f"{script} does not exist")
        if args.bluetooth and max(args.badges, len(args.script)) > 1:
            sys.exit("Only one badge can use a Bluetooth adapter")
    if sys.platform == "win32":
        main_windows(args)
    elif sys.platform == "darwin":
        main_mac(args)
    else:
        {"setup": setup, "remove": remove, "run": run}[args.command](args)


if __name__ == "__main__":
    try:
        main()
    except subprocess.CalledProcessError as error:
        sys.exit(f"{error.cmd[0]} failed with {error.returncode}")
    except KeyboardInterrupt:
        pass
