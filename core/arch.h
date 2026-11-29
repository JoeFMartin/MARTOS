// The one boundary between the core and its processor-specific code (spec section 8).
// Each processor family implements these in its own folder; x86_64 is the first.
#ifndef CORE_ARCH_H
#define CORE_ARCH_H

// Stops this processor for good.
[[noreturn]] void arch_halt(void);

// Writes text to the machine's serial port, for start-up and fault text.
void arch_serial_write(const char *text);

#endif
