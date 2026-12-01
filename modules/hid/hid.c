// The driver for USB keyboards and pointers (spec section 8). A keyboard reports, each
// time anything changes, which keys are held: eight bytes, the first for the
// shift-like keys and the last six a key each. The driver works out which keys went
// down or up and posts a record for each to the display module:
//     KEY, then DOWN or UP, the key's name, and the character it makes, if any.
// A pointer of the simple kind reports its buttons, a bit each, and how far it has
// moved right and down, a signed byte each. The driver posts the display module:
//     POINTER, then how far right, how far down, and the buttons.
#include "declared.h"

// Which character each key makes, without and with shift, for keys 4 to 56 as USB
// numbers them (spec section 7, "Keyboard and mouse input"). The US layout is built
// in. The parameter LAYOUT may name another: a record of the system account's
// KEYBOARDS file, with each key's character as a value of field 1 and, with shift, of
// field 2; a key the record leaves empty keeps what the US layout gives it.
static const char plain[] = "abcdefghijklmnopqrstuvwxyz1234567890\0\0\0\0 -=[]\\\0;'`,./";
static const char shifted[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ!@#$%^&*()\0\0\0\0 _+{}|\0:\"~<>?";
constexpr uint8_t first_character_key = 4;
constexpr uint64_t character_keys = sizeof plain - 1;
static struct {
    uint8_t bytes[4];
    uint64_t length;
} layout[2][character_keys];

static void load_layout(void) {
    uint8_t bytes[64];
    struct builder ask = {.bytes = bytes, .capacity = sizeof bytes};
    struct text why = {};
    struct text record = {};
    for (uint64_t key = 0; key < character_keys; key++) {
        layout[0][key].bytes[0] = (uint8_t)plain[key];
        layout[1][key].bytes[0] = (uint8_t)shifted[key];
        layout[0][key].length = layout[1][key].length = plain[key] != 0 ? 1 : 0;
    }
    build_record(&ask, TEXT("READ"));
    build_field(&ask, TEXT("KEYBOARDS"));
    build_part(&ask, value_mark, TEXT("SYSTEM"));
    build_field(&ask, (struct text){});
    for (uint64_t at = 0; at < parameter_layout.length; at++) {
        // A layout's name is a word, in capitals however the setting was typed.
        uint8_t byte = parameter_layout.bytes[at];
        byte = byte >= 'a' && byte <= 'z' ? byte - 32 : byte;
        build_text(&ask, (struct text){&byte, 1});
    }
    struct text answer = module_call(TEXT("STORAGE"), built(&ask));
    if (reply_failed(&answer, &why) || !set_next(&answer, &record)) {
        return;
    }
    for (uint64_t shift = 0; shift < 2; shift++) {
        for (uint64_t key = 0; key < character_keys; key++) {
            struct text made = record_part(record, 1 + shift, key + 1, 0);
            if (made.length > 0 && made.length <= sizeof layout[0][0].bytes) {
                memcpy(layout[shift][key].bytes, made.bytes, made.length);
                layout[shift][key].length = made.length;
            }
        }
    }
}

// The keys that have names.
constexpr uint8_t super_key = 227; // the left one's number among keys
static const struct {
    uint8_t key;
    struct text name;
} named[] = {
    {40, {(const uint8_t *)"ENTER", 5}},        {41, {(const uint8_t *)"ESCAPE", 6}},
    {42, {(const uint8_t *)"BACKSPACE", 9}},    {43, {(const uint8_t *)"TAB", 3}},
    {44, {(const uint8_t *)"SPACE", 5}},        {59, {(const uint8_t *)"F2", 2}},
    {60, {(const uint8_t *)"F3", 2}},           {74, {(const uint8_t *)"HOME", 4}},
    {75, {(const uint8_t *)"PAGEUP", 6}},       {76, {(const uint8_t *)"DELETE", 6}},
    {77, {(const uint8_t *)"END", 3}},          {78, {(const uint8_t *)"PAGEDOWN", 8}},
    {79, {(const uint8_t *)"RIGHT", 5}},        {80, {(const uint8_t *)"LEFT", 4}},
    {81, {(const uint8_t *)"DOWN", 4}},         {82, {(const uint8_t *)"UP", 2}},
    {super_key, {(const uint8_t *)"SUPER", 5}},
};

constexpr uint64_t report_bytes = 8;
static uint8_t held[report_bytes]; // the keyboard's last report
static uint64_t pointer_slot;      // where on the bus the pointer is; 0 if there is none

// Posts the display module a key going down or up: KEY, then DOWN or UP, the key's
// name, the character it makes, and which of CONTROL, SHIFT and ALT are held, as
// values. With Control or Alt held a key makes no character: it is a command.
static void post_key(uint8_t key, bool down, uint8_t with) {
    static const struct {
        uint8_t bits; // the left one's and the right one's, in a report's first byte
        struct text name;
    } held_names[] = {{0x11, {(const uint8_t *)"CONTROL", 7}},
                      {0x22, {(const uint8_t *)"SHIFT", 5}},
                      {0x44, {(const uint8_t *)"ALT", 3}}};
    uint8_t bytes[96];
    struct builder record = {.bytes = bytes, .capacity = sizeof bytes};
    uint64_t place = key - first_character_key;
    bool shift = (with & 0x22) != 0;
    bool makes = key >= first_character_key && place < character_keys && (with & 0x55) == 0;
    bool placed = key >= first_character_key && place < character_keys;
    struct text character = makes ? (struct text){layout[shift ? 1 : 0][place].bytes,
                                                  layout[shift ? 1 : 0][place].length}
                                  : (struct text){};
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
    } else if (placed && layout[0][place].length > 0) {
        // A key that makes a character is named by it: a letter by its capital, any
        // other by what it makes unshifted.
        bool letter = layout[0][place].length == 1 && layout[0][place].bytes[0] >= 'a' &&
                      layout[0][place].bytes[0] <= 'z';
        uint8_t capital = layout[0][place].bytes[0] & (uint8_t)~0x20;
        build_field(&record, letter
                                 ? (struct text){&capital, 1}
                                 : (struct text){layout[0][place].bytes, layout[0][place].length});
    } else {
        build_field(&record, TEXT("KEY"));
        build_number(&record, 0, key);
    }
    build_field(&record, character);
    build_field(&record, (struct text){});
    for (uint64_t index = 0, count = 0; index < sizeof held_names / sizeof *held_names; index++) {
        if ((with & held_names[index].bits) != 0) {
            build_part(&record, count++ > 0 ? value_mark : 0, held_names[index].name);
        }
    }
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

// DRIVE: takes charge of a keyboard or a pointer. The record sent along is the
// device's; its field 5 holds the slot, the interface, and the address, packet size
// and interval of the endpoint the reports come in at.
void do_drive(const struct request *request, struct builder *reply) {
    uint8_t bytes[128];
    struct builder ask = {.bytes = bytes, .capacity = sizeof bytes};
    struct text records = request->records;
    struct text device = {};
    struct text why = {};
    set_next(&records, &device);
    bool pointer = text_same(record_part(device, 1, 0, 0), TEXT("USB.030102"));
    if (pointer) {
        pointer_slot = text_number(record_part(device, 5, 1, 0));
    } else {
        load_layout();
    }
    // Ask for the simple reports, and for one only when something changes.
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
    build_number(&ask, field_mark, pointer ? 4 : report_bytes);
    struct text answer = module_call(TEXT("USB"), built(&ask));
    if (reply_failed(&answer, &why)) {
        reply_error(reply, why);
    }
}

// Adds a mark and a number that may be below zero.
static void build_signed(struct builder *builder, int64_t number) {
    build_field(builder, number < 0 ? TEXT("-") : (struct text){});
    build_number(builder, 0, (uint64_t)(number < 0 ? -number : number));
}

// A key held down goes down again and again (the parameters REPEATWAIT and REPEATEVERY,
// in hundredths of a second, say after how long and how often; with REPEATEVERY 0 it
// does not): the last key to go down, with the keys held with it, until it comes up or
// another goes down. The core's timer says when.
static uint8_t repeating;
static uint8_t repeating_with;
static bool repeating_begun;

static void repeat(uint8_t key, uint8_t with) {
    uint8_t bytes[32];
    struct builder ask = {.bytes = bytes, .capacity = sizeof bytes};
    repeating = parameter_repeatevery == 0 ? 0 : key;
    repeating_with = with;
    repeating_begun = false;
    build_record(&ask, TEXT("TIMER"));
    build_number(&ask, field_mark, repeating == 0 ? 0 : parameter_repeatwait);
    module_call(TEXT("CORE"), built(&ask));
}

// TIMER: the key held has been held long enough to go down again.
void do_timer(const struct request *request, struct builder *reply) {
    (void)reply;
    if (repeating == 0 || !text_same(request->module, TEXT("CORE"))) {
        return;
    }
    post_key(repeating, true, repeating_with);
    if (!repeating_begun) {
        uint8_t bytes[32];
        struct builder ask = {.bytes = bytes, .capacity = sizeof bytes};
        repeating_begun = true;
        build_record(&ask, TEXT("TIMER"));
        build_number(&ask, field_mark, parameter_repeatevery);
        build_field(&ask, TEXT("EVERY"));
        module_call(TEXT("CORE"), built(&ask));
    }
}

// INPUT: a report from a keyboard or a pointer, posted by the controller's driver.
// Field 1 is the device's slot, and the raw record sent along is the report.
void do_input(const struct request *request, struct builder *reply) {
    struct text records = request->records;
    struct text data = {};
    (void)reply;
    set_next(&records, &data);
    data = record_raw(data);
    if (pointer_slot != 0 && text_number(record_part(request->record, 1, 0, 0)) == pointer_slot) {
        uint8_t bytes[64];
        struct builder moved = {.bytes = bytes, .capacity = sizeof bytes};
        if (data.length >= 3) {
            build_record(&moved, TEXT("POINTER"));
            build_signed(&moved, (int8_t)data.bytes[1]);
            build_signed(&moved, (int8_t)data.bytes[2]);
            build_number(&moved, field_mark, data.bytes[0]);
            // A fourth byte is how far the wheel has turned, away from the user or towards.
            build_signed(&moved, data.length >= 4 ? (int8_t)data.bytes[3] : 0);
            module_post(TEXT("DISPLAY"), built(&moved));
        }
        return;
    }
    if (data.length < report_bytes) {
        return;
    }
    // The key between Control and Alt, either of the two, is told of as a key of its
    // own, SUPER, though a report has it among the keys held with others.
    if (((data.bytes[0] & 0x88) != 0) != ((held[0] & 0x88) != 0)) {
        post_key(super_key, (data.bytes[0] & 0x88) != 0, data.bytes[0]);
    }
    for (uint64_t index = 2; index < report_bytes; index++) {
        if (held[index] > 3 && !among(data.bytes, held[index])) {
            post_key(held[index], false, data.bytes[0]);
            if (held[index] == repeating) {
                repeat(0, 0);
            }
        }
    }
    for (uint64_t index = 2; index < report_bytes; index++) {
        if (data.bytes[index] > 3 && !among(held, data.bytes[index])) {
            post_key(data.bytes[index], true, data.bytes[0]);
            repeat(data.bytes[index], data.bytes[0]);
        }
    }
    memcpy(held, data.bytes, report_bytes);
}

// SETTINGS: the layout may have changed.
void do_settings(const struct request *request, struct builder *reply) {
    (void)request;
    (void)reply;
    load_layout();
}
