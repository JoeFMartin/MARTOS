// The driver for USB keyboards (spec section 8). A keyboard reports, each time
// anything changes, which keys are held: eight bytes, the first for the shift-like
// keys and the last six a key each. The driver works out which keys went down or up
// and posts a record for each to the display module:
//     KEY, then DOWN or UP, the key's name, and the character it makes, if any.
#include "declared.h"

// Which character each key makes, with and without shift, for keys 4 to 56 as USB
// numbers them. This is the US layout; it will be a parameter (spec section 7).
static const char plain[] = "abcdefghijklmnopqrstuvwxyz1234567890\0\0\0\0 -=[]\\\0;'`,./";
static const char shifted[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ!@#$%^&*()\0\0\0\0 _+{}|\0:\"~<>?";
constexpr uint8_t first_character_key = 4;

// The keys that have names.
static const struct {
    uint8_t key;
    struct text name;
} named[] = {
    {40, {(const uint8_t *)"ENTER", 5}},     {41, {(const uint8_t *)"ESCAPE", 6}},
    {42, {(const uint8_t *)"BACKSPACE", 9}}, {43, {(const uint8_t *)"TAB", 3}},
    {44, {(const uint8_t *)"SPACE", 5}},     {74, {(const uint8_t *)"HOME", 4}},
    {75, {(const uint8_t *)"PAGEUP", 6}},    {76, {(const uint8_t *)"DELETE", 6}},
    {77, {(const uint8_t *)"END", 3}},       {78, {(const uint8_t *)"PAGEDOWN", 8}},
    {79, {(const uint8_t *)"RIGHT", 5}},     {80, {(const uint8_t *)"LEFT", 4}},
    {81, {(const uint8_t *)"DOWN", 4}},      {82, {(const uint8_t *)"UP", 2}},
};

constexpr uint64_t report_bytes = 8;
static uint8_t held[report_bytes]; // the last report

static void post_key(uint8_t key, bool down, bool shift) {
    uint8_t bytes[64];
    struct builder record = {.bytes = bytes, .capacity = sizeof bytes};
    uint64_t place = key - first_character_key;
    char character = key >= first_character_key && place < sizeof plain - 1
                         ? (shift ? shifted : plain)[place]
                         : 0;
    struct text name = {};
    for (uint64_t index = 0; index < sizeof named / sizeof *named; index++) {
        if (named[index].key == key) {
            name = named[index].name;
        }
    }
    build_record(&record, TEXT("KEY"));
    build_field(&record, down ? TEXT("DOWN") : TEXT("UP"));
    if (name.length > 0) {
        build_field(&record, name);
    } else if (character != 0) {
        // A key that makes a character is named by it: a letter by its capital, any
        // other by what it makes unshifted.
        build_field(&record,
                    (struct text){(const uint8_t *)(place < 26 ? shifted : plain) + place, 1});
    } else {
        build_field(&record, TEXT("KEY"));
        build_number(&record, 0, key);
    }
    build_field(&record, (struct text){(const uint8_t *)&character, character != 0 ? 1 : 0});
    module_post(TEXT("DISPLAY"), built(&record));
}

static bool among(const uint8_t *report, uint8_t key) {
    for (uint64_t index = 2; index < report_bytes; index++) {
        if (report[index] == key) {
            return true;
        }
    }
    return false;
}

// DRIVE: takes charge of a keyboard. The record sent along is the device's; its field
// 5 holds the slot, the interface, and the address, packet size and interval of the
// endpoint the reports come in at.
void do_drive(const struct request *request, struct builder *reply) {
    uint8_t bytes[128];
    struct builder ask = {.bytes = bytes, .capacity = sizeof bytes};
    struct text records = request->records;
    struct text device = {};
    struct text why = {};
    set_next(&records, &device);
    // Ask for the simple eight-byte reports, and for one only when something changes.
    for (uint64_t setting = 11; setting >= 10; setting--) {
        ask.length = 0;
        build_record(&ask, TEXT("CONTROL"));
        build_field(&ask, record_part(device, 5, 1, 0));
        build_number(&ask, field_mark, 0x21);
        build_number(&ask, field_mark, setting);
        build_number(&ask, field_mark, 0);
        build_field(&ask, record_part(device, 5, 2, 0));
        build_number(&ask, field_mark, 0);
        module_call(TEXT("USB"), built(&ask));
    }
    ask.length = 0;
    build_record(&ask, TEXT("LISTEN"));
    build_field(&ask, record_part(device, 5, 1, 0));
    build_field(&ask, record_part(device, 5, 3, 0));
    build_field(&ask, record_part(device, 5, 4, 0));
    build_field(&ask, record_part(device, 5, 5, 0));
    build_number(&ask, field_mark, report_bytes);
    struct text answer = module_call(TEXT("USB"), built(&ask));
    if (reply_failed(&answer, &why)) {
        reply_error(reply, why);
    }
}

// INPUT: a report from the keyboard, posted by the controller's driver. The raw
// record sent along is the report.
void do_input(const struct request *request, struct builder *reply) {
    struct text records = request->records;
    struct text data = {};
    (void)reply;
    set_next(&records, &data);
    data = record_raw(data);
    if (data.length < report_bytes) {
        return;
    }
    bool shift = (data.bytes[0] & 0x22) != 0;
    for (uint64_t index = 2; index < report_bytes; index++) {
        if (held[index] > 3 && !among(data.bytes, held[index])) {
            post_key(held[index], false, shift);
        }
    }
    for (uint64_t index = 2; index < report_bytes; index++) {
        if (data.bytes[index] > 3 && !among(held, data.bytes[index])) {
            post_key(data.bytes[index], true, shift);
        }
    }
    memcpy(held, data.bytes, report_bytes);
}
