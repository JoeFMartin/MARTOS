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
static volatile uint32_t *controller;
// Each processor has a controller of its own at the same address, told apart by its
// identity; and all count time at the rate measured on the first.
static uint32_t identities[most_processors];
static uint64_t processors = 1;
static uint32_t timer_count;

uint64_t arch_processor(void) {
    uint32_t mine = controller == nullptr ? 0 : controller[identity] >> 24;
    for (uint64_t which = 1; which < processors; which++) {
        if (identities[which] == mine) {
            return which;
        }
    }
    return 0;
}

void controller_join(uint64_t which) {
    controller[spurious] = 0x100 | spurious_vector;
    controller[timer_divide] = 3;
    identities[which] = controller[identity] >> 24;
    processors = which + 1 > processors ? which + 1 : processors;
    controller[timer] = clock_vector | 1 << 17;
    controller[timer_start] = timer_count;
}

// The PC's interval timer: it counts at a known rate, so the processor's timer, whose
// rate differs from machine to machine, is measured against it.
constexpr uint64_t interval_hertz = 1193182;
constexpr uint16_t interval_command = 0x43;
constexpr uint16_t interval_count = 0x42; // channel 2, the one whose end can be read back
constexpr uint16_t interval_gate = 0x61;

void arch_clock_start(uint64_t ticks_per_second) {
    controller = arch_device(cpu_register(controller_base_register) & ~(page_size - 1));
    controller[spurious] = 0x100 | spurious_vector; // bit 8 switches the controller on
    controller[timer_divide] = 3;                   // count one in sixteen

    // Count how far the timer gets in a hundredth of a second.
    constexpr uint64_t fraction = 100;
    uint64_t count = interval_hertz / fraction;
    port_write8(interval_gate, (port_read8(interval_gate) & 0xfc) | 1);
    port_write8(interval_command, 0xb0); // channel 2 counts down once
    port_write8(interval_count, (uint8_t)count);
    port_write8(interval_count, (uint8_t)(count >> 8));
    controller[timer_start] = UINT32_MAX;
    while ((port_read8(interval_gate) & 0x20) == 0) {
    }
    uint64_t counted = UINT32_MAX - controller[timer_now];

    timer_count = (uint32_t)(counted * fraction / ticks_per_second);
    controller[timer] = clock_vector | 1 << 17; // bit 17: start again each time it ends
    controller[timer_start] = timer_count;
}

void interrupt_acknowledge(void) { controller[acknowledge] = 0; }

void arch_signal(uint64_t line, uint64_t *address, uint64_t *data) {
    // A device signals by writing the data to the address: the address picks this
    // processor's controller and the data is the interrupt vector to raise.
    *address = 0xfee00000 | (controller[identity] >> 24) << 12;
    *data = first_signal_vector + line;
}
