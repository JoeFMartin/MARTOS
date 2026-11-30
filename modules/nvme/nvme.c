// The NVMe disk driver (spec section 8). One command is in flight at a time: the
// driver hands it to the controller and waits for the controller's signal.
#include "abi.h"
#include "declared.h"

constexpr uint64_t page = 4096;

static uint32_t read32(uint64_t at) { return *(volatile uint32_t *)at; }
static void write32(uint64_t at, uint32_t value) { *(volatile uint32_t *)at = value; }
static void write64(uint64_t at, uint64_t value) {
    write32(at, (uint32_t)value);
    write32(at + 4, (uint32_t)(value >> 32));
}

// The device's memory as the core granted it: its page of PCI bus registers, then
// the controller's own registers.
static uint64_t bus_registers;
static uint64_t registers;
enum {
    capabilities = 0x00,
    configuration = 0x14,
    status = 0x1c,
    admin_sizes = 0x24,
    admin_submissions = 0x28,
    admin_completions = 0x30,
    doorbells = 0x1000,
};

// Memory the controller itself reads and writes, so it is told each page's physical
// address: two pages for each of the two queues, one for lists, and the rest for data.
enum { list_page = 4, data_page = 5, shared_pages = 5 + 64 };
static uint64_t shared_at;
static uint8_t *shared;
static uint64_t physical[shared_pages];
constexpr uint64_t data_bytes = (shared_pages - data_page) * page;

// A queue is a page of 64-byte commands and a page of 16-byte completions. The
// controller marks each completion it writes with a phase bit that flips on every lap.
constexpr uint32_t depth = 64;
struct queue {
    uint32_t number; // 0 is the admin queue, 1 the queue for reads and writes
    uint32_t tail;   // where the next command goes
    uint32_t head;   // where the next completion will appear
    uint32_t phase;
};
static struct queue admin = {.number = 0, .phase = 1};
static struct queue transfers = {.number = 1, .phase = 1};
static uint32_t doorbell_bytes;

static uint64_t block_count;
static uint64_t block_bytes;

// Hands the controller one command and waits until it is done. A command is sixteen
// 32-bit words. Returns whether the controller said it succeeded.
static bool command(struct queue *queue, const uint32_t words[16]) {
    uint8_t *commands = shared + 2 * queue->number * page;
    const volatile uint32_t *done =
        (const volatile uint32_t *)(shared_at + (2 * queue->number + 1) * page) + 4 * queue->head;
    memcpy(commands + 64 * queue->tail, words, 64);
    queue->tail = (queue->tail + 1) % depth;
    write32(registers + doorbells + 2 * queue->number * doorbell_bytes, queue->tail);
    while ((done[3] >> 16 & 1) != queue->phase) {
        module_wait();
    }
    queue->head = (queue->head + 1) % depth;
    queue->phase ^= queue->head == 0 ? 1 : 0;
    write32(registers + doorbells + (2 * queue->number + 1) * doorbell_bytes, queue->head);
    return done[3] >> 17 == 0;
}

// Reads or writes whole blocks through the data pages. The command names the first
// data page, and either the second or a list of all the others.
static bool transfer(uint32_t operation, uint64_t first_block, uint64_t blocks) {
    uint64_t pages = (blocks * block_bytes + page - 1) / page;
    memcpy(shared + list_page * page, &physical[data_page + 1], (pages - 1) * sizeof *physical);
    uint64_t second = pages <= 1 ? 0 : pages == 2 ? physical[data_page + 1] : physical[list_page];
    const uint32_t words[16] = {
        [0] = operation,
        [1] = 1, // the disk's first namespace
        [6] = (uint32_t)physical[data_page],
        [7] = (uint32_t)(physical[data_page] >> 32),
        [8] = (uint32_t)second,
        [9] = (uint32_t)(second >> 32),
        [10] = (uint32_t)first_block,
        [11] = (uint32_t)(first_block >> 32),
        [12] = (uint32_t)(blocks - 1),
    };
    return command(&transfers, words);
}

// Asks the core for the shared memory. Its reply says where each page physically is.
static bool take_shared_memory(void) {
    uint8_t bytes[64];
    struct builder ask = {.bytes = bytes, .capacity = sizeof bytes};
    build_record(&ask, TEXT("MEMORY"));
    build_number(&ask, field_mark, shared_pages * page);
    struct text answer = module_call(TEXT("CORE"), built(&ask));
    struct text why = {};
    if (reply_failed(&answer, &why)) {
        return false;
    }
    struct text at = set_find(answer, TEXT("AT"));
    shared_at = text_number(record_part(at, 1, 0, 0));
    shared = (uint8_t *)shared_at;
    for (uint64_t index = 0; index < shared_pages; index++) {
        physical[index] = text_number(record_part(at, 2, index + 1, 0));
    }
    return true;
}

// Has the device signal by message (MSI-X), which every NVMe controller offers. The
// bus registers hold a chain of capabilities; this one names a table in the
// controller's registers, whose first entry is the signal for everything.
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
    write64(registers + table, address);
    write32(registers + table + 8, (uint32_t)data);
    write32(registers + table + 12, 0);                                 // not masked
    write32(bus_registers + at, read32(bus_registers + at) | 1u << 31); // switched on
    // Let the device use memory and start transfers itself, and turn off its old-style signal.
    write32(bus_registers + 4, read32(bus_registers + 4) | 0x406);
    return true;
}

// DRIVE: takes charge of the controller. Fields 1 to 3 are where its memory is and
// the address and data that make its signal.
void do_drive(const struct request *request, struct builder *reply) {
    bus_registers = text_number(record_part(request->record, 1, 0, 0));
    registers = bus_registers + page;
    if (!take_shared_memory() ||
        !route_signal(text_number(record_part(request->record, 2, 0, 0)),
                      text_number(record_part(request->record, 3, 0, 0)))) {
        reply_error(reply, TEXT("The disk controller could not be set up."));
        return;
    }
    // Switch the controller off, tell it where the admin queue is, switch it on.
    doorbell_bytes = 4u << (read32(registers + capabilities + 4) & 0xf);
    write32(registers + configuration, 0);
    while ((read32(registers + status) & 1) != 0) {
    }
    write32(registers + admin_sizes, (depth - 1) << 16 | (depth - 1));
    write64(registers + admin_submissions, physical[0]);
    write64(registers + admin_completions, physical[1]);
    write32(registers + configuration, 1 | 6 << 16 | 4 << 20); // entries of 64 and 16 bytes
    while ((read32(registers + status) & 1) == 0) {
    }
    // Ask what the first namespace is: its size in blocks, and from its current
    // format, the size of a block. Then make the queue for reads and writes.
    const uint32_t identify[16] = {[0] = 0x06,
                                   [1] = 1,
                                   [6] = (uint32_t)physical[list_page],
                                   [7] = (uint32_t)(physical[list_page] >> 32)};
    const uint32_t make_completions[16] = {[0] = 0x05,
                                           [6] = (uint32_t)physical[3],
                                           [7] = (uint32_t)(physical[3] >> 32),
                                           [10] = (depth - 1) << 16 | 1,
                                           [11] = 3}; // one stretch of memory, signals on
    const uint32_t make_submissions[16] = {[0] = 0x01,
                                           [6] = (uint32_t)physical[2],
                                           [7] = (uint32_t)(physical[2] >> 32),
                                           [10] = (depth - 1) << 16 | 1,
                                           [11] = 1 << 16 | 1}; // completions go to queue 1
    if (!command(&admin, identify)) {
        reply_error(reply, TEXT("The disk did not describe itself."));
        return;
    }
    const uint8_t *described = shared + list_page * page;
    memcpy(&block_count, described, sizeof block_count);
    block_bytes = 1ull << described[128 + 4 * (described[26] & 0xf) + 2];
    if (!command(&admin, make_completions) || !command(&admin, make_submissions)) {
        reply_error(reply, TEXT("The disk controller refused a queue."));
    }
}

// SIZE: the reply's record SIZE holds the number of blocks and the bytes in each.
void do_size(const struct request *request, struct builder *reply) {
    (void)request;
    build_record(reply, TEXT("OK"));
    build_record(reply, TEXT("SIZE"));
    build_number(reply, field_mark, block_count);
    build_number(reply, field_mark, block_bytes);
}

// PARTITION: finds a part of the disk by its type, the 16 bytes in field 1. The
// disk's partition table (GPT) is in block 1; each of its entries gives a type and,
// at bytes 32 and 40, the partition's first and last block. The reply's record
// PARTITION holds the first block and how many blocks there are.
void do_partition(const struct request *request, struct builder *reply) {
    const uint8_t *data = shared + data_page * page;
    struct text type = record_part(request->record, 1, 0, 0);
    uint64_t entries_at = 0;
    uint64_t entry_count = 0;
    uint64_t entry_bytes = 0;
    if (transfer(0x02, 1, 1) && text_same((struct text){data, 8}, TEXT("EFI PART"))) {
        memcpy(&entries_at, data + 72, 8);
        memcpy(&entry_count, data + 80, 4);
        memcpy(&entry_bytes, data + 84, 4);
    }
    uint64_t blocks = (entry_count * entry_bytes + block_bytes - 1) / block_bytes;
    if (blocks == 0 || blocks * block_bytes > data_bytes || !transfer(0x02, entries_at, blocks)) {
        reply_error(reply, TEXT("The disk has no partition table that can be read."));
        return;
    }
    for (uint64_t entry = 0; entry < entry_count; entry++, data += entry_bytes) {
        if (text_same((struct text){data, 16}, type)) {
            uint64_t first = 0;
            uint64_t last = 0;
            memcpy(&first, data + 32, 8);
            memcpy(&last, data + 40, 8);
            build_record(reply, TEXT("OK"));
            build_record(reply, TEXT("PARTITION"));
            build_number(reply, field_mark, first);
            build_number(reply, field_mark, last + 1 - first);
            return;
        }
    }
    reply_error(reply, TEXT("The disk has no such partition."));
}

// Carries out READ or WRITE. Field 1 holds, as values, the first block of each run of
// blocks. For READ, field 2 holds the length of each run in blocks, and the reply has
// a raw record DATA for each. For WRITE, a raw record with the data of each run comes
// with the request.
static void runs(const struct request *request, struct builder *reply, bool write) {
    static uint8_t reply_bytes[8 << 20];
    struct text records = request->records;
    *reply = (struct builder){.bytes = reply_bytes, .capacity = sizeof reply_bytes};
    build_record(reply, TEXT("OK"));
    for (uint64_t run = 1; record_part(request->record, 1, run, 0).length > 0; run++) {
        uint64_t block = text_number(record_part(request->record, 1, run, 0));
        uint64_t blocks = text_number(record_part(request->record, 2, run, 0));
        struct text data = {};
        if (write) {
            set_next(&records, &data);
            data = record_raw(data);
            blocks = data.length / block_bytes;
        } else {
            build_record(reply, TEXT("DATA"));
            build_field(reply, (struct text){});
        }
        // A run goes through the data pages a piece at a time.
        for (uint64_t piece; blocks > 0; blocks -= piece, block += piece) {
            piece = blocks < data_bytes / block_bytes ? blocks : data_bytes / block_bytes;
            uint64_t bytes = piece * block_bytes;
            if (write) {
                memcpy(shared + data_page * page, data.bytes, bytes);
                data.bytes += bytes;
            }
            if (block + piece > block_count || !transfer(write ? 0x01 : 0x02, block, piece)) {
                reply_error(reply, TEXT("The disk could not read or write those blocks."));
                return;
            }
            if (!write) {
                build_text(reply, (struct text){shared + data_page * page, bytes});
            }
        }
    }
    if (reply->full) {
        reply_error(reply, TEXT("That is more than one reply can hold."));
    }
}

void do_read(const struct request *request, struct builder *reply) { runs(request, reply, false); }

void do_write(const struct request *request, struct builder *reply) { runs(request, reply, true); }
