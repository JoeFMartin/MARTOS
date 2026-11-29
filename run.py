"""Starts the built disk image in QEMU:  py run.py [extra QEMU options]"""

import pathlib
import subprocess
import sys

from build import BUILD, IMAGE, tool

qemu = pathlib.Path(tool("qemu-system-x86_64"))
firmware = qemu.parent / "share" / "edk2-x86_64-code.fd"  # UEFI, shipped with QEMU
sys.exit(
    subprocess.run(
        [
            qemu,
            *("-machine", "q35"),
            *("-m", "256M"),
            *("-drive", f"if=pflash,format=raw,readonly=on,file={firmware}"),
            *("-drive", f"if=none,id=disk,format=raw,file={IMAGE}"),
            *("-device", "nvme,drive=disk,serial=martinos"),
            # The serial port's text goes to this terminal and to build/serial.log.
            *("-chardev", f"stdio,id=serial,logfile={BUILD / 'serial.log'}"),
            *("-serial", "chardev:serial"),
            *sys.argv[1:],
        ]
    ).returncode
)
