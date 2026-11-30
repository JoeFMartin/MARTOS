"""Starts the built disk image in QEMU:  py run.py [extra QEMU options]

The folder share, beside this file, is in the machine as a USB stick, for bringing
modules in (spec section 11): what is in it when QEMU starts is what the stick holds,
and it is only read. A file share.img there instead, the image of a stick, is one the
system can write to as well."""

import pathlib
import subprocess
import sys

from build import BUILD, IMAGE, ROOT, tool

SERIAL_LOG = BUILD / "serial.log"


def command(*extra, image=IMAGE, stick=None):
    """Returns the QEMU command line that starts a disk image, with a USB stick. The
    stick is a folder, of which QEMU makes a FAT volume to be read only, or the image of
    a stick, which can be written; if none is given, the image share.img beside this
    file if there is one, and else the folder share."""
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
        *("-m", "256M"),
        *("-smp", "2"),
        *("-drive", f"if=pflash,format=raw,readonly=on,file={firmware}"),
        *("-drive", f"if=none,id=disk,format=raw,file={image}"),
        *("-device", "nvme,drive=disk,serial=martinos"),
        *("-device", "qemu-xhci"),
        *("-device", "usb-kbd"),
        *("-device", "usb-mouse"),
        *("-blockdev", f"node-name=stick,{held}"),
        *("-device", "usb-storage,drive=stick,id=stick"),
        *("-device", "intel-iommu"),  # so that devices can be confined to their drivers' memory
        # The serial port's text goes to this terminal and to the log file.
        *("-chardev", f"stdio,id=serial,logfile={SERIAL_LOG}"),
        *("-serial", "chardev:serial"),
        *extra,
    ]


if __name__ == "__main__":
    sys.exit(subprocess.run(command(*sys.argv[1:])).returncode)
