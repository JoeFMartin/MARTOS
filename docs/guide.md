[Overview](index.md) · [Compared with Linux and Windows](compared.md) · **User guide** · [Writing software](developing.md) · [Internals](internals.md)

# User guide

This guide covers how to start MartinOS, the ideas you need, and how to work with it
day to day. Writing programs for it has [a page of its own](developing.md).

The sessions shown here were typed into the running system, and the replies are what
it said.

- [Getting it running](#getting-it-running)
- [Your first minutes](#your-first-minutes)
- [Core concepts](#core-concepts)
- [The command language](#the-command-language)
- [Working with data](#working-with-data)
- [Notes and other free text](#notes-and-other-free-text)
- [Data in and out](#data-in-and-out)
- [Making the language your own](#making-the-language-your-own)
- [Accounts](#accounts)
- [Looking at and controlling the system](#looking-at-and-controlling-the-system)
- [Programs and windows](#programs-and-windows)
- [The desktop](#the-desktop)
- [Installing, sharing and removing modules](#installing-sharing-and-removing-modules)
- [When something goes wrong](#when-something-goes-wrong)
- [What is not there yet](#what-is-not-there-yet)

## Getting it running

MartinOS runs in the QEMU virtual machine. It is built on a Windows computer.

**You need**

- Python 3
- LLVM (Clang and LLD)
- QEMU, which brings its own UEFI firmware
- the Windows SDK, for the module tests only

The boot loader (Limine) is in the repository.

**Build, start, test**

    py build.py     builds everything into build/martinos.img, a disk image
    py run.py       starts MartinOS in QEMU, full screen
    py test.py      tests each module alone, then the whole system in QEMU

**Ways to start it**

| Command | What it does |
| --- | --- |
| `py run.py` | Full screen, at your screen's own resolution. Ctrl+Alt+F leaves and enters full screen; Ctrl+Alt+G gives the mouse back. |
| `py run.py window` | In a window of 1280 by 800. |
| `py run.py fresh` | Starts over with a new, empty disk. The old one is copied to `backups` first. |
| `py run.py stick` | Makes `share.img`, a USB stick the system can write to. Needed for `BACKUP` and `EXPORT`. |
| `py run.py disk 1024` | Makes the disk 1024 MB, keeping what is on it. It starts at 128 MB. |

Words can be combined (`py run.py window stick`), and anything else on the line is
passed on to QEMU.

**Your disk is kept.** The machine's disk is the file `disk.img` beside `run.py`.
What you make in MartinOS stays there between runs. When you build the system again,
the next `py run.py` brings the disk's system up to the new build and keeps your
accounts, files, words and the modules you brought in. A copy of the disk as it was
goes to the folder `backups` first.

**The USB stick.** The folder `share` beside `run.py` appears inside MartinOS as a
USB stick that can only be read. Put files there before you start. For a stick that
can also be written, use `py run.py stick`.

**Speed.** `py run.py` uses the Windows Hypervisor Platform when it is switched on,
which is many times quicker. Without it QEMU still works, more slowly.

**Starting and stopping**

The screen stays blank while the system starts, then shows one input line. To stop,
enter the system account and type `SHUTDOWN` (see [Power](#power)).

The boot loader waits one second for a key. Its menu offers a **recovery start**, in
which every module runs with its default settings. Use it if a setting you changed
stops the system from starting.

## Your first minutes

The screen shows one line at the bottom, with the account you are in:

    HOME>

Type a sentence and press Enter. The reply appears above the input line.

    HOME> calc (2 + 3) * 4
    20
    HOME> clock
    ID   Date and time        Seconds running
    NOW  2026-12-02 08:02:58                7

Type `help` for a summary, the list of verbs and the help topics. `help notes` shows
one topic, and `help list` explains one word.

Things to know straight away:

- **Words can be typed in any case.** `calc`, `Calc` and `CALC` are the same word.
- **Words are coloured as you type.** A verb is green, a file blue, text in quotes
  yellow, and a first word that is not a verb red, before you press Enter.
- **The system says nothing unless asked.** No reply beyond a short confirmation
  means the sentence worked.
- **If a sentence is incomplete, the system asks.** Type the missing part, or press
  Enter on an empty line to drop the question.
- **A program you start takes the keyboard.** Press **Escape** to return to the input
  line. The program keeps running in its window.

**Keys at the input line**

| Key | Does |
| --- | --- |
| Tab | Finishes the word being typed; shows the choices if there are several |
| Up, Down | Bring back earlier sentences that begin as the line does |
| Left, Right, Home, End | Move within the line; with Control, a word at a time |
| Control+Backspace | Takes out the word before the cursor |
| Page Up, Page Down, the mouse wheel | Look back through what has been said (512 lines are kept) |
| Control+C | Copies the line, or the last reply if the line is empty |
| Control+V | Puts in what was copied |
| Escape | Brings the keyboard back from a window |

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
write must meet. A name can also be **derived**: worked out from other names, or
looked up in another file. A file works without a dictionary, but `LIST` shows only
the fields that have names, and names are what let you write `WITH QUANTITY > 100`.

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
| Order | Names to sort or group by, after `BY` | `BY DATE`, `BY QUANTITY DOWN` |
| Names | The fields to show or act on | `CUSTOMER QUANTITY` |
| Target | Where the result goes, or a new value, after `TO` | `TO BIGORDERS` |
| Settings | A module's parameters for this one run, after `USING` | `USING KIND RAW` |

Every part is optional unless the verb needs it. If a needed part is missing, the
system asks for it.

### The standard verbs

| Verb | What it does | Example |
| --- | --- | --- |
| `LIST` | Shows records as a table | `LIST ORDERS BY DATE CUSTOMER QUANTITY` |
| `READ` | Shows one record whole, a line for each value | `READ ORDERS 1002` |
| `SELECT` | Picks records, to keep or to pass on | `SELECT ORDERS WITH QUANTITY > 100 TO BIGORDERS` |
| `COUNT` | Counts records, in all or per group | `COUNT ORDERS BY CUSTOMER` |
| `SUM` | Totals a field, in all or per group | `SUM ORDERS QUANTITY BY CUSTOMER` |
| `CREATE` | Makes a file | `CREATE ORDERS` |
| `NEW` | Makes a record by asking for each field | `NEW NOTES` |
| `SET` | Gives a field a value, making the record if need be | `SET ORDERS 1001 QUANTITY TO 15` |
| `COPY` | Copies records to another file, which must exist | `COPY ORDERS 1001 TO ARCHIVE` |
| `DELETE` | Removes records, or a whole file | `DELETE ORDERS 1001` |
| `IMPORT`, `EXPORT` | Bring a file of data in from the stick, or send one out | `IMPORT PEOPLE.CSV TO PEOPLE` |
| `ENTER` | Moves the terminal to another account | `ENTER SYSTEM` |
| `EXPLAIN` | Says how a sentence is read, or what a word means | `EXPLAIN CLOCK` |
| `HELP` | Shows the summary, a topic or a word | `HELP NOTES` |

`SHOW` is a synonym of `LIST`. The system also comes with programs that have verbs of
their own (see [Programs and windows](#programs-and-windows)).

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
| `CONTAINS` | | has this text somewhere in it |
| `STARTS` | | begins with this text |
| `ENDS` | | ends with this text |

    COUNT ORDERS WITH CUSTOMER = C117 AND QUANTITY < 200
    COUNT ORDERS WITH CUSTOMER C204 OR QUANTITY > 200
    LIST NOTES WITH TEXT CONTAINS milk

`CONTAINS`, `STARTS` and `ENDS` take no notice of capitals. The other comparisons do.

### Order and groups

`BY` and a name puts the records in order, smallest first. `DOWN` after the name puts
the greatest first:

    LIST ORDERS BY QUANTITY DOWN

With `SUM` and `COUNT`, `BY` makes groups instead, and you get a line for each group
and one for the total:

    HOME> sum orders quantity by customer
    CUSTOMER  QUANTITY
    C117           370
    C204            15
    Total          385

### Choosing the columns

Names after the selection and the order are the columns to show:

    HOME> list orders by quantity customer
    CUSTOMER
    C204
    C117
    C117

That sorted by quantity and showed only the customer.

### Friendlier wording

Fillers are ignored and synonyms are replaced, so these two sentences are the same:

    LIST ORDERS WITH QUANTITY > 100
    Show me the orders with a quantity over 100

### Joining sentences with THEN

`THEN` passes the records of one sentence to the next, in place of its file:

    SELECT ORDERS WITH QUANTITY > 100 THEN COUNT
    SELECT ORDERS WITH QUANTITY > 100 THEN LIST BY QUANTITY QUANTITY

Only the last sentence's reply is shown. A chain that writes is one change, so one
`UNDO` takes all of it back.

### Quotes

Put text in quotes when it has spaces, or when it is a word the system would
otherwise read as part of the sentence:

    SET CUSTOMERS C117 TITLE TO "Bell and Sons"
    SET VOCABULARY "BIG" MEANS TO "ORDERS WITH QUANTITY > 100"

### Questions and confirmation

    HOME> copy orders 1001
    Copy to what?
    HOME> new notes
    TEXT? (Enter leaves one empty; Control+C gives up)

Answer with the missing part. An empty line drops the question, and a line that
starts with a verb is taken as a new sentence.

A sentence that would destroy more than one record, or a whole file, asks first:

    HOME> delete bigorders with quantity > 100
    Delete 2 records from BIGORDERS?
    HOME? y
    2 records deleted

How many records may be destroyed without asking is the parameter
`READER.CONFIRMOVER`.

A first word that is not a verb gets a pointer to help:

    HOME> frobnicate
    I do not know how to frobnicate. HELP says what I can do.

### Case

Words of the language can be typed in any case. **Values are kept exactly as typed.**
`C117` and `c117` are different values. The values the system itself understands are
in capitals: write `TYPE TO NUMBER`, `KIND TO SYNONYM`, `INDEX TO YES`.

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
set many records at once. `NEW ORDERS` asks for each field in turn instead.

### Ask questions

    HOME> show me the orders with a quantity over 100
    ID    CUSTOMER  QUANTITY
    1002  C117           120
    1003  C117           250
    HOME> count orders with customer = C117
    2 records
    HOME> sum orders quantity
    385
    HOME> list orders by quantity down
    ID    CUSTOMER  QUANTITY
    1003  C117           250
    1002  C117           120
    1001  C204            15
    HOME> read orders 1002
    ORDERS 1002
    CUSTOMER  C117
    QUANTITY  120

### Keep a result

    select orders with quantity > 100 to bigorders
    list bigorders

`TO` and a name puts the selected records in a file of that name.

### Names worked out from other data

A **derived** name stands for no field. It is worked out each time it is wanted, and
nothing is kept.

**A calculation** over the record's other names, with `+ - * /` and brackets:

    set dict.orders price field to 3
    set dict.orders price type to NUMBER
    set orders 1001 price to 4
    set orders 1002 1003 price to 2.5
    set dict.orders total derived to "PRICE * QUANTITY"

    HOME> list orders
    ID    CUSTOMER  QUANTITY  PRICE  TOTAL
    1001  C204            15      4     60
    1002  C117           120    2.5    300
    1003  C117           250    2.5    625

**A lookup** in another file. This is how files are related:

    create customers
    set dict.customers title field to 1
    set customers C204 title to "Acme Ltd"
    set customers C117 title to "Bell and Sons"
    set dict.orders who derived to "TITLE IN CUSTOMERS FOR CUSTOMER"

`WHO` is now what the file `CUSTOMERS` calls `TITLE`, for the customer that the
order's `CUSTOMER` field names. A derived name is listed, compared, sorted, totalled
and grouped by like any other, and cannot be set:

    HOME> list orders by total down who quantity total
    WHO            QUANTITY  TOTAL
    Bell and Sons       250    625
    Bell and Sons       120    300
    Acme Ltd             15     60
    HOME> sum orders total by who
    WHO            TOTAL
    Acme Ltd          60
    Bell and Sons    925
    Total            985
    HOME> list orders with who contains bell
    ID    CUSTOMER  QUANTITY  PRICE  TOTAL  WHO
    1002  C117           120    2.5    300  Bell and Sons
    1003  C117           250    2.5    625  Bell and Sons

A lookup of a name that is itself derived in the other file is not followed.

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
| `DERIVED` | For a derived name, how it is worked out. |

A name that is one of these words goes in quotes where it is made:
`SET DICT.CUSTOMERS "NAME" FIELD TO 1`.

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
Indexes are not used for numbers, for ranges or for part of a text.

### Raw files

    create snaps using kind RAW

A raw file holds records whose contents the system does not interpret.

### Undo

    HOME> set orders 1001 quantity to 400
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

## Notes and other free text

There are no text files. A note is a record, and its text is a field.

    create notes
    set dict.notes text field to 1
    set dict.notes tags field to 2

    HOME> new notes
    TEXT? (Enter leaves one empty; Control+C gives up)
    HOME? Buy milk
    TAGS?
    HOME? home
    NOTES 1 made
    HOME> set notes 2 text to "Call the bank about the loan"
    1 record set
    HOME> set notes 2 tags to work
    1 record set

`NEW` numbers the record for you. Then:

    HOME> list notes
    ID  TEXT                          TAGS
    1   Buy milk                      home
    2   Call the bank about the loan  work
    HOME> list notes with text contains MILK
    ID  TEXT      TAGS
    1   Buy milk  home
    HOME> read notes 1
    NOTES 1
    TEXT  Buy milk
    TAGS  home

**A note of several lines** is one field with several values. Open the field in the
editor and write a line on each line:

    edit notes 1 text

`READ NOTES 1` then shows every line, and in a table the lines stand one under
another. A field with several tags is written the same way (`EDIT NOTES 1 TAGS`), and
`LIST NOTES WITH TAGS = work` finds every note that has that tag among them.

**In place of folders**, group by a field such as `TAGS`, or keep a file for each
group.

`EDIT NOTES 1` without a name opens the whole record, a field to a line. That suits
source code, where each line is a field. For notes, name the field.

## Data in and out

Data comes in from the USB stick and goes out to it (see
[Getting it running](#getting-it-running) for the stick).

    HOME> list outside
    File                          Begins
    PEOPLE.CSV                    id,name,town,age
    HOME> import people.csv to people
    3 records brought into PEOPLE, in 4 columns
    HOME> list people
    ID  NAME          TOWN       AGE
    1   Ada Lovelace  London      36
    2   Alan Turing   Wilmslow    41
    3   Grace Hopper  Arlington   85
    HOME> export people with age > 40 to old.csv
    2 records written to old.csv

`LIST OUTSIDE` shows what is on the stick. The ending of the file's name says what
kind of file it is:

| Ending | Kind of file |
| --- | --- |
| `.csv`, `.tsv` | A table whose first line names the columns |
| `.json` | A list of objects |
| `.xml` | A document with an element for each record |
| `.sql` | A database's dump: `CREATE TABLE` and `INSERT` statements |

- **Importing** makes the file if it is not there. Each column becomes a name in its
  dictionary, and numbers are marked as numbers. A column called `ID` gives the
  records their identifiers; without one they are numbered. `UNDO` takes an import
  back.
- **Exporting** writes the records and names that `LIST` would show, so a selection
  and derived names work: `EXPORT ORDERS WITH TOTAL > 100 TO BIG.JSON`.
- A file can be 4 MB at most either way.

Exporting needs a stick that can be written (`py run.py stick`).

**Backup.** `BACKUP` copies every file of the account you are in to the stick, and
`RESTORE` puts them back over what is there now, after asking. The system account is
not backed up, since the system is built anew.

    HOME> backup
    7 files backed up, 12 records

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

**A stored sentence can hold several sentences.** Open its meaning in the editor and
write a sentence on each line; the word then runs them one after another:

    set vocabulary morning kind to SENTENCE
    edit vocabulary morning means

**Seeing what you have**

    list files               the files of this account
    list overrides           the words this account has added
    explain clock            what one word means: "CLOCK stands for: LIST TIME"

The system's own words are in the system account: `ENTER SYSTEM`, then
`LIST VOCABULARY WITH KIND = VERB` or `WITH KIND = SENTENCE`.

Words in your vocabulary win over the system's, so you can also rename or replace a
standard word for your account alone.

**Help topics of your own.** `CREATE GUIDE`, then `EDIT GUIDE SHOPPING` and write the
topic, a line to a line. `HELP SHOPPING` shows it, and `HELP` lists it.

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
| `TASKS` | Running copies of modules | `LIST TASKS`, `STOP 16` |
| `MODULES` | Installed modules: job, operations, size in bytes | `LIST MODULES BY SIZE DOWN MODULE SIZE` |
| `PARAMETERS` | Every setting | `LIST PARAMETERS`, `SET PARAMETERS ... VALUE TO ...` |
| `EVENTS` | What has happened | `LIST EVENTS` |
| `CHANGES` | Changes that can be undone | `LIST CHANGES` |
| `DEVICES` | The machine's devices and their drivers | `LIST DEVICES` |
| `WINDOWS` | Windows on the screen | `LIST WINDOWS`, `SET WINDOWS 2 WIDTH TO 600` |
| `DOCK` | The programs in the desktop's dock | `LIST DOCK` |
| `TIME` | The clock, one record `NOW` | `CLOCK` |
| `POWER` | The power switch, one record `MACHINE` | `SHUTDOWN`, `RESTART` |
| `ACCOUNTS` | Accounts | `SET ACCOUNTS JOE PASSWORD TO ...` |
| `VOCABULARY` | The words of the account you are in | `LIST VOCABULARY` |
| `GUIDE` | The help topics | `HELP`, `LIST GUIDE` |
| `SOURCE` | The system's source, a record per source file | `EDIT SOURCE CALC/CALC.C` |
| `CODE`, `OLDCODE` | Built modules, and the versions they replaced | `COPY OLDCODE CLOCK TO CODE` |
| `OUTSIDE`, `OUTSIDE.RAW` | The files on the USB stick, as text and as bytes | `LIST OUTSIDE` |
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
| `DARK`, `LIGHT` | set the display's eight colours to a ready-made look |
| `DESKTOP`, `TERMINAL` | set what the system starts to (see [The desktop](#the-desktop)) |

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
| `DISPLAY.SIZE` | 16 | Size of text, in pixels |
| `DISPLAY.FONT` | MONO | The font: `MONO` or `SANS` (the Liberation fonts) |
| `DISPLAY.BACKGROUND`, `TEXT`, `HIGHLIGHT`, `ALERT`, `DIM`, `QUIET`, `GOOD`, `NOTE` | | Colours, as six hexadecimal digits. `DARK` and `LIGHT` set them all. |
| `DISPLAY.RESERVEDKEY` | ESCAPE | The key that returns to the input line |
| `DISPLAY.GROUND` | TERMINAL | What fills the screen at start-up: `TERMINAL` or `DESKTOP` |
| `HID.LAYOUT` | US | Keyboard layout; others are records of `KEYBOARDS`, such as `DVORAK` |
| `HID.REPEATWAIT`, `HID.REPEATEVERY` | 40, 3 | How soon and how fast a held key repeats, in hundredths of a second |
| `READER.CONFIRMOVER` | 1 | Destroying more records than this asks first |
| `STORAGE.WRITEWAIT` | 0 | Seconds a change may wait before reaching the disk |
| `STORAGE.UNDOSECONDS` | 604800 | How long old values are kept for undo |
| `CORE.TURN` | 2 | Length of a turn on the processor, in clock ticks |
| `CORE.REPLYLIMIT` | 30 | Seconds a module may take to reply before it is treated as failed |
| `CORE.ACCOUNTMEMORY` | 131072 | Most memory, in kilobytes, all of one account's programs may have |
| `MANAGER.RESTARTS` | 3 | How often a failing module is restarted within `MANAGER.PERIOD` seconds |
| *module*`.MEMORY` | 65536 | Most memory, in kilobytes, one running copy may have |
| *module*`.PRIORITY` | normal | The level it runs at: `interactive`, `normal` or `background` |

Every module has the last two. The core acts on them, not the module's own code.

### Tasks

    SYSTEM> list tasks
    Task  Module      Account  Started              Doing    Pages  On disk  Proc
       1  MANAGER     SYSTEM   2026-12-02 08:07:15  READY     1169        0     1
       4  STORAGE     SYSTEM   2026-12-02 08:07:15  READY     6873        0     1
      15  TERMINAL    SYSTEM   2026-12-02 08:07:15  CALLING    162        0     1
     ...

Each line is a running copy of a module: its account, when it started, what it is
doing, its memory in pages, how many of those are on disk, and the processor it last
ran on. `STOP 16`, or `DELETE TASKS 16`, stops task 16.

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
| `EDIT` | Opens a record, or one field of it, as lines of text in a window. |
| `COMPILE` | Builds a module from its source and installs it: `COMPILE CLOCK`. |
| `SKETCH` | Draws where you press and move the pointer. `C` clears. It belongs to `HOME`. |
| `BROWSE` | Files: your files, a file's records, a record's fields. Opens the editor on a record. |
| `SETTINGS` | Settings: the look, the size of text, the keyboard, the desktop, the accounts. |
| `PROGRAMS` | Programs: the modules installed and what each may call. Removes one, or brings one in from the stick. |
| `RUNNING` | Tasks: what is running, refreshed every two seconds. Stops a task. |
| `MANUAL` | Help: the help topics, to read and to search. |
| `BACKUP`, `RESTORE` | Copy the account's files to the stick, and back. |

### Windows

A graphical program appears in a window with a strip along the top.

- Press on a window to bring it to the front and give it the keyboard.
- Drag the strip to move it. Drag an edge to resize it.
- The marks on the strip put the window out of sight, make it largest, and close it.
- Press the strip twice to make the window largest, or as it was.
- Let a window go at the top of the screen to make it largest, or at a side to fill
  that half.
- **Alt+Tab** goes from window to window.
- The key between Control and Alt shows every window at once; press one to pick it.
- **Escape** gives the keyboard back to the input line.

Windows are records too:

    list windows
    set windows 2 width to 600
    set windows 2 shown to LARGE
    delete windows 2

Typing a program's verb twice gives two windows and two running copies. Closing a
window ends its copy.

### The editor

    edit notes 1 text              one field, a value to a line
    edit notes 1                   the whole record, a field to a line
    edit source calc/calc.c        a source file of the system

A record that does not exist yet starts empty, and writing it makes it.

| Key | Does |
| --- | --- |
| Arrows, Home, End, Page Up, Page Down | Move. With Control, Left and Right go a word, Home and End to the start and end of it all. |
| Pressing the pointer; the wheel | Puts the cursor there; moves three lines a notch |
| Shift with a movement | Selects. Control+A selects everything. |
| Control+C, Control+X, Control+V | Copy, cut and paste, between windows too |
| Control+Z | Takes back the last change |
| Control+F, then F3 | Asks what to find; finds it again |
| Control+G | Asks which line to go to |
| **F2** or Control+S | Writes the record. Closing the window also writes it. |

A new line begins as far in as the line before it. A record whose name ends `.C` or
`.H` is shown as C, in colours. `UNDO` at the terminal takes a write back.

![The editor showing a module's source in colours](images/editor.png)

## The desktop

MartinOS starts to the terminal alone. It can start to a desktop instead: a bar along
the top, a dock down the left, and programs in windows, the terminal among them.

![The desktop, with the terminal and the Files program open](images/desktop.png)

**Turning it on and off**, from the system account:

    enter system
    desktop
    restart

`DESKTOP` sets what the system starts to from now on, and `RESTART` makes it take
effect. `TERMINAL` and `RESTART` go back to the terminal alone.

**The bar**

- **Activities**, in the left corner, shows the overview: every window at once, to
  pick one. The key between Control and Alt does the same.
- The middle shows the date and time.
- The right end shows the account. Press it to enter another: type the account's
  name and Enter, then its password if it has one. Escape cancels.

**The dock** has a mark for each program. Press a mark to start the program or bring
its window forward; press it again to put the window out of sight. The programs are
the terminal, Files, Settings, Programs, Tasks, Help and Sketch, the same ones the
verbs `BROWSE`, `SETTINGS`, `PROGRAMS`, `RUNNING`, `MANUAL` and `SKETCH` start.

**Things to know**

- The terminal is a window like the others. After starting a program from it, press
  the terminal's window or use Alt+Tab to type in it again; Escape does not bring the
  keyboard back here.
- What the dock starts runs for the account shown in the bar. Enter `SYSTEM` there
  before changing settings in Settings.
- Windows an account opened stay open after you enter another account. Close them if
  the account has a password that matters.
- The dock is the file `DOCK`: `LIST DOCK` shows it, and a new record adds a program.
- Settings cannot yet say how full the disk is.

## Installing, sharing and removing modules

A module travels as its source: a folder holding its declaration (`.decl`) and its C
file, as in the repository's `modules` folder. Put the folder on the stick, then:

    HOME> enter system
    SYSTEM> copy outside hi/ to source
    2 records copied
    SYSTEM> compile hi
    Install HI, which is new here? It uses no other module.
    SYSTEM? y
    HI compiled: 33707 bytes.
    SYSTEM> hi there
    Hi from a module that came in on a stick, there

A folder's name with `/` after it stands for all its files. `COMPILE` builds the
module and installs it with its verbs, for every account.

**Installing asks first** when the module is new, or when a new version would call a
module its last version did not. The question says which modules it may call. A
module can call nothing else.

**For your account alone.** `CREATE SOURCE` gives your account a file `SOURCE` of its
own. Copy the folder there and `COMPILE` from your account: the module and its verbs
are then yours only.

**Sending one out** (the stick must be one that can be written):

    copy source calc/calc.decl calc/calc.c to outside       its source
    copy code clock to outside.raw                          its built form

Another system installs a built form with `COPY OUTSIDE.RAW CLOCK TO CODE`.

**Removing and putting back**

    delete code calc             removes the module, its settings and its verbs
    copy oldcode calc to code    installs it again

Removal is refused if the system cannot start without the module, if another module
uses it, if it serves a file, or if it is running.

**Going back a version.** `COPY OLDCODE name TO CODE` also puts back the version a
module had before its last change.

The stick must hold a FAT16 or FAT32 volume. A stick can be plugged in and pulled out
while the system runs.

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
- **You want yesterday's disk back.** `py run.py` copies the disk to the folder
  `backups` before it updates it or starts fresh.
- **The machine has no device confinement.** The system refuses to start and says
  so, and says how to allow it. Started that way, it shows a critical alert at every
  start-up.

## What is not there yet

- Networking of any kind.
- Running on real hardware. Only QEMU has been used, and only QEMU's USB sticks.
- Device confinement on AMD processors.
- Sharing an account's own module with other accounts, and changing its settings
  through `PARAMETERS`.
- Sending a request without waiting for the reply.
- Replacing the manager module while it runs: its new code is used from the next
  start.
- Showing the output of a long `THEN` chain as it comes: it is shown when the chain
  is done.
- Compiling the core inside the system.
- Choosing the screen's resolution by a setting.
- Getting a USB device going again after it has refused a transfer.
- Power management, and text in scripts that do not run left to right.

### Known limits

- A lookup in a derived name is not followed through a second derived name.
- Indexes serve equal values only.
- An imported or exported file, and a file on the stick, can be 4 MB at most.
- Small text is a little soft, because the font outlines are not fitted to the
  pixels.
- Windows opened by one account stay usable after the desktop moves to another.
