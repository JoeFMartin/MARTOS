// The one boundary between the core and its processor-specific code (spec section 8).
// Each processor family implements these in its own folder; x86_64 is the first.
#ifndef CORE_ARCH_H
#define CORE_ARCH_H

#include "processor.h"
#include "record.h"

// Readies this processor: its tables and its interrupt entry.
void arch_start(void);

// Stops this processor for good.
[[noreturn]] void arch_halt(void);

// Writes text to the machine's serial port, for start-up and fault text.
void arch_serial_write(struct text text);

// Starts the clock: copy_tick is called this many times a second from then on.
void arch_clock_start(uint64_t ticks_per_second);

// Signal lines are how devices interrupt. Says what a device must be told so that it
// raises a line: copy_signal is then called with that line.
void arch_signal(uint64_t line, uint64_t *address, uint64_t *data);

// Reads a byte from, or writes one to, an I/O port, where devices have such ports.
uint8_t arch_port(uint64_t port, uint8_t value, bool writing);

// Turns the machine off, or restarts it, by writing a value of one or two bytes to
// the I/O port the firmware's tables name for that; with no port, or if the machine
// carries on regardless, restarts it the PC's old way if asked to, and stops.
[[noreturn]] void arch_power(bool restart, uint64_t port, uint64_t value, uint64_t bytes);

// Device confinement (spec section 4, "Hardware access for driver modules"): the
// machine's own feature that keeps a device to the memory its driver was given.
// confine_start turns it on, given where the firmware's tables say its registers are;
// from then on no device on the bus reaches any memory until it is let. A domain is a
// set of pages: confine_domain makes an empty one (0 if it cannot), confine_let adds
// a page, confine_device lets the device at a place on the bus reach just that set,
// and confine_end takes the device's leave away again and gives the domain back.
bool confine_start(uint64_t registers);
uint64_t confine_domain(void);
bool confine_let(uint64_t domain, uint64_t physical);
void confine_device(uint64_t domain, uint64_t place);
void confine_end(uint64_t domain, uint64_t place);

// Lets the core itself reach one page of a device, and returns where.
void *arch_device(uint64_t physical);

// Confined memory spaces. A space is named by the physical address of its top table,
// and 0 names the core's own space, which holds no module. Modules get addresses
// below module_limit; every space maps the core above that, out of a module's reach.
enum access {
    access_write = 1,
    access_execute = 2,
    access_borrowed = 4, // the page is not the space's own, so it is never given back
    access_uncached = 8, // the page is a device's registers
};
uint64_t space_create(void); // returns 0 when memory has run out
void space_destroy(uint64_t space);
void space_enter(uint64_t space);
// Puts a page at an address. Fails if one is there already or memory has run out.
bool space_map(uint64_t space, uint64_t address, uint64_t physical, unsigned access);
// Takes the page at an address away and returns it, or 0 if there was none.
uint64_t space_unmap(uint64_t space, uint64_t address);
// Returns the page a module can reach at an address, or 0.
uint64_t space_find(uint64_t space, uint64_t address);
// Returns how many pages of memory a space holds for its module, not counting a device's.
uint64_t space_pages(uint64_t space);

// Makes a context that starts a module at its entry, or one that rests the processor.
void context_start(struct context *context, uint64_t entry, uint64_t stack);
void context_idle(struct context *context);
// Leaves the core for whatever a context describes.
[[noreturn]] void arch_resume(const struct context *context);

#endif
