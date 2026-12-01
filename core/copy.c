#include "copy.h"
#include "abi.h"
#include "declared.h"
#include "image.h"
#include "memory.h"
#include <stdatomic.h>

constexpr uint64_t most_copies = 64;
constexpr uint64_t name_bytes = 32;
constexpr uint64_t stack_bytes = 16 * page_size;

// Scheduling (spec section 6). Copies at one priority level take equal turns, as
// many ticks long as the core's parameter TURN says, and one turn in as many as its
// parameter SPARE says goes to the lowest level first, so none starves.
constexpr uint64_t ticks_per_second = 100;
static const struct text levels[] = {
    {(const uint8_t *)"interactive", 11},
    {(const uint8_t *)"normal", 6},
    {(const uint8_t *)"background", 10},
};
constexpr uint64_t level_count = sizeof levels / sizeof *levels;
constexpr uint64_t usual_level = 1;

struct name {
    uint8_t bytes[name_bytes];
    uint64_t length;
};

enum state {
    unused,
    ready,     // can run
    receiving, // waiting for a request
    calling,   // waiting for the copy it called to receive its request
    awaiting,  // waiting for the reply
    waiting,   // waiting for its device to signal
    fetching,  // waiting for memory of its own to be brought back from disk
};

struct copy {
    enum state state;
    struct context context;
    uint64_t space;
    uint64_t level;           // its priority: an index into levels
    struct name module;       // the name requests reach it by
    struct name copy_of;      // the module it is a copy of, if it was made for callers of that
    struct name known;        // the name its requests are stamped with: its module's, also
                              // while it runs beside the version it is to replace
    struct name account;      // the account it runs for
    struct name acting;       // the account of the request it is handling
    struct copy *serving;     // whose request it is handling
    struct copy *callers;     // copies waiting for it to receive their requests, first come first
    struct copy *next_caller; // the next in the line this copy is waiting in
    uint64_t inbox_bytes;     // how much of each message region is filled
    uint64_t reply_bytes;
    uint64_t granted_end; // where the next device memory it is granted will go
    uint64_t ports;       // the first I/O port of its device, and how many
    uint64_t port_count;
    uint64_t timer_at;        // the tick at which it is to get the request TIMER; 0 if none
    uint64_t timer_every;     // and how many ticks later again; 0 if only once
    bool timed;               // its timer has run out and it has not yet been told
    bool held;                // it is being replaced: only the manager's calls reach it
    uint64_t limit;           // the most pages of memory it may have; 0 for no limit
    uint64_t domain;          // the memory its device may reach (see confine_domain); 0 if none
    bool stays;               // its memory is never moved to disk
    uint64_t on;              // the processor it is running on, counted from 1; 0 if none
    bool doomed;              // it is to be stopped, by the processor it is running on
    uint64_t last_on;         // the processor it ran on last, counted from 1
    uint64_t out_pages;       // how many of its pages are on disk
    uint64_t missing;         // the address of the page it is waiting to have back
    bool bring_asked;         // the keeper has been asked for that page
    uint64_t idle_from;       // where the look for its idle pages carries on
    uint64_t place;           // where on the bus that device is
    uint64_t memory_end;      // where the next memory it asks for will go
    bool signalled;           // its device signalled and it has not yet waited for that
    struct text from_core[2]; // a request from the core itself that it has yet to receive
    struct name wanted;       // the module it called that is not running yet
    bool asked;               // the manager has been asked to start that module
    uint64_t posts;           // messages posted to it, oldest first: a chain of pages
    uint64_t post_count;
    uint64_t started;  // when it was started, in ticks
    uint64_t asked_at; // when the request it awaits a reply to was received
};

// Posting: a request sent without waiting, whose reply nobody collects (spec section
// 6, "Scheduling and time"). It must fit in one page with its heading, and a copy can
// have only so many waiting, so that a fast sender cannot flood a slow receiver.
constexpr uint64_t most_posts = 64;
struct post {
    uint64_t next; // the physical address of the next post's page
    uint64_t length;
    struct name account;
    struct name module;
    uint8_t bytes[];
};

// More than one processor (spec section 6, "Scheduling and time"). Only one is in
// the core at a time: each takes the lock on the way in and gives it up on the way
// out. What follows is true of the processor that is in: its number, the copy whose
// registers are live on it, and what is left of that copy's turn; the other
// processors' are kept beside.
static atomic_flag lock = ATOMIC_FLAG_INIT;
static uint64_t me;
static struct {
    struct copy *current;
    uint64_t turn_left;
} theirs[most_processors];

static struct copy copies[most_copies];
static struct copy *current; // the copy whose registers are live; null when none is
static struct copy the_core; // stands for the core where a copy serves a request of its own
static uint64_t ticks;       // since the core started
static uint64_t started_at;  // when that was, in seconds since 1970, once a clock driver says
static uint64_t turn_left;   // ticks before the current copy's turn ends
static bool started_up;      // the manager has answered the core's START
static struct copy *manager; // the one module the core knows by name

// Moving memory to disk (spec section 6). The keeper module decides when, and keeps
// the pages; the core chooses which, by priority level, and notices when one is
// needed again. Each place in the keeper's area holds one page, of the copy noted.
constexpr uint64_t most_places = 65536;
static struct copy *keeper;
static uint64_t places;               // how many the keeper's area has
static uint8_t place_of[most_places]; // which copy's page is there: its number, or 0
static uint64_t shortage;             // pages that were wanted lately and could not be had

static void offer(struct copy *copy);

// Memory has run short: so many pages more should be free. The keeper is woken, as
// if its timer had run out, to move memory to disk.
static void short_of(uint64_t pages) {
    constexpr uint64_t most = 32768;
    shortage = shortage + pages < most ? shortage + pages : most;
    if (keeper != nullptr) {
        keeper->timed = true;
        if (keeper->state == receiving) {
            offer(keeper);
        }
    }
}

static const struct handover *handed;
static const struct text manager_name = TEXT("MANAGER");
static const struct text system_account = TEXT("SYSTEM");

static struct text name_text(const struct name *name) {
    return (struct text){name->bytes, name->length};
}

static void name_set(struct name *name, struct text text) {
    name->length = text.length < name_bytes ? text.length : name_bytes;
    memcpy(name->bytes, text.bytes, name->length);
}

static struct text manager_start(bool again);

static struct copy *find(struct text module) {
    for (struct copy *copy = copies; copy < copies + most_copies; copy++) {
        if (copy->state != unused && !copy->doomed && text_same(name_text(&copy->module), module)) {
            return copy;
        }
    }
    return nullptr;
}

// Replaces what one of a copy's message regions holds with the pieces given, end to end.
// Fails, leaving the region empty, if memory runs out or a piece cannot be read.
static bool deliver(struct copy *to, uint64_t base, uint64_t *held, const struct span *pieces,
                    uint64_t count) {
    space_empty(to->space, base, *held);
    *held = 0;
    for (uint64_t piece = 0; piece < count; piece++) {
        *held += pieces[piece].length;
    }
    bool fits = space_fill(to->space, base, *held, access_write);
    for (uint64_t piece = 0, at = base; fits && piece < count; at += pieces[piece++].length) {
        fits = space_copy(to->space, at, pieces[piece]);
    }
    if (!fits) {
        space_empty(to->space, base, *held);
        *held = 0;
    }
    return fits;
}

// Gives a waiting copy its reply and lets it run again.
static void answer(struct copy *caller, struct span reply) {
    static uint8_t lost_bytes[64];
    struct builder lost = {.bytes = lost_bytes, .capacity = sizeof lost_bytes};
    reply_error(&lost, TEXT("The reply could not be delivered."));
    if (!deliver(caller, reply_base, &caller->reply_bytes, &reply, 1)) {
        struct span instead = {0, (uint64_t)lost_bytes, lost.length};
        deliver(caller, reply_base, &caller->reply_bytes, &instead, 1);
    }
    trap_result(&caller->context, caller->reply_bytes);
    caller->state = ready;
}

static void answer_error(struct copy *caller, struct text why) {
    uint8_t bytes[128];
    struct builder reply = {.bytes = bytes, .capacity = sizeof bytes};
    reply_error(&reply, why);
    answer(caller, (struct span){0, (uint64_t)bytes, reply.length});
}

// Puts a request in a receiving copy's inbox, led by a record only the core can
// write: the account the request is made for, and in field 1 the module that made it
// (spec section 4). On success the copy is ready to handle it.
static bool hand_over(struct copy *to, struct copy *from, const struct name *account,
                      struct text module, const struct span *request, uint64_t count) {
    uint8_t stamp_bytes[2 * name_bytes + 16];
    struct builder stamp = {.bytes = stamp_bytes, .capacity = sizeof stamp_bytes};
    build_record(&stamp, name_text(account));
    build_field(&stamp, module);
    struct span pieces[3] = {{0, (uint64_t)stamp_bytes, stamp.length}};
    memcpy(pieces + 1, request, count * sizeof *request);
    if (!deliver(to, inbox_base, &to->inbox_bytes, pieces, count + 1)) {
        return false;
    }
    to->serving = from;
    to->acting = *account;
    to->state = ready;
    trap_result(&to->context, to->inbox_bytes);
    return true;
}

// Moves the first waiting request into a receiving copy and runs that copy at once,
// in its caller's place (the direct hand-off of spec section 4).
static void take(struct copy *target) {
    while (target->state == receiving && target->callers != nullptr) {
        struct copy *caller = target->callers;
        target->callers = caller->next_caller;
        struct span request = {caller->space, trap_argument(&caller->context, 3),
                               trap_argument(&caller->context, 4)};
        // A module acts for the account of the request it is handling, unless it
        // asks to act for its own (spec section 4, "Calls between modules").
        bool own = trap_argument(&caller->context, 0) == trap_call_own;
        const struct name *account =
            caller->serving != nullptr && !own ? &caller->acting : &caller->account;
        if (hand_over(target, caller, account, name_text(&caller->known), &request, 1)) {
            caller->state = awaiting;
            caller->asked_at = ticks;
            current = target;
        } else {
            answer_error(caller, TEXT("The request could not be delivered."));
        }
    }
}

// Stops a copy for good. Everything waiting on it gets an answer (spec section 4).
static void stop(struct copy *copy) {
    const struct text why = TEXT("The module stopped.");
    if (copy->on != 0 && copy->on != me + 1) {
        // It is running on another processor, which stops it when it next comes in.
        copy->doomed = true;
        return;
    }
    if (copy->serving == &the_core && !started_up) {
        arch_serial_write(TEXT("MartinOS: start-up failed, a module stopped\n"));
    } else if (copy->serving != nullptr && copy->serving != &the_core) {
        answer_error(copy->serving, why);
    }
    while (copy->callers != nullptr) {
        struct copy *caller = copy->callers;
        copy->callers = caller->next_caller;
        answer_error(caller, why);
    }
    for (struct copy *other = copies; other < copies + most_copies; other++) {
        if (other->serving == copy) {
            other->serving = nullptr;
        }
        if (other->state == calling &&
            text_same(name_text(&other->wanted), name_text(&copy->module))) {
            other->asked = false; // it was waiting out a replacement that will not finish now
        }
        for (struct copy **link = &other->callers; *link != nullptr; link = &(*link)->next_caller) {
            if (*link == copy) {
                *link = copy->next_caller;
                break;
            }
        }
    }
    while (copy->posts != 0) {
        uint64_t page = copy->posts;
        copy->posts = ((const struct post *)memory_at(page))->next;
        page_give(page);
    }
    if (copy->domain != 0) {
        confine_end(copy->domain, copy->place); // before its memory goes to anyone else
    }
    for (uint64_t place = 0; copy->out_pages > 0 && place < places; place++) {
        if (place_of[place] == copy - copies + 1) {
            place_of[place] = 0; // what it had on disk is forgotten
        }
    }
    if (copy == keeper) {
        // Whoever waits for memory asks again when a keeper is back.
        keeper = nullptr;
        for (struct copy *other = copies; other < copies + most_copies; other++) {
            other->bring_asked = false;
        }
    }
    space_destroy(copy->space);
    *copy = (struct copy){};
    if (current == copy) {
        current = nullptr;
    }
}

// Puts a device's memory in a copy's space, after whatever it was granted before, and
// reports where it went. Each value of memory is one stretch: its physical address,
// then its length. Device registers can be written; the firmware's tables can only be
// read; nothing else that is the machine's memory can be handed out this way (spec
// section 4, "Hardware access for driver modules"). A value that begins PORTS is
// instead the device's I/O ports: the first, then how many; one that begins BUS is the
// device's place on the bus, by which it is confined.
static bool grant(struct copy *copy, struct text memory, uint64_t *first) {
    if (first != nullptr) {
        *first = copy->granted_end;
    }
    for (uint64_t value = 1; record_part(memory, 0, value, 0).length > 0; value++) {
        uint64_t physical = text_number(record_part(memory, 0, value, 1));
        uint64_t length = text_number(record_part(memory, 0, value, 2));
        if (text_same(record_part(memory, 0, value, 1), TEXT("PORTS"))) {
            copy->ports = length;
            copy->port_count = text_number(record_part(memory, 0, value, 3));
            continue;
        }
        if (text_same(record_part(memory, 0, value, 1), TEXT("BUS"))) {
            // The device is one that reads and writes memory itself: from now on it
            // reaches only what its driver asks the core for (spec section 4).
            copy->place = length;
            copy->domain = copy->domain != 0 ? copy->domain : confine_domain();
            if (copy->domain != 0) {
                confine_device(copy->domain, copy->place);
            }
            continue;
        }
        enum memory_kind kind = memory_kind(physical, length);
        unsigned access =
            access_borrowed | (kind == memory_none ? access_write | access_uncached : 0);
        if (physical % page_size != 0 || kind == memory_used || kind == memory_free) {
            return false;
        }
        for (uint64_t end = copy->granted_end + length; copy->granted_end < end;
             copy->granted_end += page_size, physical += page_size) {
            if (!space_map(copy->space, copy->granted_end, physical, access)) {
                return false;
            }
        }
    }
    return true;
}

static void line_up(struct copy *caller, struct copy *target);
static void want(void);
static void offer(struct copy *copy);

// Lines up at a copy every caller that was waiting for a module of its name.
static void release(struct copy *copy) {
    for (struct copy *other = copies; other < copies + most_copies; other++) {
        if (other->state == calling &&
            text_same(name_text(&other->wanted), name_text(&copy->module))) {
            line_up(other, copy);
        }
    }
}

// Says whether so many more pages would take an account's running copies, all
// together, over what the parameter ACCOUNTMEMORY allows. The system account's are
// not counted (spec section 6, "Memory limits").
static bool account_over(struct text account, uint64_t more) {
    uint64_t pages = more;
    for (struct copy *copy = copies; copy < copies + most_copies; copy++) {
        if (copy->state != unused && text_same(name_text(&copy->account), account)) {
            pages += space_pages(copy->space);
        }
    }
    return !text_same(account, system_account) &&
           pages > parameter_accountmemory * 1024 / page_size;
}

// Lines up at a copy the callers that wait for it: those waiting for a module of its
// name; and, if it is a copy made for one call (spec section 6, "How long a module
// runs"), the one caller that has waited longest for the module it is a copy of; or, if
// it is the one copy of a module an account owns, whose name has an @, every caller of
// that account that waits for the module.
static void meet(struct copy *copy) {
    struct text module = name_text(&copy->module);
    struct text copy_of = name_text(&copy->copy_of);
    bool owned = false;
    for (uint64_t at = 0; at < module.length; at++) {
        owned = owned || module.bytes[at] == '@';
    }
    for (struct copy *other = copies; copy_of.length > 0 && other < copies + most_copies; other++) {
        const struct name *acting = other->serving != nullptr ? &other->acting : &other->account;
        if (other->state == calling && text_same(name_text(&other->wanted), copy_of) &&
            (!owned || text_same(name_text(acting), name_text(&copy->account)))) {
            line_up(other, copy);
            if (!owned) {
                break;
            }
        }
    }
    release(copy);
}

// Starts a running copy of a module from its built code, with the device memory it is
// granted, if any. The callers that wait for it line up at it (see meet), unless it is
// started held: then they wait until the manager lets it go (HOLD), having first told
// it its settings. Returns why not, or nothing.
static struct text start(struct text module, struct text account, struct span image,
                         struct text device_memory, struct text level, struct text copy_of,
                         uint64_t limit, bool stays, struct text known, bool held) {
    struct copy *copy = copies;
    while (copy < copies + most_copies && copy->state != unused) {
        copy++;
    }
    if (copy == copies + most_copies) {
        return TEXT("No more copies can run.");
    }
    if (find(module) != nullptr) {
        return TEXT("A module of that name is running.");
    }
    uint64_t space = space_create();
    uint64_t entry = 0;
    *copy = (struct copy){.space = space,
                          .level = usual_level,
                          .granted_end = device_base,
                          .memory_end = memory_base};
    if (space == 0 || !image_load(space, image, &entry) ||
        !space_fill(space, stack_top - stack_bytes, stack_bytes, access_write) ||
        !grant(copy, device_memory, nullptr)) {
        // If the machine's memory ran out on the way, more is made free, for another try.
        bool ran_out = pages_free() < 16;
        *copy = (struct copy){};
        if (space != 0) {
            space_destroy(space);
        }
        if (ran_out) {
            short_of(4096);
            return TEXT("There is not enough free memory just now.");
        }
        return TEXT("The module could not be given its code, memory and device.");
    }
    shortage = 0;
    if ((limit != 0 && space_pages(space) > limit) || account_over(account, space_pages(space))) {
        *copy = (struct copy){};
        space_destroy(space);
        return TEXT("The module needs more memory than it, or its account, may have.");
    }
    copy->limit = limit;
    copy->stays = stays;
    copy->state = ready;
    copy->started = ticks;
    for (uint64_t index = 0; index < level_count; index++) {
        if (text_same(level, levels[index])) {
            copy->level = index;
        }
    }
    name_set(&copy->module, module);
    name_set(&copy->known, known.length > 0 ? known : module);
    name_set(&copy->account, account);
    context_start(&copy->context, entry, stack_top);
    name_set(&copy->copy_of, copy_of);
    copy->held = held;
    if (!held) {
        meet(copy);
    }
    return (struct text){};
}

// Takes the next record off a set that is in a module's memory.
static bool span_next(struct span *set, struct span *record) {
    uint8_t length_bytes[4];
    uint32_t length = 0;
    if (set->length < sizeof length_bytes ||
        !space_copy(0, (uint64_t)length_bytes,
                    (struct span){set->space, set->address, sizeof length_bytes})) {
        return false;
    }
    memcpy(&length, length_bytes, sizeof length);
    if (length > set->length - sizeof length_bytes) {
        return false;
    }
    *record = (struct span){set->space, set->address + sizeof length_bytes, length};
    set->address += sizeof length_bytes + length;
    set->length -= sizeof length_bytes + length;
    return true;
}

// Copies as much of a module's bytes as fits into the core's memory.
static struct text bring(struct span from, uint8_t *to, uint64_t capacity) {
    from.length = from.length < capacity ? from.length : capacity;
    return space_copy(0, (uint64_t)to, from) ? (struct text){to, from.length} : (struct text){};
}

// Writes the reply record AT for a module that was just granted device memory: field 1
// is where the memory went, and fields 2 and 3 are the address and data its device
// must be told so that its signals reach the module.
static void build_at(struct builder *reply, const struct copy *copy, uint64_t at) {
    uint64_t address = 0;
    uint64_t data = 0;
    arch_signal((uint64_t)(copy - copies), &address, &data);
    build_record(reply, TEXT("AT"));
    build_number(reply, field_mark, at);
    build_number(reply, field_mark, address);
    build_number(reply, field_mark, data);
}

// The core's own operations. A request to the module named CORE is carried out here.
// Only the manager may use the ones that start modules and hand out devices.
static void core_operation(struct copy *caller, struct span request) {
    uint8_t record_bytes[256];
    uint8_t code_bytes[name_bytes + 1];
    struct span record_at = {};
    struct span code_at = {};
    static uint8_t reply_bytes[16384];
    struct builder reply = {.bytes = reply_bytes, .capacity = sizeof reply_bytes};
    span_next(&request, &record_at);
    struct text record = bring(record_at, record_bytes, sizeof record_bytes);
    struct text operation = record_part(record, 0, 0, 0);
    struct text why = TEXT("The core has no such operation.");
    bool trusted = caller == manager;
    build_record(&reply, TEXT("OK"));
    if (text_same(operation, TEXT("TIME"))) {
        // TIME: the reply's record TIME says in field 1 how long the core has been
        // running, in hundredths of a second, and in field 2 the date and time, in
        // seconds since the start of 1970.
        why = (struct text){};
        build_record(&reply, TEXT("TIME"));
        build_number(&reply, field_mark, ticks * 100 / ticks_per_second);
        build_number(&reply, field_mark, started_at + ticks / ticks_per_second);
    } else if (text_same(operation, TEXT("TIMER"))) {
        // TIMER: the caller is sent the request TIMER after as many hundredths of a
        // second as field 1 says, and if field 2 is EVERY, again and again that far
        // apart. A copy has one timer: asking again replaces it, and 0 ends it.
        uint64_t wait = text_number(record_part(record, 1, 0, 0)) * ticks_per_second / 100;
        why = (struct text){};
        caller->timer_at = wait == 0 ? 0 : ticks + wait;
        caller->timer_every = text_same(record_part(record, 2, 0, 0), TEXT("EVERY")) ? wait : 0;
    } else if (text_same(operation, TEXT("CLOCK"))) {
        // CLOCK: a module that drives a device with I/O ports, which the clock driver
        // is, says in field 1 what the date and time are, in seconds since 1970.
        why = caller->port_count == 0 ? TEXT("Only a clock's driver may tell the time.")
                                      : (struct text){};
        if (why.length == 0) {
            started_at = text_number(record_part(record, 1, 0, 0)) - ticks / ticks_per_second;
        }
    } else if (text_same(operation, TEXT("MEMORY"))) {
        // MEMORY: gives the caller fresh memory, as many bytes as field 1 says. The
        // reply's record AT says in field 1 where it is. A module that drives a device
        // is also told, in field 2, the physical address of each page, because its
        // device will be given them.
        // Memory is limited for each copy and for all the copies of one account
        // together; the system account's are not counted. A copy that asks for more
        // is told no, and carries on (spec section 6, "Memory limits").
        uint64_t bytes = text_number(record_part(record, 1, 0, 0));
        uint64_t at = caller->memory_end;
        uint64_t pages = (bytes + page_size - 1) / page_size;
        why = (struct text){};
        build_record(&reply, TEXT("AT"));
        build_number(&reply, field_mark, at);
        if (caller->limit != 0 && space_pages(caller->space) + pages > caller->limit) {
            why = TEXT("That is more memory than this module may have.");
        } else if (account_over(name_text(&caller->account), pages)) {
            why = TEXT("That is more memory than this account may have.");
        } else if (!space_fill(caller->space, at, bytes, access_write)) {
            space_empty(caller->space, at, bytes);
            short_of(pages);
            why = TEXT("There is not that much memory.");
        } else {
            uint8_t mark = field_mark;
            for (; caller->memory_end < at + bytes; caller->memory_end += page_size) {
                if (caller->granted_end != device_base) {
                    build_number(&reply, mark, space_find(caller->space, caller->memory_end));
                    mark = value_mark;
                }
                if (caller->domain != 0) {
                    confine_let(caller->domain, space_find(caller->space, caller->memory_end));
                }
            }
        }
    } else if (text_same(operation, TEXT("KEEPER"))) {
        // KEEPER: the module of that name, running for the system account, says it
        // keeps the memory moved to disk, and in field 1 how many pages it has room
        // for. The reply's record USED says how many of them hold pages already.
        uint64_t in_use = 0;
        why = TEXT("Only the keeper module may ask that.");
        if (text_same(name_text(&caller->module), TEXT("KEEPER")) &&
            text_same(name_text(&caller->account), system_account)) {
            why = (struct text){};
            keeper = caller;
            places = text_number(record_part(record, 1, 0, 0));
            places = places < most_places ? places : most_places;
            for (uint64_t place = 0; place < places; place++) {
                in_use += place_of[place] != 0 ? 1 : 0;
            }
            build_record(&reply, TEXT("USED"));
            build_number(&reply, field_mark, in_use);
        }
    } else if (text_same(operation, TEXT("OUT")) && caller == keeper) {
        // OUT: the keeper asks which memory to move to disk: at most as many pages as
        // field 1 says. If fewer pages are free than the core's parameter RESERVE,
        // the reply has a raw record PAGE for each page moved out: the place it is to
        // be kept at, then its contents. Pages no copy has used lately go first, from
        // background copies, then normal ones, and interactive ones last.
        static uint8_t out_bytes[17 * (page_size + 32)];
        uint64_t most = text_number(record_part(record, 1, 0, 0));
        uint64_t place = 0;
        reply = (struct builder){.bytes = out_bytes, .capacity = sizeof out_bytes};
        build_record(&reply, TEXT("OK"));
        why = (struct text){};
        most = most < 16 ? most : 16;
        for (uint64_t rank = level_count;
             rank-- > 0 && pages_free() < parameter_reserve + shortage;) {
            for (struct copy *copy = copies; copy < copies + most_copies && most > 0; copy++) {
                // Not a copy that stays, nor a driver, whose device uses its memory,
                // nor one that is running on a processor just now.
                if (copy->state == unused || copy->level != rank || copy->stays || copy->on != 0 ||
                    copy->granted_end != device_base || copy->port_count > 0) {
                    continue;
                }
                static const uint64_t stretches[][2] = {{0, inbox_base},
                                                        {memory_base, device_base},
                                                        {stack_top - stack_bytes, stack_top}};
                for (uint64_t stretch = 0; stretch < 3 && most > 0; stretch++) {
                    uint64_t from = copy->idle_from > stretches[stretch][0] &&
                                            copy->idle_from < stretches[stretch][1]
                                        ? copy->idle_from
                                        : stretches[stretch][0];
                    for (uint64_t address; most > 0; from = address + page_size) {
                        address = space_idle(copy->space, from, stretches[stretch][1]);
                        while (place < places && place_of[place] != 0) {
                            place++;
                        }
                        copy->idle_from = address;
                        if (address == 0 || place == places) {
                            break;
                        }
                        uint64_t physical = space_out(copy->space, address, place);
                        build_record(&reply, TEXT("PAGE"));
                        build_number(&reply, field_mark, place);
                        build_field(&reply, (struct text){memory_at(physical), page_size});
                        page_give(physical);
                        place_of[place] = (uint8_t)(copy - copies + 1);
                        copy->out_pages++;
                        most--;
                    }
                }
            }
        }
        answer(caller, (struct span){0, (uint64_t)out_bytes, reply.length});
        return;
    } else if (text_same(operation, TEXT("BACK")) && caller == keeper) {
        // BACK: the keeper brings a page back. Field 1 is the number of the copy that
        // waits for it and field 2 the page's address; the raw record after it is
        // the page's contents. The copy carries on from where it stopped.
        uint64_t number = text_number(record_part(record, 1, 0, 0));
        uint64_t address = text_number(record_part(record, 2, 0, 0));
        struct copy *copy = number > 0 && number <= most_copies ? &copies[number - 1] : nullptr;
        struct span page_at = {};
        uint64_t place = 0;
        uint64_t physical = 0;
        why = TEXT("No copy waits for that page.");
        if (copy != nullptr && copy->state == fetching && copy->missing == address &&
            space_kept(copy->space, address, &place) && span_next(&request, &page_at) &&
            page_at.length == page_size + 5 && (physical = page_take()) != 0) {
            page_at.address += 5; // past the record's name, PAGE, and its mark
            page_at.length -= 5;
            const void *fresh = memory_at(physical);
            space_copy(0, (uint64_t)fresh, page_at);
            space_back(copy->space, address, physical);
            place_of[place] = 0;
            copy->out_pages--;
            copy->state = ready;
            why = (struct text){};
        }
    } else if (!trusted) {
        why = TEXT("Only the manager may ask the core for that.");
    } else if (text_same(operation, TEXT("START"))) {
        // START: field 1 is the module's name, field 2 its account, field 3 the device
        // memory it is granted, field 4 its priority level, and field 5 the module it
        // is a copy of, if it is made for one call to that module, and field 6 the
        // most memory it may have, in kilobytes, and field 7 STAYS if its memory is
        // never to be moved to disk, and field 8 the module it is a new version of, if
        // it is started beside the old one: what it asks for while it is made ready is
        // asked in that module's name, which it will have (see SWAP). Field 9 is HELD
        // if nothing but the manager's calls is to reach it until the manager lets it
        // go (see HOLD). The record after it is raw: the built code. The reply holds
        // the record AT (see build_at).
        span_next(&request, &code_at);
        struct text code = bring(code_at, code_bytes, sizeof code_bytes);
        uint64_t skip = record_part(code, 0, 0, 0).length + 1;
        struct span image = {code_at.space, code_at.address + skip, code_at.length - skip};
        why = skip > code_at.length
                  ? TEXT("The request holds no code.")
                  : start(record_part(record, 1, 0, 0), record_part(record, 2, 0, 0), image,
                          record_part(record, 3, 0, 0), record_part(record, 4, 0, 0),
                          record_part(record, 5, 0, 0),
                          text_number(record_part(record, 6, 0, 0)) * 1024 / page_size,
                          record_part(record, 7, 0, 0).length > 0, record_part(record, 8, 0, 0),
                          record_part(record, 9, 0, 0).length > 0);
        if (why.length == 0) {
            build_at(&reply, find(record_part(record, 1, 0, 0)), device_base);
        }
    } else if (text_same(operation, TEXT("LEVEL")) || text_same(operation, TEXT("LIMIT"))) {
        // LEVEL: the running module named in field 1 has from now on the priority
        // level field 2 names. LIMIT: it may have at most as much memory as field 2
        // says, in kilobytes.
        struct copy *copy = find(record_part(record, 1, 0, 0));
        why = copy == nullptr ? TEXT("No such module is running.") : (struct text){};
        for (uint64_t index = 0; copy != nullptr && index < level_count; index++) {
            if (text_same(record_part(record, 2, 0, 0), levels[index])) {
                copy->level = index;
            }
        }
        if (copy != nullptr && text_same(operation, TEXT("LIMIT"))) {
            copy->limit = text_number(record_part(record, 2, 0, 0)) * 1024 / page_size;
        }
    } else if (text_same(operation, TEXT("ACCOUNT"))) {
        // ACCOUNT: from now on the running module named in field 1 runs for the
        // account in field 2.
        struct copy *copy = find(record_part(record, 1, 0, 0));
        why = copy == nullptr ? TEXT("No such module is running.") : (struct text){};
        if (copy != nullptr) {
            name_set(&copy->account, record_part(record, 2, 0, 0));
        }
    } else if (text_same(operation, TEXT("TASKS"))) {
        // TASKS: replies with a record for each running copy: its number, then its
        // module, its account, when it started in seconds since 1970, what it is
        // doing, how many pages of memory it holds, how many more are on disk, and
        // which processor it last ran on.
        static const struct text doing[] = {
            [ready] = {(const uint8_t *)"READY", 5},
            [receiving] = {(const uint8_t *)"IDLE", 4},
            [calling] = {(const uint8_t *)"CALLING", 7},
            [awaiting] = {(const uint8_t *)"CALLING", 7},
            [waiting] = {(const uint8_t *)"WAITING", 7},
            [fetching] = {(const uint8_t *)"FETCHING", 8},
        };
        why = (struct text){};
        for (struct copy *copy = copies; copy < copies + most_copies; copy++) {
            if (copy->state != unused) {
                build_record(&reply, (struct text){});
                build_number(&reply, 0, (uint64_t)(copy - copies) + 1);
                build_field(&reply, name_text(&copy->module));
                build_field(&reply, name_text(&copy->account));
                build_number(&reply, field_mark, started_at + copy->started / ticks_per_second);
                build_field(&reply, doing[copy->state]);
                build_number(&reply, field_mark, space_pages(copy->space));
                build_number(&reply, field_mark, copy->out_pages);
                build_number(&reply, field_mark, copy->last_on);
            }
        }
    } else if (text_same(operation, TEXT("STOP"))) {
        // STOP: stops the running module named in field 1, or the copy whose number
        // is in field 2.
        uint64_t number = text_number(record_part(record, 2, 0, 0));
        struct copy *copy =
            number > 0 && number <= most_copies && copies[number - 1].state != unused
                ? &copies[number - 1]
                : find(record_part(record, 1, 0, 0));
        why = copy == nullptr || copy == manager ? TEXT("No such module is running.")
                                                 : (struct text){};
        if (why.length == 0) {
            stop(copy);
        }
    } else if (text_same(operation, TEXT("HOLD"))) {
        // HOLD: while a module is replaced (spec section 4), calls to the running
        // module named in field 1 wait, and so do messages posted to it; only the
        // manager's calls reach it. With OFF in field 2 they go ahead again.
        struct copy *copy = find(record_part(record, 1, 0, 0));
        why = copy == nullptr ? TEXT("No such module is running.") : (struct text){};
        if (copy != nullptr) {
            copy->held = !text_same(record_part(record, 2, 0, 0), TEXT("OFF"));
            if (!copy->held) {
                meet(copy);
                if (copy->state == receiving) {
                    offer(copy);
                }
            }
        }
    } else if (text_same(operation, TEXT("SWAP"))) {
        // SWAP: stops the running module named in field 1 and gives its name to the
        // one named in field 2, which gets the calls and the posted messages that waited.
        struct copy *old = find(record_part(record, 1, 0, 0));
        struct copy *fresh = find(record_part(record, 2, 0, 0));
        why = old == nullptr || fresh == nullptr || old == manager || old == fresh
                  ? TEXT("There are no two such modules to swap.")
                  : (struct text){};
        if (why.length == 0) {
            uint64_t *last = &fresh->posts;
            while (*last != 0) {
                last = &((struct post *)memory_at(*last))->next;
            }
            *last = old->posts;
            fresh->post_count += old->post_count;
            old->posts = 0;
            struct name account = old->account;
            stop(old);
            fresh->account = account; // it carries on for the account the old one ran for
            fresh->module = (struct name){};
            name_set(&fresh->module, record_part(record, 1, 0, 0));
            fresh->known = fresh->module;
            release(fresh);
            if (fresh->state == receiving) {
                offer(fresh);
            }
        }
    } else if (text_same(operation, TEXT("REFUSE"))) {
        // REFUSE: the manager has given up starting the module named in field 1,
        // which it had put off: whoever waits for it gets the reason in field 2.
        why = (struct text){};
        for (struct copy *other = copies; other < copies + most_copies; other++) {
            if (other->state == calling &&
                text_same(name_text(&other->wanted), record_part(record, 1, 0, 0))) {
                other->wanted.length = 0;
                answer_error(other, record_part(record, 2, 0, 0));
            }
        }
    } else if (text_same(operation, TEXT("CONFINE"))) {
        // CONFINE: turns device confinement on. Field 1 is where the registers of
        // the machine's hardware for it are, as the device finder read from the
        // firmware's tables.
        why = confine_start(text_number(record_part(record, 1, 0, 0)))
                  ? (struct text){}
                  : TEXT("The machine's device confinement could not be turned on.");
    } else if (text_same(operation, TEXT("POWER"))) {
        // POWER: the end of shutting down (spec section 8). Field 1 is OFF or RESTART;
        // fields 2 to 4 are the I/O port to write to, the value, and how many bytes
        // it is, as the device finder read them from the firmware's tables.
        // What is said last tells whoever started the machine which of the two it is:
        // a machine that hosts this one may have to be started again from outside.
        arch_serial_write(text_same(record_part(record, 1, 0, 0), TEXT("RESTART"))
                              ? TEXT("MartinOS restarting\n")
                              : TEXT("MartinOS stopped\n"));
        arch_power(text_same(record_part(record, 1, 0, 0), TEXT("RESTART")),
                   text_number(record_part(record, 2, 0, 0)),
                   text_number(record_part(record, 3, 0, 0)),
                   text_number(record_part(record, 4, 0, 0)));
    } else if (text_same(operation, TEXT("GRANT"))) {
        // GRANT: lets the running module named in field 1 reach the device memory in
        // field 2 as well. The reply holds the record AT (see build_at).
        struct copy *copy = find(record_part(record, 1, 0, 0));
        uint64_t at = 0;
        if (copy != nullptr && grant(copy, record_part(record, 2, 0, 0), &at)) {
            why = (struct text){};
            build_at(&reply, copy, at);
        } else {
            why = TEXT("The module could not be given that memory.");
        }
    } else if (text_same(operation, TEXT("HANDOVER"))) {
        // HANDOVER: replies with a record for each device the boot loader handed over,
        // laid out as records of the DEVICES file are: field 1 its kind, field 2 its
        // driver, field 3 its memory, field 4 its interrupt, field 5 what else its
        // driver needs. For a display that is width, height, row bytes and pixel bytes.
        const struct display *display = &handed->display;
        why = (struct text){};
        if (display->pixels != nullptr) {
            build_record(&reply, TEXT("DISPLAY"));
            build_field(&reply, TEXT("DISPLAY"));
            build_field(&reply, (struct text){});
            build_number(&reply, field_mark, memory_where(display->pixels));
            build_number(&reply, subvalue_mark, display->height * display->row_bytes);
            build_field(&reply, (struct text){});
            build_number(&reply, field_mark, display->width);
            build_number(&reply, value_mark, display->height);
            build_number(&reply, value_mark, display->row_bytes);
            build_number(&reply, value_mark, display->pixel_bytes);
        }
        // The firmware's tables: their memory is every stretch that holds them, and
        // what else their driver needs is where the table of tables is.
        if (handed->firmware_tables != 0) {
            build_record(&reply, TEXT("FIRMWARE"));
            build_field(&reply, TEXT("FIRMWARE"));
            build_field(&reply, (struct text){});
            uint8_t mark = field_mark;
            for (uint64_t region = 0; region < handed->memory_count; region++) {
                if (handed->memory[region].kind == memory_firmware) {
                    build_number(&reply, mark, handed->memory[region].base);
                    build_number(&reply, subvalue_mark, handed->memory[region].length);
                    mark = value_mark;
                }
            }
            build_field(&reply, (struct text){});
            build_number(&reply, field_mark, handed->firmware_tables);
        }
    }
    if (why.length > 0) {
        reply_error(&reply, why);
    }
    answer(caller, (struct span){0, (uint64_t)reply_bytes, reply.length});
}

static void offer(struct copy *copy);

// Lines a calling copy up at the copy it called.
static void line_up(struct copy *caller, struct copy *target) {
    caller->state = calling;
    caller->wanted.length = 0;
    caller->next_caller = nullptr;
    struct copy **last = &target->callers;
    while (*last != nullptr) {
        last = &(*last)->next_caller;
    }
    *last = caller;
}

// Starts the manager from the bundle and leaves it the core's request: START, with
// the bundle as its records. Field 1 is AGAIN if the manager is being started after
// failing, when the rest of the system is already running, and field 2 is RECOVERY
// if a recovery start was chosen. Returns why not, or nothing.
static struct text manager_start(bool again) {
    static uint8_t request_bytes[32];
    struct builder request = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    // The bundle is a set of records, each a file's name, then a record of that file.
    // A record of MODULES is a module's name, then a set: its declaration and its CODE.
    struct text bundle = {handed->bundle, handed->bundle_bytes};
    struct text rest = bundle;
    struct text record = {};
    struct text why = TEXT("The bundle holds no manager.");
    while (why.length > 0 && set_next(&rest, &record)) {
        if (text_same(record_part(record, 0, 0, 0), TEXT("MODULES")) &&
            text_same(record_part(record, 1, 0, 0), manager_name)) {
            struct text code = record_raw(set_find(record_raw(record_raw(record)), TEXT("CODE")));
            why = start(manager_name, system_account,
                        (struct span){0, (uint64_t)code.bytes, code.length}, (struct text){},
                        (struct text){}, (struct text){}, 0, true, (struct text){}, false);
        }
    }
    if (why.length == 0) {
        build_record(&request, TEXT("START"));
        build_field(&request, again ? TEXT("AGAIN") : (struct text){});
        build_field(&request, handed->recovery ? TEXT("RECOVERY") : (struct text){});
        manager = find(manager_name);
        manager->from_core[0] = built(&request);
        manager->from_core[1] = bundle;
    }
    return why;
}

// A copy that fails is stopped, and the manager is told, so that it can start the
// module again (spec section 4, "When a module fails"): the request FAILED, with the
// module's name in field 1. A copy that ends itself is stopped too, and the manager
// told ENDED. The core itself starts the manager again.
constexpr uint64_t most_failed = 16;
static struct {
    struct name module;
    bool ended;
} failed[most_failed];
static uint64_t failed_count;

static void fail(struct copy *copy, bool ended) {
    if (copy == manager) {
        stop(copy);
        for (struct copy *other = copies; other < copies + most_copies; other++) {
            other->asked = false; // whatever the old manager was asked for is asked again
        }
        manager_start(true);
    } else {
        if (failed_count < most_failed) {
            failed[failed_count].ended = ended;
            failed[failed_count++].module = copy->module;
        }
        stop(copy);
        want();
    }
}

// A copy that has waited too long for a reply marks a module that has stopped
// answering. The one to blame is at the end of the chain of copies waiting on each
// other: the one that is not itself waiting for a reply.

static void fail_overdue(void) {
    for (struct copy *caller = copies; caller < copies + most_copies; caller++) {
        if (caller->state != awaiting ||
            ticks - caller->asked_at <= parameter_replylimit * ticks_per_second) {
            continue;
        }
        struct copy *blamed = nullptr;
        for (struct copy *link = caller; link != nullptr && link->state == awaiting;
             link = blamed) {
            blamed = nullptr;
            for (struct copy *other = copies; other < copies + most_copies; other++) {
                if (other->state != unused && other->serving == link) {
                    blamed = other;
                }
            }
        }
        if (blamed != nullptr && blamed->state != fetching) {
            // Time spent waiting for memory to come back from disk does not count.
            event(event_overdue, name_text(&blamed->module));
            fail(blamed, false);
            return;
        }
    }
}

// A module that is not running is started when something first calls it (spec
// section 8, "Startup order"). The caller waits while the manager, the next time it
// is free, is asked to start the module: the request WANT, with the name in field 1
// and in field 2 the account the caller is acting for.
static struct name wanted_now; // the module the manager is starting; empty if none

static void want(void) {
    static uint8_t request_bytes[2 * name_bytes + 16];
    struct builder request = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct name account = {};
    if (manager->state == receiving && failed_count > 0) {
        build_record(&request, failed[0].ended ? TEXT("ENDED") : TEXT("FAILED"));
        build_field(&request, name_text(&failed[0].module));
        name_set(&account, system_account);
        struct span whole = {0, (uint64_t)request_bytes, request.length};
        if (hand_over(manager, &the_core, &account, TEXT("CORE"), &whole, 1)) {
            for (uint64_t index = 1; index < failed_count; index++) {
                failed[index - 1] = failed[index];
            }
            failed_count--;
        }
    }
    for (struct copy *copy = copies; copy < copies + most_copies; copy++) {
        if (manager->state == receiving && copy->state == calling && copy->wanted.length > 0 &&
            !copy->asked) {
            request.length = 0;
            build_record(&request, TEXT("WANT"));
            build_field(&request, name_text(&copy->wanted));
            build_field(&request,
                        name_text(copy->serving != nullptr ? &copy->acting : &copy->account));
            name_set(&account, system_account);
            struct span whole = {0, (uint64_t)request_bytes, request.length};
            if (hand_over(manager, &the_core, &account, TEXT("CORE"), &whole, 1)) {
                wanted_now = copy->wanted;
                // Everyone waiting for this module has now been asked for.
                for (struct copy *other = copies; other < copies + most_copies; other++) {
                    other->asked = other->asked ||
                                   (other->state == calling &&
                                    text_same(name_text(&other->wanted), name_text(&wanted_now)));
                }
            }
        }
    }
}

// Asks the keeper, when it is free, for the page each copy in turn waits for: the
// request BRING, with the place the page is kept at, the copy's number and the address.
static void ask_keeper(void) {
    static uint8_t request_bytes[80];
    struct builder request = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct name account = {};
    for (struct copy *copy = copies; keeper != nullptr && copy < copies + most_copies; copy++) {
        uint64_t place = 0;
        if (keeper->state == receiving && copy->state == fetching && !copy->bring_asked &&
            space_kept(copy->space, copy->missing, &place)) {
            request.length = 0;
            build_record(&request, TEXT("BRING"));
            build_number(&request, field_mark, place);
            build_number(&request, field_mark, (uint64_t)(copy - copies) + 1);
            build_number(&request, field_mark, copy->missing);
            name_set(&account, system_account);
            struct span whole = {0, (uint64_t)request_bytes, request.length};
            copy->bring_asked = hand_over(keeper, &the_core, &account, TEXT("CORE"), &whole, 1);
        }
    }
}

// A copy is about to hand the core bytes of its own. If any of them have been moved
// to disk, the copy waits for them and then makes its trap again. Returns true if so.
static bool wait_for(struct copy *copy, uint64_t address, uint64_t length) {
    uint64_t place = 0;
    for (uint64_t page = address & ~(page_size - 1); copy->out_pages > 0 && page < address + length;
         page += page_size) {
        if (space_kept(copy->space, page, &place)) {
            trap_again(&copy->context);
            copy->state = fetching;
            copy->missing = page;
            copy->bring_asked = false;
            ask_keeper();
            return true;
        }
    }
    return false;
}

static void call(struct copy *caller) {
    uint8_t name_buffer[name_bytes];
    struct span name_at = {caller->space, trap_argument(&caller->context, 1),
                           trap_argument(&caller->context, 2)};
    struct text name = bring(name_at, name_buffer, sizeof name_buffer);
    struct copy *target = find(name);
    if (target == nullptr) {
        // A module an account owns runs under its name, @ and the account's (spec
        // section 6, "Modules owned by an account"): only that account's callers
        // reach it by the plain name.
        uint8_t owned_bytes[2 * name_bytes + 8];
        struct builder owned = {.bytes = owned_bytes, .capacity = sizeof owned_bytes};
        build_record(&owned, name);
        build_part(&owned, '@',
                   name_text(caller->serving != nullptr ? &caller->acting : &caller->account));
        target = find((struct text){owned_bytes + 4, owned.length - 4});
    }
    if (text_same(name, TEXT("CORE"))) {
        core_operation(caller, (struct span){caller->space, trap_argument(&caller->context, 3),
                                             trap_argument(&caller->context, 4)});
    } else if (target != nullptr && (!target->held || caller == manager)) {
        line_up(caller, target);
        take(target);
    } else if (target == nullptr && (caller == manager || name.length == 0)) {
        answer_error(caller, TEXT("No module of that name is running."));
    } else {
        // The module is not running, so the manager is asked to start it; or it is
        // being replaced, and the call waits for the new version.
        caller->state = calling;
        caller->asked = target != nullptr;
        name_set(&caller->wanted, name);
        want();
    }
}

// Leaves a posted message waiting for a copy: a request from the bytes given, made
// for the account and by the module named. Returns false if it could not be left.
static bool post_to(struct copy *target, struct span request, const struct name *account,
                    const struct name *module) {
    uint64_t page = target != nullptr && target->post_count < most_posts &&
                            request.length <= page_size - sizeof(struct post)
                        ? page_take()
                        : 0;
    if (page == 0) {
        return false;
    }
    struct post *post = memory_at(page);
    if (!space_copy(0, (uint64_t)post->bytes, request)) {
        page_give(page);
        return false;
    }
    post->next = 0;
    post->length = request.length;
    post->account = *account;
    post->module = *module;
    uint64_t *last = &target->posts;
    while (*last != 0) {
        last = &((struct post *)memory_at(*last))->next;
    }
    *last = page;
    target->post_count++;
    if (target->state == receiving) {
        offer(target);
    }
    return true;
}

// The core records its events as a module does (spec section 4, "The core"): the
// build's event() calls this, which posts the events module what the runtime
// library's function of the same name would.
void module_record(struct text name, struct text severity, struct text lowest, struct text detail) {
    uint8_t bytes[256];
    struct builder record = {.bytes = bytes, .capacity = sizeof bytes};
    struct name core = {};
    (void)lowest; // the core records few events, and all of them
    name_set(&core, TEXT("CORE"));
    build_record(&record, TEXT("RECORD"));
    build_field(&record, name);
    build_field(&record, severity);
    build_field(&record, detail);
    post_to(find(TEXT("EVENTS")), (struct span){0, (uint64_t)bytes, record.length},
            &the_core.account, &core);
}

static void post(struct copy *sender) {
    uint8_t name_buffer[name_bytes];
    struct span name_at = {sender->space, trap_argument(&sender->context, 1),
                           trap_argument(&sender->context, 2)};
    struct span request = {sender->space, trap_argument(&sender->context, 3),
                           trap_argument(&sender->context, 4)};
    struct text name = bring(name_at, name_buffer, sizeof name_buffer);
    if (text_same(name, TEXT("CORE"))) {
        // The core's settings arrive as any module's do: the request SETTINGS, each
        // record after it a parameter's name and its new value. Only the manager and
        // the parameters module send them.
        uint8_t bytes[512];
        struct text set = bring(request, bytes, sizeof bytes);
        struct text record = {};
        bool trusted =
            sender == manager || text_same(name_text(&sender->module), TEXT("PARAMETERS"));
        bool settings =
            set_next(&set, &record) && text_same(record_part(record, 0, 0, 0), TEXT("SETTINGS"));
        while (trusted && settings && set_next(&set, &record)) {
            module_setting(record_part(record, 0, 0, 0), record_part(record, 1, 0, 0), true);
        }
        trap_result(&sender->context, trusted && settings ? 1 : 0);
        return;
    }
    trap_result(&sender->context,
                post_to(find(name), request,
                        sender->serving != nullptr ? &sender->acting : &sender->account,
                        &sender->known)
                    ? 1
                    : 0);
}

// Gives a receiving copy the next thing waiting for it: a request from the core
// itself, its device's signal (the request SIGNAL), its timer running out (the
// request TIMER), a posted message, or the request of the first copy in line.
static void offer(struct copy *copy) {
    static uint8_t signal_bytes[16];
    struct builder signal = {.bytes = signal_bytes, .capacity = sizeof signal_bytes};
    if (copy->from_core[0].length > 0) {
        const struct span request[2] = {
            {0, (uint64_t)copy->from_core[0].bytes, copy->from_core[0].length},
            {0, (uint64_t)copy->from_core[1].bytes, copy->from_core[1].length},
        };
        struct name account = {};
        name_set(&account, system_account);
        hand_over(copy, &the_core, &account, TEXT("CORE"), request, 2);
        copy->from_core[0].length = 0;
    }
    if (copy == manager) {
        want();
    }
    if (copy == keeper) {
        ask_keeper();
    }
    if (copy->state == receiving && (copy->signalled || copy->timed)) {
        struct name account = {};
        name_set(&account, system_account);
        build_record(&signal, copy->signalled ? TEXT("SIGNAL") : TEXT("TIMER"));
        struct span request = {0, (uint64_t)signal_bytes, signal.length};
        hand_over(copy, nullptr, &account, TEXT("CORE"), &request, 1);
        *(copy->signalled ? &copy->signalled : &copy->timed) = false;
    }
    if (copy->state == receiving && copy->posts != 0 && !copy->held) {
        uint64_t page = copy->posts;
        const struct post *post = memory_at(page);
        struct span request = {0, (uint64_t)post->bytes, post->length};
        copy->posts = post->next;
        copy->post_count--;
        hand_over(copy, nullptr, &post->account, name_text(&post->module), &request, 1);
        page_give(page);
    }
    take(copy);
}

static void receive(struct copy *copy) {
    if (copy->serving != nullptr && copy->serving != &the_core) {
        answer_error(copy->serving, TEXT("The module gave no reply."));
    }
    copy->serving = nullptr;
    copy->state = receiving;
    offer(copy);
}

static void reply(struct copy *copy) {
    struct copy *caller = copy->serving;
    struct span bytes = {copy->space, trap_argument(&copy->context, 1),
                         trap_argument(&copy->context, 2)};
    uint8_t reply_bytes[256];
    struct text why = {};
    copy->serving = nullptr;
    if (caller == &the_core && !started_up) {
        // The manager has answered the core's START, so start-up is over.
        struct text set = bring(bytes, reply_bytes, sizeof reply_bytes);
        started_up = true;
        if (reply_failed(&set, &why)) {
            arch_serial_write(TEXT("MartinOS: start-up failed: "));
            arch_serial_write(why);
            arch_serial_write(TEXT("\n"));
        } else {
            arch_serial_write(TEXT("MartinOS started\n"));
        }
    } else if (caller == &the_core && wanted_now.length > 0) {
        // The manager has answered a WANT. Whoever still waits for that module gets
        // the manager's reason for not starting it; or, if it gave none, the module is
        // one that gets a copy for each call, and the manager is asked for the next.
        // If it answered WAIT, it will start the module when there is memory for it,
        // and the callers go on waiting.
        struct text all = bring(bytes, reply_bytes, sizeof reply_bytes);
        struct text set = all;
        struct text first = {};
        set_next(&all, &first);
        bool put_off = text_same(record_part(first, 0, 0, 0), TEXT("WAIT"));
        bool refused = !put_off && reply_failed(&set, &why);
        for (struct copy *other = copies; other < copies + most_copies; other++) {
            if (other->state == calling &&
                text_same(name_text(&other->wanted), name_text(&wanted_now))) {
                other->asked = put_off;
                if (refused) {
                    other->wanted.length = 0;
                    answer_error(other, why);
                }
            }
        }
        wanted_now.length = 0;
    } else if (caller != nullptr && caller != &the_core) {
        answer(caller, bytes);
        current = caller; // straight back to the caller
    }
}

// Chooses the copy to have the next turn, or none.
static struct copy *choose(void) {
    static uint64_t turns;
    static uint64_t last;
    bool spare = ++turns % parameter_spare == 0;
    for (uint64_t rank = 0; rank < level_count; rank++) {
        uint64_t level = spare ? level_count - 1 - rank : rank;
        for (uint64_t step = 1; step <= most_copies; step++) {
            struct copy *copy = &copies[(last + step) % most_copies];
            if (copy->state == ready && copy->level == level && copy->on == 0) {
                last = (last + step) % most_copies;
                return copy;
            }
        }
    }
    return nullptr;
}

// Makes the live context that of the copy to run next, or of a resting processor.
// The current copy keeps its turn while it can run; a copy it hands off to runs on
// what is left of that turn.
static void run(struct context *live) {
    if (current == nullptr || current->state != ready) {
        current = choose();
        turn_left = parameter_turn;
    }
    if (current != nullptr) {
        *live = current->context;
        space_enter(current->space);
    } else {
        context_idle(live);
        space_enter(0);
    }
}

bool copy_absent(struct context *live, uint64_t address) {
    uint64_t place = 0;
    if (keeper == nullptr || !space_kept(current->space, address, &place)) {
        return false;
    }
    current->context = *live;
    current->state = fetching;
    current->missing = address & ~(page_size - 1);
    current->bring_asked = false;
    ask_keeper();
    run(live);
    return true;
}

// Tells each copy whose timer has run out (spec section 6, "Scheduling and time").
static void timers(void) {
    for (struct copy *copy = copies; copy < copies + most_copies; copy++) {
        if (copy->state != unused && copy->timer_at != 0 && ticks >= copy->timer_at) {
            copy->timer_at = copy->timer_every == 0 ? 0 : ticks + copy->timer_every;
            copy->timed = true;
            if (copy->state == receiving) {
                offer(copy);
            }
        }
    }
}

bool copy_enter(void) {
    while (atomic_flag_test_and_set(&lock)) {
    }
    me = arch_processor();
    current = theirs[me].current;
    turn_left = theirs[me].turn_left;
    bool doomed = current != nullptr && current->doomed;
    if (doomed) {
        // Another processor wanted this copy stopped while it ran here.
        current->doomed = false;
        stop(current);
    }
    return !doomed;
}

void copy_gone(struct context *live) { run(live); }

void copy_leave(void) {
    for (struct copy *copy = copies; copy < copies + most_copies; copy++) {
        copy->on = copy == current ? me + 1 : copy->on == me + 1 ? 0 : copy->on;
    }
    if (current != nullptr) {
        current->last_on = me + 1;
    }
    theirs[me].current = current;
    theirs[me].turn_left = turn_left;
    atomic_flag_clear(&lock);
}

// Where each processor after the first begins, once the first has the system going:
// it readies itself and takes up whatever there is to run.
[[noreturn]] static void join(uint64_t which) {
    struct context first;
    arch_join(which);
    copy_enter();
    run(&first);
    copy_leave();
    arch_resume(&first);
}

void copy_tick(struct context *live) {
    // Time is counted on the first processor only.
    if (me != 0) {
        if (current != nullptr) {
            if (--turn_left > 0) {
                return;
            }
            current->context = *live;
            current = nullptr;
        }
        run(live);
        return;
    }
    ticks++;
    timers();
    if (ticks % ticks_per_second == 0) {
        if (current != nullptr) {
            current->context = *live;
        }
        fail_overdue();
        if (current == nullptr) {
            run(live);
            return;
        }
    }
    if (current != nullptr) {
        if (--turn_left > 0) {
            return;
        }
        current->context = *live;
        current = nullptr;
    }
    run(live);
}

void copy_trap(struct context *live) {
    uint64_t which = trap_argument(live, 0);
    bool names = which == trap_call || which == trap_call_own || which == trap_post;
    current->context = *live;
    // What the trap hands the core must be in memory: a name and a request, or a reply.
    if ((names && (wait_for(current, trap_argument(live, 1), trap_argument(live, 2)) ||
                   wait_for(current, trap_argument(live, 3), trap_argument(live, 4)))) ||
        (which == trap_reply &&
         wait_for(current, trap_argument(live, 1), trap_argument(live, 2)))) {
        run(live);
        return;
    }
    switch (which) {
    case trap_call:
    case trap_call_own:
        call(current);
        break;
    case trap_receive:
        receive(current);
        break;
    case trap_reply:
        reply(current);
        break;
    case trap_post:
        post(current);
        break;
    case trap_wait:
        current->state = current->signalled ? ready : waiting;
        current->signalled = false;
        break;
    case trap_port:
        if (trap_argument(live, 1) - current->ports >= current->port_count) {
            fail(current, false); // not a port of its device
            break;
        }
        trap_result(&current->context,
                    arch_port(trap_argument(live, 1), (uint8_t)trap_argument(live, 2),
                              trap_argument(live, 3) != 0));
        break;
    case trap_end:
        fail(current, true);
        break;
    default:
        fail(current, false);
    }
    run(live);
}

void copy_signal(struct context *live, uint64_t line) {
    struct copy *copy = &copies[line < most_copies ? line : 0];
    if (line >= most_copies || copy->state == unused) {
        return;
    }
    copy->signalled = true;
    if (copy->state == waiting) {
        copy->signalled = false;
        copy->state = ready;
    } else if (copy->state == receiving) {
        offer(copy);
    }
    if (copy->state == ready && current != copy && copy->on == 0) {
        // Its device is waiting on it, so it runs at once.
        if (current != nullptr) {
            current->context = *live;
        }
        current = copy;
        run(live);
    }
}

void copy_fault(struct context *live) {
    event(event_faulted, name_text(&current->module));
    fail(current, false);
    run(live);
}

[[noreturn]] void copies_start(const struct handover *handover) {
    handed = handover;
    name_set(&the_core.account, system_account);
    // The core's own settings, as the bundle holds them (spec section 8, "Startup
    // order"), unless a recovery start was chosen.
    struct text record = {};
    for (struct text rest = {handed->bundle, handed->bundle_bytes};
         !handed->recovery && set_next(&rest, &record);) {
        struct text setting = record_part(record, 1, 0, 0);
        if (text_same(record_part(record, 0, 0, 0), TEXT("PARAMETERS")) && setting.length > 5 &&
            text_same((struct text){setting.bytes, 5}, TEXT("CORE."))) {
            module_setting((struct text){setting.bytes + 5, setting.length - 5},
                           record_part(record, 2, 0, 0), true);
        }
    }
    struct text why = manager_start(false);
    if (why.length > 0) {
        arch_serial_write(TEXT("MartinOS: start-up failed: "));
        arch_serial_write(why);
        arch_serial_write(TEXT("\n"));
        arch_halt();
    }
    arch_clock_start(ticks_per_second);
    for (uint64_t which = 1; which < handed->processors && which < most_processors; which++) {
        handed->processor_start(which, join);
    }
    struct context first;
    copy_enter();
    run(&first);
    copy_leave();
    arch_resume(&first);
}
