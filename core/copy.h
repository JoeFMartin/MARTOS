// Running copies of modules and the messages between them (spec sections 4 and 6).
#ifndef CORE_COPY_H
#define CORE_COPY_H

#include "arch.h"
#include "handover.h"

// Starts the manager from the bundle, hands it the bundle and runs modules from then on.
[[noreturn]] void copies_start(const struct handover *handover);

// Every way into the core from a module or an interrupt begins with copy_enter and
// ends with copy_leave: only one processor is in the core at a time. copy_enter
// returns false if the copy that was running on this processor has been stopped on
// the way in, because another processor wanted it stopped. What it trapped for or did
// wrong is then of no account, and there is nothing of its to go back to: after
// whatever else brought the processor in has been seen to, copy_gone finds the
// processor something else to run.
bool copy_enter(void);
void copy_leave(void);
void copy_gone(struct context *live);

// A module trapped into the core. The context is the module's and is live: what it
// holds on return is what runs next.
void copy_trap(struct context *live);

// The clock ticked.
void copy_tick(struct context *live);

// A device raised its signal line.
void copy_signal(struct context *live, uint64_t line);

// A module broke its confinement. It is stopped.
void copy_fault(struct context *live);

// A module touched an address where it has no memory. Returns true if that memory
// has only been moved to disk: the module then waits while the keeper brings it back.
bool copy_absent(struct context *live, uint64_t address);

#endif
