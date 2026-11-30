// The build's way to what a module's declaration stands for (spec section 9, "Declaring
// a module"): the code the system's own compiler uses, modules/compiler/declare.c, run
// on the development computer.
//
//     declare <given> <folder>
//
// given is a file holding a set of records: DECLARATION, with the declaration's lines;
// LIBRARY, with which runtime library this is; and each record the declaration
// embeds, named by its file, a stroke and its name. Into the folder go declared.h and
// declared.c, for the module to be compiled with, and declared.set: the declaration's
// records as the built form holds them.
#include <stdio.h>
#include <stdlib.h>

#include "declare.h"

static struct text given;

static struct text embedded(struct text file, struct text record) {
    uint8_t name[128];
    struct builder named = {.bytes = name, .capacity = sizeof name};
    build_record(&named, file);
    build_text(&named, TEXT("/"));
    build_text(&named, record);
    return record_raw(set_find(given, (struct text){name + 4, named.length - 4}));
}

// Writes a file of the folder: as it is, or as lines, where a field mark ends one.
static void write(const char *folder, const char *name, struct text bytes, bool lines) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", folder, name);
    FILE *file = fopen(path, "wb");
    if (file == NULL) {
        fprintf(stderr, "declare: %s cannot be written\n", path);
        exit(1);
    }
    for (uint64_t at = 0; at < bytes.length; at++) {
        fputc(lines && bytes.bytes[at] == field_mark ? '\n' : bytes.bytes[at], file);
    }
    if (lines) {
        fputc('\n', file);
    }
    fclose(file);
}

int main(int count, char **arguments) {
    enum { room = 4 << 20 };
    static uint8_t bytes[4][room];
    struct builder records = {.bytes = bytes[1], .capacity = room};
    struct builder header = {.bytes = bytes[2], .capacity = room};
    struct builder code = {.bytes = bytes[3], .capacity = room};
    struct text why = {0};
    FILE *file = count == 3 ? fopen(arguments[1], "rb") : NULL;
    if (file == NULL) {
        fprintf(stderr, "usage: declare <given> <folder>\n");
        return 1;
    }
    given = (struct text){bytes[0], fread(bytes[0], 1, room, file)};
    fclose(file);
    if (!declare(record_raw(set_find(given, TEXT("DECLARATION"))),
                 record_raw(set_find(given, TEXT("LIBRARY"))), embedded, &records, &header, &code,
                 &why)) {
        fprintf(stderr, "declare: %.*s\n", (int)why.length, (const char *)why.bytes);
        return 1;
    }
    write(arguments[2], "declared.h", (struct text){header.bytes + 4, header.length - 4}, true);
    write(arguments[2], "declared.c", (struct text){code.bytes + 4, code.length - 4}, true);
    write(arguments[2], "declared.set", built(&records), false);
    return 0;
}
