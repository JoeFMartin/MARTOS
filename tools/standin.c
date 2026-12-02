// A stand-in for the core, so that one module can run alone on the development
// computer (spec section 9, "Building, running and testing"). It is linked with the
// module in place of the runtime library's trap, feeds the module the requests of a
// test file and compares the module's replies with the ones the file expects.
//
//     standin <test file> [disk image]
//
// A test file is lines:
//     # a comment
//     = ACCOUNT          the account the following requests are made for (SYSTEM at first)
//     from MODULE        the module the following requests come from (TEST at first)
//     > record           a record of a request; the first is the request itself
//     < record           a record of the reply expected
//     repeat N           the next request is made N times; {#} in its lines is the count
//     timer              the module's timer runs out: the core's request TIMER
//     crash N            the disk takes N more runs of blocks and then no more, as if
//                        the power had gone; the module is not told
//     screen HASH        what the display module's screen shows must be this: a number
//                        made from its pixels, 16 hexadecimal digits (a wrong one is
//                        answered with the right one)
// test.py adds one more: at a line "restart" the module is started afresh, with the
// disk as the lines before left it.
// In a record ^ is the field mark, ] the value mark and \ the subvalue mark, %XX is
// the byte with that hexadecimal code, and {N*text} is text repeated N times. In a
// reply expected, * stands for any run of bytes, for what differs from run to run.
//
// The module's calls to other modules are answered here: CORE gives memory and the
// time, an I/O port always reads as 1, and NVME is the disk image, in blocks of 512 bytes. Any
// other module is started as a process of its own from the program beside this one that bears its
// name, and stays until the test ends. A module that drives the display gets a screen of 1280 by
// 800 pixels at device_base; when the environment names a file in MARTINOS_SCREEN, the display
// module's screen is written there at the end, as a PPM picture.
//
// When the environment names a file in MARTINOS_REPLIES, replies are not checked but
// kept there, each whole: a line "request N", then its records as a test file writes
// them, with every byte that is not a letter, a digit or plain punctuation as %XX. The
// build reads what a disk holds that way (build.py, asked).
//
// Compiled with BUILT defined, no module is linked in. The module is one the system's
// own compiler built (spec section 10): the environment names it in MARTINOS_MODULE and
// the file holding its image in MARTINOS_CODE. And
//     standin --code MODULE <disk image> <file> ACCOUNT
// writes the image of a module installed on a disk, for an account, to a file.
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#undef TEXT // Windows has a TEXT of its own; the one meant here is the runtime library's

#include "abi.h"
#ifdef BUILT
#define module_name linked_name // no module is linked in, so its name is learnt at the start
#endif
#include "module.h"
#ifdef BUILT
#undef module_name
static struct text module_name;
#endif

uint64_t core_trap(enum trap operation, uint64_t first, uint64_t second, uint64_t third,
                   uint64_t fourth);
[[noreturn]] void module_entry(void);

enum { region_bytes = 64 << 20, disk_block = 512, line_bytes = 16 << 20 };

static FILE *test;
static FILE *disk;
static long long disk_runs = -1;    // how many more runs the disk will take; below 0, any number
static char account[64] = "SYSTEM"; // the account the test's requests are made for
static char acting[64] = "SYSTEM";  // the account the request being handled is made for
static char from[64] = "TEST";      // the module the test's requests come from
static bool delivering_post;        // the next request sent to a module is a posted one
static char pending[line_bytes];    // a line read but not yet used
static bool have_pending;
static uint8_t *expected;
static uint64_t expected_length;
static long repeat_at;     // where in the test file the repeated request starts
static uint64_t remaining; // how many more times it is to be made
static uint64_t iteration; // which time this is, from 1
static uint64_t request_length;
static uint64_t steps;
static uint64_t failures;

static void stop(const char *why) {
    fprintf(stderr, "standin: %s\n", why);
    exit(2);
}

// Adds one record of a test file to a set, turning the file's marks into real ones.
static uint64_t add_record(uint8_t *set, uint64_t length, const char *text) {
    uint8_t *start = set + length + 4;
    uint8_t *to = start;
    for (const char *at = text; *at != '\0' && *at != '\n' && *at != '\r'; at++) {
        if (*at == '{' && strncmp(at, "{#}", 3) == 0) {
            to += sprintf((char *)to, "%llu", (unsigned long long)iteration);
            at += 2;
        } else if (*at == '{') {
            char *star;
            unsigned long times = strtoul(at + 1, &star, 10);
            const char *end = strchr(star, '}');
            if (*star != '*' || end == NULL) {
                stop("a { without N*text}");
            }
            for (unsigned long count = 0; count < times; count++) {
                memcpy(to, star + 1, (size_t)(end - star - 1));
                to += end - star - 1;
            }
            at = end;
        } else if (*at == '%') {
            unsigned byte = 0;
            sscanf(at + 1, "%2x", &byte);
            *to++ = (uint8_t)byte;
            at += 2;
        } else {
            *to++ = *at == '^'    ? field_mark
                    : *at == ']'  ? value_mark
                    : *at == '\\' ? subvalue_mark
                                  : (uint8_t)*at;
        }
    }
    uint32_t record_length = (uint32_t)(to - start);
    memcpy(set + length, &record_length, 4);
    return length + 4 + record_length;
}

// Shows a set the way a test file writes it: the first 300 bytes of each record, for
// reading; or, exactly, each record whole, with the characters that stand for marks
// in a test file written as %XX too, so that it reads back as the same bytes.
static void show(FILE *to, const char *label, struct text set, bool exactly) {
    struct text record = {};
    while (set_next(&set, &record)) {
        fprintf(to, "    %s ", label);
        for (uint64_t at = 0; at < record.length && (exactly || at < 300); at++) {
            uint8_t byte = record.bytes[at];
            if (byte == field_mark || byte == value_mark || byte == subvalue_mark) {
                fputc(byte == field_mark ? '^' : byte == value_mark ? ']' : '\\', to);
            } else if (byte < 0x20 || byte > 0x7e || byte == '%' ||
                       (exactly && strchr("^]\\{}", byte) != NULL)) {
                fprintf(to, "%%%02X", byte);
            } else {
                fputc(byte, to);
            }
        }
        fprintf(to, record.length > 300 && !exactly ? "... (%llu bytes)\n" : "\n",
                (unsigned long long)record.length);
    }
}

// Requests posted and not yet delivered, because the module they are for was busy.
struct posted {
    char account[64];
    char caller[64];
    char target[64];
    uint8_t *request;
    uint64_t length;
};
static struct posted posts[256];
static int post_count;
static uint64_t post_changes; // goes up whenever the list of waiting posts changes
static bool unchecked;        // the module under test is handling a post, whose reply nobody sees

// Writes the record that leads every request: the account, and the module that asks.
static uint64_t stamp(uint8_t *to, struct text module) {
    struct builder builder = {.bytes = to, .capacity = 200};
    build_record(&builder, (struct text){(const uint8_t *)acting, strlen(acting)});
    build_field(&builder, module);
    return builder.length;
}

// The screen a module that drives the display is given.
enum { screen_wide = 1280, screen_high = 800 };

// Reads the next request into the inbox and the reply expected into expected. A
// request is its lines starting with >, then the lines starting with <.
static uint64_t next_request(void) {
    static char line[line_bytes];
    uint8_t *inbox = (uint8_t *)inbox_base;
    uint64_t length = 0;
    enum { before, in_request, in_reply } phase = before;
    for (int index = 0; index < post_count; index++) {
        // A post for the module under test comes before the test file's next request.
        struct posted post = posts[index];
        if (text_same((struct text){(const uint8_t *)post.target, strlen(post.target)},
                      module_name)) {
            memmove(&posts[index], &posts[index + 1],
                    (size_t)(post_count - index - 1) * sizeof *posts);
            post_count--;
            strcpy(acting, post.account);
            length = stamp(inbox, (struct text){(const uint8_t *)post.caller, strlen(post.caller)});
            strcpy(acting, "SYSTEM");
            memcpy(inbox + length, post.request, post.length);
            free(post.request);
            unchecked = true;
            return length + post.length;
        }
    }
    if (remaining > 0) {
        fseek(test, repeat_at, SEEK_SET);
        have_pending = false;
        iteration++;
    } else {
        iteration = 0;
    }
    expected_length = 0;
    for (;;) {
        if (have_pending) {
            strcpy(line, pending);
            have_pending = false;
        } else if (fgets(line, line_bytes, test) == NULL) {
            break;
        }
        if (line[0] == '>' && phase != in_reply) {
            if (phase == before) {
                strcpy(acting, account);
                length = stamp(inbox, (struct text){(const uint8_t *)from, strlen(from)});
            }
            length = add_record(inbox, length, line + 2);
            phase = in_request;
        } else if (line[0] == '<' && phase != before) {
            expected_length = add_record(expected, expected_length, line + 2);
            phase = in_reply;
        } else if (phase != before) {
            strcpy(pending, line); // this line belongs to what comes next
            have_pending = true;
            break;
        } else if (line[0] == '=') {
            sscanf(line + 1, "%63s", account);
        } else if (strncmp(line, "from ", 5) == 0) {
            sscanf(line + 5, "%63s", from);
        } else if (strncmp(line, "timer", 5) == 0) {
            strcpy(acting, "SYSTEM");
            length = add_record(inbox, stamp(inbox, TEXT("CORE")), "TIMER");
            unchecked = true;
            return length;
        } else if (strncmp(line, "crash ", 6) == 0) {
            disk_runs = strtoll(line + 6, NULL, 10);
        } else if (strncmp(line, "screen ", 7) == 0) {
            uint64_t shown = text_hash((struct text){(const uint8_t *)device_base,
                                                     (uint64_t)screen_wide * screen_high * 4});
            steps++;
            if (shown != strtoull(line + 7, NULL, 16)) {
                failures++;
                fprintf(stderr,
                        "check %llu: the screen is not the one expected\n    screen %016llx\n",
                        (unsigned long long)steps, (unsigned long long)shown);
            }
        } else if (strncmp(line, "repeat ", 7) == 0) {
            remaining = strtoull(line + 7, NULL, 10);
            iteration = 1;
            repeat_at = ftell(test);
        }
    }
    if (phase == before) {
        printf("%llu requests, %llu wrong\n", (unsigned long long)steps,
               (unsigned long long)failures);
        exit(failures == 0 ? 0 : 1);
    }
    remaining -= remaining > 0 ? 1 : 0;
    steps++;
    request_length = length;
    return length;
}

// Says whether text is what a pattern describes, where * in the pattern stands for
// any run of bytes.
static bool matches(struct text pattern, struct text text) {
    while (pattern.length > 0 && pattern.bytes[0] != '*') {
        if (text.length == 0 || text.bytes[0] != pattern.bytes[0]) {
            return false;
        }
        pattern = (struct text){pattern.bytes + 1, pattern.length - 1};
        text = (struct text){text.bytes + 1, text.length - 1};
    }
    if (pattern.length == 0) {
        return text.length == 0;
    }
    for (uint64_t skipped = 0; skipped <= text.length; skipped++) {
        if (matches((struct text){pattern.bytes + 1, pattern.length - 1},
                    (struct text){text.bytes + skipped, text.length - skipped})) {
            return true;
        }
    }
    return false;
}

static void check_reply(struct text reply) {
    struct text wanted = {expected, expected_length};
    struct text wanted_left = wanted;
    struct text reply_left = reply;
    struct text wanted_record = {};
    struct text reply_record = {};
    bool same = true;
    if (unchecked) {
        unchecked = false;
        return;
    }
    const char *kept = getenv("MARTINOS_REPLIES");
    if (kept != NULL) {
        FILE *file = fopen(kept, "ab");
        if (file == NULL) {
            stop("the replies cannot be kept in the file MARTINOS_REPLIES names");
        }
        fprintf(file, "request %llu\n", (unsigned long long)steps);
        show(file, "<", reply, true);
        fclose(file);
        return;
    }
    while (same && set_next(&wanted_left, &wanted_record)) {
        same = set_next(&reply_left, &reply_record) && matches(wanted_record, reply_record);
    }
    if (!same || reply_left.length > 0) {
        failures++;
        fprintf(stderr, "request %llu: the reply is not the one expected\n",
                (unsigned long long)steps);
        show(stderr, "<", wanted, false);
        show(stderr, "got", reply, false);
        show(stderr, ">", (struct text){(const uint8_t *)inbox_base, request_length}, false);
    }
}

// The other modules. Each is this same program linked with that module, started with
// --serve, and spoken to over its standard input and output in frames: a kind, a
// length as eight bytes, and that many bytes.
//     Q  a request for the module: the account's record and then the request
//     R  the module's reply
//     C  a call the module makes: the called module's name, a zero byte, the request
//     O  the same, made for the module's own account
//     A  the answer to that call
//     P  a request the module posts, in the same two frames as a call; it gets no answer
// The program started by hand is the hub. Every call comes to it, so there is one of
// each module and one disk, as in the real system.
struct other {
    char name[64];
    HANDLE to;
    HANDLE from;
    bool busy; // it is in the middle of a request
};
static struct other others[32];
static bool own_call; // the call being passed up to the hub is for the module's own account
static int other_count;
static bool serving; // this process is one of the others
static HANDLE hub_in;
static HANDLE hub_out;

static void frame_write(HANDLE to, char kind, struct text first, struct text second) {
    DWORD written = 0;
    uint64_t length = first.length + second.length;
    if (!WriteFile(to, &kind, 1, &written, NULL) || !WriteFile(to, &length, 8, &written, NULL) ||
        !WriteFile(to, first.bytes, (DWORD)first.length, &written, NULL) ||
        !WriteFile(to, second.bytes, (DWORD)second.length, &written, NULL)) {
        stop("a module's process has gone");
    }
}

static bool read_all(HANDLE from, void *to, uint64_t length) {
    for (DWORD got = 0; length > 0; length -= got, to = (char *)to + got) {
        if (!ReadFile(from, to, (DWORD)length, &got, NULL) || got == 0) {
            return false;
        }
    }
    return true;
}

// Reads a frame into memory the caller frees. Returns false when the other end has gone.
static bool frame_read(HANDLE from, char *kind, uint8_t **bytes, uint64_t *length) {
    if (!read_all(from, kind, 1) || !read_all(from, length, 8)) {
        return false;
    }
    *bytes = malloc(*length + 1);
    return *bytes != NULL && read_all(from, *bytes, *length);
}

static uint64_t answer(struct text caller, struct text module, struct text request, uint8_t *to,
                       bool own);

static void post_add(struct text caller, struct text target, struct text request) {
    struct posted *post = &posts[post_count < 256 ? post_count++ : 255];
    memset(post, 0, sizeof *post);
    strcpy(post->account, acting);
    memcpy(post->caller, caller.bytes, caller.length < 63 ? caller.length : 63);
    memcpy(post->target, target.bytes, target.length < 63 ? target.length : 63);
    post_changes++;
    post->request = malloc(request.length + 1);
    post->length = request.length;
    memcpy(post->request, request.bytes, request.length);
}

static void posts_deliver(void);

// Returns the process of another module, starting it if it is not running yet.
static struct other *other_for(struct text module) {
    char name[64] = "";
    char command[MAX_PATH + 100];
    for (uint64_t at = 0; at < module.length && at < sizeof name - 1; at++) {
        name[at] = (char)tolower(module.bytes[at]);
    }
    for (int index = 0; index < other_count; index++) {
        if (strcmp(others[index].name, name) == 0) {
            return &others[index];
        }
    }
    GetModuleFileNameA(NULL, command, MAX_PATH);
    sprintf(strrchr(command, '\\') + 1, "%s.exe --serve", name);
    SECURITY_ATTRIBUTES inherited = {.nLength = sizeof inherited, .bInheritHandle = TRUE};
    HANDLE its_in, its_out;
    struct other *other = &others[other_count];
    PROCESS_INFORMATION process;
    if (other_count == 32 || !CreatePipe(&its_in, &other->to, &inherited, 1 << 20) ||
        !CreatePipe(&other->from, &its_out, &inherited, 1 << 20)) {
        return NULL;
    }
    SetHandleInformation(other->to, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(other->from, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOA start = {.cb = sizeof start,
                          .dwFlags = STARTF_USESTDHANDLES,
                          .hStdInput = its_in,
                          .hStdOutput = its_out,
                          .hStdError = GetStdHandle(STD_ERROR_HANDLE)};
    if (!CreateProcessA(NULL, command, NULL, NULL, TRUE, 0, NULL, NULL, &start, &process)) {
        return NULL;
    }
    CloseHandle(its_in);
    CloseHandle(its_out);
    strcpy(other->name, name);
    other_count++;
    if (strcmp(name, "display") == 0) {
        // Play the manager's part: tell it to drive the screen.
        static uint8_t drive[300];
        static uint8_t dropped[300];
        struct builder request = {.bytes = drive, .capacity = sizeof drive};
        build_record(&request, TEXT("DRIVE"));
        build_number(&request, field_mark, device_base);
        build_record(&request, TEXT("DISPLAY"));
        build_field(&request, TEXT("DISPLAY"));
        build_text(&request, TEXT("\xfe\xfe\xfe\xfe"));
        build_number(&request, 0, screen_wide);
        build_number(&request, value_mark, screen_high);
        build_number(&request, value_mark, screen_wide * 4);
        build_number(&request, value_mark, 4);
        answer(TEXT("MANAGER"), module, built(&request), dropped, true);
    }
    return other;
}

// Delivers each waiting post whose module is free. One for the module under test
// waits until that module next asks for a request.
static void posts_deliver(void) {
    for (int index = 0; index < post_count; index++) {
        struct posted post = posts[index];
        struct text target = {(const uint8_t *)post.target, strlen(post.target)};
        uint64_t changes = post_changes;
        struct other *other = text_same(target, module_name) || serving ? NULL : other_for(target);
        if (post_changes != changes) {
            index = -1; // starting that module delivered or added posts: look again
            continue;
        }
        if (other == NULL || other->busy) {
            continue;
        }
        memmove(&posts[index], &posts[index + 1], (size_t)(post_count - index - 1) * sizeof *posts);
        post_count--;
        post_changes++;
        index = -1; // delivering may add posts and deliver others: start again
        // The post bears the account it was made for; what its receiver then does, it
        // does for its own account.
        char saved[64];
        uint8_t *dropped = malloc(region_bytes);
        strcpy(saved, acting);
        strcpy(acting, post.account);
        delivering_post = true;
        answer((struct text){(const uint8_t *)post.caller, strlen(post.caller)}, target,
               (struct text){post.request, post.length}, dropped, false);
        strcpy(acting, saved);
        free(dropped);
        free(post.request);
    }
}

// The disk driver, as far as the storage engine can tell.
static void answer_disk(struct text record, struct text request, struct builder *reply) {
    static uint8_t block[disk_block];
    struct text operation = record_part(record, 0, 0, 0);
    if (text_same(operation, TEXT("SIZE"))) {
        fseek(disk, 0, SEEK_END);
        build_record(reply, TEXT("SIZE"));
        build_number(reply, field_mark, (uint64_t)_ftelli64(disk) / disk_block);
        build_number(reply, field_mark, disk_block);
    }
    if (text_same(operation, TEXT("PARTITION"))) {
        // As the driver does it: the table in block 1 says where its entries are.
        static uint8_t entries[128 * 128];
        uint64_t entries_at = 0;
        _fseeki64(disk, disk_block + 72, SEEK_SET);
        fread(&entries_at, 8, 1, disk);
        _fseeki64(disk, (long long)entries_at * disk_block, SEEK_SET);
        fread(entries, 1, sizeof entries, disk);
        for (const uint8_t *entry = entries; entry < entries + sizeof entries; entry += 128) {
            if (text_same((struct text){entry, 16}, record_part(record, 1, 0, 0))) {
                uint64_t first = 0;
                uint64_t last = 0;
                memcpy(&first, entry + 32, 8);
                memcpy(&last, entry + 40, 8);
                build_record(reply, TEXT("PARTITION"));
                build_number(reply, field_mark, first);
                build_number(reply, field_mark, last + 1 - first);
                return;
            }
        }
        reply_error(reply, TEXT("The disk has no such partition."));
        return;
    }
    bool write = text_same(operation, TEXT("WRITE"));
    bool read = text_same(operation, TEXT("READ"));
    for (uint64_t run = 1; (read || write) && record_part(record, 1, run, 0).length > 0; run++) {
        struct text data = {};
        uint64_t blocks = text_number(record_part(record, 2, run, 0));
        _fseeki64(disk, (long long)text_number(record_part(record, 1, run, 0)) * disk_block,
                  SEEK_SET);
        if (write) {
            set_next(&request, &data);
            data = record_raw(data);
            if (disk_runs != 0) {
                fwrite(data.bytes, 1, data.length, disk);
                disk_runs -= disk_runs > 0 ? 1 : 0;
            }
        } else {
            build_record(reply, TEXT("DATA"));
            build_field(reply, (struct text){});
            for (uint64_t count = 0; count < blocks; count++) {
                if (fread(block, 1, disk_block, disk) != disk_block) {
                    reply_error(reply, TEXT("The disk could not read or write those blocks."));
                    return;
                }
                build_text(reply, (struct text){block, disk_block});
            }
        }
    }
    fflush(disk);
}

// Answers a call one module makes to another, writing the reply where asked, and
// returns its length. The call is made for the account being acted for, as are the
// calls the called module makes in its turn; or for the system account, if the
// caller asked to act for its own.
static uint64_t answer_acting(struct text caller, struct text module, struct text request,
                              uint8_t *to);

static uint64_t answer(struct text caller, struct text module, struct text request, uint8_t *to,
                       bool own) {
    char saved[64];
    strcpy(saved, acting);
    if (own) {
        strcpy(acting, "SYSTEM");
    }
    uint64_t length = answer_acting(caller, module, request, to);
    strcpy(acting, saved);
    return length;
}

static uint64_t answer_acting(struct text caller, struct text module, struct text request,
                              uint8_t *to) {
    struct builder reply = {.bytes = to, .capacity = region_bytes};
    struct text rest = request;
    struct text record = {};
    set_next(&rest, &record);
    build_record(&reply, TEXT("OK"));
    struct text core_asks = record_part(record, 0, 0, 0);
    bool local = text_same(core_asks, TEXT("MEMORY")) || text_same(core_asks, TEXT("TIME")) ||
                 text_same(core_asks, TEXT("TIMER")) || text_same(core_asks, TEXT("CLOCK"));
    if (text_same(module, TEXT("CORE")) && (local || !serving)) {
        if (text_same(core_asks, TEXT("ACCOUNT"))) {
            // The module moved is taken to be the one the test's requests come from.
            struct text name = record_part(record, 2, 0, 0);
            memset(account, 0, sizeof account);
            memcpy(account, name.bytes, name.length < 63 ? name.length : 63);
        }
        static uint64_t clock;
        static uint64_t clock_set;
        if (text_same(core_asks, TEXT("CLOCK"))) {
            clock_set = text_number(record_part(record, 1, 0, 0));
        }
        if (text_same(core_asks, TEXT("TIME"))) {
            // The time is how often it has been asked, so that tests always go the same
            // way: that many hundredths of a second, and that many seconds after the
            // time the module set as a clock's driver, if it did.
            build_record(&reply, TEXT("TIME"));
            build_number(&reply, field_mark, ++clock);
            build_number(&reply, field_mark, clock_set + clock);
        }
        if (text_same(record_part(record, 0, 0, 0), TEXT("MEMORY"))) {
            void *memory = VirtualAlloc(NULL, text_number(record_part(record, 1, 0, 0)),
                                        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            build_record(&reply, TEXT("AT"));
            build_number(&reply, field_mark, (uint64_t)(uintptr_t)memory);
        }
        return reply.length;
    }
    if (serving) {
        // Pass the call up to the hub and wait for its answer.
        char kind;
        uint8_t *bytes;
        uint64_t length;
        frame_write(hub_out, own_call ? 'O' : 'C', module, (struct text){(const uint8_t *)"", 1});
        frame_write(hub_out, 'c', request, (struct text){});
        if (!frame_read(hub_in, &kind, &bytes, &length)) {
            exit(0);
        }
        memcpy(to, bytes, length);
        free(bytes);
        return length;
    }
    if (text_same(module, TEXT("NVME")) && disk != NULL) {
        answer_disk(record, rest, &reply);
        return reply.length;
    }
    struct other *other = other_for(module);
    if (other == NULL) {
        reply_error(&reply, TEXT("No module of that name is running."));
        return reply.length;
    }
    uint8_t stamped[200];
    other->busy = true;
    frame_write(other->to, 'Q', (struct text){stamped, stamp(stamped, caller)}, request);
    if (delivering_post) {
        delivering_post = false;
        strcpy(acting, "SYSTEM");
    }
    for (;;) {
        char kind;
        uint8_t *bytes;
        uint8_t *called;
        uint64_t length;
        uint64_t called_length;
        if (!frame_read(other->from, &kind, &bytes, &length)) {
            reply_error(&reply, TEXT("The module stopped."));
            return reply.length;
        }
        if (kind == 'R') {
            memcpy(to, bytes, length);
            free(bytes);
            other->busy = false;
            posts_deliver();
            return length;
        }
        // It called another module, or posted to one: the name came in this frame, the
        // request comes in the next.
        char first_kind = kind;
        if (!frame_read(other->from, &kind, &called, &called_length)) {
            stop("a module's process has gone");
        }
        char name[64] = "";
        for (uint64_t at = 0; other->name[at] != 0; at++) {
            name[at] = (char)toupper(other->name[at]);
        }
        if (first_kind == 'P') {
            post_add((struct text){(const uint8_t *)name, strlen(name)},
                     (struct text){bytes, length - 1}, (struct text){called, called_length});
            free(called);
            free(bytes);
            continue;
        }
        uint8_t *answered = malloc(region_bytes);
        uint64_t answered_length = answer(
            (struct text){(const uint8_t *)name, strlen(name)}, (struct text){bytes, length - 1},
            (struct text){called, called_length}, answered, first_kind == 'O');
        frame_write(other->to, 'A', (struct text){answered, answered_length}, (struct text){});
        free(answered);
        free(called);
        free(bytes);
    }
}

uint64_t core_trap(enum trap operation, uint64_t first, uint64_t second, uint64_t third,
                   uint64_t fourth) {
    char kind;
    uint8_t *bytes;
    uint64_t length;
    switch (operation) {
    case trap_receive:
        if (!serving) {
            return next_request();
        }
        if (!frame_read(hub_in, &kind, &bytes, &length)) {
            exit(0);
        }
        memcpy((void *)inbox_base, bytes, length);
        free(bytes);
        return length;
    case trap_reply:
        if (serving) {
            frame_write(hub_out, 'R', (struct text){(const uint8_t *)first, second},
                        (struct text){});
        } else {
            check_reply((struct text){(const uint8_t *)first, second});
        }
        return 0;
    case trap_call:
    case trap_call_own:
        own_call = operation == trap_call_own;
        return answer(module_name, (struct text){(const uint8_t *)first, second},
                      (struct text){(const uint8_t *)third, fourth}, (uint8_t *)reply_base,
                      own_call);
    case trap_post:
        if (serving) {
            frame_write(hub_out, 'P', (struct text){(const uint8_t *)first, second},
                        (struct text){(const uint8_t *)"", 1});
            frame_write(hub_out, 'c', (struct text){(const uint8_t *)third, fourth},
                        (struct text){});
        } else {
            post_add(module_name, (struct text){(const uint8_t *)first, second},
                     (struct text){(const uint8_t *)third, fourth});
            posts_deliver();
        }
        return 1;
    case trap_wait:
        return 0;
    case trap_port:
        return 1;
    case trap_end:
        if (serving) {
            exit(0);
        }
        return 0;
    }
    return 0;
}

// Writes the display module's screen to the file the environment names, if any.
static void save_screen(void) {
    const char *path = getenv("MARTINOS_SCREEN");
    FILE *file = path != NULL && text_same(module_name, TEXT("DISPLAY")) ? fopen(path, "wb") : NULL;
    if (file != NULL) {
        const uint8_t *pixel = (const uint8_t *)device_base;
        fprintf(file, "P6 %d %d 255\n", screen_wide, screen_high);
        for (int count = 0; count < screen_wide * screen_high; count++, pixel += 4) {
            fputc(pixel[2], file);
            fputc(pixel[1], file);
            fputc(pixel[0], file);
        }
        fclose(file);
    }
}

#ifdef BUILT
// The module's image is entered as the core would enter it. Where it traps into the
// core the processor stops it, this computer's system not knowing that trap, and the
// trap is carried out here: the arguments are in rdi, rsi, rdx, rcx and r8, and the
// result goes in rax (runtime/abi.h).
static uint64_t image_from, image_to;

static LONG CALLBACK trapped(EXCEPTION_POINTERS *stopped) {
    CONTEXT *at = stopped->ContextRecord;
    const uint8_t *instruction = (const uint8_t *)at->Rip;
    if (at->Rip < image_from || at->Rip >= image_to || instruction[0] != 0xcd ||
        instruction[1] != 0x80) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    at->Rax = core_trap((enum trap)at->Rdi, at->Rsi, at->Rdx, at->Rcx, at->R8);
    at->Rip += 2;
    return EXCEPTION_CONTINUE_EXECUTION;
}

[[noreturn]] void module_entry(void) {
    // The image is an ELF file: at 24 its entry, at 32 where its programs are, at 56 how
    // many; of each program, at 0 its type (1: to be loaded), at 8 where it is in the
    // file, at 16 its address, at 32 its bytes in the file and at 40 its bytes in memory.
    const char *path = getenv("MARTINOS_CODE");
    FILE *file = path != NULL ? fopen(path, "rb") : NULL;
    static uint8_t image[16 << 20];
    uint64_t length = file != NULL ? fread(image, 1, sizeof image, file) : 0;
    uint64_t entry = 0, programs = 0;
    uint16_t program_count = 0;
    if (length < 64) {
        stop("MARTINOS_CODE names no image");
    }
    memcpy(&entry, image + 24, 8);
    memcpy(&programs, image + 32, 8);
    memcpy(&program_count, image + 56, 2);
    image_from = UINT64_MAX;
    for (int pass = 0; pass < 2; pass++) {
        for (uint64_t index = 0; index < program_count; index++) {
            const uint8_t *program = image + programs + index * 56;
            uint64_t at = 0, address = 0, file_bytes = 0, memory_bytes = 0;
            memcpy(&at, program + 8, 8);
            memcpy(&address, program + 16, 8);
            memcpy(&file_bytes, program + 32, 8);
            memcpy(&memory_bytes, program + 40, 8);
            if (program[0] != 1) {
                continue;
            }
            if (pass == 0) {
                image_from = address < image_from ? address : image_from;
                image_to = address + memory_bytes > image_to ? address + memory_bytes : image_to;
            } else {
                memcpy((void *)address, image + at, file_bytes);
            }
        }
        image_from &= ~(uint64_t)0xffff;
        if (pass == 0 && VirtualAlloc((void *)image_from, image_to - image_from,
                                      MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE) == NULL) {
            stop("the image cannot be put where it says");
        }
    }
    AddVectoredExceptionHandler(1, trapped);
    ((void (*)(void))entry)();
    exit(0);
}

// Writes the image of a module installed on the disk to a file.
static void code_out(const char *name, const char *path) {
    static uint8_t request[256];
    struct builder ask = {.bytes = request, .capacity = sizeof request};
    uint8_t *answered = malloc(region_bytes);
    struct text record = {};
    struct text why = {};
    build_record(&ask, TEXT("READ"));
    build_field(&ask, TEXT("CODE"));
    build_field(&ask, (struct text){(const uint8_t *)name, strlen(name)});
    struct text reply = {answered,
                         answer(TEXT("TEST"), TEXT("STORAGE"), built(&ask), answered, false)};
    FILE *file = fopen(path, "wb");
    if (reply_failed(&reply, &why) || !set_next(&reply, &record) || file == NULL) {
        stop("the disk has no such module, or the file cannot be written");
    }
    struct text code = record_raw(set_find(record_raw(record), TEXT("CODE")));
    fwrite(code.bytes, 1, code.length, file);
    fclose(file);
}
#endif

int main(int count, char **arguments) {
    serving = count == 2 && strcmp(arguments[1], "--serve") == 0;
    hub_in = GetStdHandle(STD_INPUT_HANDLE);
    hub_out = GetStdHandle(STD_OUTPUT_HANDLE);
#ifdef BUILT
    const char *named = getenv("MARTINOS_MODULE");
    module_name = (struct text){(const uint8_t *)named, named != NULL ? strlen(named) : 0};
    if (count == 6 && strcmp(arguments[1], "--code") == 0) {
        if ((disk = fopen(arguments[3], "r+b")) == NULL) {
            stop("the disk image cannot be opened");
        }
        strncpy(acting, arguments[5], sizeof acting - 1);
        code_out(arguments[2], arguments[4]);
        return 0;
    }
#endif
    if (!serving && (count < 2 || (test = fopen(arguments[1], "rb")) == NULL)) {
        stop("usage: standin <test file> [disk image]");
    }
    if (count > 2 && (disk = fopen(arguments[2], "r+b")) == NULL) {
        stop("the disk image cannot be opened");
    }
    expected = malloc(region_bytes);
    if (expected == NULL ||
        VirtualAlloc((void *)inbox_base, region_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) ==
            NULL ||
        VirtualAlloc((void *)reply_base, region_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) ==
            NULL ||
        VirtualAlloc((void *)device_base, region_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) ==
            NULL) {
        stop("no memory");
    }
    atexit(save_screen);
    module_entry();
}
