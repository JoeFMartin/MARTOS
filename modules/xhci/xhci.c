// The driver for a USB controller of the xHCI kind (spec section 8). It knows
// nothing of what the devices are: the USB layer asks it to attach a device, to carry
// control transfers, and to listen at an endpoint, whose data it then posts on.
//
// The controller is given work on rings of 16-byte entries ("TRBs") and reports what
// happened on an event ring. Every structure it reads is in memory whose physical
// address this driver knows.
#include "abi.h"
#include "declared.h"

constexpr uint64_t page = 4096;

static uint32_t read32(uint64_t at) { return *(volatile uint32_t *)at; }
static void write32(uint64_t at, uint32_t value) { *(volatile uint32_t *)at = value; }
static void write64(uint64_t at, uint64_t value) {
    write32(at, (uint32_t)value);
    write32(at + 4, (uint32_t)(value >> 32));
}

// The device's memory as the core granted it: its page of PCI bus registers, then the
// controller's registers, which come in four groups.
static uint64_t bus_registers;
static uint64_t capabilities;
static uint64_t operational;
static uint64_t runtime;
static uint64_t doorbells;
static uint64_t context_bytes; // 32 or 64, as the controller says
enum {
    command = 0x00,
    status = 0x04,
    command_ring = 0x18,
    contexts_base = 0x30,
    configure = 0x38,
    port_base = 0x400,  // each port has 16 bytes from here
    interrupter = 0x20, // in the runtime group
};

// Memory the controller reads and writes, taken from the core once, a page at a time.
enum { pool_pages = 160 };
static uint64_t pool_at;
static uint64_t pool_physical[pool_pages];
static uint64_t pool_used;

static void *page_new(uint64_t *physical) {
    if (pool_used == pool_pages) {
        return nullptr;
    }
    *physical = pool_physical[pool_used];
    return (void *)(pool_at + pool_used++ * page);
}

// A ring the controller takes work from. Its last entry links back to its first. The
// cycle bit of an entry says whether it is new: it flips on each lap.
constexpr uint32_t ring_entries = 256;
struct ring {
    uint32_t *entries;
    uint64_t physical;
    uint32_t next;
    uint32_t cycle;
};
enum {
    kind_normal = 1,
    kind_setup = 2,
    kind_data = 3,
    kind_status = 4,
    kind_link = 6,
    kind_enable_slot = 9,
    kind_disable_slot = 10,
    kind_address = 11,
    kind_configure = 12,
    kind_transfer_event = 32,
    kind_command_event = 33,
    kind_port_event = 34,
};
constexpr uint32_t report = 1 << 5; // raise an event when this entry is done

// Makes a ring ready: empty, in a page of its own, which it keeps if it has one.
static bool ring_new(struct ring *ring) {
    ring->entries = ring->entries != nullptr ? ring->entries : page_new(&ring->physical);
    ring->next = 0;
    ring->cycle = 1;
    if (ring->entries == nullptr) {
        return false;
    }
    memset(ring->entries, 0, page);
    uint32_t *link = ring->entries + 4 * (ring_entries - 1);
    link[0] = (uint32_t)ring->physical;
    link[1] = (uint32_t)(ring->physical >> 32);
    link[3] = kind_link << 10 | 1 << 1; // bit 1: flip the cycle here
    return true;
}

static void ring_put(struct ring *ring, uint64_t parameter, uint32_t length, uint32_t control) {
    uint32_t *entry = ring->entries + 4 * ring->next;
    entry[0] = (uint32_t)parameter;
    entry[1] = (uint32_t)(parameter >> 32);
    entry[2] = length;
    entry[3] = control | ring->cycle;
    if (++ring->next == ring_entries - 1) {
        uint32_t *link = ring->entries + 4 * (ring_entries - 1);
        link[3] = (link[3] & ~1u) | ring->cycle;
        ring->cycle ^= 1;
        ring->next = 0;
    }
}

// A device on the controller: a slot. Each has an input context, through which this
// driver describes it, a ring for control transfers and a page for their data, and
// for each endpoint listened at a ring, a page of data and who to post the data to.
constexpr uint64_t most_slots = 16;
constexpr uint64_t most_endpoints = 32;
struct slot {
    bool attached;   // a device is in it; its pages are kept for the next one when not
    uint8_t *output; // the controller's own description of the device
    uint64_t output_physical;
    uint32_t *input;
    uint64_t input_physical;
    struct ring control;
    uint8_t *data;
    uint64_t data_physical;
    struct listening {
        struct ring ring;
        bool ready; // the controller has been told of it
        uint8_t *data;
        uint64_t data_physical;
        uint32_t length;
        uint8_t listener[32];
        uint64_t listener_length;
    } endpoints[most_endpoints];
};
static struct slot slots[most_slots + 1];
static uint64_t *slot_contexts; // where the controller keeps each slot's own context
static struct ring commands;

// The module that drives the bus this controller offers: it is told when a device is
// plugged in or pulled out (the request CHANGED, posted).
static uint8_t bus[32];
static uint64_t bus_length;

// The event ring, and what the last command and the last control transfer came to.
static uint32_t *events;
static uint64_t events_physical;
static uint32_t event_next;
static uint32_t event_cycle = 1;
struct outcome {
    bool done;
    uint32_t code; // 1 is success, and 13 that less data came than there was room for
    uint32_t slot;
    uint32_t left; // how much of the data asked for did not come
};
static struct outcome command_outcome;
static struct outcome transfer_outcome;

// Asks for the next data at an endpoint being listened at.
static void listen_again(uint32_t slot, uint32_t endpoint) {
    struct listening *listening = &slots[slot].endpoints[endpoint];
    ring_put(&listening->ring, listening->data_physical, listening->length,
             kind_normal << 10 | report | 1 << 2);
    write32(doorbells + 4 * slot, endpoint);
}

// Takes every new event off the event ring. Data from an endpoint being listened at
// is posted to its listener: the request INPUT, with the slot and the endpoint's
// number in fields 1 and 2, and the data in a raw record after it.
static void take_events(void) {
    static uint8_t bytes[page];
    while ((events[4 * event_next + 3] & 1) == event_cycle) {
        const uint32_t *event = events + 4 * event_next;
        uint32_t kind = event[3] >> 10 & 63;
        struct outcome outcome = {.done = true,
                                  .code = event[2] >> 24,
                                  .slot = event[3] >> 24,
                                  .left = event[2] & 0xffffff};
        uint32_t endpoint = event[3] >> 16 & 31;
        if (kind == kind_command_event) {
            command_outcome = outcome;
        } else if (kind == kind_port_event) {
            uint8_t told[16];
            struct builder changed = {.bytes = told, .capacity = sizeof told};
            build_record(&changed, TEXT("CHANGED"));
            module_post((struct text){bus, bus_length}, built(&changed));
        } else if (kind == kind_transfer_event &&
                   (endpoint == 1 || outcome.slot > most_slots ||
                    slots[outcome.slot].endpoints[endpoint].listener_length == 0)) {
            transfer_outcome = outcome; // a transfer this driver is waiting for
        } else if (kind == kind_transfer_event) {
            struct listening *listening = &slots[outcome.slot].endpoints[endpoint];
            struct builder input = {.bytes = bytes, .capacity = sizeof bytes};
            build_record(&input, TEXT("INPUT"));
            build_number(&input, field_mark, outcome.slot);
            build_number(&input, field_mark, endpoint);
            build_record(&input, TEXT("DATA"));
            build_field(&input, (struct text){listening->data, listening->length - outcome.left});
            module_post((struct text){listening->listener, listening->listener_length},
                        built(&input));
            listen_again(outcome.slot, endpoint);
        }
        if (++event_next == ring_entries) {
            event_next = 0;
            event_cycle ^= 1;
        }
    }
    // Tell the controller how far the ring has been read, and that its signal was seen.
    write64(runtime + interrupter + 0x18, (events_physical + 16 * event_next) | 1 << 3);
    write32(runtime + interrupter, 3);
    write32(operational + status, 1 << 3);
}

static bool wait_for(const struct outcome *outcome) {
    for (;;) {
        take_events();
        if (outcome->done) {
            return outcome->code == 1;
        }
        module_wait();
    }
}

static bool send_command(uint64_t parameter, uint32_t control) {
    command_outcome.done = false;
    ring_put(&commands, parameter, 0, control);
    write32(doorbells, 0);
    return wait_for(&command_outcome);
}

// Asks the core for the memory pool. Its reply says where each page physically is.
static bool take_pool(void) {
    uint8_t bytes[64];
    struct builder ask = {.bytes = bytes, .capacity = sizeof bytes};
    struct text why = {};
    build_record(&ask, TEXT("MEMORY"));
    build_number(&ask, field_mark, pool_pages * page);
    struct text answer = module_call(TEXT("CORE"), built(&ask));
    if (reply_failed(&answer, &why)) {
        return false;
    }
    struct text at = set_find(answer, TEXT("AT"));
    pool_at = text_number(record_part(at, 1, 0, 0));
    for (uint64_t index = 0; index < pool_pages; index++) {
        pool_physical[index] = text_number(record_part(at, 2, index + 1, 0));
    }
    return pool_physical[pool_pages - 1] != 0;
}

// Has the device signal by message (MSI-X): the bus registers hold a chain of
// capabilities, and this one names a table in the controller's registers whose first
// entry is the signal for everything.
static bool route_signal(uint64_t address, uint64_t data) {
    constexpr uint32_t message_signals = 0x11;
    uint64_t at = read32(bus_registers + 0x34) & 0xfc;
    while (at != 0 && (read32(bus_registers + at) & 0xff) != message_signals) {
        at = read32(bus_registers + at) >> 8 & 0xfc;
    }
    uint32_t table = at == 0 ? 1 : read32(bus_registers + at + 4);
    if ((table & 7) != 0) {
        return false; // no such capability, or its table is not in the first stretch
    }
    write64(capabilities + table, address);
    write32(capabilities + table + 8, (uint32_t)data);
    write32(capabilities + table + 12, 0);
    write32(bus_registers + at, read32(bus_registers + at) | 1u << 31);
    write32(bus_registers + 4, read32(bus_registers + 4) | 0x406);
    return true;
}

// DRIVE: takes charge of the controller. Fields 1 to 3 are where its memory is and
// the address and data that make its signal. The reply is the record of the USB bus
// it offers, for the USB layer to drive.
void do_drive(const struct request *request, struct builder *reply) {
    uint64_t physical = 0;
    bus_registers = text_number(record_part(request->record, 1, 0, 0));
    capabilities = bus_registers + page;
    operational = capabilities + (read32(capabilities) & 0xff);
    doorbells = capabilities + (read32(capabilities + 0x14) & ~3u);
    runtime = capabilities + (read32(capabilities + 0x18) & ~31u);
    context_bytes = read32(capabilities + 0x10) & 4 ? 64 : 32;
    if ((pool_at == 0 && !take_pool()) ||
        !route_signal(text_number(record_part(request->record, 2, 0, 0)),
                      text_number(record_part(request->record, 3, 0, 0)))) {
        reply_error(reply, TEXT("The USB controller could not be set up."));
        return;
    }
    // Stop the controller, reset it, and wait until it is ready again.
    write32(operational + command, read32(operational + command) & ~1u);
    while ((read32(operational + status) & 1) == 0) {
    }
    write32(operational + command, 2);
    while ((read32(operational + command) & 2) != 0 ||
           (read32(operational + status) & 1 << 11) != 0) {
    }
    // Told to drive a second time (the controller was found again), this driver starts
    // afresh as the controller has: it forgets every device, and uses its pool again.
    memset((void *)pool_at, 0, pool_pages * page);
    memset(slots, 0, sizeof slots);
    pool_used = 0;
    event_next = 0;
    event_cycle = 1;
    // Give it the table of slot contexts, any scratch pages it asks for, the command
    // ring and the event ring.
    uint32_t wants = read32(capabilities + 0x08);
    uint64_t scratch_pages = (wants >> 21 & 0x1f) << 5 | (wants >> 27 & 0x1f);
    slot_contexts = page_new(&physical);
    write32(operational + configure, most_slots);
    write64(operational + contexts_base, physical);
    if (scratch_pages > 0) {
        uint64_t *scratch = page_new(&slot_contexts[0]);
        for (uint64_t index = 0; index < scratch_pages; index++) {
            page_new(&scratch[index]);
        }
    }
    ring_new(&commands);
    write64(operational + command_ring, commands.physical | 1);
    events = page_new(&events_physical);
    uint32_t *segments = page_new(&physical);
    if (events == nullptr || segments == nullptr) {
        reply_error(reply, TEXT("The USB controller needs more memory than was set aside."));
        return;
    }
    segments[0] = (uint32_t)events_physical;
    segments[1] = (uint32_t)(events_physical >> 32);
    segments[2] = ring_entries;
    write32(runtime + interrupter + 0x08, 1);
    write64(runtime + interrupter + 0x18, events_physical);
    write64(runtime + interrupter + 0x10, physical);
    write32(runtime + interrupter, 2);
    write32(operational + command, 1 | 1 << 2); // run, with signals on
    while ((read32(operational + status) & 1) != 0) {
    }
    build_record(reply, TEXT("OK"));
    build_record(reply, TEXT("USBBUS.0"));
    build_field(reply, TEXT("USBBUS"));
}

// PORTS: replies with a record PORT for each port that has a device: the port's number
// and the device's speed. A device on a port not yet switched on is reset first.
void do_ports(const struct request *request, struct builder *reply) {
    constexpr uint32_t powered = 1 << 9;
    constexpr uint32_t changes = 0x7f << 17;
    uint32_t ports = read32(capabilities + 0x04) >> 24;
    bus_length = request->module.length <= sizeof bus ? request->module.length : 0;
    memcpy(bus, request->module.bytes, bus_length);
    build_record(reply, TEXT("OK"));
    for (uint32_t port = 1; port <= ports; port++) {
        uint64_t at = operational + port_base + 16 * (port - 1);
        if ((read32(at) & 1) == 0) {
            write32(at, powered | changes); // seen: the port will say when it changes again
            continue;
        }
        if ((read32(at) & 2) == 0) {
            // Writing a one to bit 1 would switch the port off, so only the power bit is kept.
            write32(at, powered | 1 << 4);
            while ((read32(at) & 1 << 21) == 0) {
            }
        }
        write32(at, powered | changes);
        build_record(reply, TEXT("PORT"));
        build_number(reply, field_mark, port);
        build_number(reply, field_mark, read32(at) >> 10 & 15);
    }
}

static uint32_t *context(struct slot *slot, uint64_t index) {
    return slot->input + index * context_bytes / 4;
}

// ATTACH: makes the device on the port in field 1, of the speed in field 2, ready for
// control transfers. The reply's record SLOT holds the number it is known by from then on.
void do_attach(const struct request *request, struct builder *reply) {
    uint32_t port = (uint32_t)text_number(record_part(request->record, 1, 0, 0));
    uint32_t speed = (uint32_t)text_number(record_part(request->record, 2, 0, 0));
    uint32_t packet = speed == 4 ? 512 : speed == 3 ? 64 : 8; // the most a control packet holds
    if (!send_command(0, kind_enable_slot << 10) || command_outcome.slot > most_slots) {
        reply_error(reply, TEXT("The USB controller has no room for another device."));
        return;
    }
    uint32_t number = command_outcome.slot;
    struct slot *slot = &slots[number];
    // A slot whose number an earlier device had uses that device's pages again.
    slot->input = slot->input != nullptr ? slot->input : page_new(&slot->input_physical);
    slot->data = slot->data != nullptr ? slot->data : page_new(&slot->data_physical);
    slot->output = slot->output != nullptr ? slot->output : page_new(&slot->output_physical);
    if (slot->output == nullptr || !ring_new(&slot->control)) {
        reply_error(reply, TEXT("The USB controller needs more memory than was set aside."));
        return;
    }
    memset(slot->input, 0, page);
    memset(slot->output, 0, page);
    slot_contexts[number] = slot->output_physical;
    slot->attached = true;
    context(slot, 0)[1] = 3;                     // the slot and its control endpoint are described
    context(slot, 1)[0] = speed << 20 | 1 << 27; // one endpoint so far
    context(slot, 1)[1] = port << 16;
    context(slot, 2)[1] = 3 << 1 | 4 << 3 | packet << 16; // a control endpoint, three tries
    context(slot, 2)[2] = (uint32_t)slot->control.physical | 1;
    context(slot, 2)[3] = (uint32_t)(slot->control.physical >> 32);
    context(slot, 2)[4] = 8;
    if (!send_command(slot->input_physical, kind_address << 10 | number << 24)) {
        reply_error(reply, TEXT("The USB device did not take an address."));
        return;
    }
    build_record(reply, TEXT("OK"));
    build_record(reply, TEXT("SLOT"));
    build_number(reply, field_mark, number);
}

// DETACH: forgets the device in the slot of field 1, which has been pulled out.
void do_detach(const struct request *request, struct builder *reply) {
    uint64_t number = text_number(record_part(request->record, 1, 0, 0));
    struct slot *slot = &slots[number <= most_slots ? number : 0];
    (void)reply;
    if (number == 0 || number > most_slots || !slot->attached) {
        return;
    }
    send_command(0, kind_disable_slot << 10 | (uint32_t)number << 24);
    slot->attached = false;
    slot_contexts[number] = 0;
    for (uint64_t endpoint = 0; endpoint < most_endpoints; endpoint++) {
        slot->endpoints[endpoint].ready = false;
        slot->endpoints[endpoint].listener_length = 0;
    }
}

// CONTROL: carries one control transfer to the device in the slot of field 1. Fields
// 2 to 6 are the request as USB defines it: its type, the request, its value, its
// index and the length of data. Data going out comes in a raw record with the
// request; data coming in is the raw record DATA of the reply.
void do_control(const struct request *request, struct builder *reply) {
    uint64_t number = text_number(record_part(request->record, 1, 0, 0));
    uint64_t type = text_number(record_part(request->record, 2, 0, 0));
    uint64_t length = text_number(record_part(request->record, 6, 0, 0));
    struct text records = request->records;
    struct text out = {};
    struct slot *slot = &slots[number <= most_slots ? number : 0];
    bool in = (type & 0x80) != 0;
    if (number == 0 || number > most_slots || !slot->attached || length > page) {
        reply_error(reply, TEXT("There is no such USB device, or that is too much data."));
        return;
    }
    if (!in && set_next(&records, &out)) {
        out = record_raw(out);
        memcpy(slot->data, out.bytes, out.length < length ? out.length : length);
    }
    uint64_t setup = type | text_number(record_part(request->record, 3, 0, 0)) << 8 |
                     text_number(record_part(request->record, 4, 0, 0)) << 16 |
                     text_number(record_part(request->record, 5, 0, 0)) << 32 | length << 48;
    transfer_outcome.done = false;
    ring_put(&slot->control, setup, 8,
             kind_setup << 10 | 1 << 6 |
                 (length == 0 ? 0
                  : in        ? 3u << 16
                              : 2u << 16));
    if (length > 0) {
        ring_put(&slot->control, slot->data_physical, (uint32_t)length,
                 kind_data << 10 | (in ? 1 << 16 : 0));
    }
    ring_put(&slot->control, 0, 0, kind_status << 10 | report | (in && length > 0 ? 0 : 1 << 16));
    write32(doorbells + 4 * number, 1);
    if (!wait_for(&transfer_outcome)) {
        reply_error(reply, TEXT("The USB device refused the request."));
        return;
    }
    build_record(reply, TEXT("OK"));
    build_record(reply, TEXT("DATA"));
    build_field(reply, (struct text){slot->data, in ? length : 0});
}

// ENDPOINT: sets up an endpoint. Field 1 is the slot, field 2 the endpoint's address
// and field 3 the most one packet holds. It is one that sends data in at intervals,
// field 4 the interval as a power of two of eighths of a millisecond; or, if field 5
// is BULK, one that carries data in bulk when asked (TRANSFER), in or out as its
// address says.
void do_endpoint(const struct request *request, struct builder *reply) {
    uint64_t number = text_number(record_part(request->record, 1, 0, 0));
    uint32_t address = (uint32_t)text_number(record_part(request->record, 2, 0, 0));
    uint32_t packet = (uint32_t)text_number(record_part(request->record, 3, 0, 0));
    uint32_t interval = (uint32_t)text_number(record_part(request->record, 4, 0, 0));
    uint32_t endpoint = 2 * (address & 15) + (address >> 7);
    bool bulk = text_same(record_part(request->record, 5, 0, 0), TEXT("BULK"));
    uint32_t kind = !bulk ? 7 : address >> 7 != 0 ? 6 : 2;
    struct slot *slot = &slots[number <= most_slots ? number : 0];
    if (number == 0 || number > most_slots || !slot->attached || endpoint < 2) {
        reply_error(reply, TEXT("There is no such USB device or endpoint."));
        return;
    }
    struct listening *listening = &slot->endpoints[endpoint];
    if (listening->ready) {
        return; // set up already: a new version of the device's driver is asking again
    }
    listening->data =
        listening->data != nullptr ? listening->data : page_new(&listening->data_physical);
    if (listening->data == nullptr || !ring_new(&listening->ring)) {
        reply_error(reply, TEXT("The USB controller needs more memory than was set aside."));
        return;
    }
    context(slot, 0)[1] = 1 | 1u << endpoint;
    if (context(slot, 1)[0] >> 27 < endpoint) {
        context(slot, 1)[0] = (context(slot, 1)[0] & 0x07ffffff) | endpoint << 27;
    }
    uint32_t *described = context(slot, endpoint + 1);
    described[0] = bulk ? 0 : interval << 16;
    described[1] = 3 << 1 | kind << 3 | packet << 16; // three tries, and which kind it is
    described[2] = (uint32_t)listening->ring.physical | 1;
    described[3] = (uint32_t)(listening->ring.physical >> 32);
    described[4] = packet << 16 | packet;
    listening->ready =
        send_command(slot->input_physical, kind_configure << 10 | (uint32_t)number << 24);
    if (!listening->ready) {
        reply_error(reply, TEXT("The USB controller refused the endpoint."));
    }
}

// TRANSFER: carries data in bulk to or from the endpoint whose address is field 2, of
// the device in the slot of field 1: a page at most. Data going out comes in a raw
// record with the request. Field 3 is how much to bring in; what came is the raw
// record DATA of the reply.
void do_transfer(const struct request *request, struct builder *reply) {
    uint64_t number = text_number(record_part(request->record, 1, 0, 0));
    uint32_t address = (uint32_t)text_number(record_part(request->record, 2, 0, 0));
    uint64_t length = text_number(record_part(request->record, 3, 0, 0));
    uint32_t endpoint = 2 * (address & 15) + (address >> 7);
    bool in = address >> 7 != 0;
    struct text records = request->records;
    struct text out = {};
    struct slot *slot = &slots[number <= most_slots ? number : 0];
    struct listening *bulk = &slot->endpoints[endpoint];
    if (!in && set_next(&records, &out)) {
        out = record_raw(out);
        length = out.length;
    }
    if (number == 0 || number > most_slots || !bulk->ready || bulk->listener_length > 0 ||
        length > page) {
        reply_error(reply, TEXT("There is no such USB endpoint, or that is too much data."));
        return;
    }
    memcpy(bulk->data, out.bytes, in ? 0 : length);
    transfer_outcome.done = false;
    ring_put(&bulk->ring, bulk->data_physical, (uint32_t)length,
             kind_normal << 10 | report | (in ? 1 << 2 : 0));
    write32(doorbells + 4 * number, endpoint);
    wait_for(&transfer_outcome);
    if (transfer_outcome.code != 1 && transfer_outcome.code != 13) {
        reply_error(reply, TEXT("The USB device did not carry the data."));
        return;
    }
    build_record(reply, TEXT("OK"));
    build_record(reply, TEXT("DATA"));
    build_field(reply, (struct text){bulk->data, in ? length - transfer_outcome.left : 0});
}

// LISTEN: from now on, posts the data that arrives at an endpoint to the module named
// in field 4. Field 1 is the slot, field 2 the endpoint's address and field 3 how
// many bytes to take at a time.
void do_listen(const struct request *request, struct builder *reply) {
    uint64_t number = text_number(record_part(request->record, 1, 0, 0));
    uint32_t address = (uint32_t)text_number(record_part(request->record, 2, 0, 0));
    uint32_t endpoint = 2 * (address & 15) + (address >> 7);
    struct text listener = record_part(request->record, 4, 0, 0);
    struct slot *slot = &slots[number <= most_slots ? number : 0];
    struct listening *listening = &slot->endpoints[endpoint];
    if (number == 0 || number > most_slots || !listening->ready ||
        listener.length > sizeof listening->listener) {
        reply_error(reply, TEXT("That endpoint has not been set up."));
        return;
    }
    bool asked = listening->listener_length > 0; // the next data has been asked for already
    listening->length = (uint32_t)text_number(record_part(request->record, 3, 0, 0));
    listening->listener_length = listener.length;
    memcpy(listening->listener, listener.bytes, listener.length);
    if (!asked) {
        listen_again((uint32_t)number, endpoint);
    }
}

// SIGNAL: the core's request when the controller signals while this driver is idle.
void do_signal(const struct request *request, struct builder *reply) {
    (void)request;
    (void)reply;
    take_events();
}
