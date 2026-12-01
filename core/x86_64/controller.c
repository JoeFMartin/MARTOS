// The processor's local interrupt controller: its timer, which drives scheduling
// (spec section 8), and the signals devices send through it.
#include "arch.h"
#include "cpu.h"

constexpr uint32_t controller_base_register = 0x1b;
// The controller's registers, as indexes into 32-bit words.
enum {
    identity = 0x20 / 4,
    acknowledge = 0xb0 / 4,
    spurious = 0xf0 / 4,
    timer = 0x320 / 4,
    timer_start = 0x380 / 4,
    timer_now = 0x390 / 4,
    timer_divide = 0x3e0 / 4,
};
// The controller's registers are reached in one of two ways. In its first mode they
// are in memory, at an address the processor tells. In its second (x2APIC), which a
// boot loader or a machine that hosts this one may have switched it to, they are
// registers of the processor's own: number 0x800 and a sixteenth of the place each has
// in memory. Bit 10 of the controller's base register says the second mode is on.
static volatile uint32_t *controller;
static bool second_mode;
static bool found;
constexpr uint32_t second_mode_registers = 0x800;

static uint32_t get(uint32_t which) {
    return second_mode ? (uint32_t)cpu_register(second_mode_registers + which / 4)
                       : controller[which];
}

static void set(uint32_t which, uint32_t value) {
    if (second_mode) {
        cpu_register_set(second_mode_registers + which / 4, value);
    } else {
        controller[which] = value;
    }
}

// A controller's identity: in the first mode the top byte of its register, in the
// second the whole of it.
static uint32_t identity_now(void) { return second_mode ? get(identity) : get(identity) >> 24; }

// Each processor has a controller of its own at the same address, told apart by its
// identity; and all count time at the rate measured on the first.
static uint32_t identities[most_processors];
static uint64_t processors = 1;
static uint32_t timer_count;

uint64_t arch_processor(void) {
    uint32_t mine = found ? identity_now() : 0;
    for (uint64_t which = 1; which < processors; which++) {
        if (identities[which] == mine) {
            return which;
        }
    }
    return 0;
}

void controller_join(uint64_t which) {
    set(spurious, 0x100 | spurious_vector);
    set(timer_divide, 3);
    identities[which] = identity_now();
    processors = which + 1 > processors ? which + 1 : processors;
    set(timer, clock_vector | 1 << 17);
    set(timer_start, timer_count);
}

// The PC's interval timer: it counts at a known rate, so the processor's timer, whose
// rate differs from machine to machine, is measured against it.
constexpr uint64_t interval_hertz = 1193182;
constexpr uint16_t interval_command = 0x43;
constexpr uint16_t interval_count = 0x42; // channel 2, the one whose end can be read back
constexpr uint16_t interval_gate = 0x61;

void arch_clock_start(uint64_t ticks_per_second) {
    uint64_t base = cpu_register(controller_base_register);
    second_mode = (base >> 10 & 1) != 0;
    controller = second_mode ? nullptr : arch_device(base & ~(page_size - 1));
    found = true;
    set(spurious, 0x100 | spurious_vector); // bit 8 switches the controller on
    set(timer_divide, 3);                   // count one in sixteen

    // Count how far the timer gets in a hundredth of a second.
    constexpr uint64_t fraction = 100;
    uint64_t count = interval_hertz / fraction;
    port_write8(interval_gate, (port_read8(interval_gate) & 0xfc) | 1);
    port_write8(interval_command, 0xb0); // channel 2 counts down once
    port_write8(interval_count, (uint8_t)count);
    port_write8(interval_count, (uint8_t)(count >> 8));
    set(timer_start, UINT32_MAX);
    while ((port_read8(interval_gate) & 0x20) == 0) {
    }
    uint64_t counted = UINT32_MAX - get(timer_now);

    timer_count = (uint32_t)(counted * fraction / ticks_per_second);
    set(timer, clock_vector | 1 << 17); // bit 17: start again each time it ends
    set(timer_start, timer_count);
}

void interrupt_acknowledge(void) { set(acknowledge, 0); }

void arch_signal(uint64_t line, uint64_t *address, uint64_t *data) {
    // A device signals by writing the data to the address: the address picks this
    // processor's controller and the data is the interrupt vector to raise.
    *address = 0xfee00000 | (identity_now() & 0xff) << 12;
    *data = first_signal_vector + line;
}
