"""Tests MartinOS:  py test.py

First each module alone: every file in tests/<module>/ is run through that module on
this computer, with a stand-in for the core (tools/standin.c) and a copy of the built disk.
A line "restart" in such a file starts the module afresh, with the disk as it was left;
"restart" and another module's name carries on with that module instead.

Then the whole system, from tests/system.txt: a copy of the built image is started in
QEMU without a window. The serial port must say each of the file's first lines, in
order. Each line starting "type " is then typed at the terminal, with Enter after it.
The last lines typed shut the system down, so QEMU must end by itself. The rest of the
file is a test for the storage engine, run on the disk QEMU leaves behind, to see that
what was typed took effect and was all written before the power went."""

import json
import re
import shutil
import socket
import subprocess
import sys
import time

from build import BUILD, IMAGE, ROOT
from run import SERIAL_LOG, command

SECONDS = 60  # how long the system gets to say everything
PORT = 45454  # where QEMU listens for the test's commands

# How to type each character: the name QEMU gives its key, and whether shift is held.
KEYS = {" ": "spc", ".": "dot", "-": "minus", "=": "equal", ",": "comma", "/": "slash", ";": "semicolon"}
SHIFTED = {">": "dot", "<": "comma", "_": "minus", "+": "equal", "?": "slash", ":": "semicolon", '"': "apostrophe"}


def press(qemu, character):
    names = ["shift", SHIFTED[character]] if character in SHIFTED else [KEYS.get(character, character.lower())]
    if character.isupper():
        names.insert(0, "shift")
    keys = [{"type": "qcode", "data": name} for name in names]
    qemu.write(json.dumps({"execute": "send-key", "arguments": {"keys": keys}}) + "\n")
    qemu.flush()
    time.sleep(0.15)


failed = False
for test in sorted((ROOT / "tests").glob("*/*.txt")):
    disk = BUILD / "test.img"
    shutil.copyfile(IMAGE, disk)
    # Split at the restart lines: the parts, with a module's name or None between them.
    parts = re.split(r"\nrestart(?: (\w+))?\n", test.read_text())
    for part, module in zip(parts[::2], [None, *parts[1::2]]):
        program = BUILD / "host" / f"{module or test.parent.name}.exe"
        script = BUILD / "test-part.txt"
        script.write_text(part + "\n")
        result = subprocess.run([program, script, disk], capture_output=True, text=True)
        print(f"{test.relative_to(ROOT)}: {result.stdout.strip() or 'stopped early'}")
        if result.returncode != 0:
            print(result.stderr)
            failed = True

lines = (ROOT / "tests" / "system.txt").read_text().splitlines()
typed = [line[5:] for line in lines if line.startswith("type ")]
check = [line for line in lines if line[:1] in ("=", ">", "<")]
expected = [line for line in lines if line and not line.startswith("type ") and line not in check]

disk = BUILD / "system.img"
shutil.copyfile(IMAGE, disk)
SERIAL_LOG.unlink(missing_ok=True)
qemu = subprocess.Popen(
    command("-display", "none", "-qmp", f"tcp:127.0.0.1:{PORT},server,nowait", image=disk),
    stdin=subprocess.DEVNULL,
    stdout=subprocess.DEVNULL,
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
if not missing:
    with socket.create_connection(("127.0.0.1", PORT), timeout=10) as connection:
        monitor = connection.makefile("rw")
        monitor.write('{"execute": "qmp_capabilities"}\n')
        monitor.flush()
        time.sleep(1)
        for line in typed:
            for character in line:
                press(monitor, character)
            press(monitor, "ret")
            time.sleep(1)
    try:
        qemu.wait(timeout=20)
    except subprocess.TimeoutExpired:
        qemu.kill()
        sys.exit(f"FAILED: the system did not shut itself down\nSee {SERIAL_LOG}")
else:
    qemu.kill()
    sys.exit(f"FAILED: the system never said: {missing[0]}\nSee {SERIAL_LOG}")
print(f"tests/system.txt: the system said all {len(expected)} expected lines")
if check:
    script = BUILD / "system-check.txt"
    script.write_text("\n".join(check) + "\n")
    result = subprocess.run([BUILD / "host" / "storage.exe", script, disk], capture_output=True, text=True)
    print(f"tests/system.txt: after typing {len(typed)} lines: {result.stdout.strip() or 'stopped early'}")
    if result.returncode != 0:
        print(result.stderr)
        failed = True
sys.exit(1 if failed else 0)
