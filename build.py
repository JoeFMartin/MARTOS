"""Builds MartinOS from source into a disk image that QEMU can start:  py build.py

py build.py self  goes on to make the disk again with every module as the system's own
compiler builds it (spec section 10), in place of what Clang built; the core stays Clang's."""

import hashlib
import os
import re
import pathlib
import shutil
import struct
import subprocess
import sys
import uuid
import zlib

ROOT = pathlib.Path(__file__).parent
# Everything built goes here; MARTINOS_BUILD names another folder beside it, so that a build and
# its tests can run while the system built before is in use.
BUILD = ROOT / os.environ.get("MARTINOS_BUILD", "build")
IMAGE = BUILD / "martinos.img"
PROCESSOR = "x86_64"  # names the processor-specific folders and the compiler target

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


def system_record(file, name):
    """Returns a record of one of the system account's raw files, built from system/SYSTEM/."""
    converters = {"FONTS": font}
    return converters[file](ROOT / "system" / "SYSTEM" / file / f"{name}.txt")


def declare(source, folder):
    """Turns a module's declaration file into the C that ties requests to its functions,
    and returns the module's name, the declaration as records, and the C file.

    The header declares one function per operation, named do_ and the operation's name
    in small letters; a module that leaves one out does not link. It also declares each
    system record the module embeds, named after the file and record in small letters.

    An event line is a name and its severity: TRACE, NOTE, WARNING or CRITICAL. The
    module records one by calling event(event_<name>, detail).

    A parameter line is a name, NUMBER or TEXT, the least and most it may be (- for
    none), its default, and live or load. Each becomes a variable, parameter_ and the
    name in small letters, which module_setting changes after checking the value.
    Also returns the declaration's lines as (key, value) pairs."""
    pairs = [line.split(": ", 1) for line in source.read_text().splitlines() if line]
    # Which runtime library the module is built with: the first digits of a hash of
    # its source (spec section 9, "Code shared by every module").
    library = hashlib.sha256(b"".join(path.read_bytes() for path in sorted((ROOT / "runtime").rglob("*.[chs]"))))
    pairs.append(["library", library.hexdigest()[:8].upper()])
    name = next(value for key, value in pairs if key == "name")
    operations = [value.split()[0] for key, value in pairs if key == "operation"]
    embedded = [value.split() for key, value in pairs if key == "embed"]
    parameters = [value.split() for key, value in pairs if key == "parameter"]
    events = [value.split() for key, value in pairs if key == "event"]
    if events:
        # Each module has a parameter for the lowest severity it records (spec section 2).
        pairs.append(["parameter", "LOWEST TEXT - - NOTE live"])
        parameters.append(pairs[-1][1].split())
    if name != "CORE":
        # And one for its priority level, which starts as its declaration says (section 6).
        level = next((value for key, value in pairs if key == "priority"), "normal")
        pairs.append(["parameter", f"PRIORITY TEXT - - {level} live"])
        parameters.append(pairs[-1][1].split())
        # And one for the most memory a running copy of it may have, in kilobytes.
        most = next((value for key, value in pairs if key == "memory"), "65536")
        pairs.append(["parameter", f"MEMORY NUMBER 64 16777216 {most} live"])
        parameters.append(pairs[-1][1].split())
    takes_settings = ["SETTINGS" in value.split()[1:] for key, value in pairs if key == "operation"]

    def text(value):
        return f'{{(const uint8_t *)"{value}", {len(value)}}}'

    functions = [f"do_{operation.lower()}" for operation in operations]
    header = [f"// Made from {source.name} by the build.", '#include "module.h"']
    code = ['#include "declared.h"']
    if name != "CORE":  # the core's requests do not come in the way a module's do
        header += [f"operation {function};" for function in functions]
        code += [
            f"const struct text module_name = {text(name)};",
            "const struct operation_entry module_operations[] = {",
            *[
                f"    {{{text(o)}, {f}, {str(s).lower()}}},"
                for o, f, s in zip(operations, functions, takes_settings)
            ],
            "};",
            f"const uint64_t module_operation_count = {len(operations)};",
        ]
    if events:
        header.append("enum event { " + ", ".join(f"event_{event.lower()}" for event, severity in events) + " };")
        header.append("// Records one of the events the declaration lists, with a line of detail.")
        header.append("void event(enum event which, struct text detail);")
        code += [
            "void event(enum event which, struct text detail) {",
            "    static const struct text said[][2] = {",
            *[f"        {{{text(event)}, {text(severity)}}}," for event, severity in events],
            "    };",
            "    module_record(said[which][0], said[which][1], parameter_lowest, detail);",
            "}",
        ]
    setter = ["bool module_setting(struct text name, struct text value, bool keep) {"]
    restore = ["void module_settings_restore(void) {"]
    for parameter, kind, least, most, default, when in parameters:
        variable = parameter.lower()
        setter.append(f"    if (text_same(name, (struct text){text(parameter)})) {{")
        if kind == "NUMBER":
            header.append(f"extern uint64_t parameter_{variable};")
            code.append(f"uint64_t parameter_{variable} = {default};")
            code.append(f"static uint64_t kept_{variable} = {default};")
            limits = [f"number < {least}" if least not in "-0" else "", f"number > {most}" if most != "-" else ""]
            refuse = " || ".join(["value.length == 0", "value.bytes[0] < '0'", "value.bytes[0] > '9'", *filter(None, limits)])
            setter += [
                "        uint64_t number = text_number(value);",
                f"        if ({refuse}) {{",
                "            return false;",
                "        }",
                f"        parameter_{variable} = number;",
                f"        kept_{variable} = keep ? number : kept_{variable};",
            ]
            restore.append(f"    parameter_{variable} = kept_{variable};")
        else:
            header.append(f"extern struct text parameter_{variable};")
            code.append(f'static uint8_t bytes_{variable}[2][64] = {{"{default}", "{default}"}};')
            code.append(f"struct text parameter_{variable} = {{bytes_{variable}[0], {len(default)}}};")
            code.append(f"static uint64_t kept_{variable} = {len(default)};")
            setter += [
                "        if (value.length > 64) {",
                "            return false;",
                "        }",
                f"        memcpy(bytes_{variable}[0], value.bytes, value.length);",
                f"        parameter_{variable}.length = value.length;",
                "        if (keep) {",
                f"            memcpy(bytes_{variable}[1], value.bytes, value.length);",
                f"            kept_{variable} = value.length;",
                "        }",
            ]
            restore += [
                f"    memcpy(bytes_{variable}[0], bytes_{variable}[1], kept_{variable});",
                f"    parameter_{variable}.length = kept_{variable};",
            ]
        setter += ["        return true;", "    }"]
    setter += ["    (void)name;", "    (void)value;", "    (void)keep;", "    return false;", "}"]
    code += [*setter, *restore, "}"]
    for file, record in embedded:
        content = system_record(file, record)
        variable = f"{file}_{record}".lower()
        header.append(f"extern const struct text {variable};")
        code.append(f"static const uint8_t {variable}_bytes[] = {{{', '.join(map(str, content))}}};")
        code.append(f"const struct text {variable} = {{{variable}_bytes, {len(content)}}};")
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "declared.h").write_text("\n".join(header) + "\n")
    (folder / "declared.c").write_text("\n".join(code) + "\n")
    # As records, a declaration line is its key, then its words; a job is one field.
    records = [
        FIELD.join(part.encode() for part in ([key, value] if key == "job" else [key, *value.split()]))
        for key, value in pairs
    ]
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
    modules = {}
    for source in sorted((ROOT / "modules").iterdir()):
        folder = BUILD / "modules" / source.name
        name, pairs, declaration, table = declare(source / f"{source.name}.decl", folder)
        objects = compile_into(folder, [*source.glob("*.c"), table], f"-I{folder}")
        built = folder / f"{source.name}.elf"
        run(tool("ld.lld"), *LINK_FLAGS, "--entry=module_entry", *objects, *shared, "-o", built)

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
    run(
        tool("clang"), "-std=c23", "-O1", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS",
        # This computer's own C library has these two, so the runtime library's get other names here.
        "-Dmemcpy=runtime_memcpy", "-Dmemset=runtime_memset",
        f"-I{ROOT / 'runtime'}", f"-I{folder}", *sources, ROOT / "tools" / "standin.c", "-o", program,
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
    in each field. A module's records include what the build made from its declaration."""
    found = [(path.parent.name, path) for path in sorted((ROOT / "modules").glob("*/*.*"))]
    found += [(path.parent.name, path) for path in sorted((BUILD / "modules").glob("*/declared.[ch]"))]
    found += [("runtime", path) for path in sorted((ROOT / "runtime").rglob("*.[chs]"))]
    found += [("core", path) for path in sorted((ROOT / "core").rglob("*.*"))]
    records = [
        FIELD.join([f"{folder}/{path.name}".upper().encode(), *path.read_text().encode().splitlines()])
        for folder, path in found
    ]
    assert len({record.split(FIELD)[0] for record in records}) == len(records), "two source files share a name"
    return records


def fill_storage(image, modules):
    """Prepares the storage area of a disk image and writes into it the files the
    system starts with, by running the storage engine itself on this computer.

    system/ has a folder for each account. A file ending .txt is a structured file:
    each line is a record, written as test files write them, and a first line starting
    #! gives the file's kind and whether ALL accounts may read it. A folder is a raw
    file whose records the build converts. None of this is kept as changes that could
    be undone. Every module is then installed as it would be in the running system: by
    one write of its built form to the manager, which makes the module's records in
    the module index, MODULES, and in PARAMETERS (spec section 9)."""
    lines = ["> PREPARE^256", "< OK"]

    def add_file(name, attributes, records):
        nonlocal lines
        lines += [f"> CREATE^{name}^{'^'.join(attributes)}", "< OK", f"> WRITE^{name}^^NONE", *records, "< OK"]

    for account in sorted((ROOT / "system").iterdir()):
        lines.append(f"= {account.name}")
        for source in sorted(account.iterdir()):
            if source.is_dir():
                records = [
                    test_line(">", path.stem.encode() + FIELD + system_record(source.name, path.stem))
                    for path in sorted(source.iterdir())
                ]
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
    script = BUILD / "fill.txt"
    script.write_text("\n".join(lines) + "\n")
    run(BUILD / "host" / "storage.exe", script, image)
    lines = []
    for name, (code, bundled, settings, owner) in modules.items():
        lines += [f"= {owner}", "> WRITE^CODE", test_line(">", name.encode() + FIELD + code), "< OK"]
    script = BUILD / "install.txt"
    script.write_text("\n".join(lines) + "\n")
    run(BUILD / "host" / "manager.exe", script, image)


def reports():
    """Writes the build's three reports into build/reports (spec section 9). Nothing
    in them fails the build: they are for reading.

    sizes.txt        every module's built size, largest first
    untested.txt     operations no module test sends: for each module, the operations
                     of its declaration that no request in tests/<module>/ names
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
        missing = [name for name in operations if name not in sent.get(declaration.stem, set())]
        if missing:
            untested.append(f"{declaration.stem.upper()}: {' '.join(missing)}")
    (folder / "untested.txt").write_text("\n".join(untested) + "\n")

    # Duplication: runs of lines that match in two places. A line is compared without
    # its comment and spacing; in the second pass also with every name and number
    # replaced, so that copies with the names changed are found too.
    sources = sorted(path for part in ("core", "runtime", "modules") for path in (ROOT / part).rglob("*.c"))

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


def fat16_volume(files, hidden):
    """Returns a FAT16 volume, the format UEFI firmware reads, holding files (path -> content),
    and for each file in the volume's top folder the disk sector its content starts at.
    hidden is how many sectors of the disk come before the volume."""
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
                cluster = store(content)
                entries += long + entry(short, FILE, cluster, len(content))
                if not own:
                    first_data = hidden + 1 + 2 * FAT_SECTORS + ROOT_ENTRIES * 32 // SECTOR
                    placed[name] = first_data + (cluster - 2) * (CLUSTER // SECTOR)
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
        hidden,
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
    return volume.ljust(VOLUME_SECTORS * SECTOR, b"\0"), placed


DISK_SECTORS = 262144  # 128 MiB
BUNDLE_SECTORS = 2048  # room for each copy of the start-up bundle: 1 MiB
BOOT_AT = 2048  # the sector the boot partition starts at
AREA_TYPE = b"MARTINOSSTORAGE1"  # the storage area's partition type; modules/storage/blocks.c has it too
KEEPER_TYPE = b"MARTINOSKEEPER01"  # where memory moved to disk is kept; modules/keeper/keeper.c has it too
KEEPER_SECTORS = 65536  # 32 MiB


def disk_image(boot):
    """Returns a whole disk: a GPT partition table, the boot partition UEFI firmware
    starts from, after it the storage area, empty, and last the keeper's area."""
    last = DISK_SECTORS - 1
    area_at = BOOT_AT + len(boot) // SECTOR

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
    guard = struct.pack("<446xB3sB3sII48x2s", 0, b"\0\2\0", 0xEE, b"\xff\xff\xff", 1, last, b"\x55\xaa")
    disk = bytearray(DISK_SECTORS * SECTOR)
    for sector, content in [
        (0, guard),
        (1, header(1, last, 2)),
        (2, entries),
        (BOOT_AT, boot),
        (last - 32, entries),
        (last, header(last, 1, last - 32)),
    ]:
        disk[sector * SECTOR : sector * SECTOR + len(content)] = content
    return bytes(disk)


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
    check = 0xCBF29CE484222325  # the FNV-1a hash (runtime/record.c)
    for byte in bundle:
        check = (check ^ byte) * 0x100000001B3 % 2**64
    heading = f"BUNDLE^1^{len(bundle)}^{check}^{placed['bundle.a']}^{placed['bundle.b']}^{BUNDLE_SECTORS}"
    heading = record_set([heading.replace("^", "\xfe").encode("latin-1")])
    assert len(heading) + len(bundle) <= room, "the bundle has outgrown its room"
    IMAGE.write_bytes(disk_image(volume(heading + bundle)[0]))


def main():
    shutil.rmtree(BUILD, ignore_errors=True)
    # One tool formats all source the same way (spec section 9).
    sources = [
        path
        for folder in ("core", "runtime", "modules", "tools")
        for path in (ROOT / folder).rglob("*.[ch]")
    ]
    run(tool("clang-format"), "-i", *sources)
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
