// The clock driver (spec section 8, "The first device drivers"). When it is given the
// PC's battery-backed clock it reads the date and time and tells the core, which keeps
// time from then on. It also serves the system file TIME, whose one record, NOW, holds
// the date and time in field 1 and for how many seconds the system has run in field 2.
#include "declared.h"

// The clock is reached through two I/O ports: the first chooses one of its registers,
// the second reads it.
static uint64_t ports;

static uint8_t read_register(uint8_t which) {
    module_port(ports, which, true);
    return module_port(ports + 1, 0, false);
}

static void write_register(uint8_t which, uint8_t value) {
    module_port(ports, which, true);
    module_port(ports + 1, value, true);
}

// The parts of a date and time, and the register each is kept in; the century's
// register is told with the device, and is 0 if there is none.
enum { seconds, minutes, hours, day, month, year, century, count };
static uint8_t places[count] = {0, 2, 4, 7, 8, 9, 0};

constexpr uint8_t status_a = 10;
constexpr uint8_t status_b = 11;
constexpr uint8_t updating = 0x80;  // status A: the registers are changing just now
constexpr uint8_t binary = 0x04;    // status B: a value is a plain number, not two decimal digits
constexpr uint8_t whole_day = 0x02; // status B: the hours run from 0 to 23
constexpr uint8_t afternoon = 0x80; // on the hour, when they run from 1 to 12
constexpr uint8_t holding = 0x80;   // status B: the clock holds still while it is set

// Tells the core the date and time: the parts as numbers, the year whole. Returns why
// it would not listen, or nothing.
static struct text tell(const uint64_t parts[count], uint64_t whole_year) {
    uint8_t bytes[48];
    struct builder ask = {.bytes = bytes, .capacity = sizeof bytes};
    struct text why = {};
    // The days since the start of 1970, counting each year from March, so that a leap
    // day comes last, and the years in the calendar's cycles of 400.
    uint64_t years = whole_year - (parts[month] <= 2 ? 1 : 0);
    uint64_t in_cycle = years % 400;
    uint64_t in_year = (153 * (parts[month] > 2 ? parts[month] - 3 : parts[month] + 9) + 2) / 5;
    uint64_t days = years / 400 * 146097 + in_cycle * 365 + in_cycle / 4 - in_cycle / 100 +
                    in_year + parts[day] - 1 - 719468;
    build_record(&ask, TEXT("CLOCK"));
    build_number(&ask, field_mark,
                 ((days * 24 + parts[hours]) * 60 + parts[minutes]) * 60 + parts[seconds]);
    struct text answer = module_call(TEXT("CORE"), built(&ask));
    reply_failed(&answer, &why);
    return why;
}

// DRIVE: the record sent along is the device's. Its memory names the ports, and what
// else its driver needs is which register holds the century, or 0 if none does.
void do_drive(const struct request *request, struct builder *reply) {
    uint8_t read[2][count] = {};
    uint64_t parts[count];
    struct text records = request->records;
    struct text device = {};
    set_next(&records, &device);
    ports = text_number(record_part(device, 3, 1, 2));
    places[century] = (uint8_t)text_number(record_part(device, 5, 0, 0));
    // Read everything twice and alike, so that no change falls between two registers.
    do {
        for (int pass = 0; pass < 2; pass++) {
            while ((read_register(status_a) & updating) != 0) {
            }
            for (int part = 0; part < count; part++) {
                read[pass][part] = read_register(places[part]);
            }
        }
    } while (!text_same((struct text){read[0], count}, (struct text){read[1], count}));
    uint8_t mode = read_register(status_b);
    for (int part = 0; part < count; part++) {
        bool half_days = part == hours && (mode & whole_day) == 0;
        uint8_t raw = read[0][part] & (half_days ? ~afternoon : 0xff);
        parts[part] = (mode & binary) != 0 ? raw : (raw >> 4) * 10u + (raw & 15u);
        if (half_days) {
            parts[part] = parts[part] % 12 + ((read[0][part] & afternoon) != 0 ? 12 : 0);
        }
    }
    struct text why =
        tell(parts, (places[century] != 0 ? parts[century] * 100 : 2000) + parts[year]);
    if (why.length > 0) {
        reply_error(reply, why);
    }
}

// WRITE: sets the clock. The record NOW of the file TIME is given a date and time in
// field 1, written like 2024-03-05 14:07:09. Only the system account may. The
// battery-backed clock is set, in whichever way it keeps its numbers, and the core told.
void do_write(const struct request *request, struct builder *reply) {
    static const uint8_t starts[count] = {17, 14, 11, 8,
                                          5,  2,  0}; // where each part's two digits are
    static const uint8_t most[count] = {59, 59, 23, 31, 12, 99, 99};
    struct text records = request->records;
    struct text record = {};
    uint64_t parts[count];
    set_next(&records, &record);
    struct text given = record_part(record, 1, 0, 0);
    bool good = text_same(request->account, TEXT("SYSTEM")) &&
                text_same(record_part(record, 0, 0, 0), TEXT("NOW")) && given.length == 19;
    for (int part = 0; good && part < count; part++) {
        const uint8_t *digits = given.bytes + starts[part];
        good = digits[0] >= '0' && digits[0] <= '9' && digits[1] >= '0' && digits[1] <= '9';
        parts[part] = (digits[0] - '0') * 10u + (digits[1] - '0');
        good = good && parts[part] <= most[part];
    }
    if (!good || parts[month] == 0 || parts[day] == 0) {
        reply_error(reply, TEXT("The system account sets the clock: the record NOW, to a "
                                "date and time like 2024-03-05 14:07:09."));
        return;
    }
    uint8_t mode = read_register(status_b);
    write_register(status_b, mode | holding);
    for (int part = 0; part < count; part++) {
        uint64_t value = parts[part];
        uint8_t mark = 0;
        if (part == hours && (mode & whole_day) == 0) {
            mark = value >= 12 ? afternoon : 0;
            value = value % 12 == 0 ? 12 : value % 12;
        }
        uint64_t kept = (mode & binary) != 0 ? value : value / 10 << 4 | value % 10;
        if (part != century || places[century] != 0) {
            write_register(places[part], (uint8_t)kept | mark);
        }
    }
    write_register(status_b, mode);
    struct text why = tell(parts, parts[century] * 100 + parts[year]);
    if (why.length > 0) {
        reply_error(reply, why);
    }
}

// READ and SCAN: reply with the record NOW, unless a READ asks only for others.
static void serve(const struct request *request, struct builder *reply) {
    uint8_t bytes[16];
    struct builder ask = {.bytes = bytes, .capacity = sizeof bytes};
    struct text wanted = record_part(request->record, 2, 0, 0);
    struct text why = {};
    bool asked = text_same(record_part(request->record, 0, 0, 0), TEXT("SCAN"));
    for (uint64_t index = 1; record_part(wanted, 0, index, 0).length > 0; index++) {
        asked = asked || text_same(record_part(wanted, 0, index, 0), TEXT("NOW"));
    }
    build_record(&ask, TEXT("TIME"));
    struct text answer = module_call(TEXT("CORE"), built(&ask));
    reply_failed(&answer, &why);
    struct text time = set_find(answer, TEXT("TIME"));
    build_record(reply, TEXT("OK"));
    if (asked) {
        build_record(reply, TEXT("NOW"));
        build_field(reply, record_part(time, 2, 0, 0));
        build_number(reply, field_mark, text_number(record_part(time, 1, 0, 0)) / 100);
    }
}

void do_read(const struct request *request, struct builder *reply) { serve(request, reply); }

void do_scan(const struct request *request, struct builder *reply) { serve(request, reply); }
