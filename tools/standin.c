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
//     > record           a record of a request; the first is the request itself
//     < record           a record of the reply expected
//     repeat N           the next request is made N times; {#} in its lines is the count
// In a record ^ is the field mark, ] the value mark and \ the subvalue mark, %XX is
// the byte with that hexadecimal code, and {N*text} is text repeated N times.
//
// The module's calls to other modules are answered here: CORE gives memory, and NVME
// is the disk image, in blocks of 512 bytes. Nothing else is running.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#undef TEXT // Windows has a TEXT of its own; the one meant here is the runtime library's

#include "abi.h"
#include "record.h"

uint64_t core_trap(enum trap operation, uint64_t first, uint64_t second, uint64_t third,
                   uint64_t fourth);
[[noreturn]] void module_entry(void);

enum { region_bytes = 64 << 20, disk_block = 512, line_bytes = 16 << 20 };

static FILE *test;
static FILE *disk;
static char account[64] = "SYSTEM";
static char pending[line_bytes]; // a line read but not yet used
static bool have_pending;
static uint8_t *expected;
static uint64_t expected_length;
static long repeat_at;     // where in the test file the repeated request starts
static uint64_t remaining; // how many more times it is to be made
static uint64_t iteration; // which time this is, from 1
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

// Shows a set the way a test file writes it.
static void show(const char *label, struct text set) {
    struct text record = {};
    while (set_next(&set, &record)) {
        fprintf(stderr, "    %s ", label);
        for (uint64_t at = 0; at < record.length && at < 300; at++) {
            uint8_t byte = record.bytes[at];
            if (byte == field_mark || byte == value_mark || byte == subvalue_mark) {
                fputc(byte == field_mark ? '^' : byte == value_mark ? ']' : '\\', stderr);
            } else if (byte < 0x20 || byte > 0x7e || byte == '%') {
                fprintf(stderr, "%%%02X", byte);
            } else {
                fputc(byte, stderr);
            }
        }
        fprintf(stderr, record.length > 300 ? "... (%llu bytes)\n" : "\n",
                (unsigned long long)record.length);
    }
}

// Reads the next request into the inbox and the reply expected into expected. A
// request is its lines starting with >, then the lines starting with <.
static uint64_t next_request(void) {
    static char line[line_bytes];
    uint8_t *inbox = (uint8_t *)inbox_base;
    uint64_t length = 0;
    enum { before, in_request, in_reply } phase = before;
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
            length = add_record(inbox, phase == before ? add_record(inbox, 0, account) : length,
                                line + 2);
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
    return length;
}

static void check_reply(struct text reply) {
    struct text wanted = {expected, expected_length};
    if (!text_same(reply, wanted)) {
        failures++;
        fprintf(stderr, "request %llu: the reply is not the one expected\n",
                (unsigned long long)steps);
        show("<", wanted);
        show("got", reply);
        show(">", (struct text){(const uint8_t *)inbox_base, 400});
    }
}

// Answers a call the module makes to another module, writing the reply at reply_base.
static uint64_t answer_call(struct text module, struct text request) {
    static uint8_t block[disk_block];
    struct builder reply = {.bytes = (uint8_t *)reply_base, .capacity = region_bytes};
    struct text record = {};
    set_next(&request, &record);
    struct text operation = record_part(record, 0, 0, 0);
    build_record(&reply, TEXT("OK"));
    if (text_same(module, TEXT("CORE")) && text_same(operation, TEXT("MEMORY"))) {
        void *memory = VirtualAlloc(NULL, text_number(record_part(record, 1, 0, 0)),
                                    MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        build_record(&reply, TEXT("AT"));
        build_number(&reply, field_mark, (uint64_t)(uintptr_t)memory);
    } else if (text_same(module, TEXT("NVME")) && disk != NULL) {
        if (text_same(operation, TEXT("SIZE"))) {
            fseek(disk, 0, SEEK_END);
            build_record(&reply, TEXT("SIZE"));
            build_number(&reply, field_mark, (uint64_t)_ftelli64(disk) / disk_block);
            build_number(&reply, field_mark, disk_block);
        }
        bool write = text_same(operation, TEXT("WRITE"));
        bool read = text_same(operation, TEXT("READ"));
        for (uint64_t run = 1; (read || write) && record_part(record, 1, run, 0).length > 0;
             run++) {
            struct text data = {};
            uint64_t blocks = text_number(record_part(record, 2, run, 0));
            _fseeki64(disk, (long long)text_number(record_part(record, 1, run, 0)) * disk_block,
                      SEEK_SET);
            if (write) {
                set_next(&request, &data);
                data = record_raw(data);
                fwrite(data.bytes, 1, data.length, disk);
            } else {
                build_record(&reply, TEXT("DATA"));
                build_field(&reply, (struct text){});
                for (uint64_t count = 0; count < blocks; count++) {
                    if (fread(block, 1, disk_block, disk) != disk_block) {
                        reply_error(&reply, TEXT("The disk could not read or write those blocks."));
                        return reply.length;
                    }
                    build_text(&reply, (struct text){block, disk_block});
                }
            }
        }
        fflush(disk);
    } else {
        reply_error(&reply, TEXT("No module of that name is running."));
    }
    return reply.length;
}

uint64_t core_trap(enum trap operation, uint64_t first, uint64_t second, uint64_t third,
                   uint64_t fourth) {
    switch (operation) {
    case trap_receive:
        return next_request();
    case trap_reply:
        check_reply((struct text){(const uint8_t *)first, second});
        return 0;
    case trap_call:
        return answer_call((struct text){(const uint8_t *)first, second},
                           (struct text){(const uint8_t *)third, fourth});
    case trap_wait:
        return 0;
    }
    return 0;
}

int main(int count, char **arguments) {
    if (count < 2 || (test = fopen(arguments[1], "rb")) == NULL) {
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
            NULL) {
        stop("no memory");
    }
    module_entry();
}
