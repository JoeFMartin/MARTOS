# MartinOS

A small operating system written from scratch in C. All data is records, you control
it by typing plain sentences, and every part of it can be inspected, tuned and
replaced while it runs.

![The MartinOS terminal: orders totalled per customer, with the customer's name looked up in another file](docs/images/terminal.png)

MartinOS is not based on Linux or any other system. It takes its data model and its
command language from the Pick operating system, and its taste for small parts that do
one job from Unix. It is about 25,000 lines of C and 240 lines of assembly: a small
privileged core and 33 confined modules, which together build to about 1.3 MB.

> **Status: early and experimental.** It runs in the QEMU virtual machine only, has no
> networking, and runs no software written for other systems. It is built and tested
> on Windows only. It is free software, under the GNU General Public License, version 3.

## A taste

Everything is typed at one input line. This is a real session:

    HOME> sum orders total by who
    WHO            TOTAL
    Acme Ltd          60
    Bell and Sons    925
    Total            985
    HOME> list orders with who contains bell
    ID    CUSTOMER  QUANTITY  PRICE  TOTAL  WHO
    1002  C117           120    2.5    300  Bell and Sons
    1003  C117           250    2.5    625  Bell and Sons

`TOTAL` is worked out from two other fields, and `WHO` is looked up in another file.
The same verbs run the system itself, because its parts are files of records too:

    list tasks                                   what is running
    delete windows 2                             closes a window
    set parameters display.size value to 20      bigger text, at once
    edit source calc/calc.c                      the calculator's source
    compile calc                                 builds it and swaps it in, no restart

## Highlights

- **One data model.** Records with named fields, in files owned by accounts. No
  folders. Dictionaries name the fields, hold rules, and define fields that are
  calculated or looked up in other files.
- **One language.** `VERB file WITH conditions BY order names TO target`, read by one
  shared reader for every program. You add your own words and stored sentences.
- **The system is data.** Tasks, settings, devices, windows, events and the power
  switch are files you list and change with the same verbs.
- **A small core.** Only the core is privileged. Drivers, the storage engine and the
  display are ordinary modules in confined memory that talk by messages.
- **Changed while it runs.** Every setting is live. Any module, drivers included, is
  replaced without a restart, hands its state to the new version, and is rolled back
  if the new version fails.
- **Self-hosting in part.** The system's source is on its own disk, with an editor
  and a C compiler written for it. Every module can be rebuilt from inside.
- **Safe by default.** A journal makes each request all-or-nothing, every change can
  be undone for a week, and a failed module is restarted without taking the rest down.
- **A desktop if you want one.** It starts to a silent terminal; one sentence switches
  it to a desktop with a bar, a dock and windowed programs.

## Quick start

You need Windows with Python 3, LLVM (Clang and LLD) and QEMU. The module tests also
need the Windows SDK. The boot loader (Limine) is in the repository.

    py build.py     builds everything into build/martinos.img
    py run.py       starts MartinOS in QEMU, full screen (py run.py window for a window)
    py test.py      tests each module alone, then the whole system in QEMU

Then type `help` at the input line. The [user guide](docs/guide.md) takes it from
there.

## Documentation

| Page | What is in it |
| --- | --- |
| [Overview](docs/index.md) | What MartinOS is, its core ideas and its features |
| [Compared with Linux and Windows](docs/compared.md) | What is different, what you gain and what you give up |
| [User guide](docs/guide.md) | Starting it, the concepts, the command language, data, the desktop |
| [Writing software](docs/developing.md) | Modules, declarations, the runtime library, windows, tests |

The rest of this file is the working reference for people changing the system: how to
build it, where things are, how the pieces meet, and what is and is not built. Where
it says "the spec", it means the MartinOS Design Specification, which is not in the
repository yet.

## Licence

MartinOS is free software: you may pass it on and change it under the terms of the GNU
General Public License, version 3, as the Free Software Foundation published it. The
file `LICENSE` is that licence. MartinOS comes with no warranty, to the extent the law
allows. Copyright (C) 2026 JoeFMartin.

The runtime library (`runtime/`) is compiled into every module, and the library of
parts (`parts/`) into every program made of them: so a module or a program built for
MartinOS is a work based on them, and the same licence covers it when it is passed on.

Two things in the repository are other people's and keep their own licences: the boot
loader Limine (`boot/limine/LICENSE`) and the Liberation fonts
(`fonts/liberation/LICENSE`).

## Build, run, test

    py build.py     builds everything into build/martinos.img, a disk image
    py run.py       starts MartinOS in QEMU, full screen, on your own disk
    py test.py      tests each module alone, then the whole system in QEMU

The serial port's text appears in the terminal and in `build/serial.log`. Anything
after `py run.py` is passed on to QEMU, for example `py run.py -display none`.
`py run.py` has this computer's processor run the machine's code itself where it can
(the Windows Hypervisor Platform, KVM on Linux, the Hypervisor framework on a Mac),
which is many times quicker than QEMU working each instruction out; where it cannot,
QEMU says so and works them out. The tests work every instruction out, so that they
run the same anywhere; `py test.py system fast` runs the whole-system test the quick
way.
Every test but one is a file in `tests/<module>/`: requests for that one module and
the replies expected, run on this computer with a stand-in for the core
(`tools/standin.c` explains the format). `tests/system.txt` is the whole-system test:
the lines the serial port must say, sentences to type at the terminal through QEMU's
USB keyboard, and then what the storage engine must find on the disk afterwards.

Needed on the development computer: Python 3, LLVM (Clang and LLD), QEMU, which
brings its own UEFI firmware, and the Windows SDK, which the module tests are built
against. The boot loader is in the repository. So far MartinOS has been built and
tested only on Windows: the stand-in for the core that the build and the tests run
modules on (`tools/standin.c`) is written for it.

The build also writes three reports into `build/reports`, which fail nothing and are
for reading: `sizes.txt` (every module's built size), `untested.txt` (operations no
module test sends) and `duplication.txt` (passages of source that are the same in two
places, or the same but for names and numbers). What it reports now is the set-up of
message signals in the two PCI drivers, NVMe and xHCI.

## Layout

    core/            the core, the only privileged code
      x86_64/        its processor-specific code, including all its assembly
      limine.c       the only file that knows which boot loader is used
    runtime/         the runtime library compiled into every module: records and messages
      abi.h          what the core and the runtime library agree on
      x86_64/        its assembly: the trap into the core, and copying and filling memory
    parts/           the library of parts, compiled into the modules that say "with: PARTS"
    modules/         one folder per module: its source and its declaration file (.decl)
    system/          what the system account's files hold at first, one folder per file
    boot/limine/     Limine 12.11.3, the existing boot loader, with its config and licences
    tests/           tests, written as data
    tools/standin.c  the stand-in for the core that module tests run on
    build.py         the build
    run.py           starts QEMU
    test.py          runs the tests

## How the pieces meet

- **Records and sets** are defined in `runtime/record.h`. Every message is a set of
  records. A request's first record names the operation; a reply's first record is
  `OK` or `ERROR`.
- **Messages**: a module traps into the core to call, receive and reply
  (`runtime/abi.h`). The core copies each message into fresh memory of the receiver
  and puts the caller's account in front of every request.
- **The core's own operations** are reached the same way, as requests to the module
  named `CORE`. The core has a declaration, `core/core.decl`, as a module has: it is in
  the module index, its turn length, the share kept for lower levels and the reply time
  limit are parameters that change live, and it records events (a module faulting, a
  module overdue with a reply). Every module also has a parameter PRIORITY, which starts
  as its declaration says; changing it changes the level the core runs the module at.
- **A declaration file** holds `key: value` lines. The build turns it into the table
  that ties each operation to the module's function `do_<operation>`.
- **A built module** is a set of records: its declaration's lines and its code.
  Installing one is a single write of that to the system account's CODE file, which
  the manager serves: the manager makes the module's record in the module index and
  its parameters' records from the declaration, and keeps the code it replaces in
  OLDCODE. The build installs every module this way, by running the manager on this
  computer.
- **A sentence** is read by the READER module only. It looks each word up in the
  account's VOCABULARY file and then the system account's, makes a standard request
  (its fields are listed in `runtime/module.h`) and sends it to the module the verb
  names. What an operation accepts is the words after its name in the declaration:
  the clauses it takes, with `!` on those it needs, and `TAKES`, `GIVES`, `SHOWS`,
  `DESTROYS` and `TYPED`.
- **A parameter** is a line of a module's declaration: its name, NUMBER or TEXT, its
  least and most, its default, and `live` or `load`. The build makes it a variable in
  the module (`parameter_<name>`) and a record in the system account's PARAMETERS
  file. Changing the record's value is the change: the storage engine checks it
  against the dictionary's rule, and the PARAMETERS module tells the running module.
  A sentence can also set one for a single run with USING.
- **An event** is a line of a module's declaration: its name and its severity. The
  module records one with `event(event_<name>, detail)`, which posts it to the EVENTS
  module unless its severity is below the module's parameter LOWEST. EVENTS adds the
  time, the module and the account, keeps it as a record, and posts a critical one to
  the display module, which shows it above the input line until it is acknowledged.
  The storage engine says what goes wrong with the disk as events too, and keeping an
  event is a request to the storage engine: so while the engine is refusing requests,
  EVENTS lets an event of the engine's wait and does not try to write it at once, or
  each refusal would be another event to write, without end.
- **A system file** that a module must watch over is served by that module: the
  file's word in the vocabulary names the module, and QUERY sends it the same READ,
  SCAN, WRITE and DELETE requests it would send the storage engine. Such a module
  reaches the file itself with `module_call_own`, which asks with its own rights.
- **Time**: the core counts ticks. The clock driver reads the battery-backed clock
  once and tells the core the date and time; from then on the core's TIME operation
  gives both how long the system has run and the date and time, as seconds since
  1970. A dictionary name of type TIME is kept as that number and shown as a date and
  a time of day. A module asks the core's TIMER operation to be sent the request
  TIMER after a delay, or at a steady interval.
- **A device with I/O ports** has them in its record's memory as `PORTS`, the first
  port and how many. Its driver reads and writes them through the core
  (`module_port`), which refuses any other port.
- **A dictionary** of a file `X` is the file `DICT.X`, looked for in the file's own
  account and then in the system account. The QUERY module reads names through it.
- **The disk** has a GPT partition table with two partitions: the boot partition the
  firmware starts from, and the storage area. The build fills the storage area by
  running the storage engine itself on this computer.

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

The storage engine keeps files of records in the disk's storage area: blocks with
check values, a journal so that a request happens completely or not at all, a map of
free blocks, files that grow and shrink by growing hashing, long records in runs of
blocks of their own, and a version on every record so that a write based on a stale
read is refused. Each account has its own files, and can let others read one. A write
that breaks a rule of the file's dictionary (a number, a date, a range) is refused.

How long a kept change may wait in memory before it reaches the disk is the engine's
parameter WRITEWAIT, in seconds. At 0, the default, every change is on the disk before
the reply. Above 0, changes wait and are written together, all or none, when the core's
timer says, or sooner if they outgrow the journal; a crash then loses at most that many
seconds of work, and never part of a request. `tests/storage/crash.txt` cuts the
power at each stage and checks what the disk holds afterwards.

Changes can be undone: before a request changes or removes a record the engine keeps
the old value, and lists the request as a record of the system account's CHANGES
file. Setting a change's UNDONE to YES puts every record back, unless something has
changed one of them since; UNDO is a stored sentence that does so for the account's
latest change, and LIST CHANGES shows them. One verb is one change, however many
requests it took. Old values are kept for UNDOSECONDS and in at most UNDOSPACE
kilobytes, the oldest going first; deleting a change's record purges it at once, and
PURGE is a stored sentence that purges all of the account's. A request can ask for no
old values to be kept (the build's filling of the disk and the event log do).
Dropping a whole file cannot be undone.

The core's clock ticks 100 times a second and shares the processor by priority level.
On success the screen stays blank and the core writes "MartinOS started" to the
serial port.

With storage running, the manager starts the modules the module index marks as
needed at start-up, reading their built code from the disk: the display module, which
takes the screen over from the text-only one, and the terminal, which opens its
window. So the system boots to its one input line. Any other module is started the
first time something calls it.

Typing works: the xHCI driver runs the USB controller, the USB layer finds and
describes the devices on it, and the keyboard driver turns a keyboard's reports into
key records, which reach the terminal as posted messages by way of the display module.
A device's signal reaches its driver as a message when the driver is idle.

The command language works (`tests/reader/sentences.txt` shows it, and
`tests/terminal/typing.txt` types at the terminal): the reader understands sentences with
fillers, synonyms, stored sentences, selections, orders, targets, settings and THEN;
asks for a missing part, naming a word it does not know where the file belongs; and has
destroying more than one record confirmed. At a question, a line with nothing typed
leaves it, and a line that begins with a verb is read as a new sentence. The query
module carries out LIST, SELECT, COUNT, SUM, CREATE, SET, COPY and DELETE, and EXPLAIN
says what a word means. CALC, a per-run program (`modules/calc`), works out a sum:
CALC (2 + 3) * 4 says 20. It knows + - * / and brackets, and its numbers are the
amounts SUM adds, so an answer has up to four decimal places.

Sentences joined by THEN pass their records as a stream, a portion at a time: the
reader asks the first sentence for a portion (the storage engine reads the file in
parts of about the reader's parameter PORTION records), gives it to each later
sentence in turn, and carries on until the first has no more. Each operation says in
its reply what it needs carried to its next portion (a count or total so far, the
change its writes belong to, a list's column widths), so the modules keep no state
between portions and one portion is in memory at a time. A chain that writes makes one
change, which one UNDO takes back. A sentence that puts its records in order is given
them all at once. Only the last sentence's reply is shown, and it is shown when the
chain is done. Keys and pointer movements travel as posted records; a module that
falls too far behind loses the newest, where the spec has the sender wait.

Accounts work: ENTER, typed at the terminal, moves the terminal to another account.
The reader hands that verb back to the terminal, the ACCOUNTS module checks the
password if the account has one (kept only scrambled, typed as stars, never kept
among earlier sentences), and the manager has the core move the terminal. The
system account makes accounts and any account can set its own password, by writes to
the ACCOUNTS file. The input line shows the account.

Records can be found by a field's value without reading the whole file: setting INDEX
to YES in a name's dictionary record has the storage engine build an index of that
field, an ordinary file of its own, and keep it in step with every write, removal and
undo, in the same change to the disk. The query module uses an index for a selection
whose conditions must all be met when one of them is that an indexed name equals
some text; sentences are written the same either way. Numbers are not looked up
through an index, since 5 and 5.0 are equal but are different text. An index is asked
for in the file's own account's dictionary, and holds values of up to 1024 bytes.

The date and time work: the device finder reports the PC's battery-backed clock, the
clock driver reads it, and CLOCK (a stored sentence, LIST TIME) shows the time. Events,
changes and tasks carry real dates. The system account sets the clock by a write to
the same record: SET TIME NOW WHEN TO "2030-01-02 03:04:05".

A module can be replaced while it runs, by writing its new built form to CODE (from
the terminal, COPY OLDCODE name TO CODE puts the previous version back, and COPY CODE
name TO CODE brings the same code in afresh). A new version that drops an operation
another module says it uses is refused. Otherwise the manager installs it and then
switches: the core holds calls and posted messages to the module, the old version
finishes what it has accepted and gives its state (operation GIVE), the new version is
started beside it with the devices the module drives, takes the state (operation
TAKE), and is given the module's name and account; held calls go ahead with the new
version. The terminal and the display hand over all they show; the storage engine and
the events module first write what is waiting. A driver's new version makes its
device ready afresh, and devices found again through it are given to their drivers
again. If the new version cannot be brought in, the old one carries on and a critical
event says why; if it fails within ROLLBACK seconds, the old code is put back. Each
replacement records an event with the old and new size. The manager itself is not
switched while running: its new code is used from the next start.

The system's own source is on its disk, and can be changed there. The build puts every
source file into the system account's file SOURCE, a record each, named by its folder
and its name (CLOCK/CLOCK.C, RUNTIME/RECORD.H), with a line in each field. EDIT, a
per-run program, shows one record of any file the storage engine keeps as lines in a
window: EDIT SOURCE CLOCK/CLOCK.C, or EDIT NOTES 1. The arrow keys, Home, End, Page Up
and Page Down move, pressing the pointer puts the cursor there, F2 or Control+S writes
the record and so does closing the window; UNDO at the terminal takes a write back.
Holding Shift while the cursor moves selects. Control+C copies what is selected,
Control+X takes it out as well, Control+V puts in what was copied, Control+A selects
everything and Control+Z takes back the last change, as far back as the window has
been open. Control+F asks what to find and F3 finds it again; Control+G asks which
line to go to. EDIT NOTES 1 TEXT opens one field of the record, named as the file's
dictionary names it, with a line for each of its values, and leaves the record's other
fields as they are: that is how to write a note of several lines, or to give a field
several values. Control with the left and right keys moves a word at a time, with Home
and End to the start and the end of it all, and with Backspace takes out the word
before the cursor; a new line begins as far in as the one before it; and the pointer's
wheel moves three lines a notch. A record whose name ends .C or .H is shown as C: its
comments, its text in quotes, its numbers and the words C keeps for itself each in one
of the display's colours. The editor works that out a line at a time as it draws, and
keeps nothing of it.

Copying goes through the display module (its operations COPY and PASTE), which keeps
what was last copied, so it passes between windows: only the window with the keyboard
may copy or paste, so a program in the background cannot read what is copied. At the
terminal Control+C copies the line being typed, or what the last sentence said if
nothing is typed, and Control+V puts what was copied into the line. The keyboard
driver sends which of Control, Shift and Alt are held with every key.

A key held down repeats. The keyboard driver asks the core's timer to tell it when the
last key to go down has been held long enough, and sends it again and again until it
comes up: its parameters REPEATWAIT and REPEATEVERY, in hundredths of a second, say
after how long and how often. The pointer's wheel reaches the window the pointer is
over (the terminal, if no other) as a pointer record, WHEEL: in the terminal it moves
back and forward through earlier lines, as Page Up and Page Down do, and Control with
Home and End shows the oldest lines kept and the newest. Control with the left and
right keys moves along the line a word at a time.

HELP shows what can be done. It is a verb of the shared reader, and what it shows is
data: the file GUIDE has a record for each topic, whose fields are the lines (`system/
SYSTEM/GUIDE.txt`). HELP NOTES shows the topic NOTES; HELP alone shows the topic START
and then the verbs, the stored sentences and the topics there are, gathered from the
vocabulary and the guide as they stand, so a module brought in is listed too. A word
that is no topic is explained, as EXPLAIN would. An account's own GUIDE is looked in
before the system's: CREATE GUIDE and EDIT GUIDE SHOPPING add a topic. A first word
that is no verb is answered with a pointer to HELP.

COMPILE builds a module inside the system. The compiler is itself a module, written for
this system (`modules/compiler`): COMPILE CLOCK reads the module's source records and
the runtime library's from SOURCE, turns them into machine code, and installs the built
form by the same write to CODE as the build makes, so a running module is replaced on
the spot. It reads the C the modules are written in, and says what is wrong with its
place: `CLOCK/CLOCK.C line 12: Nothing here is called ports`. Its code is plain: every
value goes through one register and every variable lives in memory, so a module comes
out up to twice the size Clang makes it, and slower.

It reads the module's declaration too, the record CLOCK/CLOCK.DECL, with the same code
the build uses (`modules/compiler/declare.c`, which the build runs as `tools/declare.c`),
so a declaration means one thing. A new operation or parameter, or a whole new module,
therefore needs nothing but source records: write HELLO/HELLO.DECL and HELLO/HELLO.C
with the editor and COMPILE HELLO. A declaration's line `verb: HELLO SAY` makes the word
HELLO run the operation SAY: installing the module puts the word in the vocabulary of the
account it is installed for, unless that account or the system already uses the word,
which is then left as it was and named in the reply (spec section 11). The standard verbs
are such lines too, in the declarations of QUERY, READER, TERMINAL and the programs. A module owned by an account is
compiled from that account (COMPILE SKETCH in HOME). The core is not compiled inside
the system yet.

Modules are shared as their source (spec section 11). A USB stick holding a module's
folder, as it is in `modules/`, is all another system needs: in QEMU the folder `share`
beside `run.py` is that stick, holding whatever is in the folder when QEMU starts. The
USB storage driver (`modules/stick`) reads the stick's blocks, and the FAT reader
(`modules/fat`) serves the files on it as two files of records. OUTSIDE has every text
file, named by its path with a line in each field, as SOURCE has; OUTSIDE.RAW has every
file as its bytes. A folder's name with / after it stands for all its files, so

    LIST OUTSIDE
    ENTER SYSTEM
    COPY OUTSIDE CALC/ TO SOURCE
    COMPILE CALC

brings a module in, builds it and installs it with its verbs, for every account. Any
other account brings one in for itself: CREATE SOURCE gives it a file SOURCE of its own,
which the word then means there, and COMPILE builds a module from the account's SOURCE
if it has the module's source, with the runtime library from the system's, and installs
it for that account alone.

Modules go out the same way. A record written to OUTSIDE becomes a text file, in the
folders its path names, and one written to OUTSIDE.RAW a file of its bytes; deleting a
record removes the file. So COPY SOURCE CALC/CALC.DECL CALC/CALC.C TO OUTSIDE puts a
module's source on the stick, and COPY CODE CLOCK TO OUTSIDE.RAW its built form, which
another system installs with COPY OUTSIDE.RAW CLOCK TO CODE: the module installed is
the one the built form names, whatever the file is called. QEMU's folder stick is read
only; `py run.py stick` makes the image of a stick at `share.img` beside `run.py`, and
that is the stick instead, and can be written.

A stick can be plugged in and pulled out while the system runs. The controller's
driver tells the USB layer that a port has changed; that layer looks at every port,
attaches what is new and forgets what has gone, and tells the manager (its request
FOUND), which gives a new device to its driver, tells the driver of one that has gone
(LOST), and records the event PLUGGED or UNPLUGGED. So it is with any USB device. In
QEMU's monitor, `device_del stick` pulls the stick out and `device_add
usb-storage,drive=stick,id=stick` plugs it in.

The stick must hold a FAT volume (FAT16 or
FAT32, with long names; not exFAT); a file of more than 4 megabytes is not served, a
file written has its name in capitals and the first date the format knows, and one
storage device is driven at a time. Only QEMU's sticks have been tried, never a real
one, and of the two formats only FAT16.

`py test.py` holds the compiler to the modules' own tests: it has it build every module
and runs each module's tests again on the result, and it has the compiler as built by
itself build itself again, which must give the same image byte for byte. `py test.py
system` runs only the whole-system test. `py build.py self` goes on to make the disk
again with every module as the system's own compiler builds it, drivers included: that
disk starts and passes the whole-system test too. Only the core on it is Clang's. `MARTINOS_BUILD` names another folder beside
`build` to build into and test from, so that both can be done while the system built
before is running.

The start-up bundle stays current. It holds the modules that start before the disk
can be read and a copy of their settings, and it is kept twice on the boot partition,
each copy led by a record saying how new it is and the hash of the rest. When a bundle
module is replaced or one of its settings changes, the manager writes a new bundle over
the older copy; at the next start the core takes whichever whole copy is newer, so a
crash while writing costs nothing. The boot loader waits a second for a key: its menu
offers a recovery start, in which no module is given settings, so all run with their
defaults.

Graphical programs appear in overlapping windows. A USB mouse moves the pointer:
pressing on a window brings it to the front and gives it the keyboard, its strip drags
it, an edge resizes it, the mark at the strip's end closes it, and anything else over
its contents goes to the program as a pointer record. The reserved key gives the
keyboard back to the terminal. Windows are records of the display module's file
WINDOWS: LIST WINDOWS shows an account its own, SET WINDOWS 2 WIDTH TO 600 changes one
and DELETE WINDOWS 2 closes it. A program can send a picture once (IMAGE) and then draw
it by name. SKETCH is a first graphical program: the pointer draws in its window. The
font and its size, the strip's height, where a new window appears and
whose alerts are shown are parameters of the display module, and the keyboard layout
is a parameter of the keyboard driver (the US layout is built in; others are records
of KEYBOARDS, such as DVORAK). If the display module is left stopped, the text-only
display takes the screen, so that an alert can still be shown.

Each window has a picture of its own (spec section 12). A window's frame is drawn once,
into that picture, and the screen is put together from the pictures: only the part a
change touches, which for a new frame is the rows of the picture that came out different.
So moving, raising or uncovering a window asks nothing of its program, and a key typed
at the terminal sends one line of pixels to the screen, not all of it. A colour of eight
digits is partly see-through, its last two saying how solid it is (FFFFFF80 is white,
half solid), and so is a picture a program sends, pixel by pixel; one routine does all
the mixing. A window's picture takes memory by the window's size (in pieces that hold
a power of two of pixels, kept for the next window when one closes, since the core does
not take memory back), and one account's windows may take as much as the display's
parameter PICTURES says, in megabytes.

Text is drawn from outline fonts, at any size, with smooth edges. The font engine
(`modules/font`) reads a TrueType font, a record of FONTS, and turns one character at one
size into a small picture saying how much of each pixel the character covers, in
whole-number arithmetic throughout: it follows the outline's lines and curves along
eight lines through each row of pixels. The display asks it for a character once, keeps
the picture, and mixes it in the text's colour. The display's parameter FONT names the
font and SIZE its size in pixels: SET PARAMETERS DISPLAY.SIZE VALUE TO 20 changes every
window at once. MONO, the fixed-width font of the terminal and the editor, and SANS are
the Liberation fonts, in `fonts/liberation` with their licence; a font put in
`fonts/private`, which is not part of the repository, is added under its file's name
(HELVETICA, say). If the engine cannot be reached, or the font named is not an outline
font, text is drawn from the font of ready-made pictures, PLAIN8, as before. Small text
is a little soft, since the outlines are not fitted to the pixels; and letters are not
moved closer in pairs.

The terminal decides how a line looks from what kind of line it is; no module sends
colours (spec section 12, "Terminal formatting"). The account is shown on a block of
colour before the input line, and what is typed is coloured word by word as it is typed:
the terminal asks the shared reader what kind of word each is (its operation WORDS), and
shows a verb green, a file blue, the small joining words grey, text in quotes yellow,
and a first word that is no verb red, before Enter is pressed. A question is yellow, an
error red, and a table's heading grey: the query module says which line of a table is
its heading. Page Up and Page Down move back and forward through earlier lines, 512 of
which are kept, and the terminal says how far back the view is. The line being typed is
changed where the cursor is: the arrow keys, Home and End move it, Backspace and Delete
take out what is before and after it. Tab finishes the word at the cursor from the
words the reader knows (its operation COMPLETE); if several begin so, they are shown.
Up and Down bring back the earlier sentences that begin as the line does. The colours are the
display's, by name (its parameters TEXT, HIGHLIGHT, ALERT, QUIET, GOOD and NOTE), so
changing a parameter changes the look at once.

The query module's verbs do more than list. READ NOTES 1 shows a record as it is: a line
for each field that holds anything, under its name, and a line for each further value;
in a table a field's several values stand one under another. A condition may ask for
part of a text, whatever its capitals: LIST NOTES WITH TEXT CONTAINS milk, and STARTS
and ENDS likewise (they are connectives, as = and > are). SUM ORDERS QUANTITY BY
CUSTOMER shows a total for each group of records alike in the names after BY, and one
for them all; COUNT ORDERS BY CUSTOMER counts each group.

A name in a dictionary may be derived (spec section 2, "Dictionary"): it stands for no
field, and its record's DERIVED says how it is worked out each time it is wanted. SET
DICT.ORDERS TOTAL DERIVED TO "PRICE * QUANTITY" makes TOTAL a calculation over the
record's other names, worked out by the runtime library's `text_sum`, which is also
the whole of the calculator. SET DICT.ORDERS WHO DERIVED TO "TITLE IN CUSTOMERS FOR
CUSTOMER" makes WHO a lookup: what the file CUSTOMERS calls TITLE, of the record there
that the order's CUSTOMER names; the records looked up are read in one request the
first time one is wanted, however many records point to them. A derived name is
listed, compared, put in order, totalled and grouped by like any other, and cannot be
set. A lookup of a name that is itself derived in the other file is not followed. A
word in quotes is never taken for a name, so a field may be called what the dictionary
calls one of its own: SET DICT.CUSTOMERS "NAME" FIELD TO 1.

Records are made and found in a few more ways. NEW NOTES makes a record by asking for
each name of the dictionary in turn: a verb may ask (its reply's first record is ASK),
and the shared reader has the terminal put the answer on the end of the sentence, in
quotes, and send it again, until the verb has all it needs. DOWN after a name of BY
puts the greatest first.

Data comes in from the stick and goes out to it (`modules/convert`). IMPORT
PEOPLE.CSV TO PEOPLE reads a table whose first line names the columns; the same verb
reads a list of objects in JSON, an XML document with an element for each record, and
a database's dump of CREATE TABLE and INSERT statements, the file's ending saying
which. Whatever the kind, what is read becomes columns and rows: a column becomes a
name of the file's dictionary, the one it has of that name or a new one, numbers
marked as numbers; a column ID gives the identifiers, and without one the records are
numbered on. Several values in one place (a list, an element that comes again, lines
in one piece of text) become one field's values. EXPORT PEOPLE TO PEOPLE.JSON writes
the same kinds out, for the records and names a LIST would show: the query module's
SELECT, given names, hands each record over as its identifier and its value of each
name, derived names among them. A file is 4 megabytes at most either way, and a
database's own binary file is not read.

A table is made to fit. The terminal tells the shared reader how many characters across
it has room for, the reader passes that on to the verb (the clause `clause_across` of a
standard request), and the query module narrows a table wider than that, its widest
column giving way first; an entry cut short ends in `~`.

DARK and LIGHT are two ready-made looks. Each is a stored sentence that holds eight
sentences, one for each of the display's colours: a stored sentence may hold several,
as values, and typed alone runs them one after another. They change the system's
settings, so the system account types them (ENTER SYSTEM first). A word of your own
that runs several sentences is made the same way: SET VOCABULARY MORNING KIND TO
SENTENCE, then EDIT VOCABULARY MORNING MEANS and a sentence on each line.

What you make on the system is kept apart from the system. `py build.py` makes
`build/martinos.img`, a new disk with nothing on it but the system, and the tests use
copies of that. The machine `py run.py` starts has a disk of its own, `disk.img` beside
`run.py`, made from the built image the first time. When the system has been built
again, `py run.py` brings that disk up to the build before it starts the machine: the
boot partition, with the core and the start-up bundle, is written afresh; the files the
system is made of (its dictionaries, standard words, fonts, keyboard layouts and source)
are written over; and every module is installed again, as COPY ... TO CODE would
install it, so its settings keep their values. Everything else on the disk stays: other
accounts' files, the accounts and their passwords, the events, words and records the
build does not have, modules you brought in. A copy of the disk as it was goes to
`backups` first, named for why and when (`disk-before-update-20240305-140709.img`);
the three newest made for each reason are kept, and a file there under any other kind
of name is never touched.

So that this stays safe from one version to the next, a disk says what it is. The file
`VERSION` beside `build.py` is which MartinOS the source is; the build writes it to the
system account's file VERSION (LIST VERSION). The storage area's first block has a
number for how the area is laid out (`storage_format`, `modules/storage/blocks.h`): the
storage engine turns an older layout into its own when it opens the disk, a step for
each number, and refuses a newer one without reading it, so that the system then stops
at start-up and says so. A change to how anything is kept on the disk takes the next
number and adds its step. Before anything is written, `update_disk` checks both: a disk
whose system or whose layout is newer than the build is left as it is.

The system account's file SEEDED says what the build put on the disk: for each of the
system's files, the records, and for each a number made from its bytes; and the modules
installed. By it an update tells the system's records from yours. A record of the
system's that you changed (or removed) stays as you left it, if the new build has it as
the old one did; if the new build changes it too, `py run.py` names it and asks before
replacing it, and saying no leaves the whole disk as it was. A record or a module the
old build put there and the new one does not have is removed, unless you had changed
the record. A disk from before SEEDED was kept is brought up as disks were before: the
system's records are written over. Last, a module of your own that was built with
another runtime library than the new build's is compiled again from its source, by the
system's own compiler; one that cannot be is named and stays, and the program Programs
shows it as built with an older library. The build asks a disk what it holds through
the storage engine itself, run on this computer (`asked` in `build.py`: the stand-in
keeps replies whole when MARTINOS_REPLIES names a file). `tests/update.py` makes up a
later build and tries all of this.

`py run.py fresh` starts over with a new disk. The disk is 128
megabytes; `py run.py disk 1024` makes it 1024, keeping what is on it: the file is made
longer and its partition table written anew, and the storage engine takes the room in
when it next opens the disk, giving its map of free blocks a second run of blocks for
what the first does not reach.

BACKUP copies everything the account at the terminal keeps to the stick, and RESTORE
puts it back; both are the per-run program `modules/backup`. BACKUP asks the storage
engine which files the account has (a scan of the system account's FILES, the engine's
own list, of which an account is given the part that is its own), and writes each
one's records to the folder BACKUP/<ACCOUNT> on the stick, in parts of under 4
megabytes, with a list of the files and their kinds; the account's words and its
files' dictionaries are files like any other, so they go too. RESTORE asks first, then
makes the files that are not there and writes the records saved over those there now;
a record made since the backup stays. The system account is not backed up: the system
is built anew, and what it keeps of its own stays when it is. A record of more than 3
megabytes is left out, and BACKUP says how many were. The stick has to be one that can
be written: `py run.py stick` makes `share.img`, the image of a stick of 128 megabytes
holding what the folder `share` holds, if there is none yet. While `share.img` is there
it is the stick and the folder is not looked at.

The system starts at the resolution the screen itself prefers: the firmware and the boot
loader see to that. `py run.py` gives QEMU a screen of this computer's main screen's
size and shows it full screen (Ctrl+Alt+F leaves and enters full screen, Ctrl+Alt+G
gives the mouse back); `py run.py window` starts it in a window of 1280 by 800, which
is also what the tests use. Choosing another resolution by a parameter is not built.
`tests/display/pictures.txt` holds the display to the screen it must show, pixel for
pixel, at each line "screen" (a number made from every pixel; a wrong one is answered
with the right one).

A module whose declaration says `lifetime: per-run` is a program: each call to it
gets a copy of its own, named after the module with # and a number, running for the
caller's account. The copy ends itself when its work is done (`module_end`), is not
started again if it fails, shows in TASKS like any copy, and can be stopped by
deleting its record. When a copy or a module is gone, the display closes its windows.
SKETCH is such a program: typing it twice gives two windows and two copies, and
closing a window ends its copy.

Memory is limited. Every module has a parameter MEMORY, the most kilobytes a running
copy of it may have, which starts as its declaration's `memory:` line says (64 MiB if
it has none); the core's parameter ACCOUNTMEMORY is the most all the copies of one
account may have together, the system account's not counted. A copy that asks the core
for more is told no and carries on; one that would not fit at all is not started, and
the caller is told why. The manager tells the core a module's limit and its priority
when it starts the module and whenever the settings change. The storage engine's
working memory is its parameter CACHE, in blocks.

An account can own modules. Writing a built module to CODE from an account other than
the system's installs it in that account's own MODULES, CODE and PARAMETERS files,
which are made if need be; a name a system module has is refused. The reader looks a
verb's module up in the account's index and then the system's. When the account calls
the module, the manager starts it from the account's code, for that account and with
its settings: a standing one runs as NAME@ACCOUNT, which only that account's callers
reach by the plain name. SKETCH is HOME's (its declaration says `owner: HOME`, so its
verb goes into HOME's vocabulary): the system account does not know the word. Not done:
sharing such a module with other accounts, changing its settings through the
parameters module, and replacing it while it runs.

When memory runs short, what has not been used lately is moved to disk. The keeper
module looks every PERIOD and asks the core for pages to move out: the core gives
some whenever fewer pages are free than its parameter RESERVE (or than a request just
failed for want of), choosing pages no copy has touched since it last looked, from
background copies first, then normal, interactive last. The keeper writes them to its
own partition, which no account can read and which it wipes at start-up. A copy that
touches such a page, or hands the core a request that lies in one, waits while the
keeper brings it back; that wait does not count towards the reply time limit. Modules
whose declaration says `stays: yes` (the manager, storage engine, disk driver,
text-only display and the keeper), and every driver, are never moved. LIST TASKS shows
how many pages of each copy are on disk, and heavy bringing back records a warning. A
module called when there is not the memory to start it is started as soon as the
keeper has made room, while its caller waits.

The core uses every processor the machine has, up to eight (`py run.py` gives QEMU
two). The boot loader starts the others where the core says; each has its own stack,
tables and clock. Only one processor is in the core at a time: every way in takes one
lock, so the core's own code stays as it was. A copy runs on one processor at a time;
a copy that is to be stopped while it runs on another processor is stopped by that
one when it next comes in. Time is counted on the first processor. LIST TASKS shows the
processor each copy last ran on.

Devices are confined. The device finder reports the machine's hardware for it (Intel's
VT-d, from the firmware's DMAR table; QEMU has it with `-device intel-iommu`, which
`py run.py` passes) and each PCI device's place on the bus. The core turns the
hardware on before any device on the bus is given to a driver; from then on a device
reaches only the memory its own driver has asked the core for, and nothing once its
driver stops. A machine without that hardware is refused, with a plain message saying
so and how to go on: the core's setting UNCONFINED, kept in the bundle, allows
starting without, and then a critical alert says so at every start-up. AMD's
equivalent is not driven yet.

Shutting down and restarting are writes to the record MACHINE of the manager's file
POWER, for which SHUTDOWN and RESTART are stored sentences. Only the system account
may, and the reader always asks first: a file's word in the vocabulary can say that
giving it a new value needs agreement. The manager stops the standing modules in the
reverse of the order they depend on each other, asking each that has the operation
GIVE to write out what it holds, the storage engine and the disk driver last; the core
then turns the machine off or restarts it, as the device finder read how from the
firmware's fixed tables. Programs are told first: each copy made for a call gets the
request CLOSING and CLOSETIME seconds to end itself, and is stopped if it has not.

A module that fails is contained: the core stops it, whoever was waiting on it gets
an error reply, and the manager starts it again fresh, with the devices it drove. One
that fails more than the manager's RESTARTS in its PERIOD seconds is left stopped and
a critical alert says so. A module that takes more than 30 seconds to reply is treated
as failed. If the manager itself fails, the core starts it again. LIST TASKS shows
the running copies of the account (all of them, for the system account) and STOP, or
deleting a task's record, stops one; LIST DEVICES shows every device and its driver.

The system can start to a desktop (spec section 14; all four stages of it are built). The
display module's parameter GROUND names the module whose window is the whole screen
behind every other: TERMINAL, as it always was, or DESKTOP. The sentences DESKTOP and
TERMINAL set it, for the next start. The ground may keep some of the screen's edges
for itself, and the display keeps every other window within the rest, the work area.
`modules/desktop` draws on its ground a bar along the top, with a corner that shows the
overview, the date and time and the account, and a dock down the left, with a mark for
each record of the file DOCK:
pressing a mark starts the program by the sentence the record holds, as the terminal
would, or brings its window forward, or puts it out of sight if it has the keyboard.
Under a desktop the terminal is a program in a window like any other. A window's strip
has marks to make the window smallest (out of sight until it is asked for), to make it
largest (filling the work area) and to close it; the file WINDOWS says how each is
shown, and can be written.

Windows are handled as on other desktops, and the display does it all, whatever the
ground is. A strip pressed twice within half a second makes its window largest, or as
it was. A window let go at the top of the work area fills it, and at a side fills that
half (WINDOWS shows LARGE, LEFT or RIGHT); pulled away by its strip it is first as it
was. Alt with Tab brings forward the window that has waited longest. The key between
Control and Alt (SUPER, which the keyboard's driver tells of as a key of its own), or
the ground's module by the display's operation OVERVIEW, shows the overview: every
window at once, each made small enough for all to be in sight, the mean of the pixels
it stands for; a press on one picks it, and Escape or a press elsewhere ends it.
Windows have a soft shadow, and strips rounded top corners and their title in the
proportional font SANS. For that a frame's TEXT may name a font and a size and say
CENTRE or RIGHT, and ROUND draws a box with rounded corners; the display keeps what it
has drawn of each font and size it is asked for.

Programs with windows are made of parts (`parts/`): a button, a list that scrolls, a
line to type in, a tick box and a menu, and plain words. A module whose declaration
says `with: PARTS` is built with the library, by the build and by the system's own
compiler alike; no other module carries it. Such a program has one window, the
panel: it says what its parts are (`panel_add`), places them for the room there is
(`panel_lay`, which it defines), and is told when one is acted on (`panel_act`). The
library does the rest: it draws the parts with the display's ordinary instructions
(the display knows nothing of buttons; one instruction was added for them, CLIP, which
keeps what follows within a box), and it has the module's operations POINTER, KEY,
RESIZED, CLOSED and CLOSING. A program does things as people do, by sentences: the
library sends one to the shared reader (`panel_tell`) and shows at the window's foot
what the system said; a sentence that must be agreed to is asked about there, with Yes
and No. The library's operation SHOWN says what a window shows, a record to a part,
which is how these programs are tested (tests/sample tries each part).

Five programs are built so, each started from the dock or by its verb: Files (BROWSE:
the account's files, a file's records, a record's fields by their dictionary names,
and the editor on a record), Settings (SETTINGS: the looks, the size of text, the
keyboard, starting to the desktop, the accounts; the system account changes them, as
at the terminal), Programs (PROGRAMS: the modules installed, whose each is and what it
may call; removes one, brings one in from the stick and compiles it), Tasks (RUNNING:
what is running, read again every two seconds, and stopping one) and Help (MANUAL: the
guide's topics, to read and to search). SAMPLE shows one of each part. A mark of the
dock has a picture, twelve rows of twelve dots, in its record of the file DOCK. Not
built: anything in Settings about the disk, which the system cannot yet say how full
it is.

An account is entered from the desktop as from the terminal. A press on the account at
the end of the bar turns it into a line to type in: the account's name, and then its
password if it has one, shown as stars. The desktop asks the accounts module, which
takes ENTER from the terminal and the desktop and from nothing else, and which has the
desktop moved to the account; what the dock starts from then on is started for it, so
Settings opened after SYSTEM is entered changes settings. While the line is there the
keyboard is the ground's (the display lets the ground's own module reach its window
whatever account it is in, to give it the keyboard and nothing else), and the window that had it has it back afterwards.
Windows an account opened stay open, and usable, after the desktop has moved to another.

`py run.py` starts QEMU again when the system restarts itself: run on this computer's
processor, QEMU cannot always restart the machine, so it is told to end instead, and
the core says last of all whether it is stopping or restarting.

What keeps the screen quick. The processor's interrupt controller is driven in
whichever of its two modes it is found in: a machine that hosts this one may have
switched it to the second (x2APIC), whose registers are the processor's own and not in
memory, and the core once stopped there. Memory is copied and filled by the
processor's own instructions (`runtime/x86_64/bytes.s`), eight bytes at a time, in
everything the build makes for the machine. And the display mends the screen once a
hundredth of a second for all the moves a pointer made in that time, where it used to
put the screen together again for each: a window dragged across the screen now keeps
up with the hand. Measured in QEMU at 1920 by 1080, with and without the processor's
help: a sentence is carried out and shown in about a tenth of a second, and the screen
is settled about a twentieth of a second after a drag ends, where it was a second or
more behind. Changing a window's size still draws the window again for every move.

Not there yet: sending a request without waiting for the reply; sharing an
account's module with other accounts and changing its settings through the parameters
module; AMD's device confinement; replacing the manager itself while it runs; showing
a long chain's output as it comes; getting a USB device going again after it has
refused a transfer.

A module is removed by deleting its record of CODE, as it is installed by writing one:
DELETE CODE CALC. The manager takes out its record in the module index, its settings
and the verbs its declaration gave the vocabulary, and moves its code to OLDCODE, so
COPY OLDCODE CALC TO CODE installs it again. It refuses if the system cannot start
without the module, if another module's declaration says it uses it, if a file word
names it as the module that serves the file, or if it is running. An account removes
the modules of its own; the system's are the system account's to remove.

Installing asks first when it should. COPY ... TO CODE and COMPILE are checked as a
verb that destroys is: the manager's operation CHECK says whether the module is new
to whoever installs it, or would call a module its last version did not, and its line
says which modules the declaration lets it call and for what; the user answers before
anything is installed. A module can call only what its declaration says it uses, so
the line is what it can touch.

A copy that one processor stops while it is running on another is marked, and the other
processor stops it when it next comes into the core. Whatever brought it in of the
copy's own doing, a trap or a fault, is then dropped, and the processor is given
something else to run. (It used to be carried out for a copy that was no longer there,
which once in many runs brought the core down while modules were being replaced.)

Every driver can be replaced while it runs, the keyboard's among them. A new version is
made ready beside the old under another name, and what it asks for meanwhile it asks in
the module's own name (the core stamps its requests so), so that a device's data, which
the USB controller's driver posts to whoever asked, still reaches it once the names are
swapped. A driver told to drive its device a second time, as all are when the device
finder is replaced, starts afresh.
