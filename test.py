"""Tests MartinOS:  py test.py

First each module alone: every file in tests/<module>/ is run through that module on
this computer, with a stand-in for the core (tools/standin.c) and a copy of the built disk.
Then the whole system: the built image is started in QEMU without a window, and the
serial port must say each line of tests/system.txt, in order."""

import shutil
import subprocess
import sys
import time

from build import BUILD, IMAGE, ROOT
from run import SERIAL_LOG, command

SECONDS = 60  # how long the system gets to say everything

failed = False
for test in sorted((ROOT / "tests").glob("*/*.txt")):
    disk = BUILD / "test.img"
    shutil.copyfile(IMAGE, disk)
    program = BUILD / "host" / f"{test.parent.name}.exe"
    result = subprocess.run([program, test, disk], capture_output=True, text=True)
    print(f"{test.relative_to(ROOT)}: {result.stdout.strip() or 'stopped early'}")
    if result.returncode != 0:
        print(result.stderr)
        failed = True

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
print(f"tests/system.txt: the system said all {len(expected)} expected lines")
sys.exit(1 if failed else 0)
