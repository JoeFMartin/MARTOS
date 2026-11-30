// Device confinement on Intel and compatible machines: the remapping hardware known as
// VT-d (its specification is Intel's "Virtualization Technology for Directed I/O").
// A root table has an entry for each bus, which leads to a table with an entry for
// each device on it; a device's entry names a set of page tables, which say which
// memory the device may read and write. A device with no entry reaches nothing.
#include "arch.h"
#include "cpu.h"
#include "memory.h"

enum {
    capabilities = 0x08,
    more_capabilities = 0x10,
    command = 0x18,
    status = 0x1c,
    root_address = 0x20,
    context_command = 0x28,
};
constexpr uint32_t set_root = 1u << 30;
constexpr uint32_t translate = 1u << 31;
constexpr uint32_t one_shot = 0x96ffffff; // the status bits that are not commands done once
constexpr uint64_t busy = 1ull << 63;
constexpr uint64_t present = 1;
constexpr uint64_t read_write = 3;
constexpr uint64_t table_entries = 512;

static uint64_t registers; // where the core reaches the hardware's registers
static uint64_t root;      // the root table
static int levels;         // of page tables in a domain: 3 or 4, as the hardware takes
static uint64_t flush_at;  // where its register for forgetting what it remembers is
static uint64_t domains;   // how many have been made: each has a number of its own

static uint64_t read64(uint64_t at) { return *(volatile uint64_t *)(registers + at); }
static void write64(uint64_t at, uint64_t value) { *(volatile uint64_t *)(registers + at) = value; }
static uint32_t read32(uint64_t at) { return *(volatile uint32_t *)(registers + at); }

// Gives a command and waits, not for ever, until the hardware says it is done.
static bool order(uint32_t which) {
    *(volatile uint32_t *)(registers + command) = (read32(status) & one_shot) | which;
    for (int tries = 0; tries < 1000000; tries++) {
        if ((read32(status) & which) != 0) {
            return true;
        }
    }
    return false;
}

// Has the hardware forget what it has remembered of the tables, after they change.
static void forget(void) {
    write64(context_command, busy | 1ull << 61); // every device's entry
    for (int tries = 0; tries < 1000000 && (read64(context_command) & busy) != 0; tries++) {
    }
    write64(flush_at, busy | 1ull << 60); // every translation
    for (int tries = 0; tries < 1000000 && (read64(flush_at) & busy) != 0; tries++) {
    }
}

bool confine_start(uint64_t physical) {
    const void *reached = arch_device(physical);
    registers = (uint64_t)reached;
    // Which depths of page table the hardware takes: bit 1 for three levels, bit 2 for four.
    uint64_t depths = read64(capabilities) >> 8 & 0x1f;
    levels = (depths & 4) != 0 ? 4 : (depths & 2) != 0 ? 3 : 0;
    root = levels == 0 ? 0 : page_take();
    if (root == 0) {
        return false;
    }
    flush_at = (read64(more_capabilities) >> 8 & 0x3ff) * 16 + 8;
    write64(root_address, root);
    if (!order(set_root)) {
        return false;
    }
    forget();
    return order(translate);
}

uint64_t confine_domain(void) { return root == 0 ? 0 : page_take(); }

bool confine_let(uint64_t domain, uint64_t physical) {
    uint64_t *table = memory_at(domain);
    for (int level = levels - 1; level > 0; level--) {
        uint64_t *entry = &table[physical >> (12 + 9 * level) & (table_entries - 1)];
        if ((*entry & read_write) == 0) {
            uint64_t next = page_take();
            if (next == 0) {
                return false;
            }
            *entry = next | read_write;
        }
        table = memory_at(*entry & ~0xfffull);
    }
    table[physical >> 12 & (table_entries - 1)] = physical | read_write;
    return true;
}

// Returns a device's entry: two words. Its bus's table is made if it is not there.
static uint64_t *entry_of(uint64_t place) {
    uint64_t *buses = memory_at(root);
    uint64_t *bus = &buses[2 * (place >> 8 & 0xff)];
    if ((*bus & present) == 0) {
        uint64_t table = page_take();
        if (table == 0) {
            return nullptr;
        }
        *bus = table | present;
    }
    return (uint64_t *)memory_at(*bus & ~0xfffull) + 2 * (place & 0xff);
}

void confine_device(uint64_t domain, uint64_t place) {
    uint64_t *entry = root == 0 ? nullptr : entry_of(place);
    if (entry != nullptr) {
        // The second word: the depth of the domain's tables, and the domain's number.
        entry[1] = (levels == 4 ? 2u : 1u) | (++domains & 0xffff) << 8;
        entry[0] = domain | present;
        forget();
    }
}

// Gives back the tables of a domain, though not the pages they let a device reach.
static void give_back(uint64_t table, int level) {
    const uint64_t *entry = memory_at(table);
    for (uint64_t index = 0; level > 0 && index < table_entries; index++) {
        if ((entry[index] & read_write) != 0) {
            give_back(entry[index] & ~0xfffull, level - 1);
        }
    }
    page_give(table);
}

void confine_end(uint64_t domain, uint64_t place) {
    uint64_t *entry = root == 0 ? nullptr : entry_of(place);
    // The device may have been given to a newer copy of its driver meanwhile.
    if (entry != nullptr && (entry[0] & ~0xfffull) == domain) {
        entry[0] = entry[1] = 0;
        forget();
    }
    give_back(domain, levels - 1);
}
