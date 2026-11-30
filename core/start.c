// The core's start, in the order of spec section 8.
#include "arch.h"
#include "copy.h"
#include "handover.h"
#include "memory.h"
#include "record.h"

void bundle_choose(struct handover *handover, const uint8_t *bytes, uint64_t length) {
    struct text best = {handover->bundle, handover->bundle_bytes};
    struct text rest = {bytes, length};
    struct text heading = {};
    struct text held = {};
    set_next(&best, &held);
    if (!set_next(&rest, &heading) || !text_same(record_part(heading, 0, 0, 0), TEXT("BUNDLE"))) {
        return;
    }
    uint64_t follows = text_number(record_part(heading, 2, 0, 0));
    if (follows > rest.length ||
        text_hash((struct text){rest.bytes, follows}) !=
            text_number(record_part(heading, 3, 0, 0)) ||
        text_number(record_part(heading, 1, 0, 0)) <= text_number(record_part(held, 1, 0, 0))) {
        return;
    }
    handover->bundle = bytes;
    handover->bundle_bytes = (uint64_t)(rest.bytes - bytes) + follows;
}

[[noreturn]] void core_start(const struct handover *handover) {
    arch_start();
    memory_start(handover);
    copies_start(handover);
}
