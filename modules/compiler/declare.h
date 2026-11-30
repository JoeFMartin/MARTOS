// What a module's declaration stands for (spec section 9, "Declaring a module"). The
// compiler uses this inside the system, and the build on the development computer
// uses the same code (tools/declare.c), so a declaration means one thing.
#ifndef COMPILER_DECLARE_H
#define COMPILER_DECLARE_H

#include "record.h"

// Reads a declaration: its lines, with a field mark between them, each a key, a
// colon and a space, and a value. Writes three things.
//
// records: the declaration as the built form holds it, a record for each line: the
// key, then the value's words as fields (a job is one field). Added to them are
// "library", which says which runtime library the module is built with, and the
// parameters every module has: LOWEST, the lowest severity of event it records, if it
// has events; PRIORITY, its priority level; and MEMORY, the most memory a running copy
// may have, in kilobytes. (The core has only the first.)
//
// header and code: C, a line to a field, for the module's source to include as
// "declared.h" and to be compiled with it. They declare one function for each
// operation, named do_ and the operation's name in small letters, and tie requests to
// those functions; make each parameter a variable, parameter_ and its name in small
// letters, which module_setting changes after checking the value; make event(), which
// records one of the events listed; and hold each record the declaration embeds, as
// a struct text named after its file and record in small letters.
//
// A parameter line is a name, NUMBER or TEXT, the least and most it may be (- for
// none), its default, and live or load. An event line is a name and its severity.
// An embed line is a file and a record of the system account's, which embedded
// returns the bytes of. Returns false, with why, if the declaration cannot be used.
bool declare(struct text lines, struct text library,
             struct text (*embedded)(struct text file, struct text record), struct builder *records,
             struct builder *header, struct builder *code, struct text *why);

#endif
