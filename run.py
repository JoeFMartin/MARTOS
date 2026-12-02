"""Starts MartinOS in QEMU:  py run.py [window] [fresh] [stick] [disk N] [extra QEMU options]

The machine's disk is disk.img, beside this file: it is yours, and what you make on it
stays. It is made from the built image the first time; after that, when the system has
been built again, the disk is brought up to the build before the machine starts: the
system's own files and modules are replaced and everything else on the disk is kept
(build.py, update_disk, says exactly what). A record of the system's that you changed
stays as you changed it, unless the new version changes it too: then you are asked
first. A disk whose system or whose storage is newer than the build is left alone.

Before the disk is changed a copy of it as it was is left in backups, named for why
and when: the three newest made for each reason are kept. "py run.py fresh" starts over
with a new disk (the old one goes to backups too). The disk is 128 megabytes unless it
is told to be bigger: "py run.py disk 1024" makes it 1024 megabytes, keeping what is on
it (a copy goes to backups first). A disk is never made smaller.

The system fills this computer's main screen, at the screen's own resolution: QEMU's
keys Ctrl+Alt+F leave and enter full screen, and Ctrl+Alt+G gives the mouse back.
"py run.py window" starts it in a window of 1280 by 800 instead. The machine runs on
this computer's processor itself where the computer allows it (on Windows, the Windows
Hypervisor Platform must be switched on), and is much slower where it does not.

The folder share, beside this file, is in the machine as a USB stick, for bringing
modules in (spec section 11): what is in it when QEMU starts is what the stick holds,
and it is only read. A file share.img there instead, the image of a stick, is one the
system can write to as well, which BACKUP needs: "py run.py stick" makes share.img from
what the folder holds, if there is none yet. While share.img is there it is the stick,
and the folder is not looked at; move it away to have the folder back."""

import pathlib
import re
import shutil
import subprocess
import sys
import time

from build import BUILD, IMAGE, ROOT, grow_disk, stick_image, tool, update_disk

SERIAL_LOG = BUILD / "serial.log"
DISK = ROOT / "disk.img"  # the machine's disk, which builds leave alone
BUILT = ROOT / "disk.built"  # which build that disk's system is from
BACKUPS = ROOT / "backups"
COPIES = 3  # how many copies of the disk as it was are kept, of those made for one reason


def keep_copy(disk, why, folder=None):
    """Copies the disk into backups before it is changed, named for why and when:
    disk-before-update-20240305-140709.img. Only the newest few made for that reason
    are kept; a file there under any other kind of name is never touched. Returns the copy."""
    folder = folder or BACKUPS
    folder.mkdir(exist_ok=True)
    copy = folder / f"disk-before-{why}-{time.strftime('%Y%m%d-%H%M%S')}.img"
    shutil.copyfile(disk, copy)
    dated = sorted(path for path in folder.iterdir() if re.fullmatch(rf"disk-before-{why}-\d{{8}}-\d{{6}}\.img", path.name))
    for old in dated[:-COPIES]:
        old.unlink()
    return copy


def agreed(changed):
    """Asks whether records of the system's that were changed on the disk, and that the
    build changes too, are to be replaced: each is a file and an identifier."""
    print("These records of the system's were changed on this disk, and this version changes them too:")
    print("  " + ", ".join(f"{name} {identifier}" for name, identifier in changed))
    if not sys.stdin.isatty():
        print("Start it where you can answer, to say whether this version's are to replace them.")
        return False
    return input("Replace them with this version's? Yours stay in the copy in backups. (y/n) ").strip().lower().startswith("y")


def own_disk(fresh):
    """Returns the machine's disk, up to date with the build: made from the built image
    if there is none yet or a fresh one is asked for, and else brought up to the build
    if the system has been built since. The disk as it was is copied to backups first."""
    build = (BUILD / "update" / "built").read_text() if (BUILD / "update" / "built").exists() else ""
    if not build:
        sys.exit("Nothing is built yet: py build.py")
    copy = None
    if DISK.exists() and (fresh or not BUILT.exists() or BUILT.read_text() != build):
        copy = keep_copy(DISK, "fresh" if fresh else "update")
    if fresh or not DISK.exists():
        shutil.copyfile(IMAGE, DISK)
        print("A new disk: disk.img")
    elif not BUILT.exists() or BUILT.read_text() != build:
        why, told = update_disk(DISK, agreed)
        if why:
            sys.exit(f"The disk could not be brought up to the build: {why}\nThe disk as it was is {copy.relative_to(ROOT)}")
        print("The disk's system is brought up to the build; what you made on it is kept")
        print("\n".join(told), end="\n" if told else "")
    BUILT.write_text(build)
    return DISK


def screen_size():
    """Returns the width and height of this computer's main screen, in its own pixels."""
    import ctypes

    ctypes.windll.user32.SetProcessDPIAware()
    return ctypes.windll.user32.GetSystemMetrics(0), ctypes.windll.user32.GetSystemMetrics(1)


def command(*extra, image=IMAGE, stick=None, screen=(1280, 800), fast=False):
    """Returns the QEMU command line that starts a disk image, with a USB stick. The
    stick is a folder, of which QEMU makes a FAT volume to be read only, or the image of
    a stick, which can be written; if none is given, the image share.img beside this
    file if there is one, and else the folder share. With fast, QEMU has this computer's
    processor run the machine's code itself where it can, which is many times quicker
    than working each instruction out: by the Windows hypervisor, KVM on Linux or the
    Hypervisor framework on a Mac. QEMU takes the first that works; working each
    instruction out, the last, always does."""
    stick = stick or (ROOT / "share.img" if (ROOT / "share.img").is_file() else ROOT / "share")
    if not stick.is_file():
        stick.mkdir(exist_ok=True)
    # Named as a block device of its own, the stick's contents outlive the stick: it can
    # be pulled out and plugged in again while the machine runs (device_del and device_add
    # stick, in QEMU's monitor).
    held = f"driver=file,filename={stick}" if stick.is_file() else f"driver=vvfat,read-only=on,dir={stick}"
    qemu = pathlib.Path(tool("qemu-system-x86_64"))
    firmware = qemu.parent / "share" / "edk2-x86_64-code.fd"  # UEFI, shipped with QEMU
    return [
        qemu,
        *("-machine", "q35"),
        *("-m", "512M"),
        *("-smp", "2"),
        *("-drive", f"if=pflash,format=raw,readonly=on,file={firmware}"),
        *("-drive", f"if=none,id=disk,format=raw,file={image}"),
        *("-device", "nvme,drive=disk,serial=martinos"),
        # The machine's screen says which resolution it prefers, and the firmware and the
        # boot loader start the system at that.
        *("-vga", "none"),
        *("-device", f"VGA,xres={screen[0]},yres={screen[1]},vgamem_mb=64"),
        *("-device", "qemu-xhci"),
        *("-device", "usb-kbd"),
        *("-device", "usb-mouse"),
        *("-blockdev", f"node-name=stick,{held}"),
        *("-device", "usb-storage,drive=stick,id=stick"),
        *("-device", "intel-iommu"),  # so that devices can be confined to their drivers' memory
        # The serial port's text goes to this terminal and to the log file.
        *("-chardev", f"stdio,id=serial,logfile={SERIAL_LOG}"),
        *("-serial", "chardev:serial"),
        *(["-accel", {"win32": "whpx", "linux": "kvm", "darwin": "hvf"}.get(sys.platform, "tcg"), "-accel", "tcg"] if fast else []),
        # Run so, QEMU cannot always restart the machine itself: it ends instead, and
        # whoever started it starts it again (see started).
        *(["-no-reboot"] if fast else []),
        *extra,
    ]


def start(line, **how):
    """Starts QEMU and returns it running. The machine's serial port reads this
    program's standard input. Given none at all, QEMU asks for it again and again without
    rest, which keeps one of this computer's processors busy for nothing while the
    system itself is at rest: so where there is no terminal to read, QEMU is given a
    pipe that stays open and that nothing is ever written to."""
    waits = sys.stdin is not None and sys.stdin.isatty()
    return subprocess.Popen(line, stdin=None if waits else subprocess.PIPE, **how)


def started(line):
    """Runs the machine until it is turned off: when the system restarts itself, which
    it says last of all on the serial port, QEMU is started again. Returns how QEMU ended."""
    while True:
        code = start(line).wait()
        said = SERIAL_LOG.read_text(errors="replace").split() if SERIAL_LOG.exists() else []
        if code != 0 or said[-2:] != ["MartinOS", "restarting"]:
            return code


if __name__ == "__main__":
    words = sys.argv[1:]
    megabytes = 0
    if "disk" in words:
        at = words.index("disk")
        if at + 1 == len(words) or not words[at + 1].isdigit():
            sys.exit("Say how many megabytes: py run.py disk 1024")
        megabytes = int(words[at + 1])
        del words[at : at + 2]
    asked = [word for word in words if word in ("window", "fresh", "stick")]
    extra = [word for word in words if word not in asked]
    disk = own_disk("fresh" in asked)
    if megabytes * 1024 * 1024 > disk.stat().st_size:
        keep_copy(disk, "bigger")
        why = grow_disk(disk, megabytes)
        if why:
            sys.exit(f"The disk could not be made bigger: {why}")
        print(f"The disk is now {megabytes} megabytes; what was on it is kept")
    if "stick" in asked and not (ROOT / "share.img").exists():
        (ROOT / "share").mkdir(exist_ok=True)
        (ROOT / "share.img").write_bytes(stick_image(ROOT / "share"))
        print("A stick that can be written to: share.img, holding what the folder share holds")
    if "window" in asked:
        sys.exit(started(command(*extra, image=disk, fast=True)))
    # QEMU's other kind of window (GTK) shows a full screen a few rows too low, which
    # hides the input line; this kind shows it pixel for pixel.
    sys.exit(started(command("-display", "sdl", "-full-screen", *extra, image=disk, screen=screen_size(), fast=True)))
