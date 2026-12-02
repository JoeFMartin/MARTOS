// What a module's source includes: records, and messages to and from other modules
// (spec section 9). The runtime library is compiled into every module.
#ifndef RUNTIME_MODULE_H
#define RUNTIME_MODULE_H

#include "record.h"

// A request as an operation receives it.
struct request {
    struct text account; // who the caller is acting for; the core stamps this
    struct text module;  // the module that made the request; the core stamps this too
    struct text record;  // the request itself; its identifier names the operation
    struct text records; // the set of records sent along with it
};

// The fields of a standard request, which the shared reader makes from a sentence
// for the verb's operation (spec section 3, "Clauses").
enum clause {
    clause_file = 1,  // values: the file's name, the account that owns it if not the
                      // caller's, the module that serves it if not the storage engine
    clause_records,   // identifiers, as values
    clause_selection, // conditions, as values; each is, as subvalues, AND or OR (empty
                      // for the first), a name, one of EQ NE GT LT GE LE, and what to compare with
    clause_order,     // names to sort by, as values; each may have DOWN as a second
                      // subvalue, to put the greatest first
    clause_names,     // names to show or act on, as values
    clause_target,    // where the result goes, or the new value
    clause_settings,  // values of the module's parameters for this run; each a name and a value
    clause_text,      // quoted text the clauses could not take
    clause_check,     // CHECK when the sentence must be confirmed first: the operation
                      // is to say what it would do, in field 1 of its reply, and do nothing
    clause_stream,    // for a sentence joined to others by THEN, whose records pass a
                      // portion at a time (spec section 6): as values, which portion
                      // this is (FIRST, MORE, LAST, or ONLY), what the operation's last
                      // reply asked to have carried to this one, where a sentence that
                      // reads a file is to carry on, the most records in a portion,
                      // and GIVEN if its records are those sent along, even if none are.
                      // The reply's first record has what to carry in field 3 and, if
                      // there is more of the file to read, where to carry on in field 4.
    clause_across,    // how many characters across whoever shows the reply has room
                      // for, or 0 if it did not say: a table is made to fit
};

// An operation writes its reply as a set (see record.h). One that writes nothing has
// replied OK.
typedef void operation(const struct request *request, struct builder *reply);

// Calls an operation of another module: sends a set whose first record is the request,
// waits, and returns the reply set. The reply stays readable until the next call.
struct text module_call(struct text module, struct text request);

// As module_call, but the request is made for this module's own account, not for the
// account of the request being handled. A module that serves a system file uses it
// to reach the file once it has checked who is asking.
struct text module_call_own(struct text module, struct text request);

// Records an event, unless its severity is below the lowest the module records
// (spec section 2, "Event"). The build generates event(), which calls this with what
// the module's declaration says of the event.
void module_record(struct text name, struct text severity, struct text lowest, struct text detail);

// Sends a small request to another module without waiting for it. Returns false if
// the module is not running or has too many such requests waiting.
bool module_post(struct text module, struct text request);

// Ends this running copy once the request in hand has been answered. A per-run
// module calls it when its work is done (spec section 6, "How long a module runs").
void module_end(void);

// Waits until the device this module drives signals.
void module_wait(void);

// Reads a byte from, or writes one to, an I/O port of the device this module drives,
// on machines whose devices have such ports.
uint8_t module_port(uint64_t port, uint8_t value, bool writing);

// Every module's build generates these from its declaration file.
struct operation_entry {
    struct text name;
    operation *run;
    bool settings; // it takes the settings clause: parameter values for one run
};
// Sets one of the module's parameters, if it has that parameter and the value is
// allowed; for good, or until module_settings_restore puts the kept values back.
bool module_setting(struct text name, struct text value, bool keep);
void module_settings_restore(void);
extern const struct text module_name;
extern const struct operation_entry module_operations[];
extern const uint64_t module_operation_count;

#endif
