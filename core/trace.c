#include "trace.h"
#include "arch.h"

void trace(struct text text, uint64_t number) {
    char digits[] = " 0000000000000000\n";
    for (int place = 16; place >= 1; place--, number >>= 4) {
        digits[place] = "0123456789abcdef"[number & 15];
    }
    arch_serial_write(text);
    arch_serial_write(TEXT(digits));
}
