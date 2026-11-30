[Overview](index.md) · [Compared with Linux and Windows](compared.md) · **User guide**

# User guide

This guide covers how to start MartinOS, the ideas you need, how to work with it day
to day, and how to write software for it. Everything shown here was typed into the
running system.

- [Getting it running](#getting-it-running)
- [Your first minutes](#your-first-minutes)
- [Core concepts](#core-concepts)
- [The command language](#the-command-language)
- [Working with data](#working-with-data)
- [Making the language your own](#making-the-language-your-own)
- [Accounts](#accounts)
- [Looking at and controlling the system](#looking-at-and-controlling-the-system)
- [Programs and windows](#programs-and-windows)
- [Writing software](#writing-software)
- [When something goes wrong](#when-something-goes-wrong)
- [What is not there yet](#what-is-not-there-yet)

## Getting it running

MartinOS runs in the QEMU virtual machine. It is built on a Windows computer.

**You need**

- Python 3
- LLVM (Clang and LLD)
- QEMU, which brings its own UEFI firmware
- the Windows SDK, which the module tests are built against

The boot loader (Limine) is in the repository.

**Build, start, test**

    py build.py     builds everything into build/martinos.img, a disk image
    py run.py       starts that image in QEMU
    py test.py      tests each module alone, then the whole system in QEMU

`py run.py` gives the virtual machine two processors, 256 MB of memory, an NVMe disk,
a USB keyboard and mouse, and Intel's device confinement. Anything you add after
`py run.py` is passed on to QEMU.

**Starting and stopping**

The screen stays blank while the system starts, then shows one input line. To stop,
enter the system account and type `SHUTDOWN` (see [Power](#power)).

The boot loader waits one second for a key. Its menu offers a **recovery start**, in
which every module runs with its default settings. Use it if a setting you changed
stops the system from starting.

## Your first minutes

The screen shows one line at the bottom:

    HOME>

`HOME` is the account you are in. Type a sentence and press Enter. The reply appears
above the input line.

    HOME> calc (2 + 3) * 4
    20
    HOME> clock
    ID   Date and time        Seconds running
    NOW  2026-11-30 16:02:35              124

Things to know straight away:

- **Words can be typed in any case.** `calc`, `Calc` and `CALC` are the same word.
- **Up and Down bring back earlier sentences**, the last 64.
- **The system says nothing unless asked.** No reply beyond a short confirmation
  means the sentence worked.
- **A list too wide for the screen wraps.** The setting `DISPLAY.SCALE` makes the
  characters smaller or larger.
- **If a sentence is incomplete, the system asks.** Type the missing part, or press
  Enter on an empty line to drop the question.
- **A program you start takes the keyboard.** Press **Escape** to return to the input
  line. The program keeps running in its window.

Try a graphical program: type `sketch`, draw with the mouse button held, then press
Escape.

## Core concepts

There are eight ideas. Everything else is built from them.

### Record

A record is the one unit of data. It has an **identifier** and then **fields**. A
field can hold several **values**, and a value several **subvalues**. A record is
text; a number is kept as its digits.

    identifier   field 1    field 2       field 3
    1001         C204       2024-03-05    P17, P40

A **raw** record is an identifier followed by bytes the system does not interpret,
for pictures, code and the like.

### File

A file is a named collection of records. It belongs to one account. There are no
folders: a record is found by account, file and identifier.

### Dictionary

The dictionary of a file `ORDERS` is the file `DICT.ORDERS`. Each of its records
gives a field a **name**, and says how it is read and shown, and what rule every
write must meet. A file works without a dictionary, but names are what let you write
`WITH QUANTITY > 100`.

### Account

An account owns files, modules and words. It is the only unit of ownership. You are
always working in one account, shown on the input line. The system starts in `HOME`.
The account `SYSTEM` owns the system's own files and is the only one that can change
settings, make accounts or shut down.

### Vocabulary

Each account has a file `VOCABULARY` of the words it understands. A word is looked up
there first, and then in the system's vocabulary. A word is one of these kinds:

| Kind | Meaning | Example |
| --- | --- | --- |
| Verb | Runs an operation of a module | `LIST`, `CALC` |
| File | Names a file | `ORDERS`, `TASKS` |
| Connective | Marks a part of a sentence | `WITH`, `BY`, `TO`, `THEN` |
| Filler | Ignored | `THE`, `A`, `ME`, `OF`, `ALL` |
| Synonym | Stands for other words | `SHOW` for `LIST`, `OVER` for `>` |
| Sentence | A stored sentence | `UNDO`, `SHUTDOWN` |

### Module

A module is the only kind of code. Each has one stated job and a list of
**operations** it carries out. Modules run confined, each in memory of its own, and
call each other only by messages. A program is simply a module reached through a
verb.

A module is either **standing** (one copy that stays, such as the storage engine) or
**per-run** (a fresh copy for each call, such as the editor).

### Parameter

A parameter is a named setting of a module, with a type, a least and a most. It is a
record in the file `PARAMETERS`, named `MODULE.NAME`, for example `STORAGE.WRITEWAIT`.
Changing the record changes the behaviour.

### Event

An event is a record of something that happened: which module, when, and how severe
(trace, note, warning or critical). Events are kept in the file `EVENTS`. A critical
event is also shown above the input line.

## The command language

### The shape of a sentence

A sentence starts with a verb. After it come the parts the verb accepts, in this
order:

    VERB  file  records  WITH selection  BY order  names  TO target  USING settings

| Part | What it is | Example |
| --- | --- | --- |
| File | The file to work on | `ORDERS` |
| Records | Identifiers, if you want particular records | `1001 1002` |
| Selection | Conditions, after `WITH` | `WITH QUANTITY > 100 AND CUSTOMER = C117` |
| Order | Names to sort by, after `BY` | `BY DATE` |
| Names | The fields to show or act on | `CUSTOMER QUANTITY` |
| Target | Where the result goes, or a new value, after `TO` | `TO BIGORDERS` |
| Settings | A module's parameters for this one run, after `USING` | `USING KIND RAW` |

Every part is optional unless the verb needs it. If a needed part is missing, the
system asks for it.

### The standard verbs

| Verb | What it does | Example |
| --- | --- | --- |
| `LIST` | Shows records | `LIST ORDERS BY DATE CUSTOMER QUANTITY` |
| `SELECT` | Picks records, to keep or to pass on | `SELECT ORDERS WITH QUANTITY > 100 TO BIGORDERS` |
| `COUNT` | Counts records | `COUNT ORDERS WITH CUSTOMER = C117` |
| `SUM` | Totals a field | `SUM ORDERS QUANTITY` |
| `CREATE` | Makes a file | `CREATE ORDERS` |
| `SET` | Gives a field a value, making the record if need be | `SET ORDERS 1001 QUANTITY TO 15` |
| `COPY` | Copies records to another file, which must exist | `COPY ORDERS 1001 TO ARCHIVE` |
| `DELETE` | Removes records, or a whole file | `DELETE ORDERS 1001` |
| `ENTER` | Moves the terminal to another account | `ENTER SYSTEM` |
| `EXPLAIN` | Says what words mean. Not working at the terminal yet: see [known faults](#known-faults). | `EXPLAIN SHOW COPY THE ORDERS` |

The system also comes with `EDIT`, `COMPILE`, `CALC` and, in `HOME`, `SKETCH` (see
[Programs and windows](#programs-and-windows)).

### Conditions

A condition is a name, a comparison and a value. Join conditions with `AND` or `OR`.

| You can write | Or | Meaning |
| --- | --- | --- |
| `=` | `IS`, or nothing at all | equal |
| `<>` | `NOT` | not equal |
| `>` | `OVER`, `AFTER` | greater |
| `<` | `UNDER`, `BEFORE` | less |
| `>=` | | at least |
| `<=` | | at most |

    COUNT ORDERS WITH CUSTOMER = C117 AND QUANTITY < 200
    COUNT ORDERS WITH CUSTOMER C204 OR QUANTITY > 200

### Friendlier wording

Fillers are ignored and synonyms are replaced, so these two sentences are the same:

    LIST ORDERS WITH QUANTITY > 100
    Show me the orders with a quantity over 100

### Joining sentences with THEN

`THEN` passes the records of one sentence to the next, in place of its file:

    SELECT ORDERS WITH QUANTITY > 100 THEN COUNT
    SELECT ORDERS WITH QUANTITY > 100 THEN LIST BY QUANTITY QUANTITY
    SELECT MANY WITH N > 100 THEN SELECT WITH N <= 110 THEN COUNT

Only the last sentence's reply is shown. A chain that writes is one change, so one
`UNDO` takes all of it back.

### Quotes

Put text in quotes when it has spaces, or when it is a word the system would
otherwise read as part of the sentence:

    SET NOTES 2 TEXT TO "typed in QEMU"
    SET VOCABULARY "BIG" MEANS TO "ORDERS WITH QUANTITY > 100"

### Questions and confirmation

    HOME> copy orders 1001
    Copy to what?
    HOME> list frobs with a quantity over 100
    I do not know the file FROBS. List which file?

Answer with the missing part. An empty line drops the question, and a line that
starts with a verb is taken as a new sentence.

A sentence that would destroy more than one record, or a whole file, asks first:

    HOME> delete bigorders with quantity > 100
    Delete 2 records from BIGORDERS?

Answer `y` to go ahead. How many records may be destroyed without asking is the
parameter `READER.CONFIRMOVER`.

### Case

Words of the language can be typed in any case. **Values are kept exactly as typed.**
`C117` and `c117` are different values, and the values the system itself understands
are in capitals: write `TYPE TO NUMBER`, not `type to number`.

## Working with data

This walk-through makes a small order book.

### Make a file and name its fields

    create orders
    set dict.orders customer field to 1
    set dict.orders quantity field to 2
    set dict.orders quantity type to NUMBER

The first line makes the file. The next lines write its dictionary: the name
`CUSTOMER` stands for field 1, and `QUANTITY` for field 2, read as a number. Without
`TYPE TO NUMBER` a field is compared and sorted as text, so that 15 would come after
100.

### Put records in

    set orders 1001 customer to C204
    set orders 1001 quantity to 15
    set orders 1002 1003 customer to C117
    set orders 1002 quantity to 120
    set orders 1003 quantity to 250

`SET` makes a record that does not exist yet. Several identifiers, or a selection,
set many records at once.

### Ask questions

    HOME> show me the orders with a quantity over 100
    ID    CUSTOMER  QUANTITY
    1002  C117           120
    1003  C117           250
    HOME> count orders with customer = C117
    2 records
    HOME> sum orders quantity
    385

Name the fields you want to see after the selection and order:
`LIST ORDERS BY QUANTITY CUSTOMER` shows only the customer, sorted by quantity.

### Keep a result

    select orders with quantity > 100 to bigorders
    list bigorders

`TO` and a name puts the selected records in a file of that name.

### What a dictionary record holds

A dictionary is itself a file, so you list and change it like any other:
`LIST DICT.ORDERS`.

| Name | Meaning |
| --- | --- |
| `FIELD` | The field number the name stands for. 0 is the identifier. |
| `TYPE` | How the text is read: `TEXT`, `NUMBER`, `DATE` or `TIME`. |
| `HEADING` | The column heading when listed. |
| `WIDTH` | The column width when listed. |
| `RULE` | A rule every write must meet: `NUMBER` or `DATE`. |
| `LEAST`, `MOST` | For a number rule, the range allowed. |
| `INDEX` | `YES` to keep an index of the field. |

### Rules

    set dict.orders quantity rule to NUMBER
    set dict.orders quantity most to 500

From then on a write that breaks the rule is refused, whoever makes it:

    HOME> set orders 1001 quantity to 9999
    QUANTITY must be a number up to 500.

### Indexes

    set dict.orders customer index to YES

The storage engine builds an index of the field and keeps it in step with every
change. Sentences are written the same as before; a selection that asks for an
indexed name to equal some text uses the index instead of reading the whole file.
Indexes are not used for numbers or for ranges.

### Raw files

    create snaps using kind RAW

A raw file holds records whose contents the system does not interpret.

### Undo

    HOME> set orders 1001 quantity to 999
    1 record set
    HOME> undo
    1 record set

`UNDO` takes back your latest change. `LIST CHANGES` shows what can still be undone.
Old values are kept for a week and in at most 4 MB by default
(`STORAGE.UNDOSECONDS` and `STORAGE.UNDOSPACE`), the oldest going first. `PURGE`
drops all your kept changes at once. Deleting a whole file cannot be undone.

### Safety on disk

Each request reaches the disk completely or not at all. By default every change is on
the disk before you see the reply. Setting `STORAGE.WRITEWAIT` above 0 lets changes
wait that many seconds and be written together, which is faster; a power cut then
loses at most that many seconds of work, and never part of a request.

## Making the language your own

Your account's vocabulary is a file, so you add words by writing records.

**A synonym** stands for other words:

    set vocabulary big kind to SYNONYM
    set vocabulary "big" means to "orders with quantity > 100"
    count big

**A stored sentence** runs when its word is typed first. The rest of the line follows
it:

    set vocabulary howmany kind to SENTENCE
    set vocabulary "howmany" means to "count orders"
    howmany with customer = C117

Once a word stands for something, name it in quotes to change it, as above.

Two words that come with the system help you see what you have:

    list files         the files of this account
    list overrides     the words this account has added

Words in your vocabulary win over the system's, so you can also rename or replace a
standard word for your account alone.

## Accounts

    enter system

moves the terminal to another account. The input line shows where you are. If the
account has a password you are asked for it; it is shown as stars.

At first there are two accounts, `SYSTEM` and `HOME`, and neither has a password.

- **Make an account**, from the system account, by giving it a password:
  `set accounts joe password to opensesame`
- **Change your own password** the same way, from your own account.

Passwords are kept only in scrambled form. An account sees its own files. The system
account reaches every file.

## Looking at and controlling the system

There are no special commands for running the system. Its parts are files, and you
use the standard verbs on them.

| File | What its records are | Typical use |
| --- | --- | --- |
| `TASKS` | Running copies of modules | `LIST TASKS`, `DELETE TASKS 16` |
| `MODULES` | Installed modules: job, operations, size | `LIST MODULES BY SIZE MODULE SIZE` |
| `PARAMETERS` | Every setting | `LIST PARAMETERS`, `SET PARAMETERS ... VALUE TO ...` |
| `EVENTS` | What has happened | `LIST EVENTS` |
| `CHANGES` | Changes that can be undone | `LIST CHANGES` |
| `DEVICES` | The machine's devices and their drivers | `LIST DEVICES` |
| `WINDOWS` | Windows on the screen | `LIST WINDOWS`, `SET WINDOWS 2 WIDTH TO 600` |
| `TIME` | The clock, one record `NOW` | `CLOCK` |
| `POWER` | The power switch, one record `MACHINE` | `SHUTDOWN`, `RESTART` |
| `ACCOUNTS` | Accounts | `SET ACCOUNTS JOE PASSWORD TO ...` |
| `VOCABULARY` | The words you understand | `LIST VOCABULARY` |
| `SOURCE` | The system's source, a record per source file | `EDIT SOURCE CALC/CALC.C` |
| `CODE`, `OLDCODE` | Built modules, and the versions they replaced | `COPY OLDCODE CLOCK TO CODE` |
| `KEYBOARDS`, `FONTS` | Keyboard layouts and fonts | `LIST KEYBOARDS` |

An account sees its own records in these files (its own tasks, windows, events and
changes). The system account sees them all.

The stored sentences that come with the system are short forms of such writes:

| Word | Stands for |
| --- | --- |
| `STOP` | `DELETE TASKS` (add the task's number) |
| `UNDO` | `SET CHANGES LAST UNDONE TO YES` |
| `PURGE` | `DELETE CHANGES WITH CHANGE > 0` |
| `DISMISS` | marks critical events as seen |
| `CLOCK` | `LIST TIME` |
| `SHUTDOWN` | `SET POWER MACHINE STATE TO OFF` |
| `RESTART` | `SET POWER MACHINE STATE TO RESTART` |

### Settings

    SYSTEM> list parameters reader.confirmover
    Parameter                 Value         Default       Type    Least     Most      Applies
    READER.CONFIRMOVER        1             1             NUMBER  0         1000000   LIVE
    SYSTEM> set parameters reader.confirmover value to 50
    1 record set

Only the system account can change a setting. A value outside the declared range is
refused. `LIVE` settings take effect at once; the few marked `LOAD` take effect when
the module next starts. Every change is recorded as an event.

To set a parameter for one sentence only, use `USING`: `CREATE SNAPS USING KIND RAW`.

Some settings worth knowing:

| Setting | Default | What it does |
| --- | --- | --- |
| `READER.CONFIRMOVER` | 1 | Destroying more records than this asks first |
| `STORAGE.WRITEWAIT` | 0 | Seconds a change may wait before reaching the disk |
| `STORAGE.UNDOSECONDS` | 604800 | How long old values are kept for undo |
| `DISPLAY.SCALE` | 2 | Size of the characters |
| `DISPLAY.BACKGROUND`, `TEXT`, `HIGHLIGHT`, `ALERT`, `DIM` | | Colours, as six hexadecimal digits |
| `DISPLAY.RESERVEDKEY` | ESCAPE | The key that returns to the input line |
| `DISPLAY.PLACEMENT` | CASCADE | Where a new window appears |
| `HID.LAYOUT` | US | Keyboard layout; others are records of `KEYBOARDS`, such as `DVORAK` |
| `CORE.TURN` | 2 | Length of a turn on the processor, in clock ticks |
| `CORE.REPLYLIMIT` | 30 | Seconds a module may take to reply before it is treated as failed |
| `CORE.ACCOUNTMEMORY` | 131072 | Most memory, in kilobytes, all of one account's programs may have |
| `MANAGER.RESTARTS` | 3 | How often a failing module is restarted within `MANAGER.PERIOD` seconds |
| *module*`.MEMORY` | | Most memory, in kilobytes, one running copy may have |
| *module*`.PRIORITY` | | The level it runs at: interactive, normal or background |

### Tasks

`LIST TASKS` shows what is running: the module, its account, when it started, what it
is doing, its memory in pages, how many of those are on disk, and the processor it
last ran on. `STOP 16`, or `DELETE TASKS 16`, stops task 16.

### Events and alerts

`LIST EVENTS` shows what has been recorded for your account. A critical event appears
as a line above the input line and stays until you type `DISMISS`.

### The clock

`CLOCK` shows the date and time. The system account sets it by writing the record:

    set time now when to "2030-01-02 03:04:05"

### Power

`SHUTDOWN` and `RESTART` work from the system account only, and always ask first.
Programs are told and given a few seconds (`MANAGER.CLOSETIME`) to finish, then
modules write out what they hold and the machine turns off or restarts.

## Programs and windows

A program is a module with a verb. These come with the system:

| Verb | What it does |
| --- | --- |
| `CALC` | Works out a sum: `CALC (2 + 3) * 4`. It knows `+ - * /` and brackets, to four decimal places. |
| `EDIT` | Opens one record of a file as lines of text in a window: `EDIT NOTES 1`, `EDIT SOURCE CLOCK/CLOCK.C`. |
| `COMPILE` | Builds a module from its source and installs it: `COMPILE CLOCK`. |
| `SKETCH` | Draws where you press and move the pointer. `C` clears. It belongs to `HOME`. |

### Windows

A graphical program appears in a window with a strip along the top showing its name
and a close mark.

- Press on a window to bring it to the front and give it the keyboard.
- Drag the strip to move it. Drag an edge to resize it.
- Press the mark at the end of the strip to close it.
- Press **Escape** to give the keyboard back to the input line.

Windows are records too:

    list windows
    set windows 2 width to 600
    delete windows 2

Typing a program's verb twice gives two windows and two running copies. Closing a
window ends its copy.

### The editor

    edit notes 1
    edit source calc/calc.c

Each field of the record is a line. A record that does not exist yet starts empty.

| Key | Does |
| --- | --- |
| Arrows, Home, End, Page Up, Page Down | Move |
| Pressing the pointer | Puts the cursor there |
| **F2** | Writes the record |
| Closing the window | Also writes the record |

`UNDO` at the terminal takes a write back.

## Writing software

Software for MartinOS is modules, written in C. A module is two things:

- a **declaration**: a few lines of plain text saying what the module is called, what
  its job is, and which operations, settings and events it has;
- **source**: one C function for each operation.

You can write a module inside the running system, or on the development computer.

### A first module, written inside the system

This makes a program `HELLO`, so that `hello world` replies `Hello, world`. Work in
the system account, which owns the file `SOURCE`.

**1. Write the declaration.**

    enter system
    edit source hello/hello.decl

Type these lines, press F2 to write the record, then Escape:

    name: HELLO
    job: Says hello.
    lifetime: per-run
    parameter: GREETING TEXT - - Hello live
    operation: SAY RECORDS
    verb: HELLO SAY

**2. Write the source.**

    edit source hello/hello.c

```c
#include "declared.h"

void do_say(const struct request *request, struct builder *reply) {
    build_record(reply, TEXT("OK"));
    build_field(reply, parameter_greeting);
    build_text(reply, TEXT(", "));
    build_text(reply, record_part(request->record, clause_records, 1, 0));
    module_end();
}
```

Press F2, then Escape.

![The editor with the declaration and the source of HELLO](images/editor.png)

**3. Compile it.**

    SYSTEM> compile hello
    HELLO compiled: 25652 bytes.

That one sentence built the module, installed it, made its setting a record in
`PARAMETERS`, and added the verb `HELLO` to the vocabulary.

**4. Use it.**

    SYSTEM> hello world
    Hello, world

What happened, piece by piece:

- `operation: SAY RECORDS` declared an operation `SAY` that accepts the records part
  of a sentence. The build ties it to the C function `do_say`.
- `verb: HELLO SAY` made the word `HELLO` run that operation.
- `parameter: GREETING ...` declared a setting with the default `Hello`. In the
  source it is the variable `parameter_greeting`. It shows as the record
  `HELLO.GREETING` in `PARAMETERS`. (For a per-run program a changed value does not
  reach new copies yet: see [known faults](#known-faults).)
- The shared reader read your sentence, and handed `do_say` a request with `world`
  already in the records clause. The module did no parsing.
- The function wrote its reply as a record `OK` with one field, and the terminal
  showed the field.
- `lifetime: per-run` gave the call a copy of its own, and `module_end()` ended that
  copy.

A mistake in the source is reported with its place, and nothing is installed:

    CLOCK/CLOCK.C line 12: Nothing here is called ports

### The declaration

| Line | Meaning |
| --- | --- |
| `name: HELLO` | The module's name. It must differ from every system module's. |
| `job: ...` | One line saying what it is for. Shown by `LIST MODULES`. |
| `owner: HOME` | The account it is installed for. Without it, the system account. |
| `lifetime: per-run` | A fresh copy for each call. Without it the module is standing: one copy that stays. |
| `priority: interactive` | The level it runs at: `interactive`, `normal` (the default) or `background`. |
| `memory: 131072` | The most kilobytes a running copy may have. 64 MiB without it. |
| `uses: DISPLAY OPEN FRAME` | Another module and the operations of it that this one calls. |
| `operation: NAME ...` | An operation, and what it accepts (below). |
| `verb: WORD OPERATION` | A word for the vocabulary that runs the operation. |
| `parameter: NAME TYPE LEAST MOST DEFAULT live` | A setting. `TYPE` is `NUMBER` or `TEXT`; `-` means no limit; `live` applies at once, `load` at the next start. |
| `event: NAME SEVERITY` | An event the module can record. |

Drivers and the modules the system needs at start-up use a few more lines
(`drives:`, `startup:`, `stays:`); see the declarations in `modules/`.

**What an operation accepts** is the words after its name:

| Word | The operation takes |
| --- | --- |
| `FILE`, `RECORDS`, `SELECTION`, `ORDER`, `NAMES`, `TARGET`, `SETTINGS` | That part of a sentence. Add `!` if it is needed: `RECORDS!`. The system then asks for it when it is missing. |
| `TAKES` | Records passed to it by `THEN` |
| `GIVES` | It produces records for `THEN` to pass on |
| `SHOWS` | Its reply is lines to show |
| `DESTROYS` | It removes data, so the user is asked first |
| `TYPED` | It wants its words exactly as typed |

An operation with no words after its name accepts no parts of a sentence. Most such
operations are the ones other modules call.

### The runtime library

Every module includes `declared.h`, which brings in the runtime library. It is small:
records, and messages.

**Reading a record**

```c
struct text part = record_part(record, field, value, subvalue);
```

Fields count from 0, which is the identifier. Values and subvalues count from 1, and
0 means the whole field or value. A missing part is empty. `struct text` is a pointer
and a length; `TEXT("...")` makes one from a literal. `text_same`, `text_number` and
`text_amount` compare and convert.

**Writing records**

```c
build_record(reply, TEXT("OK"));       // start a record with this identifier
build_field(reply, TEXT("a field"));   // add a field
build_number(reply, field_mark, 42);   // add a field holding a number
build_text(reply, TEXT(" more"));      // add to the field being written
```

**The request an operation receives**

```c
struct request {
    struct text account;  // who the caller is acting for
    struct text module;   // the module that made the request
    struct text record;   // the request itself
    struct text records;  // the records sent along with it
};
```

The core fills in the account and the module, so they can be trusted. For an
operation reached from a sentence, the parts are fields of `request->record`:
`clause_file`, `clause_records`, `clause_selection`, `clause_order`, `clause_names`,
`clause_target`, `clause_settings` and `clause_text`.

**Replying**

An operation that writes nothing has replied `OK`. Otherwise the reply's first record
is `OK` or `ERROR`:

```c
reply_error(reply, TEXT("I cannot work that out."));
```

**Calling another module**

This complete module, `PEEK`, shows the first field of a record of the file `NOTES`:
`peek 7`. It asks the storage engine for the record. Its declaration:

    name: PEEK
    job: Shows the first field of a record of NOTES.
    lifetime: per-run
    uses: STORAGE READ
    operation: SHOW RECORDS!
    verb: PEEK SHOW

Its source:

```c
#include "declared.h"

static uint8_t bytes[4096];

void do_show(const struct request *request, struct builder *reply) {
    struct builder ask = {.bytes = bytes, .capacity = sizeof bytes};
    struct text why = {};
    struct text record = {};
    build_record(&ask, TEXT("READ"));                 // the operation
    build_field(&ask, TEXT("NOTES"));                 // the file
    build_field(&ask, record_part(request->record, clause_records, 1, 0));
    struct text answer = module_call(TEXT("STORAGE"), built(&ask));
    if (reply_failed(&answer, &why)) {
        reply_error(reply, why);
    } else if (set_next(&answer, &record)) {
        build_record(reply, TEXT("OK"));
        build_field(reply, record_part(record, 1, 0, 0));
    }
    module_end();
}
```

A call is a message: a request record, built the same way as a reply, sent to the
module named. The answer is a set of records. `reply_failed` takes the first one off
and says whether it was an error, and `set_next` takes the rest one at a time.

The call is made for the account of the request in hand, so the storage engine reads
the caller's `NOTES`, with the caller's rights. Name the module and the operations
you call in a `uses:` line.

Because the declaration says `RECORDS!`, typing `peek` alone makes the system ask
"Peek which records?" before the module is ever called.

**Settings and events**

A parameter `GREETING` is the variable `parameter_greeting`. An event declared as
`event: REFUSED WARNING` is recorded with `event(event_refused, detail)`.

**Ending**

A per-run module calls `module_end()` when its work is done.

The whole library is two headers, `runtime/record.h` and `runtime/module.h`. They are
on the system's disk: `EDIT SOURCE RUNTIME/RECORD.H`.

### A graphical program

A program appears on screen by calling the display module. `SKETCH`
(`EDIT SOURCE SKETCH/SKETCH.C`, 145 lines) is the example to read. In outline:

**Open a window**

```c
build_record(&open, TEXT("OPEN"));
build_field(&open, TEXT("Sketch"));       // the title
build_number(&open, field_mark, 480);     // width
build_number(&open, field_mark, 320);     // height
struct text answer = module_call(TEXT("DISPLAY"), built(&open));
window = text_number(record_part(set_find(answer, TEXT("WINDOW")), 1, 0, 0));
```

**Draw.** Send everything the window shows as one `FRAME`: the window's number, then
one record for each drawing instruction. Positions are measured from the window's top
left corner.

| Instruction | Fields |
| --- | --- |
| `RECT` | x, y, width, height, colour |
| `LINE` | x, y, to x, to y, colour |
| `TEXT` | x, y, colour, the text |
| `IMAGE` | x, y, the name of a picture sent before with the operation `IMAGE` |

A colour is `TEXT`, `HIGHLIGHT`, `ALERT`, `DIM` (the user's settings) or six
hexadecimal digits.

**React.** The display module sends the program requests, so the program declares
operations for the ones it wants:

| Operation | Sent when |
| --- | --- |
| `KEY` | A key goes down or up while the window has the keyboard |
| `POINTER` | The pointer is pressed, moved or released over the window |
| `RESIZED` | The window's size changed: draw again |
| `CLOSED` | The user closed the window: call `module_end()` |
| `CLOSING` | The system is shutting down: finish and call `module_end()` |

The declaration for such a program:

    name: SKETCH
    job: Draws the lines the pointer is pressed along, in a window.
    owner: HOME
    lifetime: per-run
    priority: interactive
    uses: DISPLAY OPEN FRAME IMAGE
    operation: OPEN
    operation: POINTER
    operation: KEY
    operation: RESIZED
    operation: CLOSED
    operation: CLOSING
    verb: SKETCH OPEN

### Building a program from other modules

A program is usually a top module that calls others: the storage engine for its data,
the display for its window, the query module for selections. Declare each with
`uses:` and call it with `module_call`. There is no other way for code to be shared,
which is what keeps each piece replaceable on its own.

### Changing a module that is running

Edit its source and compile it again. The new version is installed and switched to on
the spot:

    edit source calc/calc.c
    compile calc

A standing module can hand its state to its new version by having two operations,
`GIVE` and `TAKE`. A new version that drops an operation another module says it uses
is refused. If the new version fails soon after it is brought in
(`MANAGER.ROLLBACK`, 60 seconds), the old one is put back by itself.

To go back by hand:

    copy oldcode calc to code

### Working on the development computer

The same module can live in the repository instead:

    modules/hello/hello.decl
    modules/hello/hello.c

`py build.py` builds it with Clang, installs it on the disk image, and copies its
source into `SOURCE` so it can be changed inside the system later. The build treats
every compiler warning as an error.

**Tests are data.** A test is a file of requests and the replies expected, in
`tests/<module>/`:

    = HOME
    > WORK^^(2+3)*4
    < OK^20

`>` is a record of a request, `<` a record of the reply expected, `^` the mark
between fields, and `=` names the account the request is made for. Here the request
is the operation `WORK` with an empty file part and the sum as its records part. `py test.py` runs
each module's tests on the development computer, then starts the whole system in QEMU
and types at it.

The build also writes three reports to `build/reports`: every module's size, the
operations no test sends, and passages of source that appear twice.

### Limits of the compiler inside

The compiler inside MartinOS reads the C that the modules are written in. Its code is
plain, so a module comes out up to twice the size Clang makes it, and slower. It
compiles every module, itself included. The core is not compiled inside the system
yet.

## When something goes wrong

- **A program is stuck.** Press Escape, `LIST TASKS`, then `STOP` and its number.
- **A module fails.** The core stops it, the sentence that was waiting gets an error,
  and the module is started again fresh. You need do nothing.
- **A module keeps failing.** After three failures in a minute it is left stopped and
  a critical alert says so. Put its previous version back with
  `COPY OLDCODE name TO CODE`, from the system account.
- **A red line appears above the input line.** That is a critical alert. Read it,
  then type `DISMISS`.
- **A setting stops the system from starting.** Start again and choose the recovery
  start from the boot loader's menu. Every module then runs with its defaults, and
  you can put the setting right.
- **You changed or deleted the wrong thing.** `UNDO`.
- **The machine has no device confinement.** The system refuses to start and says
  so, and says how to allow it. Started that way, it shows a critical alert at every
  start-up.

## What is not there yet

- Networking of any kind.
- Running on real hardware. Only QEMU has been used.
- Device confinement on AMD processors.
- Devices coming and going while the system runs.
- Sharing an account's own module with other accounts, and changing its settings
  through `PARAMETERS`.
- Sending a request without waiting for the reply.
- Removing a module.
- Replacing the manager module while it runs: its new code is used from the next
  start.
- Showing the output of a long `THEN` chain as it comes: it is shown when the chain
  is done.
- Compiling the core inside the system.
- A search in the editor.
- Power management, scalable fonts, and text in scripts that do not run left to
  right.

### Known faults

- `EXPLAIN` does not answer when typed at the terminal. After the reply time limit
  (30 seconds) the terminal says "The module stopped." and carries on. Nothing is
  lost.
- A changed setting of a per-run program does not reach its new copies: each starts
  with the default. Settings of standing modules work.
- Once in many runs of the whole-system test, the core has faulted while modules were
  being replaced. The cause has not been found.
