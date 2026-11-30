// What the rest of the core may know about the x86-64 processor.
#ifndef CORE_X86_64_PROCESSOR_H
#define CORE_X86_64_PROCESSOR_H

#include <stdint.h>

constexpr uint64_t page_size = 4096;          // bytes in the processor's unit of memory
constexpr uint64_t module_limit = 1ull << 47; // modules' addresses are below this
constexpr uint16_t image_machine = 0x3e;      // how a module's built code names this processor
constexpr uint64_t most_processors = 8;       // how many of the machine's processors are used

// Interrupt vectors. Those below first_device_vector are the processor's own faults.
constexpr uint64_t first_device_vector = 32;
constexpr uint32_t clock_vector = 32;
constexpr uint64_t first_signal_vector = 33; // signal line n arrives on this vector plus n
constexpr uint64_t trap_vector = 0x80;       // runtime/x86_64/trap.s uses this one
constexpr uint32_t spurious_vector = 0xff;

// Everything the processor was doing when an interrupt arrived, in the order
// interrupt_common in cpu.s leaves it on the stack.
struct context {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8, rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t vector, error;
    uint64_t rip, cs, rflags, rsp, ss; // pushed by the processor itself
};

// A module's trap, as core_trap in the runtime library makes it: argument 0 is the
// operation and the rest are its own arguments.
static inline uint64_t trap_argument(const struct context *context, unsigned which) {
    const uint64_t arguments[] = {context->rdi, context->rsi, context->rdx, context->rcx,
                                  context->r8};
    return arguments[which];
}
static inline void trap_result(struct context *context, uint64_t result) { context->rax = result; }

#endif
