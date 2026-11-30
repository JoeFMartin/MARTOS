// Confined memory spaces, built from the processor's four levels of page tables.
#include "arch.h"
#include "cpu.h"
#include "memory.h"

// Bits of a table entry.
constexpr uint64_t present = 1;
constexpr uint64_t writable = 1 << 1;
constexpr uint64_t for_modules = 1 << 2;
constexpr uint64_t uncached = 3 << 3;
constexpr uint64_t used = 1 << 5;       // the processor sets it when the page is read or written
constexpr uint64_t borrowed = 1 << 9;   // a bit the processor leaves to the core
constexpr uint64_t moved_out = 1 << 10; // in an entry that is not present: its page is on disk
constexpr uint64_t no_execute = 1ull << 63;
constexpr uint64_t where = 0x000ffffffffff000; // the physical address an entry points at
constexpr uint64_t entries = 512;
constexpr int top_level = 3;

static uint64_t core_space; // the boot loader's tables, which hold the core and no module
static uint64_t entered_by[most_processors]; // the space each processor is in
#define entered entered_by[arch_processor()]

// Returns the lowest-level entry for an address, making the tables on the way if asked.
static uint64_t *entry_for(uint64_t space, uint64_t address, bool create) {
    uint64_t *table = memory_at(space);
    for (int level = top_level; level > 0; level--) {
        uint64_t *entry = &table[address >> (12 + 9 * level) & (entries - 1)];
        if ((*entry & present) == 0) {
            uint64_t fresh = create ? page_take() : 0;
            if (fresh == 0) {
                return nullptr;
            }
            *entry = fresh | present | writable | for_modules;
        }
        table = memory_at(*entry & where);
    }
    return &table[address >> 12 & (entries - 1)];
}

void *arch_device(uint64_t physical) {
    // Devices sit beside memory in the core's map of physical addresses, which every
    // space shares. The boot loader mapped some of it with large pages, marked by bit 7.
    constexpr uint64_t large = 1 << 7;
    void *reached = memory_at(physical);
    uint64_t address = (uint64_t)reached;
    uint64_t *table = memory_at(cpu_space());
    for (int level = top_level; level >= 0; level--) {
        uint64_t *entry = &table[address >> (12 + 9 * level) & (entries - 1)];
        if ((*entry & present) == 0) {
            *entry = level == 0 ? physical | present | writable | uncached | no_execute
                                : page_take() | present | writable;
        }
        if (level == 0 || (*entry & large) != 0) {
            break;
        }
        table = memory_at(*entry & where);
    }
    cpu_forget(address);
    return reached;
}

uint64_t space_create(void) {
    if (core_space == 0) {
        core_space = entered = cpu_space();
    }
    uint64_t space = page_take();
    if (space != 0) {
        // The upper half of every space is the core's.
        memcpy((uint64_t *)memory_at(space) + entries / 2,
               (uint64_t *)memory_at(core_space) + entries / 2, page_size / 2);
    }
    return space;
}

// Gives back a table and all it leads to. Level 0 tables lead to the pages themselves.
static void destroy(uint64_t table, int level, uint64_t count) {
    const uint64_t *entry = memory_at(table);
    for (uint64_t index = 0; index < count; index++) {
        if ((entry[index] & present) == 0) {
            continue;
        }
        if (level > 0) {
            destroy(entry[index] & where, level - 1, entries);
        } else if ((entry[index] & borrowed) == 0) {
            page_give(entry[index] & where);
        }
    }
    page_give(table);
}

// Counts the pages a table leads to that are the space's own, not a device's.
static uint64_t count(uint64_t table, int level, uint64_t entries_used) {
    const uint64_t *entry = memory_at(table);
    uint64_t pages = 0;
    for (uint64_t index = 0; index < entries_used; index++) {
        if ((entry[index] & present) != 0) {
            pages += level > 0 ? count(entry[index] & where, level - 1, entries)
                     : (entry[index] & borrowed) == 0 ? 1
                                                      : 0;
        }
    }
    return pages;
}

uint64_t space_pages(uint64_t space) { return count(space, top_level, entries / 2); }

void space_destroy(uint64_t space) {
    if (entered == space) {
        space_enter(0);
    }
    destroy(space, top_level, entries / 2);
}

void space_enter(uint64_t space) {
    if (space == 0) {
        space = core_space;
    }
    if (space != entered) {
        entered = space;
        cpu_enter_space(space);
    }
}

bool space_map(uint64_t space, uint64_t address, uint64_t physical, unsigned access) {
    uint64_t *entry = address < module_limit ? entry_for(space, address, true) : nullptr;
    if (entry == nullptr || (*entry & present) != 0) {
        return false;
    }
    *entry = physical | present | for_modules | (access & access_write ? writable : 0) |
             (access & access_execute ? 0 : no_execute) |
             (access & access_borrowed ? borrowed : 0) | (access & access_uncached ? uncached : 0);
    return true;
}

uint64_t space_unmap(uint64_t space, uint64_t address) {
    uint64_t physical = space_find(space, address);
    if (physical != 0) {
        *entry_for(space, address, false) = 0;
        if (space == entered) {
            cpu_forget(address);
        }
    }
    return physical;
}

uint64_t space_find(uint64_t space, uint64_t address) {
    const uint64_t *entry = address < module_limit ? entry_for(space, address, false) : nullptr;
    return entry != nullptr && (*entry & present) != 0 ? *entry & where : 0;
}

uint64_t space_idle(uint64_t space, uint64_t from, uint64_t limit) {
    for (uint64_t address = from; address < limit;) {
        uint64_t *table = memory_at(space);
        int level = top_level;
        for (; level > 0; level--) {
            uint64_t entry = table[address >> (12 + 9 * level) & (entries - 1)];
            if ((entry & present) == 0) {
                break;
            }
            table = memory_at(entry & where);
        }
        if (level > 0) {
            // Nothing is there: pass over the whole stretch this entry stands for.
            uint64_t stretch = 1ull << (12 + 9 * level);
            address = (address / stretch + 1) * stretch;
            continue;
        }
        uint64_t *entry = &table[address >> 12 & (entries - 1)];
        if ((*entry & present) != 0 && (*entry & borrowed) == 0) {
            if ((*entry & used) == 0) {
                return address;
            }
            *entry &= ~used; // used since last time: noted, and passed over
        }
        address += page_size;
    }
    return 0;
}

uint64_t space_out(uint64_t space, uint64_t address, uint64_t place) {
    uint64_t *entry = entry_for(space, address, false);
    uint64_t physical = *entry & where;
    *entry = (*entry & (writable | for_modules | no_execute)) | moved_out | place << 12;
    return physical;
}

bool space_kept(uint64_t space, uint64_t address, uint64_t *place) {
    const uint64_t *entry = address < module_limit ? entry_for(space, address, false) : nullptr;
    if (entry == nullptr || (*entry & present) != 0 || (*entry & moved_out) == 0) {
        return false;
    }
    *place = (*entry & where) >> 12;
    return true;
}

void space_back(uint64_t space, uint64_t address, uint64_t physical) {
    uint64_t *entry = entry_for(space, address, false);
    *entry = (*entry & (writable | for_modules | no_execute)) | physical | present;
}
