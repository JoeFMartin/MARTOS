// The core's start, in the order of spec section 8.
#include "arch.h"
#include "copy.h"
#include "handover.h"
#include "memory.h"

[[noreturn]] void core_start(const struct handover *handover) {
    arch_start();
    memory_start(handover);
    copies_start(handover);
}
