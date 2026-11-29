// The device finder (spec section 8, "Finding devices"). It is told to drive two
// things, the firmware's tables and then each device bus those tables name, and
// replies with a record for every device it finds there. Device records are laid out
// as the core's HANDOVER operation describes.
#include "declared.h"

constexpr uint64_t page = 4096;

// Reads a number stored lowest byte first.
static uint64_t number(const uint8_t *at, uint64_t bytes) {
    uint64_t value = 0;
    memcpy(&value, at, bytes);
    return value;
}

// Adds a number to the record being written, in a base up to 16, at least so many digits.
static void build_digits(struct builder *builder, uint64_t value, uint64_t base, int at_least) {
    uint8_t digits[20];
    uint64_t first = sizeof digits;
    do {
        digits[--first] = (uint8_t)"0123456789ABCDEF"[value % base];
        value /= base;
    } while (value > 0 || sizeof digits - first < (uint64_t)at_least);
    build_text(builder, (struct text){digits + first, sizeof digits - first});
}

// The firmware's tables give physical addresses. Returns where in this module's
// memory one is, given the device record's memory and where the core put it.
static const uint8_t *table_at(struct text memory, uint64_t granted_at, uint64_t physical) {
    for (uint64_t stretch = 1; record_part(memory, 0, stretch, 0).length > 0; stretch++) {
        uint64_t base = text_number(record_part(memory, 0, stretch, 1));
        uint64_t length = text_number(record_part(memory, 0, stretch, 2));
        if (physical >= base && physical - base < length) {
            return (const uint8_t *)(granted_at + physical - base);
        }
        granted_at += (length + page - 1) / page * page;
    }
    return nullptr;
}

// Reads the firmware's tables and writes a record for each device bus they name.
static bool read_tables(struct text device, uint64_t granted_at, struct builder *reply) {
    constexpr uint64_t heading = 36; // every table starts with one; its length is at byte 4
    struct text memory = record_part(device, 3, 0, 0);
    const uint8_t *root = table_at(memory, granted_at, text_number(record_part(device, 5, 0, 0)));
    const uint8_t *list =
        root == nullptr ? nullptr : table_at(memory, granted_at, number(root + 24, 8));
    if (list == nullptr) {
        return false;
    }
    for (uint64_t entry = heading; entry < number(list + 4, 4); entry += 8) {
        const uint8_t *table = table_at(memory, granted_at, number(list + entry, 8));
        if (table == nullptr) {
            return false;
        }
        if (text_same((struct text){table, 4}, TEXT("FACP"))) {
            // FACP describes the machine's fixed parts. A PC has a battery-backed clock
            // at two I/O ports unless a flag here says not; the table also says which
            // of the clock's registers holds the century. Older tables stop short of both.
            constexpr uint64_t century_at = 108;
            constexpr uint64_t flags_at = 109;
            constexpr uint64_t no_clock = 1 << 5;
            bool told = number(table + 4, 4) >= flags_at + 2;
            if (!told || (number(table + flags_at, 2) & no_clock) == 0) {
                build_record(reply, TEXT("CLOCK"));
                build_field(reply, TEXT("CLOCK"));
                build_field(reply, (struct text){});
                build_field(reply, TEXT("PORTS"));
                build_number(reply, subvalue_mark, 0x70);
                build_number(reply, subvalue_mark, 2);
                build_field(reply, (struct text){});
                build_number(reply, field_mark, told ? table[century_at] : 0);
            }
        }
        // MCFG lists each PCI bus group: where its devices' registers are in memory,
        // its group number and its first and last bus.
        bool buses_listed = text_same((struct text){table, 4}, TEXT("MCFG"));
        for (uint64_t group = heading + 8; buses_listed && group < number(table + 4, 4);
             group += 16) {
            uint64_t first_bus = table[group + 10];
            uint64_t buses = table[group + 11] - first_bus + 1;
            build_record(reply, TEXT("PCIBUS."));
            build_digits(reply, number(table + group + 8, 2), 10, 1);
            build_field(reply, TEXT("PCIBUS"));
            build_field(reply, (struct text){});
            build_number(reply, field_mark, number(table + group, 8) + (first_bus << 20));
            build_number(reply, subvalue_mark, buses << 20);
            build_field(reply, (struct text){});
            build_number(reply, field_mark, first_bus);
        }
    }
    return true;
}

static uint32_t registers_read(uint64_t registers, uint64_t at) {
    return *(volatile uint32_t *)(registers + at);
}

static void registers_write(uint64_t registers, uint64_t at, uint32_t value) {
    *(volatile uint32_t *)(registers + at) = value;
}

// Writes the record of one PCI device. Its memory is its page of bus registers and
// then each stretch of memory it answers at; what else its driver needs is its maker
// and model.
static void describe(struct text bus, uint64_t granted_at, uint64_t place, struct builder *reply) {
    uint64_t registers = granted_at + (place << 12);
    uint32_t identity = registers_read(registers, 0);
    uint32_t class = registers_read(registers, 8) >> 8;
    build_record(reply, TEXT("PCI."));
    build_digits(reply, text_number(record_part(bus, 5, 0, 0)) + (place >> 8), 10, 1);
    build_text(reply, TEXT("."));
    build_digits(reply, place >> 3 & 31, 10, 1);
    build_text(reply, TEXT("."));
    build_digits(reply, place & 7, 10, 1);
    build_field(reply, TEXT("PCI."));
    build_digits(reply, class, 16, 6);
    build_field(reply, (struct text){});
    build_number(reply, field_mark, text_number(record_part(bus, 3, 1, 1)) + (place << 12));
    build_number(reply, subvalue_mark, page);
    // A device that is not a bridge has up to six stretches, each named by a register
    // that also tells the stretch's size: write all ones and see which bits stay.
    constexpr uint64_t first_stretch = 0x10;
    uint64_t stretches = (registers_read(registers, 0xc) >> 16 & 0x7f) == 0 ? 6 : 0;
    for (uint64_t stretch = 0; stretch < stretches; stretch++) {
        uint64_t at = first_stretch + 4 * stretch;
        uint32_t low = registers_read(registers, at);
        bool ports = (low & 1) != 0; // answered at I/O ports, which no driver here uses
        bool wide = !ports && (low & 6) == 4;
        registers_write(registers, at, UINT32_MAX);
        uint32_t size = ~(registers_read(registers, at) & ~0xfu) + 1;
        registers_write(registers, at, low);
        uint64_t base =
            (low & ~0xfu) | (wide ? (uint64_t)registers_read(registers, at + 4) << 32 : 0);
        if (!ports && base != 0 && size != 0) {
            build_number(reply, value_mark, base);
            build_number(reply, subvalue_mark, size);
        }
        stretch += wide ? 1 : 0;
    }
    build_field(reply, (struct text){});
    build_field(reply, (struct text){});
    build_digits(reply, identity & 0xffff, 16, 4);
    build_text(reply, TEXT("."));
    build_digits(reply, identity >> 16, 16, 4);
}

// Looks at every place on a PCI bus group and describes each device found. A place
// is a bus, one of its 32 slots and one of the slot's 8 functions.
static void read_bus(struct text bus, uint64_t granted_at, struct builder *reply) {
    uint64_t places = text_number(record_part(bus, 3, 1, 2)) >> 12;
    for (uint64_t place = 0; place < places; place++) {
        uint64_t registers = granted_at + (place << 12);
        bool present = (registers_read(registers, 0) & 0xffff) != 0xffff;
        if (present) {
            describe(bus, granted_at, place, reply);
        }
        // A slot has more than its first function only if that function is there and says so.
        if ((place & 7) == 0 && (!present || (registers_read(registers, 0xc) >> 16 & 0x80) == 0)) {
            place |= 7;
        }
    }
}

// DRIVE: field 1 is where the device's memory is; the record sent along is the device's.
void do_drive(const struct request *request, struct builder *reply) {
    struct text records = request->records;
    struct text device = {};
    set_next(&records, &device);
    uint64_t granted_at = text_number(record_part(request->record, 1, 0, 0));
    struct text kind = record_part(device, 1, 0, 0);
    build_record(reply, TEXT("OK"));
    if (text_same(kind, TEXT("PCIBUS"))) {
        read_bus(device, granted_at, reply);
    } else if (!text_same(kind, TEXT("FIRMWARE")) || !read_tables(device, granted_at, reply)) {
        reply_error(reply, TEXT("The firmware's tables could not be read."));
    }
}
