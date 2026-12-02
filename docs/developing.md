[Overview](index.md) · [Compared with Linux and Windows](compared.md) · [User guide](guide.md) · **Writing software** · [Internals](internals.md)

# Writing software

Software for MartinOS is modules, written in C. This page shows how to write one,
inside the running system or in the repository, and describes everything a module
can use. It assumes you have read the [user guide](guide.md) as far as the command
language.

- [What a module is](#what-a-module-is)
- [A first module, written inside the system](#a-first-module-written-inside-the-system)
- [The declaration](#the-declaration)
- [The runtime library](#the-runtime-library)
- [Calling another module](#calling-another-module)
- [A program that draws](#a-program-that-draws)
- [A program made of parts](#a-program-made-of-parts)
- [Changing a module that is running](#changing-a-module-that-is-running)
- [Working in the repository](#working-in-the-repository)
- [Tests](#tests)
- [The compiler inside the system](#the-compiler-inside-the-system)
- [How the code is written](#how-the-code-is-written)

## What a module is

A module is two things:

- a **declaration**: a few lines of plain text saying what the module is called, what
  its job is, which operations, settings and events it has, and which other modules
  it calls;
- **source**: one C function for each operation.

There is no other kind of code. A driver, the storage engine, the editor and a
ten-line utility are all modules. Each runs in its own confined memory and reaches
the rest of the system only by sending messages, which are sets of records.

Three things follow from that, and they shape how you write one:

- **A module does no parsing.** The shared reader reads the user's sentence and hands
  your operation a request with the parts already sorted out.
- **A module does no printing.** It replies with records. The terminal shows them.
- **A module declares what it calls.** Its `uses:` lines list the operations of other
  modules it calls. The user is shown them when the module is installed, and the
  manager uses them to refuse removing a module another one depends on. Calls are not
  yet checked against them when they are made.

## A first module, written inside the system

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

![The editor with the source of HELLO](images/editor.png)

**3. Compile it.**

    SYSTEM> compile hello
    Install HELLO, which is new here? It uses no other module.
    SYSTEM? y
    HELLO compiled: 33860 bytes.

That one sentence built the module, asked before installing it, made its setting a
record in `PARAMETERS`, and added the verb `HELLO` to the vocabulary.

**4. Use it.**

    SYSTEM> hello world
    Hello, world
    SYSTEM> set parameters hello.greeting value to Howdy
    1 record set
    SYSTEM> hello world
    Howdy, world

What happened, piece by piece:

- `operation: SAY RECORDS` declared an operation `SAY` that accepts the records part
  of a sentence. The build ties it to the C function `do_say`.
- `verb: HELLO SAY` made the word `HELLO` run that operation.
- `parameter: GREETING ...` declared a setting with the default `Hello`. In the
  source it is the variable `parameter_greeting`. It shows as the record
  `HELLO.GREETING` in `PARAMETERS`, and changing the record changes the variable.
- The shared reader read your sentence, and handed `do_say` a request with `world`
  already in the records clause.
- The function wrote its reply as a record `OK` with one field, and the terminal
  showed the field.
- `lifetime: per-run` gave the call a copy of its own, and `module_end()` ended that
  copy.

A mistake in the source is reported with its place, and nothing is installed:

    CLOCK/CLOCK.C line 12: Nothing here is called ports

**In your own account.** The steps above install `HELLO` for every account. To keep a
module to one account, type `CREATE SOURCE` there first: the account then has a
`SOURCE` file of its own, and `COMPILE` installs what it builds from it for that
account alone. The next example is written that way, in `HOME`.

## The declaration

| Line | Meaning |
| --- | --- |
| `name: HELLO` | The module's name. It must differ from every system module's. |
| `job: ...` | One line saying what it is for. Shown by `LIST MODULES`. |
| `owner: HOME` | The account it is installed for. Without it, the account that installs it. |
| `lifetime: per-run` | A fresh copy for each call. Without it the module is standing: one copy that stays. |
| `priority: interactive` | The level it runs at: `interactive`, `normal` (the default) or `background`. |
| `memory: 131072` | The most kilobytes a running copy may have. 64 MiB without it. |
| `uses: DISPLAY OPEN FRAME` | Another module and the operations of it that this one calls. |
| `with: PARTS` | Builds the module with the library of parts (see below). |
| `operation: NAME ...` | An operation, and what it accepts (below). |
| `verb: WORD OPERATION` | A word for the vocabulary that runs the operation. |
| `parameter: NAME TYPE LEAST MOST DEFAULT live` | A setting. `TYPE` is `NUMBER` or `TEXT`; `-` means no limit; `live` applies at once, `load` at the next start. |
| `event: NAME SEVERITY` | An event the module can record. |

Every module also gets two settings without declaring them: `PRIORITY` and `MEMORY`,
which start as its `priority:` and `memory:` lines say. The core acts on those.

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

## The runtime library

Every module includes `declared.h`, which brings in the runtime library. It is small:
records, and messages. The whole of it is two headers, `runtime/record.h` and
`runtime/module.h`, which are on the system's disk too:
`EDIT SOURCE RUNTIME/RECORD.H`.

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

**Settings and events**

A parameter `GREETING` is the variable `parameter_greeting`. An event declared as
`event: REFUSED WARNING` is recorded with `event(event_refused, detail)`.

**Ending**

A per-run module calls `module_end()` when its work is done.

## Calling another module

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

Written in `HOME` (after `CREATE SOURCE`, as `PEEK/PEEK.DECL` and `PEEK/PEEK.C`):

    HOME> compile peek
    Install PEEK, which is new here? It uses STORAGE READ.
    HOME? y
    PEEK compiled: 33712 bytes.
    HOME> peek 7
    seven
    HOME> peek
    Peek which records?
    HOME? 7
    seven

The question before installing names what the module may call. Because `PEEK` was
installed from `HOME`, only `HOME` knows the word.

A call is a message: a request record, built the same way as a reply, sent to the
module named. The answer is a set of records. `reply_failed` takes the first one off
and says whether it was an error, and `set_next` takes the rest one at a time.

The call is made for the account of the request in hand, so the storage engine reads
the caller's `NOTES`, with the caller's rights. Name the module and the operations
you call in a `uses:` line. The system does not yet refuse a call that is not listed,
but the list is what the user is shown, and what keeps a module you depend on from
being removed.

Because the declaration says `RECORDS!`, typing `peek` alone makes the system ask
for the records before the module is ever called.

A program is usually a top module that calls others like this: the storage engine
for its data, the display for its window, the query module for selections. There is
no other way for code to be shared between modules, which is what keeps each piece
replaceable on its own.

## A program that draws

A program appears on screen by calling the display module. `SKETCH`
(`modules/sketch/sketch.c`, about 150 lines) is the example to read. In outline:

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
| `ROUND` | x, y, width, height, the radius of its rounded corners, colour |
| `LINE` | x, y, to x, to y, colour |
| `TEXT` | x, y, colour, the text; then, if wanted, a font's name and a size, and `CENTRE` or `RIGHT` if x is the text's middle or its end |
| `IMAGE` | x, y, the name of a picture sent before with the operation `IMAGE` |
| `CLIP` | x, y, width, height: what follows is drawn only within that box |

A colour is one of the user's settings by name (`TEXT`, `HIGHLIGHT`, `ALERT`, `DIM`,
`QUIET`, `GOOD`, `NOTE`), or six hexadecimal digits, or eight, where the last two say
how solid it is. The display keeps a picture of each window, so moving or uncovering
a window asks nothing of your program.

**React.** The display module sends the program requests, so the program declares
operations for the ones it wants:

| Operation | Sent when |
| --- | --- |
| `KEY` | A key goes down or up while the window has the keyboard |
| `POINTER` | The pointer is pressed, moved or released over the window, or its wheel turns |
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

## A program made of parts

Most windowed programs do not draw for themselves. They are built from the library of
parts (`parts/parts.h`): a button, a tick box, a line to type in, a list that
scrolls, a menu, and plain words. The desktop's programs (Files, Settings, Programs,
Tasks, Help) are all made this way, each in 100 to 200 lines.

A declaration that says `with: PARTS` is built with the library:

    name: EXAMPLE
    job: Shows a button and says when it is pressed.
    lifetime: per-run
    priority: interactive
    with: PARTS
    uses: DISPLAY OPEN FRAME
    uses: READER SENTENCE
    operation: OPEN
    operation: POINTER
    operation: KEY
    operation: RESIZED
    operation: CLOSED
    operation: CLOSING
    operation: SHOWN
    verb: EXAMPLE OPEN

Such a program has one window, the panel, and supplies three functions:

```c
#include "declared.h"
#include "parts.h"

static struct part said, button;

// Where each part goes, for the room there is now.
void panel_lay(void) {
    said.x = button.x = 12;
    said.y = 12;
    said.wide = panel.wide - 24;
    said.high = button.high = 28;
    button.y = 48;
    button.wide = 110;
}

// Called when a part has been acted on.
void panel_act(struct part *part) {
    if (part == &button) {
        said.words = TEXT("Pressed.");
    }
}

// OPEN: what the program's verb runs.
void do_open(const struct request *request, struct builder *reply) {
    (void)request;
    panel_add(&said, part_words, TEXT("Press the button."));
    panel_add(&button, part_button, TEXT("Press"));
    if (panel_open(TEXT("Example"), 300, 120, reply)) {
        panel_show();
    }
}
```

    SYSTEM> compile example
    Install EXAMPLE, which is new here? It uses DISPLAY OPEN FRAME; READER SENTENCE.
    SYSTEM? y
    EXAMPLE compiled: 71677 bytes.
    SYSTEM> example

![The window of the example program: a line of words and a button](images/example.png)

The library does the rest. It draws the parts, takes the pointer and the keyboard for
them, and has the module's operations `POINTER`, `KEY`, `RESIZED`, `CLOSED`,
`CLOSING` and `SHOWN`, which the declaration still lists. `modules/sample` shows one
of each part, and is the program to copy from.

**Programs act by sentences.** `panel_tell` has the shared reader carry out a
sentence as if it were typed, and shows the answer at the window's foot:

```c
panel_tell(TEXT("DELETE NOTES "), identifier, (struct text){});
```

A sentence that must be agreed to is asked about there, with Yes and No. So a program
with buttons can do exactly what the user could type, and nothing more. The
declaration needs `uses: READER SENTENCE` for it.

To put such a program in the desktop's dock, add a record to the file `DOCK`
(`LIST DOCK` shows the ones there).

## Changing a module that is running

Edit its source and compile it again. The new version is installed and switched to on
the spot:

    edit source calc/calc.c
    compile calc

A standing module can hand its state to its new version by having two operations,
`GIVE` and `TAKE`. A new version that drops an operation another module says it uses
is refused. If the new version fails soon after it is brought in
(`MANAGER.ROLLBACK`, 60 seconds), the old one is put back by itself.

To go back by hand, or to remove a module:

    copy oldcode calc to code
    delete code hello

Removing a module also removes its settings and its verbs. `COPY OLDCODE HELLO TO
CODE` installs it again, with its settings at their defaults.

## Working in the repository

The same module can live in the repository instead:

    modules/hello/hello.decl
    modules/hello/hello.c

`py build.py` builds it with Clang, installs it on the disk image, and copies its
source into `SOURCE` so it can be changed inside the system later. The build treats
every compiler warning as an error.

Where things are:

    core/            the core, the only privileged code
    runtime/         the runtime library compiled into every module
    parts/           the library of parts, for modules that say "with: PARTS"
    modules/         one folder per module: its source and its declaration
    system/          what the system account's files hold at first
    tests/           tests, written as data
    build.py         the build
    run.py           starts QEMU
    test.py          runs the tests

`MARTINOS_BUILD` names another folder to build into and test from (for example
`MARTINOS_BUILD=build2`), so you can build and test while the system built before is
still running.

The build also writes three reports to `build/reports`: every module's size, the
operations no test sends, and passages of source that appear twice.

## Tests

A test is data: a file of requests and the replies expected, in `tests/<module>/`.

    = HOME
    > WORK^^(2+3)*4
    < OK^20

`>` is a record of a request, `<` a record of the reply expected, `^` the mark
between fields, and `=` names the account the request is made for. Here the request
is the operation `WORK` with an empty file part and the sum as its records part.

`py test.py` runs each module's tests on the development computer, against a stand-in
for the core (`tools/standin.c` explains the format). It then has the system's own
compiler build every module and runs the tests again on the result, and finally
starts the whole system in QEMU and types at it (`tests/system.txt`).
`py test.py system` runs only that last part.

## The compiler inside the system

The compiler inside MartinOS reads the C that the modules are written in, and the
declarations, with the same code the build uses. Its output is plain: every value
goes through one register and every variable lives in memory, so a module comes out
up to twice the size Clang makes it, and slower.

It compiles every module, itself included: built by itself, it builds itself again to
the same bytes. `py build.py self` makes a whole disk with every module built by it.
Only the core is not compiled inside the system yet.

## How the code is written

If you change the system itself, these are the rules it has been written by:

- **One mechanism for each job.** Before adding code, look for the code that already
  does it. The build's duplication report exists to catch the same passage written
  twice.
- **Nothing hardcoded.** A number the system runs by is a `parameter:` line with a
  least and a most, not a constant in the source.
- **Silence.** A module says nothing unless asked. What is worth keeping is an event.
- **Small modules.** There is no size limit, but a module has one job, stated in one
  line in its declaration.
- **Plain words.** Messages to the user are whole sentences without jargon:
  "There is no file of that name."
- **Tests are data.** A new operation comes with requests and expected replies in
  `tests/<module>/`.

MartinOS is under the GNU General Public License, version 3 (the file `LICENSE`). The
runtime library is compiled into every module, so a module you pass on to others
carries that licence too. There is no contribution process to describe yet.
