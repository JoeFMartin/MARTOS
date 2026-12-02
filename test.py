"""Tests MartinOS:  py test.py     (py test.py system  runs only the whole-system test)

First each module alone: every file in tests/<module>/ is run through that module on
this computer, with a stand-in for the core (tools/standin.c) and a copy of the built disk.
A line "restart" in such a file starts the module afresh, with the disk as it was left;
"restart" and another module's name carries on with that module instead. A line "grow"
and a number, at the start of such a part, first makes the disk that many megabytes.

Then a disk that has been used is brought up to a later build, which tests/update.py
makes up, to see that what is the user's stays and what is the system's is replaced.

Then every module again, as the system's own compiler builds it: the compiler module,
run the same way, compiles each module from the source on the built disk, and the
module's tests are run on the result.

Then the whole system, from tests/system.txt: a copy of the built image is started in
QEMU without a window. The serial port must say each of the file's first lines, in
order. Each line starting "type " is then typed at the terminal, with Enter after it,
and a line "wait" and a number waits that many seconds. The machine has a USB stick,
which holds what the folder tests/stick does; the lines "stick out" and "stick in" pull
it out and plug it in again.
The last lines typed shut the system down, so QEMU must end by itself. The rest of the
file is a test for the storage engine, run on the disk QEMU leaves behind, to see that
what was typed took effect and was all written before the power went."""

import json
import os
import re
import shutil
import socket
import subprocess
import sys
import time

from build import BUILD, IMAGE, ROOT, grow_disk, own_compiled, stick_image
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


def run(program, script_text, disk, environment=None):
    """Runs one program of build/host on a test script and a disk. Returns the result."""
    script = BUILD / "test-part.txt"
    script.write_text(script_text + "\n")
    return subprocess.run([BUILD / "host" / program, script, disk], capture_output=True, text=True, env=environment)


def run_tests(tests, program_of, label="", environment=None):
    """Runs test files, each on a fresh copy of the built disk. program_of gives the
    program that stands for a module."""
    global failed
    for test in tests:
        disk = BUILD / "test.img"
        shutil.copyfile(IMAGE, disk)
        # Split at the restart lines: the parts, with a module's name or None between them.
        parts = re.split(r"\nrestart(?: (\w+))?\n", test.read_text())
        for part, module in zip(parts[::2], [None, *parts[1::2]]):
            grown = re.match(r"grow (\d+)\n", part)
            if grown:
                grow_disk(disk, int(grown.group(1)))
                part = part[grown.end() :]
            result = run(program_of(module or test.parent.name), part, disk, environment)
            print(f"{test.relative_to(ROOT)}{label}: {result.stdout.strip() or 'stopped early'}")
            if result.returncode != 0:
                print(result.stderr)
                failed = True


ALONE = "system" not in sys.argv[1:]  # whether the modules are tested alone first
if ALONE:
    run_tests(sorted((ROOT / "tests").glob("*/*.txt")), lambda module: f"{module}.exe")

# Then bringing a used disk up to a later build.
if ALONE:
    result = subprocess.run([sys.executable, ROOT / "tests" / "update.py"], capture_output=True, text=True)
    print(result.stdout.strip() or result.stderr[-2000:])
    failed = failed or result.returncode != 0

# Then the system's own compiler (spec section 10): it builds every module, and each
# module's tests are run again on what it built, in place of what Clang built. Last,
# the compiler as it built itself builds itself again: the two must be the same.


for declaration in sorted((ROOT / "modules").glob("*/*.decl")) if ALONE else []:
    module = declaration.stem
    owner = (re.findall(r"^owner: (\w+)", declaration.read_text(), re.MULTILINE) + ["SYSTEM"])[0]
    image = own_compiled(module, owner)
    failed = failed or image is None
    if image:
        environment = {**os.environ, "MARTINOS_MODULE": module.upper(), "MARTINOS_CODE": str(image)}
        run_tests(
            sorted((ROOT / "tests" / module).glob("*.txt")),
            lambda name: "built.exe" if name == module else f"{name}.exe",
            " (as the system's compiler built it)",
            environment,
        )
        if module == "compiler":
            first = image.read_bytes()
            again = own_compiled(module, owner, "built.exe", environment)
            same = again is not None and again.read_bytes() == first
            print(f"modules/compiler: built by itself, it builds itself {'the same' if same else 'DIFFERENTLY'}")
            failed = failed or not same

lines = (ROOT / "tests" / "system.txt").read_text().splitlines()
typed = [line for line in lines if line.startswith(("type ", "wait ", "stick "))]
check = [line for line in lines if line[:1] in ("=", ">", "<")]
expected = [line for line in lines if line and line not in typed and line not in check]

disk = BUILD / "system.img"
shutil.copyfile(IMAGE, disk)
stick = BUILD / "stick.img"  # an image, so that the system can write to the stick
stick.write_bytes(stick_image(ROOT / "tests" / "stick"))
SERIAL_LOG.unlink(missing_ok=True)
qemu = subprocess.Popen(
    command(
        "-display", "none", "-qmp", f"tcp:127.0.0.1:{PORT},server,nowait", image=disk, stick=stick,
        fast="fast" in sys.argv[1:],  # as "py run.py" runs it; else every instruction is worked out
    ),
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
            if line.startswith("wait "):
                time.sleep(float(line[5:]))
                continue
            if line.startswith("stick "):
                plug = {"execute": "device_add", "arguments": {"driver": "usb-storage", "drive": "stick", "id": "stick"}}
                pull = {"execute": "device_del", "arguments": {"id": "stick"}}
                monitor.write(json.dumps(plug if line == "stick in" else pull) + "\n")
                monitor.flush()
                continue
            for character in line[5:]:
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
