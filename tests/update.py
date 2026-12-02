"""Tests bringing a disk that has been used up to a later build (build.py, update_disk),
and the copies of a disk kept before it is changed (run.py, keep_copy):  py tests/update.py

test.py runs it after the modules' tests. Each disk here is a copy of the built image:
things are done to it as someone using the system would do them, through the storage
engine, the manager and the compiler run on this computer; a later build is made up by
changing what this build would put on a disk; and the disk is brought up to it and
looked at. Each check says what must be so; those that are not are printed."""

import hashlib
import json
import pathlib
import shutil
import struct
import sys
import zlib

repo = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(repo))
import run  # noqa: E402
from build import BUILD, FIELD, IMAGE, SECTOR, VERSION, asked, records_on, test_line, update_disk  # noqa: E402

BLOCK = 4096  # the storage engine's block (modules/storage/blocks.h)
checks, wrong = [], []


def check(what, ok):
    checks.append(what)
    if not ok:
        wrong.append(what)
        print(f"tests/update.py: WRONG: {what}")


def field(disk, account, name, identifier, number=1):
    """Returns a field of a record on a disk, or None if the record is not there."""
    found = records_on(disk, account, name, [identifier.encode()])
    return (found[0].split(FIELD) + [b""] * 12)[number].decode() if found else None


def summed(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def layout(path, value=None):
    """Reads the number a disk's storage area gives its layout, or writes another
    there, sealing the area's first block again as the storage engine seals a block."""
    with open(path, "r+b") as file:
        file.seek(2 * SECTOR)
        first = struct.unpack_from("<Q", file.read(256), 128 + 32)[0]
        file.seek(first * SECTOR)
        block = bytearray(file.read(BLOCK))
        if value is None:
            return struct.unpack_from("<Q", block, 72)[0]
        struct.pack_into("<Q", block, 72, value)
        struct.pack_into("<I", block, BLOCK - 4, zlib.crc32(bytes(block[: BLOCK - 4])))
        file.seek(first * SECTOR)
        file.write(block)


disk = BUILD / "updated.img"
shutil.copyfile(IMAGE, disk)
# What someone did on the disk: a file of their own, and in the system's files a record
# changed, one added, one removed, and another changed.
asked("storage", "HOME", [["CREATE^NOTES^STRUCTURED"], ["WRITE^NOTES", "1^Mine"]], disk)
asked(
    "storage",
    "SYSTEM",
    [
        ["WRITE^DOCK^^NONE", "3^Mine^SETTINGS^SETTINGS^000000"],
        ["WRITE^DOCK^^NONE", "9^Own^SKETCH^SKETCH^FFFFFF"],
        ["DELETE^GUIDE^LOOKS^^NONE"],
        ["WRITE^GUIDE^^NONE", "START^My own start"],
    ],
    disk,
)
# Two modules of HOME's own, built with another runtime library: one whose source HOME
# has, and one nobody has the source of.
library = json.loads((BUILD / "update" / "seed.json").read_text())["library"]
source = [
    test_line("", FIELD.join([f"HI/{path.name}".upper().encode(), *path.read_text().encode().splitlines()]))[1:]
    for path in sorted((repo / "tests" / "stick" / "hi").iterdir())
]
asked("storage", "HOME", [["CREATE^SOURCE^STRUCTURED"], ["WRITE^SOURCE", *source]], disk)
check("a module of HOME's own is compiled", asked("compiler", "HOME", [["COMPILE^^HI"]], disk)[0][0].startswith(b"OK"))
record = records_on(disk, "HOME", "MODULES", [b"HI"])[0].split(FIELD)
record[8] = b"OLDOLD00"
asked("storage", "HOME", [["WRITE^MODULES^^NONE", test_line("", FIELD.join(record))[1:]]], disk)
toy = "TOY^%08%00%00%00name^TOY%13%00%00%00job^Plays a little.%0C%00%00%00operation^GO%10%00%00%00library^ABCD1234%09%00%00%00CODE^code"
check("another is installed", asked("manager", "HOME", [["WRITE^CODE", toy]], disk)[0][0].startswith(b"OK"))
check("HOME's HI says the older library", field(disk, "HOME", "MODULES", "HI", 8) == "OLDOLD00")

# A later build: it changes two topics of the guide, drops one, and drops a module.
later = BUILD / "update-later"
shutil.rmtree(later, ignore_errors=True)
shutil.copytree(BUILD / "update", later)
seed = json.loads((later / "seed.json").read_text())
seed["version"] = "99.0"
del seed["modules"]["SAMPLE"]
for file in seed["files"]:
    if file[0] == "GUIDE":
        file[2] = [line for line in file[2] if not line.startswith("NAMES^")]
        file[2] = ["KEYS^Keys, as the later build has them" if line.startswith("KEYS^") else line for line in file[2]]
        file[2] = ["START^The later start" if line.startswith("START^") else line for line in file[2]]
    if file[0] == "VERSION":
        file[2] = ["MARTINOS^99.0"]
(later / "seed.json").write_text(json.dumps(seed))

asked_about = []
why, told = update_disk(disk, lambda changed: asked_about.append(changed) or True, later)
check("the disk is brought up to the later build: " + why, why == "")
check("it asks about the record changed on the disk and by the build, and no other", asked_about == [[("GUIDE", "START")]])
check("another account's file stays", field(disk, "HOME", "NOTES", "1") == "Mine")
check("a record of the system's changed on the disk, and not by the build, stays as changed", field(disk, "SYSTEM", "DOCK", "3") == "Mine")
check("a record added to a file of the system's stays", field(disk, "SYSTEM", "DOCK", "9") == "Own")
check("a record removed on the disk, and not changed by the build, stays removed", field(disk, "SYSTEM", "GUIDE", "LOOKS") is None)
check("a record the build changed is the build's", field(disk, "SYSTEM", "GUIDE", "KEYS") == "Keys, as the later build has them")
check("a record both changed is the build's, once agreed", field(disk, "SYSTEM", "GUIDE", "START") == "The later start")
check("a record the build dropped is removed", field(disk, "SYSTEM", "GUIDE", "NAMES") is None)
check("the disk says which MartinOS it is", field(disk, "SYSTEM", "VERSION", "MARTINOS") == "99.0")
check("a module the build dropped is removed", field(disk, "SYSTEM", "MODULES", "SAMPLE") is None)
check("a module of an account's own is compiled again with this runtime library", field(disk, "HOME", "MODULES", "HI", 8) == library)
check(
    "one that cannot be stays, and is named",
    field(disk, "HOME", "MODULES", "TOY", 8) == "ABCD1234" and any("TOY" in line and "could not" in line for line in told),
)

# Again: nothing is asked, and what was kept is kept still.
asked_about = []
why, told = update_disk(disk, lambda changed: asked_about.append(changed) or True, later)
check("brought up again, nothing is asked", why == "" and asked_about == [])
check("and what was kept is kept still", field(disk, "SYSTEM", "DOCK", "3") == "Mine" and field(disk, "SYSTEM", "GUIDE", "LOOKS") is None)

# A disk whose system is newer than the build is left alone.
before = summed(disk)
why, told = update_disk(disk)
check("a disk with a newer system is refused: " + why, "newer than this build" in why)
check("and nothing of it is changed", summed(disk) == before)

# Saying no leaves the disk as it was.
second = BUILD / "updated2.img"
shutil.copyfile(IMAGE, second)
asked("storage", "SYSTEM", [["WRITE^GUIDE^^NONE", "START^My own start"]], second)
before = summed(second)
why, told = update_disk(second, lambda changed: False, later)
check("saying no stops it: " + why, why.startswith("it was left"))
check("and nothing of the disk is changed", summed(second) == before)

# The storage area's layout: a newer one is refused.
check("a disk says how its storage is laid out", layout(second) == 1)
layout(second, 7)
before = summed(second)
why, told = update_disk(second, lambda changed: True, later)
check("a newer layout is refused: " + why, "newer MartinOS (layout 7)" in why)
check("and nothing of the disk is changed", summed(second) == before)

# A disk from before any of this was kept: no file SEEDED, no version, and its storage
# laid out as it was before layouts were numbered. It is brought up as disks always
# were: the system's records are written over.
third = BUILD / "updated3.img"
shutil.copyfile(IMAGE, third)
asked("storage", "SYSTEM", [["DROP^SEEDED"], ["DROP^VERSION"], ["WRITE^GUIDE^^NONE", "START^My own start"]], third)
layout(third, 0)
why, told = update_disk(third)
check("a disk from before versions were kept is brought up: " + why, why == "" and any("before versions were kept" in line for line in told))
check("its storage is laid out as this build lays it out", layout(third) == 1)
check("it says which MartinOS it is now", field(third, "SYSTEM", "VERSION", "MARTINOS") == VERSION)
check("the system's records are as the build has them", field(third, "SYSTEM", "GUIDE", "START") not in (None, "My own start"))
check("and what the build put there is kept from now on", records_on(third, "SYSTEM", "SEEDED") is not None)

# A disk whose storage area's first block is damaged. The storage engine reports the
# damage as an event, and keeping an event is a request to the storage engine, which
# it refuses, with another event: the events module lets that one wait, so the engine
# goes on to answer, and says each time that it cannot open the disk.
fourth = BUILD / "updated4.img"
shutil.copyfile(IMAGE, fourth)
with open(fourth, "r+b") as file:
    file.seek(2 * SECTOR)
    file.seek(struct.unpack_from("<Q", file.read(256), 128 + 32)[0] * SECTOR + 200)
    file.write(bytes([255]))
replies = asked("storage", "SYSTEM", [["SCAN^GUIDE"], ["READ^GUIDE^START"]], fourth)
check("a storage engine that cannot open its disk says so, each time it is asked", [reply[0] for reply in replies] == [b"ERROR" + FIELD + b"The disk's storage area has not been prepared."] * 2)
why, told = update_disk(fourth)
check("and such a disk is not brought up: " + why, "cannot be read" in why)

# Copies of the disk as it was: the newest three made for one reason are kept, and a
# file under any other kind of name is left alone.
copies = BUILD / "copies"
shutil.rmtree(copies, ignore_errors=True)
copies.mkdir()
old = ["disk-before-update.img", "disk-before-fresh-20200101-000000.img", *[f"disk-before-update-2020010{day}-000000.img" for day in range(1, 5)]]
for name in old:
    (copies / name).write_bytes(b"old")
made = run.keep_copy(BUILD / "update" / "built", "update", copies)
check(
    "a copy is made, and the newest three of its kind are kept",
    sorted(path.name for path in copies.iterdir()) == sorted([old[0], old[1], old[4], old[5], made.name]),
)

print(f"tests/update.py: {len(checks)} checks, {len(wrong)} wrong")
sys.exit(1 if wrong else 0)
