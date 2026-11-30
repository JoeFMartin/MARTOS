**Overview** · [Compared with Linux and Windows](compared.md) · [User guide](guide.md)

# MartinOS

MartinOS is a small operating system written from scratch in C. It is not based on
Linux or any other system. It keeps all data as records, you control it by typing
plain sentences, and every part of it can be inspected, tuned and replaced while it
runs.

It takes its data model and its command language from the Pick operating system, and
its taste for small parts that do one job from Unix. It runs today in a QEMU virtual
machine and does not run software written for other systems.

![The MartinOS terminal: a file is made, filled and queried in plain sentences](images/terminal.png)

## The idea

Two rules shaped everything.

1. **Lean and modular.** There is one mechanism for each job, and everything else
   reuses it. The whole system is about 16,400 lines of C and 193 lines of assembly:
   a core and 21 modules that together build to under 1 MB.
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
| **Dictionaries** | Each file can have a dictionary that names its fields, says how they are shown, and holds rules every write must meet. |
| **Sentences** | You type sentences that start with a verb: `LIST ORDERS WITH QUANTITY > 100 BY DATE`. Words you add yourself (synonyms, stored sentences) work the same as built-in ones. |
| **Files are the controls** | Running programs, settings, devices, windows, events, even the power switch are files of records. You look at them and change them with the same ten verbs you use on your own data. |
| **Modules** | All code is modules. Each runs in its own confined memory and talks to the others only by messages made of records. Drivers, the storage engine, the display and your own programs are all modules. |
| **A small core** | Only the core is privileged. It has six jobs: memory, turns on the processor and timers, messages, interrupts, device access, and starting and stopping modules. |
| **Accounts** | An account owns files, modules and vocabulary. It is the one unit of ownership and protection. |

## Features

**Talking to it**

- A command language of plain sentences, read by one shared reader for every program.
- It asks for a missing part instead of failing, and asks before destroying more than
  a set number of records.
- Sentences join with `THEN`, passing records from one to the next a portion at a
  time.
- Your own words: synonyms, stored sentences and filler words, per account.

**Data**

- Hashed files that grow and shrink with their contents.
- A journal: each request happens completely or not at all, even if the power fails.
- Undo: every change is kept for a while and can be taken back with `UNDO`.
- Rules in the dictionary (number, date, least, most) checked on every write.
- Indexes on any named field, asked for with one setting and used automatically.
- A check value on every disk block, and a version on every record so that a write
  based on stale data is refused.

**Changing it while it runs**

- Every setting is a record. Changing the record changes the behaviour at once.
- Any module can be replaced while it runs, drivers and the storage engine included.
  The old version hands its state to the new one. A new version that fails soon after
  is rolled back.
- The system's own source is on its disk, with an editor and a C compiler written for
  it. You can change a module, compile it and have it running without leaving the
  system.

**Staying up**

- A module that fails is stopped and started again fresh. The rest carries on.
- Devices are confined by hardware to the memory of their own driver.
- Memory limits per program and per account. Memory not used lately moves to disk.
- Uses up to eight processors.

**On screen**

- Overlapping windows with a title strip and a close mark, a pointer, and one
  reserved key that always returns you to the input line.
- Programs draw with four instructions: rectangle, line, text and image.
- Fonts, colours, scale and keyboard layout are settings.

![Two programs in windows: the editor showing the calculator's source, and Sketch behind it](images/windows.png)

## Where it stands

MartinOS is a working system in an early state. Everything on this page is built and
tested in a QEMU virtual machine (x86-64, UEFI, an NVMe disk, a USB keyboard and
mouse). It has not been run on real hardware.

It has no networking, no power management, and runs none of the software written for
Linux or Windows. The [user guide](guide.md#what-is-not-there-yet) lists what is not
done.

## Read on

- [Compared with Linux and Windows](compared.md): what is different, what you gain and
  what you give up.
- [User guide](guide.md): how to start it, the concepts, the command language, and how
  to write software for it.
- [Design specification](https://claude.ai/artifact/T3uUKrmdYaqzUY6HUk8BJZ): the full
  design and the reasons behind each choice.
