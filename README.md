# MartinOS

MartinOS is an operating system for x86-64, written from scratch in C23 with a small
amount of assembly. It is not derived from Linux or any other system and has no POSIX
layer. It consists of a privileged core and 33 modules that run in separate address
spaces and communicate by messages. Its data model (records with multi-valued fields,
described by dictionaries) and its command language follow the Pick operating system.

It is experimental, at version 0.1.0, and runs only in the QEMU virtual machine.

| | |
| --- | --- |
| ![The terminal](docs/images/terminal.png) | ![The desktop](docs/images/desktop.png) |
| The terminal: sentences typed at the input line. `TOTAL` is computed from two fields and `WHO` is looked up in another file. | The desktop: the terminal and the Files program in windows, with the bar and the dock. |
| ![The editor](docs/images/editor.png) | ![The overview](docs/images/overview.png) |
| The editor on a module's declaration and C source, opened from the terminal. | The desktop's overview: every open window, including Settings, Programs, Tasks and Help. |

## Status and limitations

- **Hardware:** QEMU's `q35` machine under UEFI, two processors. It has not been run
  on real hardware.
- **Compatibility:** none. It runs only software written for it. There is no
  networking.
- **Host:** it builds and tests on Windows only. The build runs modules on the host
  through a stand-in for the core (`tools/standin.c`) that uses the Windows API.
- **Drivers:** NVMe, xHCI with USB keyboard, pointer and mass storage, the firmware's
  framebuffer, the battery-backed clock. FAT16 and FAT32 volumes on USB storage are
  read and written, for exchanging files; only FAT16 has been tried.
- **Isolation:** each module has its own address space, and devices are confined to
  their driver's memory with Intel VT-d. A module's declaration lists the operations of
  other modules it calls; that list is shown when the module is installed and is used
  to check dependencies, but calls are not checked against it at run time.
- **Processors:** the core runs under a single lock.
- **Stability:** interfaces, the declaration format and the command language may change
  without notice. The on-disk storage layout is numbered and is converted on upgrade.

## Design

- **Core** (`core/`, about 2,900 lines): scheduling by priority level, address spaces,
  message passing, timers, and delivery of interrupts to drivers as messages. Nothing
  else is privileged.
- **Modules** (`modules/`, about 20,500 lines): drivers, the storage engine, the
  display, the command reader and every program. Each has a declaration file (`.decl`)
  that lists its operations, typed parameters, events, and the operations of other
  modules it calls. The build generates the dispatch table from it.
- **Messages:** a message is a set of records. A record is an identifier and fields; a
  field may hold values, and a value subvalues, separated by the bytes `0xFE`, `0xFD`
  and `0xFC`. The same format is used on disk, between modules and for drawing.
- **Storage:** files of records owned by accounts, kept by hashing in 4 KiB blocks
  with CRC-32 check values. A journal makes each request take effect completely or not
  at all. Changes are logged and can be undone for a configurable time (seven days by
  default). A file's dictionary names its fields, gives them types and rules, and
  defines fields computed from others or looked up in another file. Files can be
  indexed.
- **Command language:** `VERB file WITH conditions BY order names TO target`. One
  module, the reader, parses every sentence using per-account vocabulary files and
  sends a standard request to the module that owns the verb. Programs do not parse.
- **System state as files:** tasks, parameters, devices, windows, events and power are
  files served by modules, read and changed with the same verbs as user data.
- **Parameters:** every tunable value is a typed, range-checked record. Most take
  effect while the module runs.
- **Replacement at run time:** a module, drivers included, can be replaced without a
  restart. The old version hands its state to the new one, and is kept and restored if
  the new one fails to start.
- **Memory:** pages a module has not used recently can be moved to disk.
- **Self-hosting:** the system's source is on its own disk, with an editor and a C
  compiler for the subset of C the system is written in. That compiler builds every
  module, and builds itself to an identical image. The core is built only by Clang.
- **Display:** a compositing display module with windows, outline fonts and a
  pointer. The system starts to a terminal; a parameter switches it to a desktop with
  a bar, a dock and windowed programs built from a small widget library (`parts/`).

There is no C library. The code is compiled by Clang with `-Weverything -Werror` and
linked by LLD. The boot loader is Limine 12.11.3, included in the repository.

## Build, run, test

Requirements: Windows, Python 3, LLVM (Clang, LLD, clang-format), QEMU, and the
Windows SDK.

    py build.py     builds build/martinos.img, a 128 MB disk image
    py run.py       starts it in QEMU, full screen; py run.py window for a window
    py test.py      runs the tests

`py run.py` uses a disk of its own, `disk.img`, created from the built image on first
use. After a rebuild it brings that disk up to the new build and keeps what was made
on it; a dated copy of the disk is kept in `backups/` first. It uses hardware
virtualisation where the host offers it.

The tests are:

- 37 files in `tests/<module>/`, each a list of requests to one module and the replies
  expected, run on the host against the stand-in;
- the same files run again against each module as the system's own compiler builds it;
- `tests/update.py`, which upgrades used disks to a later build;
- `tests/system.txt`, which boots the image in QEMU, types at the terminal, and checks
  the serial output and the disk afterwards.

## Layout

    core/       the core; x86_64/ holds its processor-specific code and assembly
    runtime/    the library compiled into every module: records and messages
    parts/      the widget library, compiled into modules that ask for it
    modules/    one folder per module: source and declaration
    system/     the initial contents of the system account's files
    boot/       the boot loader and its configuration
    tests/      the tests
    tools/      the host stand-in for the core, and the declaration tool
    docs/       the documentation
    build.py, run.py, test.py

About 25,000 lines of C and 240 lines of assembly; the core and modules build to about
1.3 MB.

## Documentation

- [Overview](docs/index.md)
- [Compared with Linux and Windows](docs/compared.md)
- [User guide](docs/guide.md)
- [Writing software](docs/developing.md): modules, declarations, the runtime library,
  windows and tests
- [Internals](docs/internals.md): a detailed account of each part, and of what is not
  built

The same pages are at <https://joefmartin.github.io/MARTOS/>.

## Licence

GNU General Public License, version 3 (`LICENSE`). Copyright (C) 2026 JoeFMartin.
There is no warranty.

The runtime library is compiled into every module, and the widget library into every
program that uses it, so a module or program built for MartinOS is covered by the same
licence when it is distributed.

Limine (`boot/limine/LICENSE`) and the Liberation fonts (`fonts/liberation/LICENSE`)
are third-party and keep their own licences.
