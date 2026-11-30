// The driver of USB storage devices (spec section 11, "USB storage"): sticks and
// drives that speak USB's bulk-only protocol. It offers the device's blocks as the
// disk driver does (SIZE, READ, WRITE), for whatever reads the file system on them.
// A command goes to the device as a wrapper of 31 bytes around a SCSI command; then
// the data goes one way or the other; then the device says in 13 bytes how it went.
// One device is driven at a time: a second one takes the first one's place.
#include "declared.h"

constexpr uint64_t block = 512;
constexpr uint64_t page = 4096; // the most the controller's driver carries at once

static uint64_t slot;   // where on the bus the device is
static uint64_t in;     // the address of the endpoint its data comes in at
static uint64_t out;    // and of the one data goes out at
static uint64_t blocks; // how many blocks it holds
static uint32_t tag;    // a number for each command, which the device says back

static uint8_t ask_bytes[2 * page];
static struct builder ask = {.bytes = ask_bytes, .capacity = sizeof ask_bytes};

static void begin(struct text operation, uint64_t address) {
    ask.length = 0;
    build_record(&ask, operation);
    build_number(&ask, field_mark, slot);
    build_number(&ask, field_mark, address);
}

// Carries bytes to the endpoint data goes out at, or brings some in from the other:
// a page at most. Returns false if the device did not take or give them.
static bool transfer(struct text sent, uint64_t wanted, struct text *got) {
    struct text why = {};
    begin(TEXT("TRANSFER"), sent.length > 0 ? out : in);
    build_number(&ask, field_mark, wanted);
    if (sent.length > 0) {
        build_record(&ask, TEXT("DATA"));
        build_field(&ask, sent);
    }
    struct text answer = module_call(TEXT("USB"), built(&ask));
    if (reply_failed(&answer, &why)) {
        return false;
    }
    *got = record_raw(set_find(answer, TEXT("DATA")));
    return true;
}

// Carries out one SCSI command, with the data it brings in or sends out. Returns
// false if the device says it failed, or says nothing.
static bool command(struct text scsi, bool bring, uint8_t *data, uint64_t length) {
    uint8_t wrapper[31] = {'U', 'S', 'B', 'C'};
    struct text got = {};
    tag++;
    for (uint64_t byte = 0; byte < 4; byte++) {
        wrapper[4 + byte] = (uint8_t)(tag >> 8 * byte);
        wrapper[8 + byte] = (uint8_t)(length >> 8 * byte);
    }
    wrapper[12] = bring ? 0x80 : 0;
    wrapper[14] = (uint8_t)scsi.length;
    memcpy(wrapper + 15, scsi.bytes, scsi.length);
    if (!transfer((struct text){wrapper, sizeof wrapper}, 0, &got)) {
        return false;
    }
    for (uint64_t done = 0; done < length; done += page) {
        uint64_t piece = length - done < page ? length - done : page;
        if (!transfer(bring ? (struct text){} : (struct text){data + done, piece},
                      bring ? piece : 0, &got)) {
            return false;
        }
        if (bring) {
            memcpy(data + done, got.bytes, got.length < piece ? got.length : piece);
        }
    }
    return transfer((struct text){}, 13, &got) && got.length == 13 && got.bytes[12] == 0;
}

// DRIVE: takes charge of a storage device. The record sent along is the device's;
// its field 5 holds the slot, the interface, and for each endpoint its address, its
// packet size and its interval. The reply is the record of the blocks it offers, for
// the module that reads the file system on them.
void do_drive(const struct request *request, struct builder *reply) {
    static const uint8_t ready[6] = {0x00};
    static const uint8_t sense[6] = {0x03, 0, 0, 0, 18};
    static const uint8_t capacity[10] = {0x25};
    uint8_t data[32];
    struct text records = request->records;
    struct text device = {};
    struct text why = {};
    set_next(&records, &device);
    struct text places = record_part(device, 5, 0, 0);
    slot = text_number(record_part(places, 0, 1, 0));
    in = out = blocks = 0;
    for (uint64_t value = 3; record_part(places, 0, value, 0).length > 0; value += 3) {
        uint64_t address = text_number(record_part(places, 0, value, 0));
        begin(TEXT("ENDPOINT"), address);
        build_field(&ask, record_part(places, 0, value + 1, 0));
        build_number(&ask, field_mark, 0);
        build_field(&ask, TEXT("BULK"));
        struct text answer = module_call(TEXT("USB"), built(&ask));
        if (!reply_failed(&answer, &why)) {
            in = (address & 0x80) != 0 ? address : in;
            out = (address & 0x80) == 0 ? address : out;
        }
    }
    // A device just plugged in says it is not ready, a few times, before it is. Asking
    // what was wrong is what lets it move on.
    bool is_ready = false;
    for (int tries = 0; in != 0 && out != 0 && !is_ready && tries < 200; tries++) {
        is_ready = command((struct text){ready, sizeof ready}, false, nullptr, 0);
        if (!is_ready && !command((struct text){sense, sizeof sense}, true, data, 18)) {
            break;
        }
    }
    if (!is_ready || !command((struct text){capacity, sizeof capacity}, true, data, 8) ||
        (data[4] << 24 | data[5] << 16 | data[6] << 8 | data[7]) != (int)block) {
        reply_error(
            reply,
            TEXT("The USB storage device did not get ready, or its blocks are not 512 bytes."));
        return;
    }
    blocks =
        ((uint64_t)data[0] << 24 | (uint64_t)data[1] << 16 | (uint64_t)data[2] << 8 | data[3]) + 1;
    build_record(reply, TEXT("OK"));
    build_record(reply, TEXT("BLOCKS."));
    build_number(reply, 0, slot);
    build_field(reply, TEXT("BLOCKS"));
    build_text(reply, TEXT("\xfe\xfe\xfe\xfe"));
    build_text(reply, module_name);
}

// LOST: the device has been pulled out. Its blocks have gone with it, and the manager
// is told so, for whatever was reading them.
void do_lost(const struct request *request, struct builder *reply) {
    (void)request;
    (void)reply;
    ask.length = 0;
    build_record(&ask, TEXT("FOUND"));
    build_field(&ask, TEXT("BLOCKS."));
    build_number(&ask, 0, slot);
    module_post(TEXT("MANAGER"), built(&ask));
    slot = in = out = blocks = 0;
}

// SIZE: the reply's record SIZE holds the number of blocks and the bytes in each.
void do_size(const struct request *request, struct builder *reply) {
    (void)request;
    build_record(reply, TEXT("OK"));
    build_record(reply, TEXT("SIZE"));
    build_number(reply, field_mark, blocks);
    build_number(reply, field_mark, block);
}

// Carries out READ or WRITE, which are the disk driver's. Field 1 holds, as values,
// the first block of each run of blocks. For READ, field 2 holds the length of each
// run in blocks, and the reply has a raw record DATA for each. For WRITE, a raw
// record with the data of each run comes with the request.
static void runs(const struct request *request, struct builder *reply, bool write) {
    constexpr uint64_t most = 64; // blocks to a command
    static uint8_t reply_bytes[1 << 20];
    static uint8_t data[most * block];
    struct text records = request->records;
    *reply = (struct builder){.bytes = reply_bytes, .capacity = sizeof reply_bytes};
    build_record(reply, TEXT("OK"));
    for (uint64_t run = 1; record_part(request->record, 1, run, 0).length > 0; run++) {
        uint64_t first = text_number(record_part(request->record, 1, run, 0));
        uint64_t count = text_number(record_part(request->record, 2, run, 0));
        struct text sent = {};
        if (write) {
            set_next(&records, &sent);
            sent = record_raw(sent);
            count = sent.length / block;
        } else {
            build_record(reply, TEXT("DATA"));
            build_field(reply, (struct text){});
        }
        for (uint64_t piece; count > 0; count -= piece, first += piece) {
            piece = count < most ? count : most;
            const uint8_t scsi[10] = {write ? 0x2a : 0x28,
                                      0,
                                      (uint8_t)(first >> 24),
                                      (uint8_t)(first >> 16),
                                      (uint8_t)(first >> 8),
                                      (uint8_t)first,
                                      0,
                                      (uint8_t)(piece >> 8),
                                      (uint8_t)piece};
            if (write) {
                memcpy(data, sent.bytes, piece * block);
                sent.bytes += piece * block;
            }
            if (first + piece > blocks ||
                !command((struct text){scsi, sizeof scsi}, !write, data, piece * block)) {
                reply_error(reply,
                            TEXT("The USB storage device could not read or write those blocks."));
                return;
            }
            if (!write) {
                build_text(reply, (struct text){data, piece * block});
            }
        }
    }
    if (reply->full) {
        reply_error(reply, TEXT("That is more than one reply can hold."));
    }
}

void do_read(const struct request *request, struct builder *reply) { runs(request, reply, false); }

void do_write(const struct request *request, struct builder *reply) { runs(request, reply, true); }
