**Overview** · [Compared with Linux and Windows](compared.md) · [User guide](guide.md) · [Writing software](developing.md) · [Internals](internals.md)

# MartinOS

MartinOS is a small operating system written from scratch in C. It is not based on
Linux or any other system. It keeps all data as records, you control it by typing
plain sentences, and every part of it can be inspected, tuned and replaced while it
runs.

It takes its data model and its command language from the Pick operating system, and
its taste for small parts that do one job from Unix.

![The MartinOS terminal: orders totalled per customer, with the customer's name looked up in another file](images/terminal.png)

## At a glance

| | |
| --- | --- |
| **Kind of system** | A small privileged core with everything else in confined modules that talk by messages (a microkernel design) |
| **Written in** | C, about 25,000 lines, and about 240 lines of x86-64 assembly |
| **Parts** | The core and 33 modules, about 1.3 MB built |
| **Runs on** | The QEMU virtual machine (x86-64, UEFI). Not yet tried on real hardware |
| **Built on** | Windows, with Python 3, LLVM and QEMU |
| **Runs existing software** | No |
| **Networking** | None |
| **Status** | Early and experimental |
| **Licence** | The GNU General Public License, version 3 |

## The idea

Two rules shaped everything.

1. **Lean and modular.** There is one mechanism for each job, and everything else
   reuses it. One reader understands every sentence for every program; one record
   format carries data on disk, between modules and to the screen.
2. **Nothing is hardcoded.** Every number the system runs by (how long a turn on the
   processor lasts, how much memory a program may have, the colour of the text) is a
   named setting you can list and change while the system runs.

For the person at the keyboard there is a third rule: **silence**. The system starts
to a blank screen with one input line. It shows you what you ask for and nothing
else, unless something critical happens.

## Core aspects

| Aspect | What it means |
| --- | --- |
| **Records** | All data is records: an identifier and fields, where a field can hold several values. Records live in files, and files belong to accounts. There are no folders. |
| **Dictionaries** | Each file can have a dictionary that names its fields, says how they are shown, holds rules every write must meet, and defines names that are calculated or looked up in another file. |
| **Sentences** | You type sentences that start with a verb: `LIST ORDERS WITH QUANTITY > 100 BY DATE`. Words you add yourself (synonyms, stored sentences) work the same as built-in ones. |
| **Files are the controls** | Running programs, settings, devices, windows, events, even the power switch are files of records. You look at them and change them with the same verbs you use on your own data. |
| **Modules** | All code is modules. Each runs in its own confined memory and talks to the others only by messages made of records. Drivers, the storage engine, the display and your own programs are all modules. |
| **A small core** | Only the core is privileged. It has six jobs: memory, turns on the processor and timers, messages, interrupts, device access, and starting and stopping modules. |
| **Accounts** | An account owns files, modules and vocabulary. It is the one unit of ownership and protection. |

## Features

**Talking to it**

- A command language of plain sentences, read by one shared reader for every program.
- It asks for a missing part instead of failing, and asks before destroying more than
  a set number of records.
- Words are coloured by kind as you type, Tab finishes a word, and `HELP` is built in.
- Sentences join with `THEN`, passing records from one to the next a portion at a
  time.
- Your own words: synonyms, stored sentences and filler words, per account.

**Data**

- Hashed files that grow and shrink with their contents.
- Selections with `=`, `<`, `>`, `CONTAINS`, `STARTS` and `ENDS`; sorting up or down;
  totals and counts per group.
- Derived names: a field worked out from others (`PRICE * QUANTITY`), or looked up in
  another file (the customer's name for an order).
- Rules in the dictionary (number, date, least, most) checked on every write.
- Indexes on any named field, asked for with one setting and used automatically.
- A journal: each request happens completely or not at all, even if the power fails.
- Undo: every change is kept for a while and can be taken back with `UNDO`.
- Import and export of CSV, TSV, JSON, XML and SQL dumps, and a backup of an account,
  all by way of a USB stick.

**Changing it while it runs**

- Every setting is a record. Changing the record changes the behaviour at once.
- Any module can be replaced while it runs, drivers and the storage engine included.
  The old version hands its state to the new one. A new version that fails soon after
  is rolled back.
- The system's own source is on its disk, with an editor and a C compiler written for
  it. You can change a module, compile it and have it running without leaving the
  system.
- Modules are shared as source on a USB stick, compiled on arrival. Installing a new
  module asks first and says what it may call.

**Staying up**

- A module that fails is stopped and started again fresh. The rest carries on.
- Devices are confined by hardware to the memory of their own driver.
- Memory limits per program and per account. Memory not used lately moves to disk.
- Uses up to eight processors.

**On screen**

- A terminal with scroll-back, tables fitted to the window, and dark and light looks.
- Text drawn from outline (TrueType) fonts at any size, by a font engine written for
  the system.
- Overlapping windows that can be moved, resized, made largest or put out of sight.
- An optional desktop: a bar, a dock, an overview of every window, and programs for
  files, settings, installed programs, running tasks and help.

![The MartinOS desktop: a bar along the top, a dock down the left, and the terminal and the Files program in windows](images/desktop.png)

## Where it stands

MartinOS is a working system in an early state. Everything on this page is built and
tested in a QEMU virtual machine (x86-64, UEFI, an NVMe disk, a USB keyboard, mouse
and stick). It has not been run on real hardware.

It has no networking, no power management, and runs none of the software written for
Linux or Windows. The [user guide](guide.md#what-is-not-there-yet) lists what is not
done.

## Read on

- [Compared with Linux and Windows](compared.md): what is different, what you gain and
  what you give up.
- [User guide](guide.md): how to start it, the concepts, the command language, working
  with data, and the desktop.
- [Writing software](developing.md): how to write a module, inside the system or on
  the development computer.
- [Internals](internals.md): building and testing, the layout of the source, and a
  detailed account of how each part works and what is not built.
