"""Builds MartinOS from source into a disk image that QEMU can start:  py build.py"""

import os
import pathlib
import shutil
import struct
import subprocess
import sys

ROOT = pathlib.Path(__file__).parent
BUILD = ROOT / "build"
IMAGE = BUILD / "martinos.img"
PROCESSOR = "x86_64"  # names the core's processor-specific folder and the compiler target

# Programs are looked for on PATH, then where their Windows installers put them.
TOOL_PATH = os.pathsep.join(
    [os.environ.get("PATH", ""), r"C:\Program Files\LLVM\bin", r"C:\Program Files\qemu"]
)

C_FLAGS = [
    "-std=c23",
    "-ffreestanding",  # no standard C library (spec section 9)
    "-O2",
    "-fno-pic",
    "-mcmodel=kernel",  # the core runs in the top 2 GiB of memory
    "-mno-red-zone",  # interrupts arrive on the stack of whatever is running
    "-mgeneral-regs-only",  # the loader leaves floating point switched off
    f"-I{ROOT / 'core'}",
    "-Weverything",
    "-Werror",
    # Warnings switched off for the whole build, each because it contradicts the spec:
    "-Wno-pre-c23-compat",  # the spec's language is C23
    "-Wno-declaration-after-statement",  # the same: it guards editions before 1999
    "-Wno-c++98-compat",  # the spec's language is not C++
    "-Wno-unsafe-buffer-usage",  # the same: it asks for C++ containers at every array index
]


def tool(name):
    """Returns the full path of an installed program, or stops with a clear message."""
    path = shutil.which(name, path=TOOL_PATH)
    if path is None:
        sys.exit(f"{name} was not found on PATH or in its usual install folder")
    return path


def run(*command):
    """Runs one build step and stops the build if it fails."""
    if subprocess.run([str(part) for part in command]).returncode != 0:
        sys.exit(1)


def build_core():
    """Compiles and links the core, and returns the path of the result."""
    target = f"--target={PROCESSOR}-unknown-none-elf"
    sources = [*(ROOT / "core").glob("*.c"), *(ROOT / "core" / PROCESSOR).glob("*.[cs]")]
    objects = []
    for source in sources:
        objects.append(BUILD / "core" / f"{source.stem}.o")
        flags = C_FLAGS if source.suffix == ".c" else ["-Wa,--fatal-warnings"]
        run(tool("clang"), target, *flags, "-c", source, "-o", objects[-1])
    core = BUILD / "core.elf"
    run(
        tool("ld.lld"),
        "--fatal-warnings",
        "-static",
        "--image-base=0xffffffff80000000",  # the boot protocol wants the core in the top 2 GiB
        "--entry=loader_entry",
        *("-z", "max-page-size=0x1000"),
        *objects,
        "-o",
        core,
    )
    return core


SECTOR = 512
CLUSTER = 4 * SECTOR
VOLUME_SECTORS = 32768  # 16 MiB
FAT_SECTORS = 32
ROOT_ENTRIES = 512
FOLDER, FILE = 0x10, 0x20  # directory entry attributes


def fat16_volume(files):
    """Returns a FAT16 volume, the format UEFI firmware reads, holding files (path -> content)."""
    fat = [0xFFF8, 0xFFFF]  # entries 0 and 1 are reserved; clusters count from 2
    data = bytearray()

    def store(content):
        """Puts content in a new chain of clusters and returns the first one (0 if empty)."""
        count = -(-len(content) // CLUSTER)
        if count == 0:
            return 0
        first = len(fat)
        fat.extend([*range(first + 1, first + count), 0xFFFF])
        data.extend(content.ljust(count * CLUSTER, b"\0"))
        return first

    def entry(short, attributes, cluster, size=0):
        return struct.pack("<11sB8x4HI", short.ljust(11), attributes, 0, 0, 0x21, cluster, size)

    def names(name, position):
        """Returns the long-name entries for name (none if it is plain 8.3) and its short name."""
        base, dot, extension = name.upper().rpartition(".")
        if not dot:
            base, extension = extension, ""
        if name == name.upper() and len(base) <= 8 and len(extension) <= 3:
            return b"", f"{base:8}{extension:3}".encode("ascii")
        tail = f"~{position}"
        short = f"{base[: 8 - len(tail)] + tail:8}{extension[:3]:3}".encode("ascii")
        checksum = 0
        for byte in short:
            checksum = ((checksum & 1) << 7) + (checksum >> 1) + byte & 0xFF
        units = [ord(character) for character in name]
        if len(units) % 13:
            units += [0, *[0xFFFF] * (12 - len(units) % 13)]
        pieces = [units[start : start + 13] for start in range(0, len(units), 13)]
        long = b""
        for number in range(len(pieces), 0, -1):  # stored last piece first
            piece = pieces[number - 1]
            order = number | (0x40 if number == len(pieces) else 0)
            long += struct.pack(
                "<B5H3B6HH2H", order, *piece[:5], 0x0F, 0, checksum, *piece[5:11], 0, *piece[11:]
            )
        return long, short

    def folder(tree, own=0, parent=0):
        """Returns the directory entries of one folder, after storing all it contains."""
        entries = entry(b".", FOLDER, own) + entry(b"..", FOLDER, parent) if own else b""
        for position, (name, content) in enumerate(tree.items(), 1):
            long, short = names(name, position)
            if isinstance(content, dict):
                # A folder's cluster is claimed first, because its contents point back to it.
                size = 64 + sum(len(names(n, p)[0]) + 32 for p, n in enumerate(content, 1))
                cluster = store(bytes(size))
                inside = folder(content, cluster, own)
                start = (cluster - 2) * CLUSTER
                data[start : start + len(inside)] = inside
                entries += long + entry(short, FOLDER, cluster)
            else:
                entries += long + entry(short, FILE, store(content), len(content))
        return entries

    tree = {}
    for path, content in files.items():
        *folders, name = path.split("/")
        place = tree
        for part in folders:
            place = place.setdefault(part, {})
        place[name] = content
    root = folder(tree)

    data_sectors = VOLUME_SECTORS - 1 - 2 * FAT_SECTORS - ROOT_ENTRIES * 32 // SECTOR
    assert len(root) <= ROOT_ENTRIES * 32 and len(data) <= data_sectors * SECTOR, "volume full"
    boot = struct.pack(
        "<3s8sHBHBHHBHHHIIBBBI11s8s",
        b"\xeb\x3c\x90",
        b"MARTINOS",
        SECTOR,
        CLUSTER // SECTOR,
        1,  # reserved sectors: this one
        2,  # copies of the allocation table
        ROOT_ENTRIES,
        VOLUME_SECTORS,
        0xF8,  # fixed disk
        FAT_SECTORS,
        63,
        255,
        0,
        0,
        0x80,
        0,
        0x29,
        0,
        b"MARTINOS   ",
        b"FAT16   ",
    )
    table = struct.pack(f"<{len(fat)}H", *fat).ljust(FAT_SECTORS * SECTOR, b"\0")
    volume = boot.ljust(SECTOR - 2, b"\0") + b"\x55\xaa" + table * 2
    volume += root.ljust(ROOT_ENTRIES * 32, b"\0") + data
    return volume.ljust(VOLUME_SECTORS * SECTOR, b"\0")


def main():
    shutil.rmtree(BUILD, ignore_errors=True)
    (BUILD / "core").mkdir(parents=True)
    core = build_core()
    limine = ROOT / "boot" / "limine"
    IMAGE.write_bytes(
        fat16_volume(
            {
                "EFI/BOOT/BOOTX64.EFI": (limine / "BOOTX64.EFI").read_bytes(),
                "EFI/BOOT/limine.conf": (limine / "limine.conf").read_bytes(),
                "core.elf": core.read_bytes(),
            }
        )
    )
    print(f"Built {IMAGE.relative_to(ROOT)}")


if __name__ == "__main__":
    main()
