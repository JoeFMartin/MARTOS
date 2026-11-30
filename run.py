"""Starts the built disk image in QEMU:  py run.py [extra QEMU options]

The folder share, beside this file, is in the machine as a USB stick, for bringing
modules in (spec section 11): what is in it when QEMU starts is what the stick holds."""

import pathlib
import subprocess
import sys

from build import BUILD, IMAGE, ROOT, tool

SERIAL_LOG = BUILD / "serial.log"


def command(*extra, image=IMAGE, stick=ROOT / "share"):
    """Returns the QEMU command line that starts a disk image, with the folder stick
    as a USB stick: QEMU makes a FAT volume of what the folder holds, to be read only."""
    stick.mkdir(exist_ok=True)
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
        *("-drive", f"if=none,id=stick,format=raw,read-only=on,file=fat:{stick}"),
        *("-device", "usb-storage,drive=stick"),
        *("-device", "intel-iommu"),  # so that devices can be confined to their drivers' memory
        # The serial port's text goes to this terminal and to the log file.
        *("-chardev", f"stdio,id=serial,logfile={SERIAL_LOG}"),
        *("-serial", "chardev:serial"),
        *extra,
    ]


if __name__ == "__main__":
    sys.exit(subprocess.run(command(*sys.argv[1:])).returncode)
