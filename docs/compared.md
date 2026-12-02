[Overview](index.md) · **Compared with Linux and Windows** · [User guide](guide.md) · [Writing software](developing.md) · [Internals](internals.md)

# Compared with Linux and Windows

MartinOS does not try to be a smaller Linux or Windows. It makes different choices
at the bottom, and those choices show everywhere. This page lists what is different,
what you gain from it, and what you give up.

- [At a glance](#at-a-glance)
- [What is different, and why it helps](#what-is-different-and-why-it-helps)
- [Quirks to know before you start](#quirks-to-know-before-you-start)
- [What you give up](#what-you-give-up)
- [How robust is it?](#how-robust-is-it)

## At a glance

| | MartinOS | Linux | Windows |
| --- | --- | --- | --- |
| **Design** | Microkernel: a small core, everything else confined | Monolithic kernel | Hybrid kernel, mostly monolithic in practice |
| **Data** | Records with named fields, in files owned by accounts. No folders. | Files of bytes in a tree of folders. | Files of bytes in a tree of folders, plus the registry. |
| **Commands** | Plain sentences, one grammar for every program. | A shell, with each program defining its own options. | PowerShell and the older command prompt, plus graphical tools. |
| **Settings** | One kind of record. Typed, range-checked, changed live. | Text files in many formats, kernel settings, environment variables. | The registry, policy, settings apps, text files. |
| **Controlling the system** | The same verbs as for data: tasks, devices, windows and power are files. | A separate tool for each job. | A separate tool or panel for each job. |
| **Privileged code** | A core of about 3,000 lines with six jobs. | A kernel of tens of millions of lines that includes drivers and file systems. | A large kernel that includes most drivers. |
| **Drivers** | Ordinary confined modules, each given one device. | Run inside the kernel. | Mostly run inside the kernel. |
| **Changing running code** | Any module is replaced while it runs, with its state handed over. | Programs restart to pick up new code; most kernel changes need a restart. | Most system updates need a restart. |
| **Installing software** | Asks first, and says which modules the new one may call. | A program can do whatever its user can. | A program can do whatever its user can, or the administrator if allowed. |
| **Undo** | Built in for every change to data. | None in the system. | None in the system, apart from the Recycle Bin for deleted files. |
| **What it says unasked** | Nothing, except critical alerts. | Start-up messages, logs, prompts. | Notifications, prompts, update notices. |
| **Existing software** | None runs. | A very large body. | A very large body. |

## What is different, and why it helps

### Data has shape

In Linux and Windows a file is a run of bytes. What the bytes mean is each program's
business, so each program brings its own format and its own way to search it.

In MartinOS a file holds records, and a dictionary says what the fields are called.
So the system itself can list, select, sort, count and total any file, and one
sentence works on your order book and on the list of running programs alike:

    LIST ORDERS WITH QUANTITY > 100 BY DATE
    LIST TASKS WITH ACCOUNT = HOME

A dictionary can also define a name that is worked out (`PRICE * QUANTITY`) or looked
up in another file (the customer's name, for the customer number in an order). That
is how files are related to each other, with no separate database on top.

There are no folders. A thing is found by its account, its file and its identifier,
or by what its fields hold.

### One language instead of many tools

On Linux you learn `ps`, `kill`, `ls`, `grep`, `systemctl`, `sysctl` and many more,
each with its own options. On Windows you learn a set of panels and a second set of
commands.

MartinOS has about a dozen standard verbs and a shared reader that reads every
sentence, for every program. A program does not parse its own command line: it
receives a request with the parts already sorted out. A new program is therefore used
the same way as the old ones.

Stopping a program is deleting its record from the file of tasks. Closing a window
is deleting its record from the file of windows. Shutting down is setting one field
of the power record.

### Every setting is live and in one place

Each module declares its settings with a type, a least and a most. They all appear as
records in one file:

    LIST PARAMETERS
    SET PARAMETERS DISPLAY.SIZE VALUE TO 20

The change is checked against the declared range and takes effect at once. There is
no configuration file to find, no format to learn, and for almost all of them no
restart.

### A small core, and everything else confined

In Linux and Windows a fault in a driver can bring down the whole system, because
drivers run with the kernel's rights.

In MartinOS only the core is privileged. This is the microkernel design, the one QNX,
MINIX 3 and seL4 follow. A driver is a module like any other. It is given exactly one
device, and the hardware (Intel VT-d) holds that device to the driver's own memory.
When a module fails, the core stops it, whoever was waiting on it gets an error
reply, and it is started again fresh. A module that keeps failing is left stopped and
you are told.

### Code is replaced while it runs

Linux can swap an ordinary program by restarting it, reload a driver that nothing is
using, and patch small kernel fixes live. Anything more needs a restart, and whatever
the old code held in memory is lost unless its authors wrote special code to carry it
over.

MartinOS has one mechanism for every module. Writing a module's new built form to the
file `CODE` installs it and switches to it on the spot. The old version finishes what
it has accepted and hands over its state, and callers do not notice. This works for
the storage engine, the display and the drivers too, while the system is running from
them. If the new version fails soon after, the old one is put back.

The system's own source is on its disk. You can open a module in the editor, change
it, type `COMPILE` and its name, and be running the new version seconds later.

Two parts are outside this: the core, and the manager module, whose new code is used
from the next start.

### Installing says what the software may touch

A module can call only the modules and operations its declaration lists. When you
install a module that is new, or a new version that would call something its last
version did not, the system shows that list and asks before anything is installed.
In Linux and Windows an installed program can normally do anything its user can.

### Mistakes can be taken back

Every change to a record is kept for a while (a week by default). `UNDO` takes back
the last thing you did, and `LIST CHANGES` shows what can still be undone. In Linux
and Windows a deleted or overwritten file is gone unless you made your own
arrangements.

Changes also reach the disk whole. A request that writes many records happens
completely or not at all, even if the power fails halfway.

### It stays quiet

MartinOS starts to a blank screen with one input line. There are no start-up
messages, no notifications and no progress chatter. Events are recorded, and you list
them when you want them. Only a critical event is shown unasked, as one line above
the input line, until you dismiss it.

### It is small enough to read

The whole system is about 25,000 lines of C and about 240 lines of assembly. One
person can read all of it. The source is on the system's own disk, and every module
has a one-line statement of its job that you can list.

## Quirks to know before you start

- **There are no folders.** You organise by account, file and identifier, or by a
  field such as a tag.
- **A sentence starts with a verb.** The reader is not a chat partner: it accepts a
  constrained English, not anything you might say.
- **Words can be typed in any case, but values are kept as you type them.** `C117`
  and `c117` are different values. The system's own values are in capitals.
- **Free text is a field, not a file of lines.** A note of several lines is one field
  with several values. `READ` shows it whole and `EDIT` opens it as lines.
- **A new program takes the keyboard.** One reserved key (Escape, unless you change
  it) always brings you back to the input line.
- **There is no separate idea of a user.** An account is who you are and what you
  own. Passwords are optional and off at first.
- **The system account can do everything.** Settings, accounts, power and the
  system's own files are changed from there.
- **Programs do not print.** A program replies with records, and the terminal shows
  them. A graphical program sends drawing instructions to the display module.
- **The desktop is optional.** The system starts to the terminal alone unless you ask
  for the desktop.

## What you give up

Be clear about these before choosing MartinOS for anything.

- **No existing software.** Nothing written for Linux or Windows runs. There is no
  browser, no office software, no language runtime other than C for MartinOS itself.
- **No networking.** This version has none.
- **A virtual machine only.** It is built and tested in QEMU with one set of devices:
  an NVMe disk, a USB keyboard, mouse and stick, and Intel's device confinement. It
  has not been run on real hardware, and AMD's device confinement is not driven yet.
- **Speed is unproven.** Every call between modules is a message that is copied.
  That is simple and safe, and it costs time. In QEMU a sentence is carried out and
  shown in about a tenth of a second, but nothing has been measured against other
  systems or under heavy load.
- **Simple graphics.** Programs draw with a handful of instructions (rectangle, line,
  text, picture). There is no graphics acceleration, text runs left to right only,
  and small text is a little soft.
- **A simple compiler inside.** The built-in C compiler produces plain code, up to
  twice the size of what Clang makes and slower. The only language is C.
- **Light protection.** Accounts keep each other's files apart, but passwords are
  optional, nothing is encrypted, and the design has had no outside security review.
- **Indexes find equal values only.** A search for a range, or for part of a text,
  reads the whole file.
- **No power management.** It does not sleep or scale the processor.
- **An early system.** It has been built quickly and tested by its own test suite,
  not by years of use.

## How robust is it?

By design it is more robust than Linux or Windows in a few specific ways. In practice
it is far less robust, because robustness mostly comes from years of use and testing
that MartinOS has not had.

**Where the design is stronger**

- A faulty driver cannot take the system down.
- Very little code is privileged, so very little code can break everything.
- A device cannot write outside its driver's memory.
- A bad update of a module undoes itself.
- Changes to data are whole and can be undone.

**Where Linux and Windows are far stronger**

- They run on billions of machines and have had decades of bug reports, fuzzing and
  security research.
- They cope with thousands of real devices and their faults.
- They are tested under heavy load and with little memory left.
- They have mature recovery tools.

**Weak points of this design as built**

- The core is a single point of failure. One fault that brought it down, once in many
  test runs, has been found and fixed; there may be others.
- The storage engine and the manager are nearly as critical: if one keeps failing,
  restarting it does not help much.
- A restarted module starts fresh. What it held in memory is gone unless it was on
  disk.
- The power-failure guarantee has only been tested by stopping the virtual machine.

Linux and Windows are the right choice for running real work today. MartinOS is for
people who want a system they can fully understand, shape to their own way of
working, and change while it runs.
