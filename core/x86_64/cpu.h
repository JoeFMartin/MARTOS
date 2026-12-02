// What the x86-64 code shares among its own files: the assembly routines of cpu.s,
// each described there, and the few C functions one file has for another.
#ifndef CORE_X86_64_CPU_H
#define CORE_X86_64_CPU_H

#include "processor.h"

uint8_t port_read8(uint16_t port);
void port_write8(uint16_t port, uint8_t value);
void port_write16(uint16_t port, uint16_t value);
void cpu_rest(void);
uint64_t cpu_space(void);
void cpu_enter_space(uint64_t space);
void cpu_forget(uint64_t address);
uint64_t cpu_register(uint32_t which);
void cpu_register_set(uint32_t which, uint64_t value);
uint64_t cpu_fault_address(void);
void cpu_load_tables(const void *segments, uint64_t segments_bytes, const void *gates,
                     uint64_t gates_bytes);
extern const uint8_t interrupt_entries[];

// tables.c: what cpu.s calls when any interrupt arrives.
void interrupt_arrived(struct context *context);
// controller.c: tells the interrupt controller an interrupt has been dealt with.
void interrupt_acknowledge(void);
// controller.c: readies another processor's interrupt controller and clock.
void controller_join(uint64_t which);

#endif
