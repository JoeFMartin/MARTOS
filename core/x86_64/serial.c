// The PC's I/O ports, and its first serial port (COM1).
#include "arch.h"
#include "cpu.h"

constexpr uint16_t com1_transmit = 0x3f8;
constexpr uint16_t com1_line_status = 0x3fd;
constexpr uint8_t transmit_empty = 0x20; // line status bit 5: ready for the next byte

uint8_t arch_port(uint64_t port, uint8_t value, bool writing) {
    if (writing) {
        port_write8((uint16_t)port, value);
        return 0;
    }
    return port_read8((uint16_t)port);
}

void arch_serial_write(struct text text) {
    for (uint64_t at = 0; at < text.length; at++) {
        while ((port_read8(com1_line_status) & transmit_empty) == 0) {
        }
        port_write8(com1_transmit, text.bytes[at]);
    }
}
