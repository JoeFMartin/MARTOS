#include "memory.h"
#include "arch.h"

// Free pages form a chain: the first word of each holds the physical address of the next.
static uint64_t direct_map;
static uint64_t first_free;
static uint64_t free_count;
static const struct handover *handed;

void *memory_at(uint64_t physical) { return (void *)(direct_map + physical); }

uint64_t memory_where(const void *pointer) { return (uint64_t)pointer - direct_map; }

enum memory_kind memory_kind(uint64_t physical, uint64_t length) {
    enum memory_kind kind = memory_none;
    for (uint64_t region = 0; region < handed->memory_count; region++) {
        const struct memory_region *memory = &handed->memory[region];
        if (physical < memory->base + memory->length && memory->base < physical + length &&
            kind != memory_used) {
            kind = memory->kind == memory_firmware ? memory_firmware : memory_used;
        }
    }
    return kind;
}

void page_give(uint64_t physical) {
    *(uint64_t *)memory_at(physical) = first_free;
    first_free = physical;
    free_count++;
}

uint64_t pages_free(void) { return free_count; }

uint64_t page_take(void) {
    uint64_t physical = first_free;
    if (physical != 0) {
        uint64_t *words = memory_at(physical);
        first_free = words[0];
        free_count--;
        for (uint64_t word = 0; word < page_size / sizeof(uint64_t); word++) {
            words[word] = 0;
        }
    }
    return physical;
}

void memory_start(const struct handover *handover) {
    handed = handover;
    direct_map = handover->direct_map;
    for (uint64_t region = 0; region < handover->memory_count; region++) {
        if (handover->memory[region].kind != memory_free) {
            continue;
        }
        uint64_t base = handover->memory[region].base;
        uint64_t end = base + handover->memory[region].length;
        // Physical address 0 is left out, because 0 means "no page".
        for (uint64_t page = base == 0 ? page_size : base; page + page_size <= end;
             page += page_size) {
            page_give(page);
        }
    }
}

static uint64_t page_of(uint64_t address) { return address & ~(page_size - 1); }

bool space_fill(uint64_t space, uint64_t address, uint64_t length, unsigned access) {
    for (uint64_t page = page_of(address); page < address + length; page += page_size) {
        uint64_t physical = page_take();
        if (physical == 0) {
            return false;
        }
        if (!space_map(space, page, physical, access)) {
            page_give(physical);
            return false;
        }
    }
    return true;
}

void space_empty(uint64_t space, uint64_t address, uint64_t length) {
    for (uint64_t page = page_of(address); page < address + length; page += page_size) {
        uint64_t physical = space_unmap(space, page);
        if (physical != 0) {
            page_give(physical);
        }
    }
}

// Returns where the core can touch one byte of a space, or null if its module cannot.
static uint8_t *reach(uint64_t space, uint64_t address) {
    if (space == 0) {
        return (uint8_t *)address;
    }
    uint64_t physical = space_find(space, page_of(address));
    return physical == 0 ? nullptr : (uint8_t *)memory_at(physical) + address % page_size;
}

bool space_copy(uint64_t to_space, uint64_t to, struct span from) {
    for (uint64_t done = 0; done < from.length;) {
        uint8_t *target = reach(to_space, to + done);
        const uint8_t *source = reach(from.space, from.address + done);
        if (target == nullptr || source == nullptr) {
            return false;
        }
        // Copy up to the end of whichever page ends first.
        uint64_t run = from.length - done;
        const uint64_t ends[] = {to + done, from.address + done};
        for (uint64_t end = 0; end < 2; end++) {
            uint64_t room = page_size - ends[end] % page_size;
            run = run < room ? run : room;
        }
        memcpy(target, source, run);
        done += run;
    }
    return true;
}
