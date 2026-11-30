// What the core and the runtime library agree on: how a module traps into the core
// and where the core puts messages in a module's memory.
#ifndef RUNTIME_ABI_H
#define RUNTIME_ABI_H

#include <stdint.h>

// The operations of the trap that carries messages (core_trap in the runtime library).
enum trap {
    trap_call = 1,     // (module name, its length, request, its length): sends a request and
                       // waits; returns the length of the reply, which is at reply_base
    trap_receive = 2,  // (): waits for the next request; returns its length; it is at inbox_base
    trap_reply = 3,    // (reply, its length): answers the request received last
    trap_wait = 4,     // (): waits until the module's device signals
    trap_call_own = 6, // as trap_call, but made for the module's own account, not for the
                       // account of the request it is handling
    trap_post = 5,     // (module name, its length, request, its length): sends a request of
                       // at most a page without waiting; nobody sees the reply. Returns 1,
                       // or 0 if it could not be sent
    trap_port = 7,     // (port, value, whether to write): reads or writes a byte at an I/O
                       // port of the device the module drives; returns the byte read
    trap_end = 8,      // (): ends this running copy, whose work is done
};

// Where things are in every module's memory.
constexpr uint64_t inbox_base = 0x100000000000;  // the request being handled
constexpr uint64_t reply_base = 0x200000000000;  // the reply to the last call
constexpr uint64_t memory_base = 0x300000000000; // memory it asked the core for
constexpr uint64_t device_base = 0x400000000000; // the memory of the device it drives
constexpr uint64_t stack_top = 0x700000000000;

#endif
