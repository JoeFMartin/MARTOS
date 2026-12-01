"""Builds MartinOS from source into a disk image that QEMU can start:  py build.py

py build.py self  goes on to make the disk again with every module as the system's own
compiler builds it (spec section 10), in place of what Clang built; the core stays Clang's."""

import functools
import os
import re
import pathlib
import shutil
import struct
import subprocess
import sys
import time
import uuid
import zlib

ROOT = pathlib.Path(__file__).parent
# Everything built goes here; MARTINOS_BUILD names another folder beside it, so that a build and
# its tests can run while the system built before is in use.
BUILD = ROOT / os.environ.get("MARTINOS_BUILD", "build")
IMAGE = BUILD / "martinos.img"
PROCESSOR = "x86_64"  # names the processor-specific folders and the compiler target
PARTS = ROOT / "parts"  # the library of parts, for the modules that say "with: PARTS"
PARTS_ANSWERS = {"POINTER", "KEY", "RESIZED", "CLOSED", "CLOSING", "SHOWN"}  # the operations it has

# Programs are looked for on PATH, then where their Windows installers put them.
TOOL_PATH = os.pathsep.join(
    [os.environ.get("PATH", ""), r"C:\Program Files\LLVM\bin", r"C:\Program Files\qemu"]
)

C_FLAGS = [
    "-std=c23",
    "-ffreestanding",  # no standard C library (spec section 9)
    "-O2",
    "-fno-pic",
    "-mgeneral-regs-only",  # nothing saves floating-point registers yet
    "-DCOPIES_IN_ASSEMBLY",  # memcpy and memset are the processor's own (runtime/x86_64/bytes.s)
    f"-I{ROOT / 'runtime'}",
    "-Weverything",
    "-Werror",
    # Warnings switched off for the whole build, each because it contradicts the spec:
    "-Wno-pre-c23-compat",  # the spec's language is C23
    "-Wno-declaration-after-statement",  # the same: it guards editions before 1999
    "-Wno-c++98-compat",  # the spec's language is not C++
    "-Wno-c++-compat",  # the same
    "-Wno-unsafe-buffer-usage",  # the same: it asks for C++ containers at every array index
    # And two because they report no fault: how C lays out every struct, and each
    # returned struct the compiler copied where it could have built it in place.
    "-Wno-padded",
    "-Wno-nrvo",
]
CORE_FLAGS = [
    "-mcmodel=kernel",  # the core runs in the top 2 GiB of memory
    "-mno-red-zone",  # interrupts arrive on the stack of whatever is running
    f"-I{ROOT / 'core'}",
    f"-I{ROOT / 'core' / PROCESSOR}",
]
LINK_FLAGS = ["--fatal-warnings", "-static", "-z", "separate-loadable-segments"]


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


def compile_into(folder, sources, *flags):
    """Compiles C and assembly sources into a folder and returns the object files."""
    folder.mkdir(parents=True, exist_ok=True)
    objects = []
    for source in sources:
        objects.append(folder / f"{source.stem}.o")
        chosen = [*C_FLAGS, *flags] if source.suffix == ".c" else ["-Wa,--fatal-warnings"]
        target = f"--target={PROCESSOR}-unknown-none-elf"
        run(tool("clang"), target, *chosen, "-c", source, "-o", objects[-1])
    return objects


def build_core():
    """Compiles and links the core, and returns the path of the result and the core's
    built form. The core has a declaration as a module has (spec section 4, "The
    core"): the build makes its parameters and events from it."""
    name, pairs, declaration, table = declare(ROOT / "core" / "core.decl", BUILD / "core")
    sources = [
        *(ROOT / "core").glob("*.c"),
        *(ROOT / "core" / PROCESSOR).glob("*.[cs]"),
        ROOT / "runtime" / "record.c",  # the core reads and writes records too
        ROOT / "runtime" / PROCESSOR / "bytes.s",
        table,
    ]
    core = BUILD / "core.elf"
    run(
        tool("ld.lld"),
        *LINK_FLAGS,
        "--image-base=0xffffffff80000000",  # the boot protocol wants the core in the top 2 GiB
        "--entry=loader_entry",
        *compile_into(BUILD / "core", sources, *CORE_FLAGS, f"-I{BUILD / 'core'}"),
        *("-o", core),
    )
    return core, built_form(name, pairs, declaration, core)


FIELD = b"\xfe"  # the field mark (runtime/record.h)


def record_set(records):
    """Returns a set: each record led by its length as four bytes, lowest first."""
    return b"".join(struct.pack("<I", len(record)) + record for record in records)


def font(source):
    """Turns a font's source text into its record in the FONTS file: glyph width and
    height, then each character in code point order: the code point as four bytes,
    lowest first, and its rows."""
    lines = [line.split() for line in source.read_text().splitlines() if line[:1] not in "#"]
    glyphs = sorted((int(code, 16), bytes(int(row, 16) for row in rows)) for code, *rows in lines[1:])
    return bytes(int(size) for size in lines[0]) + b"".join(
        struct.pack("<I", code) + rows for code, rows in glyphs
    )


def outline_fonts():
    """Returns the outline fonts that go in the FONTS file as they are, each with the
    name of its record (spec section 12): the fixed-width font MONO and the font SANS,
    which are in fonts/liberation with their licence; and any font put in fonts/private,
    which is not part of the repository, under its file's name in capitals."""
    fonts = ROOT / "fonts"
    kept = [("MONO", fonts / "liberation" / "LiberationMono-Regular.ttf"), ("SANS", fonts / "liberation" / "LiberationSans-Regular.ttf")]
    return kept + [(path.stem.upper(), path) for path in sorted((fonts / "private").glob("*.ttf"))]


def system_record(file, name):
    """Returns a record of one of the system account's raw files, built from system/SYSTEM/."""
    converters = {"FONTS": font}
    return converters[file](ROOT / "system" / "SYSTEM" / file / f"{name}.txt")


def text_hash(text):
    """Returns the hash of some bytes that the runtime library's text_hash gives (FNV-1a)."""
    check = 0xCBF29CE484222325
    for byte in text:
        check = (check ^ byte) * 0x100000001B3 % 2**64
    return check


@functools.cache
def library():
    """Says which runtime library a module is built with (spec section 9, "Code shared
    by every module"): the first digits of the sum of the hashes of its source records,
    which the system's own compiler works out the same way."""
    total = sum(text_hash(record) for record in source_records() if record.startswith(b"RUNTIME/"))
    return f"{total % 2**64 >> 32:08X}"


def build_declare():
    """Builds the program that says what a declaration stands for: the code the
    system's own compiler uses for it, for this computer."""
    program = BUILD / "host" / "declare.exe"
    program.parent.mkdir(parents=True, exist_ok=True)
    compiler = ROOT / "modules" / "compiler"
    run(
        tool("clang"), "-std=c23", "-O1", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS",
        "-Dmemcpy=runtime_memcpy", "-Dmemset=runtime_memset", f"-I{ROOT / 'runtime'}", f"-I{compiler}",
        compiler / "declare.c", ROOT / "runtime" / "record.c", ROOT / "tools" / "declare.c", "-o", program,
    )  # fmt: skip


def declare(source, folder):
    """Has a module's declaration file turned into the C that ties requests to its
    functions, declared.h and declared.c in the folder, and into the records the built
    form holds; modules/compiler/declare.h says what all of that is. Returns the
    module's name, the declaration's records as (key, value) pairs, the records, and
    the C file. A record the declaration embeds is given as the build converts it."""
    lines = source.read_text().splitlines()
    embedded = [line.split()[1:] for line in lines if line.startswith("embed: ")]
    given = [
        b"DECLARATION" + FIELD + FIELD.join(line.encode() for line in lines),
        b"LIBRARY" + FIELD + library().encode(),
        *[f"{file}/{record}".encode() + FIELD + system_record(file, record) for file, record in embedded],
    ]
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "declare.given").write_bytes(record_set(given))
    run(BUILD / "host" / "declare.exe", folder / "declare.given", folder)
    records = records_of((folder / "declared.set").read_bytes())
    pairs = [[key.decode(), b" ".join(words).decode()] for key, *words in (record.split(FIELD) for record in records)]
    name = next(value for key, value in pairs if key == "name")
    return name, pairs, records, folder / "declared.c"


def built_form(name, pairs, declaration, built):
    """Returns what the build keeps of a built module: its built form (a set of
    records: its declaration's lines and then its code, CODE), whether its declaration
    puts it in the start-up bundle, for the bundle each setting and its default, and the
    account that owns it: the system account, unless its declaration has a line "owner"."""
    code = record_set([*declaration, b"CODE" + FIELD + built.read_bytes()])
    settings = [
        f"{name}.{value.split()[0]}^{value.split()[4]}".replace("^", "\xfe").encode("latin-1")
        for key, value in pairs
        if key == "parameter"
    ]
    owner = next((value for key, value in pairs if key == "owner"), "SYSTEM")
    return code, ["startup", "bundle"] in pairs, settings, owner


def build_modules():
    """Builds every module. Returns, for each, what built_form says."""
    runtime = ROOT / "runtime"
    shared = compile_into(BUILD / "runtime", [*runtime.glob("*.c"), *(runtime / PROCESSOR).glob("*.s")])
    parts = compile_into(BUILD / "parts", PARTS.glob("*.c"))
    modules = {}
    for source in sorted((ROOT / "modules").iterdir()):
        folder = BUILD / "modules" / source.name
        name, pairs, declaration, table = declare(source / f"{source.name}.decl", folder)
        objects = compile_into(folder, [*source.glob("*.c"), table], f"-I{folder}", f"-I{PARTS}")
        built = folder / f"{source.name}.elf"
        with_parts = parts if ["with", "PARTS"] in pairs else []
        run(tool("ld.lld"), *LINK_FLAGS, "--entry=module_entry", *objects, *with_parts, *shared, "-o", built)

        modules[name] = built_form(name, pairs, declaration, built)
    return modules


def build_standin(name):
    """Builds a module to run on this computer with the stand-in for the core, for
    testing it alone (spec section 9), and returns the program."""
    source = ROOT / "modules" / name
    folder = BUILD / "modules" / name
    program = BUILD / "host" / f"{name}.exe"
    program.parent.mkdir(exist_ok=True)
    sources = [*source.glob("*.c"), folder / "declared.c", *(ROOT / "runtime").glob("*.c")]
    if "with: PARTS" in (source / f"{name}.decl").read_text().splitlines():
        sources += PARTS.glob("*.c")
    run(
        tool("clang"), "-std=c23", "-O1", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS",
        # This computer's own C library has these two, so the runtime library's get other names here.
        "-Dmemcpy=runtime_memcpy", "-Dmemset=runtime_memset",
        f"-I{ROOT / 'runtime'}", f"-I{PARTS}", f"-I{folder}", *sources, ROOT / "tools" / "standin.c", "-o", program,
    )  # fmt: skip
    return program


def build_built():
    """Builds the stand-in with no module linked in: it runs a module's image as the
    system's own compiler made it (spec section 10), to test that compiler's work."""
    program = BUILD / "host" / "built.exe"
    run(
        tool("clang"), "-std=c23", "-O1", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS", "-DBUILT",
        "-Dmemcpy=runtime_memcpy", "-Dmemset=runtime_memset",
        f"-I{ROOT / 'runtime'}", ROOT / "runtime" / "record.c", ROOT / "tools" / "standin.c", "-o", program,
    )  # fmt: skip
    return program


def test_line(prefix, record):
    """Writes a record as a line of a stand-in test file (see tools/standin.c)."""
    marks = {0xFE: "^", 0xFD: "]", 0xFC: "\\"}
    plain = set(range(0x20, 0x7F)) - set(b"^]\\%{}")
    return prefix + " " + "".join(
        marks.get(byte) or (chr(byte) if byte in plain else f"%{byte:02X}") for byte in record
    )


def source_records():
    """Returns the system's source as the records of the file SOURCE (spec section 10):
    one for each source file, named by its folder and its name in capitals, with a line
    in each field."""
    found = [(path.parent.name, path) for path in sorted((ROOT / "modules").glob("*/*.*"))]
    found += [("runtime", path) for path in sorted((ROOT / "runtime").rglob("*.[chs]"))]
    found += [("parts", path) for path in sorted(PARTS.glob("*.[ch]"))]
    found += [("core", path) for path in sorted((ROOT / "core").rglob("*.*"))]
    records = [
        FIELD.join([f"{folder}/{path.name}".upper().encode(), *path.read_text().encode().splitlines()])
        for folder, path in found
    ]
    assert len({record.split(FIELD)[0] for record in records}) == len(records), "two source files share a name"
    return records


# The system account's files that hold what has happened on a disk, not what the system
# is: the build starts them and never writes them again.
KEPT = {"ACCOUNTS", "EVENTS"}


def seed_lines(fresh):
    """Returns the storage engine's requests that write the files the system starts with.

    system/ has a folder for each account. A file ending .txt is a structured file:
    each line is a record, written as test files write them, and a first line starting
    #! gives the file's kind and whether ALL accounts may read it. A folder is a raw
    file whose records the build converts. None of this is kept as changes that could
    be undone.

    For a fresh disk the storage area is prepared first and every file is made and
    filled. For a disk that has been used, the files the system is made of are written
    over, record by record, and nothing else is touched: not what other accounts hold,
    nor the system's own files in KEPT, nor a record the build does not have."""
    lines = ["> PREPARE^256", "< OK"] if fresh else []
    made = "< OK" if fresh else "< *"  # on a used disk the file is there, and says so

    def add_file(name, attributes, records):
        nonlocal lines
        lines += [f"> CREATE^{name}^{'^'.join(attributes)}", made]
        if records:
            lines += [f"> WRITE^{name}^^NONE", *records, "< OK"]

    for account in sorted((ROOT / "system").iterdir()):
        if not fresh and account.name != "SYSTEM":
            continue
        lines.append(f"= {account.name}")
        for source in sorted(account.iterdir()):
            if not fresh and source.stem in KEPT:
                continue
            if source.is_dir():
                records = [
                    test_line(">", path.stem.encode() + FIELD + system_record(source.name, path.stem))
                    for path in sorted(source.iterdir())
                ]
                if source.name == "FONTS":
                    records += [test_line(">", name.encode() + FIELD + path.read_bytes()) for name, path in outline_fonts()]
                add_file(source.name, ["RAW", "ALL"], records)
            else:
                text = source.read_text().splitlines()
                records = [f"> {line}" for line in text if line and not line.startswith("#")]
                add_file(source.stem, text[0][2:].split(), records)
    lines.append("= SYSTEM")
    add_file("SOURCE", ["STRUCTURED", "ALL"], [test_line(">", record) for record in source_records()])
    add_file("MODULES", ["STRUCTURED", "ALL"], [])
    add_file("PARAMETERS", ["STRUCTURED", "ALL"], [])
    add_file("CODE", ["RAW"], [])
    add_file("OLDCODE", ["RAW"], [])
    return lines


def install_lines(modules, reply="< OK"):
    """Returns the manager's requests that install every module as it would be in the
    running system: by one write of its built form, from which the manager makes the
    module's records in the module index, MODULES, and in PARAMETERS (spec section 9)."""
    lines = []
    for name, (code, bundled, settings, owner) in modules.items():
        lines += [f"= {owner}", "> WRITE^CODE", test_line(">", name.encode() + FIELD + code), reply]
    return lines


def fill_storage(image, modules):
    """Prepares the storage area of a disk image and fills it, by running the storage
    engine and then the manager themselves on this computer. Also leaves in the build
    folder what brings a used disk up to this build (see update_disk)."""
    update = BUILD / "update"
    update.mkdir(exist_ok=True)
    for name, lines in [
        ("fill.txt", seed_lines(True)),
        ("install.txt", install_lines(modules)),
        ("seed.txt", seed_lines(False)),
        # A module may be refused while another, not yet replaced, still uses an operation
        # the new one has dropped: so all are tried once, and then all must go in.
        ("install-first.txt", install_lines(modules, "< *")),
    ]:
        (update / name).write_text("\n".join(lines) + "\n")
    run(BUILD / "host" / "storage.exe", update / "fill.txt", image)
    run(BUILD / "host" / "manager.exe", update / "install.txt", image)
    (update / "built").write_text(f"{time.time_ns()}\n")


def update_disk(disk):
    """Brings a disk the system has been used on up to this build, keeping what was
    made on it (spec section 11 has what a system is made of; this is the other half:
    what is the user's stays). The boot partition, which holds the core and the start-up
    bundle, is written afresh. The files the system is made of are written over, and
    every module is installed again, as COPY ... TO CODE would install it: its settings
    keep their values and its old code is kept. Every other file and record stays.
    Returns why it could not be done, or nothing."""
    update = BUILD / "update"
    boot = (update / "boot.bin").read_bytes()
    try:
        with open(disk, "r+b") as file:
            file.seek(2 * SECTOR)
            first, last = struct.unpack_from("<QQ", file.read(128), 32)
            if first != BOOT_AT or (last + 1 - first) * SECTOR != len(boot):
                return "the disk is laid out another way than this build lays one out"
            file.seek(BOOT_AT * SECTOR)
            file.write(boot)
    except PermissionError:
        return "the disk is in use: is MartinOS still running?"
    host = BUILD / "host"
    quiet = {"capture_output": True, "text": True}
    seeded = subprocess.run([host / "storage.exe", update / "seed.txt", disk], **quiet)
    if seeded.returncode != 0:
        return "the system's files could not be written:\n" + seeded.stderr[-2000:]
    subprocess.run([host / "manager.exe", update / "install-first.txt", disk], **quiet)
    installed = subprocess.run([host / "manager.exe", update / "install.txt", disk], **quiet)
    if installed.returncode != 0:
        return "not every module could be installed:\n" + installed.stderr[-2000:]
    return ""


def reports():
    """Writes the build's three reports into build/reports (spec section 9). Nothing
    in them fails the build: they are for reading.

    sizes.txt        every module's built size, largest first
    untested.txt     operations no module test sends: for each module, the operations
                     of its declaration that no request in tests/<module>/ names; the
                     operations the library of parts answers for a module are tested
                     once, in tests/sample
    duplication.txt  passages of source that are the same in two places, or the same
                     but for their names and numbers"""
    folder = BUILD / "reports"
    folder.mkdir(exist_ok=True)
    built = sorted(BUILD.glob("modules/*/*.elf"), key=lambda path: -path.stat().st_size)
    sizes = [f"{path.stat().st_size:>9}  {path.stem.upper()}" for path in [*built, BUILD / "core.elf"]]
    (folder / "sizes.txt").write_text("\n".join(sizes) + "\n")

    # Which module each request of a test goes to: the folder's, until a line
    # "restart" names another.
    sent = {}
    for test in (ROOT / "tests").glob("*/*.txt"):
        module, first = test.parent.name, True
        for line in test.read_text().splitlines():
            if line.startswith("restart"):
                module = (line.split() + [test.parent.name])[1]
            if line.startswith(">") and first:
                sent.setdefault(module, set()).add(re.split(r"[\^\s]", line[2:] + " ")[0])
            first = not line.startswith(">")
    untested = []
    for declaration in sorted((ROOT / "modules").glob("*/*.decl")):
        operations = re.findall(r"^operation: (\w+)", declaration.read_text(), re.MULTILINE)
        tested = sent.get(declaration.stem, set())
        if "with: PARTS" in declaration.read_text().splitlines():
            tested = tested | (sent.get("sample", set()) & PARTS_ANSWERS)
        missing = [name for name in operations if name not in tested]
        if missing:
            untested.append(f"{declaration.stem.upper()}: {' '.join(missing)}")
    (folder / "untested.txt").write_text("\n".join(untested) + "\n")

    # Duplication: runs of lines that match in two places. A line is compared without
    # its comment and spacing; in the second pass also with every name and number
    # replaced, so that copies with the names changed are found too.
    sources = sorted(path for part in ("core", "runtime", "parts", "modules") for path in (ROOT / part).rglob("*.c"))

    def lines_of(path, loose):
        kept = []
        for number, line in enumerate(path.read_text().splitlines(), 1):
            line = re.sub(r"//.*", "", line).strip()
            if loose:
                line = re.sub(r"[A-Za-z_]\w*|\d+", "x", line)
            if len(line) > 3:  # not blank, not a lone bracket
                kept.append((number, line))
        return kept

    found = []
    for loose, least in ((False, 6), (True, 12)):
        seen = {}
        covered = set()
        for path in sources:
            lines = lines_of(path, loose)
            for at in range(len(lines) - least + 1):
                key = tuple(text for number, text in lines[at : at + least])
                here = (path, lines[at][0])
                first = seen.setdefault(key, here)
                near = any((path, lines[at][0] - back) in covered for back in range(1, least))
                if first != here and (first[0] != path or lines[at][0] - first[1] >= least) and not near:
                    covered.add(here)
                    kind = "the same but for names and numbers" if loose else "the same"
                    found.append(
                        f"{path.relative_to(ROOT)}:{lines[at][0]} and {first[0].relative_to(ROOT)}:{first[1]}: "
                        f"{least} lines or more are {kind}"
                    )
    (folder / "duplication.txt").write_text("\n".join(found) + "\n")
    print(f"Reports in {folder.relative_to(ROOT)}: {len(untested)} modules have untested operations, "
          f"{len(found)} passages are duplicated")


SECTOR = 512
CLUSTER = 4 * SECTOR
VOLUME_SECTORS = 32768  # 16 MiB
FAT_SECTORS = 32
ROOT_ENTRIES = 512
FOLDER, FILE = 0x10, 0x20  # directory entry attributes


def fat16_volume(files, hidden, sectors=VOLUME_SECTORS, fat_sectors=FAT_SECTORS, cluster_bytes=CLUSTER):
    """Returns a FAT16 volume, the format UEFI firmware reads, holding files (path -> content),
    and for each file in the volume's top folder the disk sector its content starts at.
    hidden is how many sectors of the disk come before the volume. The volume is the
    boot partition's size unless told otherwise: how many sectors it is, how many of
    them each copy of the allocation table takes, and how many bytes a cluster is."""
    fat = [0xFFF8, 0xFFFF]  # entries 0 and 1 are reserved; clusters count from 2
    data = bytearray()

    def store(content):
        """Puts content in a new chain of clusters and returns the first one (0 if empty)."""
        count = -(-len(content) // cluster_bytes)
        if count == 0:
            return 0
        first = len(fat)
        fat.extend([*range(first + 1, first + count), 0xFFFF])
        data.extend(content.ljust(count * cluster_bytes, b"\0"))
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
                start = (cluster - 2) * cluster_bytes
                data[start : start + len(inside)] = inside
                entries += long + entry(short, FOLDER, cluster)
            else:
                cluster = store(content)
                entries += long + entry(short, FILE, cluster, len(content))
                if not own:
                    first_data = hidden + 1 + 2 * fat_sectors + ROOT_ENTRIES * 32 // SECTOR
                    placed[name] = first_data + (cluster - 2) * (cluster_bytes // SECTOR)
        return entries

    tree = {}
    placed = {}
    for path, content in files.items():
        *folders, name = path.split("/")
        place = tree
        for part in folders:
            place = place.setdefault(part, {})
        place[name] = content
    root = folder(tree)

    data_sectors = sectors - 1 - 2 * fat_sectors - ROOT_ENTRIES * 32 // SECTOR
    assert len(root) <= ROOT_ENTRIES * 32 and len(data) <= data_sectors * SECTOR, "volume full"
    boot = struct.pack(
        "<3s8sHBHBHHBHHHIIBBBI11s8s",
        b"\xeb\x3c\x90",
        b"MARTINOS",
        SECTOR,
        cluster_bytes // SECTOR,
        1,  # reserved sectors: this one
        2,  # copies of the allocation table
        ROOT_ENTRIES,
        sectors if sectors < 65536 else 0,  # a volume too big for this field says so further on
        0xF8,  # fixed disk
        fat_sectors,
        63,
        255,
        hidden,
        0 if sectors < 65536 else sectors,
        0x80,
        0,
        0x29,
        0,
        b"MARTINOS   ",
        b"FAT16   ",
    )
    table = struct.pack(f"<{len(fat)}H", *fat).ljust(fat_sectors * SECTOR, b"\0")
    volume = boot.ljust(SECTOR - 2, b"\0") + b"\x55\xaa" + table * 2
    volume += root.ljust(ROOT_ENTRIES * 32, b"\0") + data
    return volume.ljust(sectors * SECTOR, b"\0"), placed


STICK_SECTORS = 262144  # 128 MiB


def stick_image(folder):
    """Returns the image of a USB stick holding what a folder holds: one the system can
    write to, which a folder given to QEMU as a stick is not."""
    files = {path.relative_to(folder).as_posix(): path.read_bytes() for path in sorted(folder.rglob("*")) if path.is_file()}
    return fat16_volume(files, 0, STICK_SECTORS, 128, 8 * SECTOR)[0]


DISK_SECTORS = 262144  # 128 MiB
BUNDLE_SECTORS = 2048  # room for each copy of the start-up bundle: 1 MiB
BOOT_AT = 2048  # the sector the boot partition starts at
AREA_TYPE = b"MARTINOSSTORAGE1"  # the storage area's partition type; modules/storage/blocks.c has it too
KEEPER_TYPE = b"MARTINOSKEEPER01"  # where memory moved to disk is kept; modules/keeper/keeper.c has it too
KEEPER_SECTORS = 65536  # 32 MiB


def partition_table(boot_sectors, sectors):
    """Returns what lays out a disk of so many sectors, as pairs of a sector and what
    goes there: a GPT partition table, with the boot partition UEFI firmware starts
    from, after it the storage area, and last the keeper's area."""
    last = sectors - 1
    area_at = BOOT_AT + boot_sectors

    def entry(kind, unique, first, final, name):
        return struct.pack("<16s16sQQQ72s", kind, unique, first, final, 0, name.encode("utf-16-le"))

    boot_type = uuid.UUID("C12A7328-F81F-11D2-BA4B-00A0C93EC93B").bytes_le  # EFI system partition
    entries = entry(boot_type, b"MartinOS boot   ", BOOT_AT, area_at - 1, "boot")
    keeper_at = last - 33 - KEEPER_SECTORS + 1
    entries += entry(AREA_TYPE, b"MartinOS storage", area_at, keeper_at - 1, "storage")
    entries += entry(KEEPER_TYPE, b"MartinOS keeper ", keeper_at, last - 33, "keeper")
    entries = entries.ljust(128 * 128, b"\0")

    def header(here, other, entries_at):
        def fields(check):
            return struct.pack(
                "<8sIIIIQQQQ16sQIII", b"EFI PART", 0x10000, 92, check, 0, here, other, 34,
                last - 33, b"MartinOS disk   ", entries_at, 128, 128, zlib.crc32(entries),
            )  # fmt: skip

        return fields(zlib.crc32(fields(0))).ljust(SECTOR, b"\0")

    # Sector 0 tells software that predates GPT that the whole disk is taken.
    guard = struct.pack("<446xB3sB3sII48x2s", 0, b"\0\2\0", 0xEE, b"\xff\xff\xff", 1, min(last, 0xFFFFFFFF), b"\x55\xaa")
    return [(0, guard), (1, header(1, last, 2)), (2, entries), (last - 32, entries), (last, header(last, 1, last - 32))]


def disk_image(boot):
    """Returns a whole disk of the size the build makes one: laid out, with the boot
    partition filled and the storage area and the keeper's area empty."""
    disk = bytearray(DISK_SECTORS * SECTOR)
    for sector, content in [*partition_table(len(boot) // SECTOR, DISK_SECTORS), (BOOT_AT, boot)]:
        disk[sector * SECTOR : sector * SECTOR + len(content)] = content
    return bytes(disk)


def grow_disk(disk, megabytes):
    """Makes a disk bigger, where it is, to so many megabytes; one that is that big
    already is left alone. The room goes to the storage area, which the storage engine
    takes in when it next opens the disk (modules/storage/blocks.c); the keeper's area
    moves to the new end, empty, as it is whenever the machine is off. Returns why it
    could not be done, or nothing."""
    sectors = megabytes * 1024 * 1024 // SECTOR
    try:
        with open(disk, "r+b") as file:
            if sectors <= file.seek(0, 2) // SECTOR:
                return ""
            file.seek(2 * SECTOR)
            first, last = struct.unpack_from("<QQ", file.read(128), 32)
            if first != BOOT_AT:
                return "the disk is laid out another way than this build lays one out"
            file.truncate(sectors * SECTOR)
            for sector, content in partition_table(last + 1 - first, sectors):
                file.seek(sector * SECTOR)
                file.write(content)
    except PermissionError:
        return "the disk is in use: is MartinOS still running?"
    return ""


def records_of(records):
    """Returns the records of a set (see record_set)."""
    found = []
    while records:
        length = struct.unpack("<I", records[:4])[0]
        found.append(records[4 : 4 + length])
        records = records[4 + length :]
    return found


def own_compiled(module, owner, compiler="compiler.exe", environment=None):
    """Has the system's own compiler, run on this computer with the stand-in for the
    core, build a module from the source on a copy of the built disk. Returns the file
    the module's image was written to, or None, having said why, if it did not compile."""
    disk = BUILD / "compile.img"
    image = BUILD / "host" / f"{module}.image"
    script = BUILD / "compile.txt"
    shutil.copyfile(IMAGE, disk)
    script.write_text(f"= {owner}\n> COMPILE^^{module.upper()}\n< OK^*\n")
    host = BUILD / "host"
    result = subprocess.run([host / compiler, script, disk], capture_output=True, text=True, env=environment)
    if result.returncode == 0:
        result = subprocess.run([host / "built.exe", "--code", module.upper(), disk, image, owner], capture_output=True, text=True)
    if result.returncode != 0:
        print(f"modules/{module}: the system's compiler does not build it\n{result.stderr}")
    return image if result.returncode == 0 else None


def write_image(core, modules):
    """Writes the disk image: the boot partition with the core and the start-up bundle,
    and room for the storage area, which fill_storage fills."""
    # The start-up bundle is a set of records, each the name of a system file and then
    # a record of that file: the modules whose declarations say "startup: bundle", and
    # their settings. It is kept twice, each copy with room to grow, so that the running
    # system can write a new one over the older copy (modules/manager/manager.c says
    # what the first record holds). The second copy starts out empty.
    bundle = record_set(
        [
            *[FIELD.join([b"MODULES", name.encode(), code]) for name, (code, bundled, s, o) in modules.items() if bundled],
            *[b"PARAMETERS" + FIELD + setting for name, (c, bundled, settings, o) in modules.items() if bundled or name == "CORE" for setting in settings],
        ]
    )
    limine = ROOT / "boot" / "limine"
    room = BUNDLE_SECTORS * SECTOR

    def volume(first):
        return fat16_volume(
            {
                "bundle.a": first.ljust(room, b"\0"),
                "bundle.b": bytes(room),
                "EFI/BOOT/BOOTX64.EFI": (limine / "BOOTX64.EFI").read_bytes(),
                "EFI/BOOT/limine.conf": (limine / "limine.conf").read_bytes(),
                "core.elf": core.read_bytes(),
            },
            BOOT_AT,
        )

    placed = volume(b"")[1]  # laid out once to learn where the copies will be
    heading = f"BUNDLE^1^{len(bundle)}^{text_hash(bundle)}^{placed['bundle.a']}^{placed['bundle.b']}^{BUNDLE_SECTORS}"
    heading = record_set([heading.replace("^", "\xfe").encode("latin-1")])
    assert len(heading) + len(bundle) <= room, "the bundle has outgrown its room"
    boot = volume(heading + bundle)[0]
    (BUILD / "update").mkdir(exist_ok=True)
    (BUILD / "update" / "boot.bin").write_bytes(boot)  # for a disk that is brought up to date
    IMAGE.write_bytes(disk_image(boot))


def main():
    shutil.rmtree(BUILD, ignore_errors=True)
    # One tool formats all source the same way (spec section 9).
    sources = [
        path
        for folder in ("core", "runtime", "parts", "modules", "tools")
        for path in (ROOT / folder).rglob("*.[ch]")
    ]
    run(tool("clang-format"), "-i", *sources)
    build_declare()
    core, core_form = build_core()
    modules = build_modules()
    modules["CORE"] = core_form
    write_image(core, modules)
    for source in (ROOT / "modules").iterdir():
        build_standin(source.name)
    build_built()
    fill_storage(IMAGE, modules)
    reports()
    if "self" in sys.argv[1:]:
        for name, (code, bundled, settings, owner) in modules.items():
            image = own_compiled(name.lower(), owner) if name != "CORE" else None
            if name != "CORE" and image is None:
                sys.exit(f"The system's own compiler does not build {name}")
            if image is not None:
                kept = [record for record in records_of(code) if not record.startswith(b"CODE" + FIELD)]
                modules[name] = (record_set([*kept, b"CODE" + FIELD + image.read_bytes()]), bundled, settings, owner)
        write_image(core, modules)
        fill_storage(IMAGE, modules)
        print("Every module is as the system's own compiler builds it")
    print(f"Built {IMAGE.relative_to(ROOT)}")


if __name__ == "__main__":
    main()
