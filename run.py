"""Starts the built disk image in QEMU:  py run.py [extra QEMU options]"""

import pathlib
import subprocess
import sys

from build import BUILD, IMAGE, tool

SERIAL_LOG = BUILD / "serial.log"


def command(*extra, image=IMAGE):
    """Returns the QEMU command line that starts a disk image."""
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
        *("-device", "intel-iommu"),  # so that devices can be confined to their drivers' memory
        # The serial port's text goes to this terminal and to the log file.
        *("-chardev", f"stdio,id=serial,logfile={SERIAL_LOG}"),
        *("-serial", "chardev:serial"),
        *extra,
    ]


if __name__ == "__main__":
    sys.exit(subprocess.run(command(*sys.argv[1:])).returncode)
