// What a module's source includes: records, and messages to and from other modules
// (spec section 9). The runtime library is compiled into every module.
#ifndef RUNTIME_MODULE_H
#define RUNTIME_MODULE_H

#include "record.h"

// A request as an operation receives it.
struct request {
    struct text account; // who the caller is acting for; the core stamps this
    struct text record;  // the request itself; its identifier names the operation
    struct text records; // the set of records sent along with it
};

// An operation writes its reply as a set (see record.h). One that writes nothing has
// replied OK.
typedef void operation(const struct request *request, struct builder *reply);

// Calls an operation of another module: sends a set whose first record is the request,
// waits, and returns the reply set. The reply stays readable until the next call.
struct text module_call(struct text module, struct text request);

// Waits until the device this module drives signals.
void module_wait(void);

// Every module's build generates these from its declaration file.
struct operation_entry {
    struct text name;
    operation *run;
};
extern const struct text module_name;
extern const struct operation_entry module_operations[];
extern const uint64_t module_operation_count;

#endif
