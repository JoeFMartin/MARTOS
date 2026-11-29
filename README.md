# MartinOS

A bespoke operating system written from scratch in C, with a small listed amount of
assembly. The design is the
[MartinOS Design Specification](https://claude.ai/artifact/T3uUKrmdYaqzUY6HUk8BJZ);
this repository follows it.

## Build and run

    py build.py     builds everything into build/martinos.img, a disk image
    py run.py       starts that image in QEMU

The serial port's text appears in the terminal and in `build/serial.log`. Anything
after `py run.py` is passed on to QEMU, for example `py run.py -display none`.

Needed on the development computer: Python 3, LLVM (Clang and LLD) and QEMU, which
brings its own UEFI firmware. The boot loader is in the repository.

## Layout

    core/            the core, the only privileged code
      x86_64/        its processor-specific code, including all its assembly
      limine.c       the only file that knows which boot loader is used
    boot/limine/     Limine 12.11.3, the existing boot loader, with its config and licences
    build.py         the build
    run.py           starts QEMU

Two folders join these when their first code is written: `runtime/` for the runtime
library compiled into every module, and `modules/` with one folder per module, each
holding its source and its declaration file.

## Where it stands

The core starts in QEMU through UEFI, writes "MartinOS" to the serial port and to the
firmware's display area, and halts.
