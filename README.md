# MartinOS

A bespoke operating system written from scratch in C, with a small listed amount of
assembly. The design is the
[MartinOS Design Specification](https://claude.ai/artifact/T3uUKrmdYaqzUY6HUk8BJZ);
this repository follows it.

## Build, run, test

    py build.py     builds everything into build/martinos.img, a disk image
    py run.py       starts that image in QEMU
    py test.py      starts it without a window and checks what it says

The serial port's text appears in the terminal and in `build/serial.log`. Anything
after `py run.py` is passed on to QEMU, for example `py run.py -display none`.
`tests/system.txt` lists the lines the whole-system test waits for.

Needed on the development computer: Python 3, LLVM (Clang and LLD) and QEMU, which
brings its own UEFI firmware. The boot loader is in the repository.

## Layout

    core/            the core, the only privileged code
      x86_64/        its processor-specific code, including all its assembly
      limine.c       the only file that knows which boot loader is used
    runtime/         the runtime library compiled into every module: records and messages
      abi.h          what the core and the runtime library agree on
      x86_64/        its one assembly routine
    modules/         one folder per module: its source and its declaration file (.decl)
    system/          what the system account's files hold at first, one folder per file
    boot/limine/     Limine 12.11.3, the existing boot loader, with its config and licences
    tests/           tests, written as data
    build.py         the build
    run.py           starts QEMU
    test.py          the whole-system test

## How the pieces meet

- **Records and sets** are defined in `runtime/record.h`. Every message is a set of
  records. A request's first record names the operation; a reply's first record is
  `OK` or `ERROR`.
- **Messages**: a module traps into the core to call, receive and reply
  (`runtime/abi.h`). The core copies each message into fresh memory of the receiver
  and puts the caller's account in front of every request.
- **The core's own operations** are reached the same way, as requests to the module
  named `CORE`.
- **A declaration file** holds `key: value` lines. The build turns it into the table
  that ties each operation to the module's function `do_<operation>`.

## Where it stands

The core starts in QEMU through UEFI, sets up memory and the processor, starts the
manager module in its own confined space and hands it the start-up bundle as a
message. The manager asks the core what the boot loader handed over and starts every
module in the bundle that drives no device. It then gives each device to the module
that drives its kind, granting that module the device's memory:

- the text-only display module gets the display area, clears it, and can show lines
  of plain text; the manager uses it to say why start-up failed;
- the device finder gets the firmware's tables, finds the PCI bus in them, is granted
  the bus and reports every device on it as a record;
- the NVMe driver gets the disk controller, has it signal by message, and reads and
  writes runs of blocks.

The core's clock ticks 100 times a second and shares the processor by priority level.
On success the screen stays blank and the core writes "MartinOS started" to the
serial port.

Not there yet, in the order planned: the storage engine, parameters
and events, the command language, the terminal and display, USB input, moving memory
to disk, replacing and restarting modules, device confinement, more than one processor.
