// The processor's own timer, part of its local interrupt controller. It drives
// scheduling (spec section 8).
#include "arch.h"
#include "cpu.h"

constexpr uint32_t controller_base_register = 0x1b;
// The controller's registers, as indexes into 32-bit words.
enum {
    acknowledge = 0xb0 / 4,
    spurious = 0xf0 / 4,
    timer = 0x320 / 4,
    timer_start = 0x380 / 4,
    timer_now = 0x390 / 4,
    timer_divide = 0x3e0 / 4,
};
static volatile uint32_t *controller;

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

    controller[timer] = clock_vector | 1 << 17; // bit 17: start again each time it ends
    controller[timer_start] = (uint32_t)(counted * fraction / ticks_per_second);
}

void clock_acknowledge(void) { controller[acknowledge] = 0; }
