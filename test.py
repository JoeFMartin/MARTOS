"""Tests the whole system: starts the built image in QEMU without a window and checks
that the serial port says each line of tests/system.txt, in order:  py test.py"""

import subprocess
import sys
import time

from build import ROOT
from run import SERIAL_LOG, command

SECONDS = 60  # how long the system gets to say everything

expected = (ROOT / "tests" / "system.txt").read_text().splitlines()
SERIAL_LOG.unlink(missing_ok=True)
qemu = subprocess.Popen(
    command("-display", "none"), stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL
)
deadline = time.time() + SECONDS
missing = expected
while missing and time.time() < deadline and qemu.poll() is None:
    time.sleep(0.25)
    said = SERIAL_LOG.read_text(errors="replace").splitlines() if SERIAL_LOG.exists() else []
    missing = list(expected)
    for line in said:
        if missing and line.endswith(missing[0]):
            del missing[0]
qemu.kill()
if missing:
    sys.exit(f"FAILED: the system never said: {missing[0]}\nSee {SERIAL_LOG}")
print(f"Passed: the system said all {len(expected)} expected lines")
