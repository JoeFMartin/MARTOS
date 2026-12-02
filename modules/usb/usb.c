// The general USB layer (spec section 8). It finds the devices on a bus, learns from
// each what it is, and writes a record for each of its interfaces, so that the
// manager can give it to the module that drives that kind. Those modules reach their
// devices through this layer, which passes their requests to the controller's driver.
#include "declared.h"

static const struct text controller = {(const uint8_t *)"XHCI", 4};

static uint8_t ask_bytes[8192];
static struct builder ask = {.bytes = ask_bytes, .capacity = sizeof ask_bytes};

constexpr uint64_t most_slots = 16;
constexpr uint64_t most_ports = 32;
static uint64_t speeds[most_slots + 1];     // 1 full, 2 low, 3 high, 4 super
static uint64_t interfaces[most_slots + 1]; // how many interfaces the device in a slot has
static uint64_t port_slot[most_ports + 1];  // the slot of the device on a port; 0 if none

// Sends the controller's driver the request being written. Returns the reply's
// records, or nothing if it failed.
static bool send(struct text *answer) {
    struct text why = {};
    *answer = module_call(controller, built(&ask));
    return !reply_failed(answer, &why);
}

static void begin(struct text operation, uint64_t first) {
    ask.length = 0;
    build_record(&ask, operation);
    build_number(&ask, field_mark, first);
}

// Carries one control transfer that brings data in, and returns the data.
static struct text control_in(uint64_t slot, uint64_t type, uint64_t request, uint64_t value,
                              uint64_t index, uint64_t length) {
    struct text answer = {};
    begin(TEXT("CONTROL"), slot);
    build_number(&ask, field_mark, type);
    build_number(&ask, field_mark, request);
    build_number(&ask, field_mark, value);
    build_number(&ask, field_mark, index);
    build_number(&ask, field_mark, length);
    return send(&answer) ? record_raw(set_find(answer, TEXT("DATA"))) : (struct text){};
}

static void build_hex(struct builder *builder, uint64_t value, int digits) {
    for (int digit = digits - 1; digit >= 0; digit--) {
        build_text(
            builder,
            (struct text){(const uint8_t *)"0123456789ABCDEF" + (value >> 4 * digit & 15), 1});
    }
}

// Learns what the device in a slot is and writes a record for each interface: its
// kind is USB. and its class, subclass and protocol; what else its driver needs is
// the slot, the interface, and the address, packet size and interval of the endpoint
// its data comes in at at intervals, or of each endpoint that carries data in bulk.
static bool describe(uint64_t slot, struct builder *reply) {
    static uint8_t described[4096];
    enum { get_descriptor = 6, set_configuration = 9, whole = 0x0200, interface = 4, endpoint = 5 };
    struct text heading = control_in(slot, 0x80, get_descriptor, whole, 0, 9);
    if (heading.length < 9) {
        return false;
    }
    uint64_t length = heading.bytes[2] | (uint64_t)heading.bytes[3] << 8;
    uint64_t configuration = heading.bytes[5];
    struct text all =
        control_in(slot, 0x80, get_descriptor, whole, 0, length < sizeof described ? length : 9);
    if (all.length < 9) {
        return false;
    }
    memcpy(described, all.bytes, all.length);
    control_in(slot, 0x00, set_configuration, configuration, 0, 0);
    // The description is a run of pieces, each led by its length and its type. An
    // interface's endpoints follow it.
    bool open = false;
    for (uint64_t at = 0; at + 2 <= all.length && described[at] >= 2; at += described[at]) {
        const uint8_t *piece = described + at;
        if (piece[1] == interface && at + 9 <= all.length) {
            build_record(reply, TEXT("USB."));
            build_number(reply, 0, slot);
            build_text(reply, TEXT("."));
            build_number(reply, 0, piece[2]);
            interfaces[slot] = interfaces[slot] > piece[2] ? interfaces[slot] : piece[2] + 1u;
            build_field(reply, TEXT("USB."));
            build_hex(reply, (uint64_t)piece[5] << 16 | (uint64_t)piece[6] << 8 | piece[7], 6);
            build_text(reply, TEXT("\xfe\xfe\xfe\xfe"));
            build_number(reply, 0, slot);
            build_number(reply, value_mark, piece[2]);
            open = true;
        } else if (piece[1] == endpoint && at + 7 <= all.length && open &&
                   ((piece[3] & 3) == 2 || ((piece[2] & 0x80) != 0 && (piece[3] & 3) == 3))) {
            build_number(reply, value_mark, piece[2]);
            build_number(reply, value_mark, piece[4] | (uint64_t)piece[5] << 8);
            build_number(reply, value_mark, piece[6]);
            open = (piece[3] & 3) == 2; // only the first of those that send at intervals
        }
    }
    return true;
}

// Looks at every port. A device on a port that had none is attached and described: the
// records of its interfaces are added to found. A device that is no longer on its port
// is forgotten: the identifiers of its interfaces are added to gone, as values.
static bool look(struct builder *found, struct builder *gone) {
    uint64_t ports[most_ports];
    uint64_t port_speeds[most_ports];
    bool there[most_ports + 1] = {};
    uint64_t count = 0;
    struct text answer = {};
    struct text port = {};
    begin(TEXT("PORTS"), 0);
    if (!send(&answer)) {
        return false;
    }
    while (count < most_ports && set_next(&answer, &port)) {
        ports[count] = text_number(record_part(port, 1, 0, 0));
        port_speeds[count++] = text_number(record_part(port, 2, 0, 0));
    }
    for (uint64_t index = 0; index < count; index++) {
        if (ports[index] > most_ports) {
            continue;
        }
        there[ports[index]] = true;
        if (port_slot[ports[index]] != 0) {
            continue;
        }
        begin(TEXT("ATTACH"), ports[index]);
        build_number(&ask, field_mark, port_speeds[index]);
        if (!send(&answer)) {
            continue; // a device that will not attach is left alone
        }
        uint64_t slot = text_number(record_part(set_find(answer, TEXT("SLOT")), 1, 0, 0));
        if (slot <= most_slots) {
            speeds[slot] = port_speeds[index];
            interfaces[slot] = 0;
            port_slot[ports[index]] = slot;
            describe(slot, found);
        }
    }
    for (uint64_t at = 1; at <= most_ports; at++) {
        uint64_t slot = port_slot[at];
        for (uint64_t interface = 0; slot != 0 && !there[at] && interface < interfaces[slot];
             interface++) {
            build_part(gone, gone->bytes[gone->length - 1] == field_mark ? 0 : value_mark,
                       TEXT("USB."));
            build_number(gone, 0, slot);
            build_number(gone, '.', interface);
        }
        if (slot != 0 && !there[at]) {
            begin(TEXT("DETACH"), slot);
            send(&answer);
            port_slot[at] = 0;
        }
    }
    return true;
}

// DRIVE: takes charge of a USB bus, which starts afresh. Attaches every device on it
// and replies with the records of their interfaces.
void do_drive(const struct request *request, struct builder *reply) {
    uint8_t none[64];
    struct builder gone = {.bytes = none, .capacity = sizeof none};
    (void)request;
    memset(port_slot, 0, sizeof port_slot);
    build_record(&gone, TEXT("FOUND"));
    build_field(&gone, (struct text){});
    build_record(reply, TEXT("OK"));
    if (!look(reply, &gone)) {
        reply_error(reply, TEXT("The USB controller does not answer."));
    }
}

// CHANGED: what the controller's driver posts when a device has been plugged in or
// pulled out. The manager is told what has gone and what has come (its FOUND).
void do_changed(const struct request *request, struct builder *reply) {
    static uint8_t told_bytes[8192];
    static uint8_t found_bytes[4096];
    struct builder told = {.bytes = told_bytes, .capacity = sizeof told_bytes};
    struct builder found = {.bytes = found_bytes, .capacity = sizeof found_bytes};
    struct text record = {};
    (void)request;
    (void)reply;
    build_record(&told, TEXT("FOUND"));
    build_field(&told, (struct text){});
    uint64_t nothing = told.length;
    if (!look(&found, &told) || (told.length == nothing && found.length == 0)) {
        return;
    }
    for (struct text rest = built(&found); set_next(&rest, &record);) {
        build_record(&told, record);
    }
    module_post(TEXT("MANAGER"), built(&told));
}

// CONTROL, ENDPOINT and TRANSFER: pass a request on to the controller's driver, for a
// module that drives a USB device. The fields and the reply are that driver's.
static void pass(const struct request *request, struct builder *reply) {
    // The request as it arrived, a set of records, goes on unchanged: it starts four
    // bytes before its first record, at that record's length.
    struct text whole = {request->record.bytes - 4,
                         4 + request->record.length + request->records.length};
    struct text answer = module_call(controller, whole);
    struct text all = answer;
    struct text record = {};
    struct text why = {};
    if (reply_failed(&answer, &why)) {
        reply_error(reply, why);
        return;
    }
    while (set_next(&all, &record)) {
        build_record(reply, record);
    }
}

void do_control(const struct request *request, struct builder *reply) { pass(request, reply); }

void do_endpoint(const struct request *request, struct builder *reply) { pass(request, reply); }

void do_transfer(const struct request *request, struct builder *reply) { pass(request, reply); }

// LISTEN: has the data that arrives from a device posted to the calling module, as
// requests INPUT. Field 1 is the slot, field 2 the endpoint's address, field 3 the
// endpoint's packet size, field 4 its interval as the device gave it, and field 5 how
// many bytes to take at a time.
void do_listen(const struct request *request, struct builder *reply) {
    uint64_t slot = text_number(record_part(request->record, 1, 0, 0));
    uint64_t interval = text_number(record_part(request->record, 4, 0, 0));
    struct text answer = {};
    // The controller counts intervals in eighths of a millisecond, as powers of two.
    // A fast device gives its interval that way too, less one; a slower one gives
    // whole milliseconds.
    uint64_t power =
        slot <= most_slots && speeds[slot] >= 3 ? (interval > 0 ? interval - 1 : 0) : 3;
    for (uint64_t milliseconds = interval; power >= 3 && milliseconds > 1 && speeds[slot] < 3;
         milliseconds /= 2) {
        power++;
    }
    begin(TEXT("ENDPOINT"), slot);
    build_field(&ask, record_part(request->record, 2, 0, 0));
    build_field(&ask, record_part(request->record, 3, 0, 0));
    build_number(&ask, field_mark, power);
    if (send(&answer)) {
        begin(TEXT("LISTEN"), slot);
        build_field(&ask, record_part(request->record, 2, 0, 0));
        build_field(&ask, record_part(request->record, 5, 0, 0));
        build_field(&ask, request->module);
        if (send(&answer)) {
            return;
        }
    }
    reply_error(reply, TEXT("The USB device could not be listened to."));
}
