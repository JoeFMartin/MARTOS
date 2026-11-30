// The tables an x86-64 processor consults: segments, the task state, and where each
// interrupt goes. Also the first C code every interrupt reaches.
#include "arch.h"
#include "copy.h"
#include "cpu.h"
#include "trace.h"

// Segment selectors. cpu.s relies on core_code, core_data and task.
constexpr uint16_t core_code = 0x08;
constexpr uint64_t core_data = 0x10;
constexpr uint64_t module_data = 0x18;
constexpr uint64_t module_code = 0x20;
constexpr uint64_t task = 0x28;

constexpr uint64_t interrupts_on = 0x202; // the flags a context starts with

// What each processor has of its own: the stack it moves to when an interrupt
// arrives while a module is running; its task state, as 32-bit words because the
// 64-bit fields sit at odd offsets (words 1 and 2 hold the interrupt stack, word 25
// says there is no I/O port map); and its segments, because the task state is one.
constexpr uint64_t stack_bytes = 4 * page_size;
constexpr uint64_t task_words = 26;
static struct {
    alignas(16) uint8_t stack[stack_bytes];
    uint32_t task_state[task_words];
    uint64_t segments[7];
} own[most_processors];

struct gate {
    uint16_t entry_low;
    uint16_t selector;
    uint8_t stack_choice;
    uint8_t kind;
    uint16_t entry_middle;
    uint32_t entry_high;
    uint32_t reserved;
};
constexpr uint64_t vectors = 256;
constexpr uint64_t entry_bytes = 16; // cpu.s spaces the entries this far apart
static struct gate gates[vectors];

// Points a processor at its own tables and at the gates, which all share.
static void load(uint64_t which) {
    uint64_t stack_top = (uint64_t)own[which].stack + stack_bytes;
    uint64_t state = (uint64_t)own[which].task_state;
    uint64_t *segments = own[which].segments;
    own[which].task_state[1] = (uint32_t)stack_top;
    own[which].task_state[2] = (uint32_t)(stack_top >> 32);
    own[which].task_state[25] = (task_words * 4) << 16;
    segments[1] = 0x00af9a000000ffff; // core code
    segments[2] = 0x00cf92000000ffff; // core data
    segments[3] = 0x00cff2000000ffff; // module data
    segments[4] = 0x00affa000000ffff; // module code
    segments[task / 8] = 0x0000890000000000 | (task_words * 4 - 1) | (state & 0xffffff) << 16 |
                         (state >> 24 & 0xff) << 56;
    segments[task / 8 + 1] = state >> 32;
    cpu_load_tables(segments, sizeof own[which].segments, gates, sizeof gates);
}

void arch_join(uint64_t which) {
    load(which);
    controller_join(which);
}

void arch_start(void) {
    for (uint64_t vector = 0; vector < vectors; vector++) {
        uint64_t entry = (uint64_t)interrupt_entries + vector * entry_bytes;
        gates[vector] = (struct gate){
            .entry_low = (uint16_t)entry,
            .selector = core_code,
            .kind = 0x8e, // present, interrupts off on entry, reachable from the core only
            .entry_middle = (uint16_t)(entry >> 16),
            .entry_high = (uint32_t)(entry >> 32),
        };
    }
    gates[trap_vector].kind = 0xee; // the one gate modules may use
    load(0);
}

void context_start(struct context *context, uint64_t entry, uint64_t stack) {
    *context = (struct context){
        .rip = entry,
        .cs = module_code | 3, // 3 is the privilege level modules run at
        .rflags = interrupts_on,
        .rsp = stack - 8, // as if the entry had been called
        .ss = module_data | 3,
    };
}

void context_idle(struct context *context) {
    *context = (struct context){
        .rip = (uint64_t)cpu_rest,
        .cs = core_code,
        .rflags = interrupts_on,
        .rsp = (uint64_t)own[arch_processor()].stack + stack_bytes,
        .ss = core_data,
    };
}

constexpr uint64_t page_fault = 14;

void trap_again(struct context *context) {
    context->rip -= 2; // the trap is one instruction of two bytes: int 0x80
}

void interrupt_arrived(struct context *context) {
    bool from_module = (context->cs & 3) != 0;
    if (!from_module && context->vector < first_device_vector) {
        // The core itself faulted, perhaps while it held the way in: say so and stop.
        trace(TEXT("MartinOS: the core faulted, vector"), context->vector);
        trace(TEXT("  error"), context->error);
        trace(TEXT("  at"), context->rip);
        trace(TEXT("  touching"), cpu_fault_address());
        // And how it got there: whatever on its stack reads as a place in the core's
        // code, most of which are where the functions on the way are to return to.
        const uint64_t *stack = (const uint64_t *)context->rsp;
        for (uint64_t index = 0; index < 64; index++) {
            if (stack[index] >> 31 == UINT64_MAX >> 31 && stack[index] != context->rip) {
                trace(TEXT("  from, perhaps"), stack[index]);
            }
        }
        arch_halt();
    }
    // If the copy that was running here was stopped on the way in, its trap or its
    // fault is nobody's any more; a clock tick or a device's signal still counts.
    bool gone = !copy_enter();
    bool its_own = context->vector == trap_vector || context->vector < first_device_vector;
    if (gone && its_own) {
        // Nothing is carried out for it.
    } else if (context->vector == trap_vector) {
        copy_trap(context);
    } else if (from_module && context->vector == page_fault &&
               copy_absent(context, cpu_fault_address())) {
        // The module touched memory that has been moved to disk: it waits for it.
    } else if (context->vector < first_device_vector) {
        trace(TEXT("MartinOS: a module faulted, vector"), context->vector);
        trace(TEXT("  error"), context->error);
        trace(TEXT("  at"), context->rip);
        trace(TEXT("  touching"), cpu_fault_address());
        copy_fault(context);
    } else if (context->vector == clock_vector) {
        interrupt_acknowledge();
        copy_tick(context);
    } else if (context->vector != spurious_vector) {
        interrupt_acknowledge();
        copy_signal(context, context->vector - first_signal_vector);
    }
    if (gone) {
        copy_gone(context);
    }
    copy_leave();
}
