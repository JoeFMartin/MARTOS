// The PC's first serial port (COM1).
#include "arch.h"
#include <stdint.h>

// Implemented in cpu.s.
uint8_t port_read8(uint16_t port);
void port_write8(uint16_t port, uint8_t value);

constexpr uint16_t com1_transmit = 0x3f8;
constexpr uint16_t com1_line_status = 0x3fd;
constexpr uint8_t transmit_empty = 0x20; // line status bit 5: ready for the next byte

void arch_serial_write(const char *text) {
    for (; *text != '\0'; text++) {
        while ((port_read8(com1_line_status) & transmit_empty) == 0) {
        }
        port_write8(com1_transmit, (uint8_t)*text);
    }
}
