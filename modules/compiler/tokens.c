// The compiler's memory, its one failure, the source records, and the turning of a
// source file into tokens: its includes read in place and its macros replaced.
#include "compiler.h"

constexpr uint64_t kept_room = 12 << 20;
constexpr uint64_t lent_room = 32 << 20;
static uint8_t kept_bytes[kept_room];
static uint8_t lent_bytes[lent_room];
static uint64_t kept_used, lent_used;

// Takes zeroed bytes off the front of what is left of some room. If there are not
// enough the compile has failed, and the room's start is given so that nothing is
// written outside it while the compile winds up.
static void *take(uint8_t *room, uint64_t size, uint64_t *used, uint64_t bytes) {
    bytes = (bytes + 7) & ~(uint64_t)7;
    if (bytes > size - *used) {
        fail(TEXT("There is more source than the compiler has room for."), (struct text){});
        *used = 0;
        bytes = bytes < size ? bytes : size;
    }
    *used += bytes;
    memset(room + *used - bytes, 0, bytes);
    return room + *used - bytes;
}

void *keep(uint64_t bytes) { return take(kept_bytes, kept_room, &kept_used, bytes); }
void *lend(uint64_t bytes) { return take(lent_bytes, lent_room, &lent_used, bytes); }
uint64_t lent(void) { return lent_used; }
void hand_back(uint64_t mark) { lent_used = mark; }

struct text failure;
struct text place_file;
uint64_t place_line;

void fail(struct text why, struct text what) {
    static uint8_t bytes[320];
    struct builder said = {.bytes = bytes, .capacity = sizeof bytes};
    if (failure.length > 0) {
        return;
    }
    build_record(&said, place_file);
    if (place_file.length > 0) {
        build_text(&said, TEXT(" line "));
        build_number(&said, 0, place_line);
        build_text(&said, TEXT(": "));
    }
    build_text(&said, why);
    build_text(&said, what);
    failure = (struct text){bytes + 4, said.length - 4};
}

// The source records this compile may read, each a name (its folder, a stroke, the
// file's name) and the file's lines with a field mark between them.
constexpr uint64_t most_sources = 128;
static struct {
    struct text name;
    struct text lines;
} sources[most_sources];
static uint64_t source_count;

static bool in_folder(struct text name, struct text folder) {
    return name.length > folder.length && name.bytes[folder.length] == '/' &&
           text_same((struct text){name.bytes, folder.length}, folder);
}

static bool ends(struct text name, struct text ending) {
    return name.length >= ending.length &&
           text_same((struct text){name.bytes + name.length - ending.length, ending.length},
                     ending);
}

// Reads one file SOURCE: the account's own, or the system's and with it the runtime
// library. The module's records are taken if they are wanted.
static void source_scan(struct text module, bool own, bool wanted) {
    uint8_t ask_bytes[96];
    uint64_t next = 0;
    do {
        struct builder ask = {.bytes = ask_bytes, .capacity = sizeof ask_bytes};
        struct text status = {};
        struct text why = {};
        struct text record = {};
        build_record(&ask, TEXT("SCAN"));
        build_field(&ask, TEXT("SOURCE"));
        build_part(&ask, own ? 0 : value_mark, own ? (struct text){} : TEXT("SYSTEM"));
        build_field(&ask, (struct text){});
        if (next != 0) {
            build_number(&ask, 0, next);
        }
        build_number(&ask, field_mark, 8);
        struct text answer = module_call(TEXT("STORAGE"), built(&ask));
        struct text all = answer;
        set_next(&all, &status);
        if (reply_failed(&answer, &why)) {
            if (!own) {
                fail(why, (struct text){}); // an account need not have a file SOURCE
            }
            return;
        }
        next = text_number(record_part(status, 2, 0, 0));
        while (set_next(&answer, &record)) {
            struct text name = record_part(record, 0, 0, 0);
            struct text lines = record_raw(record);
            if (((wanted && in_folder(name, module)) ||
                 (!own && (in_folder(name, TEXT("RUNTIME")) || in_folder(name, TEXT("PARTS"))))) &&
                source_count < most_sources) {
                uint8_t *copy = keep(record.length);
                memcpy(copy, record.bytes, record.length);
                sources[source_count].name = (struct text){copy, name.length};
                sources[source_count++].lines =
                    (struct text){copy + record.length - lines.length, lines.length};
            }
        }
    } while (next != 0);
}

void source_load(struct text module, struct text account) {
    if (!text_same(account, TEXT("SYSTEM"))) {
        source_scan(module, true, true);
    }
    source_scan(module, false, source_count == 0);
}

void source_add(struct text folder, struct text file, struct text lines) {
    uint8_t *copy = keep(folder.length + 1 + file.length + lines.length);
    if (source_count == most_sources) {
        return;
    }
    memcpy(copy, folder.bytes, folder.length);
    copy[folder.length] = '/';
    memcpy(copy + folder.length + 1, file.bytes, file.length);
    memcpy(copy + folder.length + 1 + file.length, lines.bytes, lines.length);
    sources[source_count].name = (struct text){copy, folder.length + 1 + file.length};
    sources[source_count++].lines =
        (struct text){copy + folder.length + 1 + file.length, lines.length};
}

uint64_t source_sum(struct text folder) {
    uint64_t sum = 0;
    for (uint64_t index = 0; index < source_count; index++) {
        if (in_folder(sources[index].name, folder)) {
            // The record as it was read: its name, a field mark, its lines.
            sum += text_hash(
                (struct text){sources[index].name.bytes,
                              sources[index].name.length + 1 + sources[index].lines.length});
        }
    }
    return sum;
}

bool source_next(uint64_t *index, struct text folder, struct text ending, struct text *name) {
    while (*index < source_count) {
        *name = sources[(*index)++].name;
        if (in_folder(*name, folder) && ends(*name, ending)) {
            name->bytes += folder.length + 1;
            name->length -= folder.length + 1;
            return true;
        }
    }
    return false;
}

// Which source a file of a folder is, or most_sources if there is none.
static uint64_t source_of(struct text folder, struct text file) {
    for (uint64_t index = 0; index < source_count; index++) {
        struct text name = sources[index].name;
        if (in_folder(name, folder) && name.length == folder.length + 1 + file.length &&
            ends(name, file)) {
            return index;
        }
    }
    return most_sources;
}

bool source_lines(struct text folder, struct text file, struct text *lines) {
    uint64_t index = source_of(folder, file);
    *lines = index < most_sources ? sources[index].lines : (struct text){};
    return index < most_sources;
}

void place_at(const struct token *token) {
    place_file = sources[token->file].name;
    place_line = token->line;
}

// Source text being read: where in it, and on which line.
struct reader {
    struct text text;
    uint64_t at;
    uint16_t file;
    uint32_t line;
};

static uint8_t ahead(const struct reader *reader, uint64_t by) {
    return reader->at + by < reader->text.length ? reader->text.bytes[reader->at + by] : 0;
}

// A name is letters, digits after the first, and whatever is not plain ASCII, short of
// the marks that divide a record.
static bool in_name(uint8_t byte, bool first) {
    return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || byte == '_' ||
           (byte >= 0x80 && byte < subvalue_mark) || (!first && byte >= '0' && byte <= '9');
}

// A digit's value in bases up to 16, or 16 if the byte is no digit.
static uint64_t digit(uint8_t byte) {
    return byte >= '0' && byte <= '9'   ? byte - '0'
           : byte >= 'a' && byte <= 'f' ? byte - 'a' + 10u
           : byte >= 'A' && byte <= 'F' ? byte - 'A' + 10u
                                        : 16;
}

// The byte a character in quotes stands for, taking it off the text: itself, or what
// a backslash and the characters after it say.
static uint8_t quoted(struct reader *reader) {
    uint8_t byte = ahead(reader, 0);
    reader->at++;
    if (byte != '\\') {
        return byte;
    }
    byte = ahead(reader, 0);
    reader->at++;
    if (byte == 'x') {
        uint64_t value = 0;
        while (digit(ahead(reader, 0)) < 16) {
            value = value * 16 + digit(ahead(reader, 0));
            reader->at++;
        }
        return (uint8_t)value;
    }
    if (digit(byte) < 8) {
        uint64_t value = digit(byte);
        for (int more = 0; more < 2 && digit(ahead(reader, 0)) < 8; more++) {
            value = value * 8 + digit(ahead(reader, 0));
            reader->at++;
        }
        return (uint8_t)value;
    }
    return byte == 'n' ? '\n' : byte == 't' ? '\t' : byte == 'r' ? '\r' : byte;
}

// Takes the next token off the text. Returns false at the end of the text, or, if
// asked to stay on the line, at the end of the line.
static bool lex(struct reader *reader, struct token *token, bool same_line) {
    for (;;) {
        uint8_t byte = ahead(reader, 0);
        if (byte == field_mark || byte == '\n') {
            if (same_line) {
                return false;
            }
            reader->line++;
            reader->at++;
        } else if (byte == ' ' || byte == '\t' || byte == '\r') {
            reader->at++;
        } else if (byte == '/' && ahead(reader, 1) == '/') {
            while (reader->at < reader->text.length && ahead(reader, 0) != field_mark &&
                   ahead(reader, 0) != '\n') {
                reader->at++;
            }
        } else if (byte == '/' && ahead(reader, 1) == '*') {
            while (reader->at < reader->text.length &&
                   !(ahead(reader, 0) == '*' && ahead(reader, 1) == '/')) {
                reader->line += ahead(reader, 0) == field_mark || ahead(reader, 0) == '\n' ? 1 : 0;
                reader->at++;
            }
            reader->at += 2;
        } else {
            break;
        }
    }
    if (reader->at >= reader->text.length) {
        return false;
    }
    const uint8_t *start = reader->text.bytes + reader->at;
    uint8_t byte = *start;
    *token = (struct token){.file = reader->file, .line = reader->line};
    place_at(token);
    if (in_name(byte, true)) {
        while (in_name(ahead(reader, 0), false)) {
            reader->at++;
        }
        token->kind = token_name;
    } else if (digit(byte) < 10) {
        uint64_t base = byte != '0'                                          ? 10
                        : ahead(reader, 1) == 'x' || ahead(reader, 1) == 'X' ? 16
                        : ahead(reader, 1) == 'b' || ahead(reader, 1) == 'B' ? 2
                                                                             : 8;
        bool has_u = false;
        bool has_l = false;
        reader->at += base == 16 || base == 2 ? 2 : 0;
        while (digit(ahead(reader, 0)) < base || ahead(reader, 0) == '\'') {
            token->number = ahead(reader, 0) == '\''
                                ? token->number
                                : token->number * base + digit(ahead(reader, 0));
            reader->at++;
        }
        for (;; reader->at++) {
            uint8_t suffix = ahead(reader, 0) | 0x20;
            if (suffix != 'u' && suffix != 'l') {
                break;
            }
            has_u = has_u || suffix == 'u';
            has_l = has_l || suffix == 'l';
        }
        token->kind = token_number;
        token->is_wide = has_l || token->number > UINT32_MAX ||
                         (base == 10 && !has_u && token->number > INT32_MAX);
        token->is_unsigned =
            has_u || (base != 10 && ((!token->is_wide && token->number > INT32_MAX) ||
                                     token->number > INT64_MAX));
    } else if (byte == '\'' || byte == '"') {
        // What is in quotes: one character, a number; or text, whose bytes are never
        // more than the characters it is written with. The closing quote must be on
        // the same line.
        uint64_t length = 0;
        for (uint64_t at = 1; ahead(reader, at) != byte && ahead(reader, at) != field_mark &&
                              reader->at + at < reader->text.length;) {
            at += ahead(reader, at) == '\\' ? 2 : 1;
            length = at;
        }
        uint8_t *bytes = keep(length + 1);
        reader->at++;
        while (ahead(reader, 0) != byte && ahead(reader, 0) != field_mark &&
               reader->at < reader->text.length) {
            bytes[token->text.length++] = quoted(reader);
        }
        if (ahead(reader, 0) != byte) {
            fail(TEXT("The line ends before the quotes are closed."), (struct text){});
        }
        reader->at++;
        token->kind = byte == '"' ? token_text : token_number;
        token->number = bytes[0];
        token->text.bytes = bytes;
        return true;
    } else {
        static const char pairs[] = "->++--<<>><=>===!=&&||+=-=*=/=%=&=|=^=";
        uint64_t length = 1;
        for (uint64_t pair = 0; pair + 1 < sizeof pairs; pair += 2) {
            if (byte == (uint8_t)pairs[pair] && ahead(reader, 1) == (uint8_t)pairs[pair + 1]) {
                length = 2;
            }
        }
        if ((byte == '<' || byte == '>') && ahead(reader, 1) == byte && ahead(reader, 2) == '=') {
            length = 3;
        }
        reader->at += length;
        token->kind = token_mark;
    }
    token->text = (struct text){start, (uint64_t)(reader->text.bytes + reader->at - start)};
    return true;
}

static bool is_mark(const struct token *token, char mark) {
    return token->kind == token_mark && token->text.length == 1 &&
           token->text.bytes[0] == (uint8_t)mark;
}

// A macro: a name that stands for other tokens, which may have parameters' names
// among them to be replaced by what the macro is given.
constexpr uint64_t most_parameters = 4;
struct macro {
    struct text name;
    bool takes;
    uint64_t parameter_count;
    struct text parameters[most_parameters];
    struct token *body;
    uint64_t count;
    struct macro *next;
};
static struct macro *macros;

static struct macro *macro_named(struct text name) {
    struct macro *macro = macros;
    while (macro != nullptr && !text_same(macro->name, name)) {
        macro = macro->next;
    }
    return macro;
}

// The tokens of a source file before macros are replaced.
static struct token *raw;
static uint64_t raw_count, raw_room;
static struct text unit_folder;

static void define(struct reader *reader) {
    constexpr uint64_t most_body = 256;
    struct token token;
    struct token body[most_body];
    struct macro *macro = keep(sizeof *macro);
    if (!lex(reader, &token, true)) {
        return;
    }
    macro->name = token.text;
    if (ahead(reader, 0) == '(') {
        macro->takes = true;
        lex(reader, &token, true);
        while (lex(reader, &token, true) && !is_mark(&token, ')')) {
            if (token.kind == token_name && macro->parameter_count < most_parameters) {
                macro->parameters[macro->parameter_count++] = token.text;
            }
        }
    }
    while (macro->count < most_body && lex(reader, &body[macro->count], true)) {
        macro->count++;
    }
    macro->body = keep(macro->count * sizeof *body + 8);
    memcpy(macro->body, body, macro->count * sizeof *body);
    macro->next = macros;
    macros = macro;
}

// Passes over lines that a condition has ruled out: up to the #endif that closes
// it, or an #else of its own.
static void skip_lines(struct reader *reader) {
    struct token token;
    uint64_t depth = 1;
    uint32_t line = 0;
    while (depth > 0 && lex(reader, &token, false)) {
        bool first = token.line != line;
        line = token.line;
        if (first && is_mark(&token, '#') && lex(reader, &token, true)) {
            depth +=
                token.text.length > 1 && text_same((struct text){token.text.bytes, 2}, TEXT("if"));
            depth -= text_same(token.text, TEXT("endif")) ||
                     (depth == 1 && text_same(token.text, TEXT("else")));
        }
    }
}

static void read_source(uint64_t index, uint64_t depth) {
    struct reader reader = {.text = sources[index].lines, .file = (uint16_t)index, .line = 1};
    struct token token;
    uint32_t line = 0;
    while (failure.length == 0 && lex(&reader, &token, false)) {
        bool first = token.line != line;
        line = token.line;
        if (!first || !is_mark(&token, '#')) {
            if (raw_count < raw_room) {
                raw[raw_count++] = token;
            } else {
                fail(TEXT("The file is too long for the compiler."), (struct text){});
            }
            continue;
        }
        // A line that begins with # is for the compiler itself.
        struct token word = {};
        struct token name = {};
        lex(&reader, &word, true);
        if (text_same(word.text, TEXT("define"))) {
            define(&reader);
        } else if (text_same(word.text, TEXT("include"))) {
            lex(&reader, &name, true);
            if (name.kind == token_text) {
                // The file is the folder's own, or else the runtime library's, or
                // the library of parts'. What comes in angle brackets the compiler
                // knows without reading.
                for (uint64_t at = 0; at < name.text.length; at++) {
                    uint8_t *byte = (uint8_t *)(uint64_t)(name.text.bytes + at);
                    *byte = *byte >= 'a' && *byte <= 'z' ? *byte - 32 : *byte;
                }
                uint64_t found = source_of(unit_folder, name.text);
                found = found < most_sources ? found : source_of(TEXT("RUNTIME"), name.text);
                found = found < most_sources ? found : source_of(TEXT("PARTS"), name.text);
                if (found == most_sources || depth > 16) {
                    fail(TEXT("There is no source record to include called "), name.text);
                } else {
                    read_source(found, depth + 1);
                }
            }
        } else if (text_same(word.text, TEXT("ifndef")) || text_same(word.text, TEXT("ifdef"))) {
            lex(&reader, &name, true);
            if ((macro_named(name.text) != nullptr) != text_same(word.text, TEXT("ifdef"))) {
                skip_lines(&reader);
            }
        } else if (text_same(word.text, TEXT("else"))) {
            skip_lines(&reader);
        } else if (!text_same(word.text, TEXT("endif"))) {
            fail(TEXT("The compiler does not know the line that begins #"), word.text);
        }
        while (lex(&reader, &token, true)) {
        }
    }
}

struct token *tokens;
static uint64_t token_count, token_room;

// What a macro was given, while its tokens are being put in its place.
struct given {
    const struct macro *macro;
    const struct token *lists[most_parameters];
    uint64_t counts[most_parameters];
    const struct given *outer;
};

// Copies tokens to the finished list, each macro's name replaced by what it stands for.
static void replace(const struct token *list, uint64_t count, const struct given *given,
                    uint64_t depth) {
    for (uint64_t at = 0; at < count; at++) {
        const struct token *token = &list[at];
        bool name = token->kind == token_name && depth < 16;
        const struct macro *macro = name ? macro_named(token->text) : nullptr;
        uint64_t parameter = 0;
        while (name && given != nullptr && parameter < given->macro->parameter_count &&
               !text_same(given->macro->parameters[parameter], token->text)) {
            parameter++;
        }
        if (name && given != nullptr && parameter < given->macro->parameter_count) {
            replace(given->lists[parameter], given->counts[parameter], given->outer, depth + 1);
        } else if (macro != nullptr && !macro->takes) {
            replace(macro->body, macro->count, nullptr, depth + 1);
        } else if (macro != nullptr && at + 1 < count && is_mark(&list[at + 1], '(')) {
            struct given inner = {.macro = macro, .outer = given};
            uint64_t open = 1;
            uint64_t which = 0;
            inner.lists[0] = &list[at + 2];
            for (at += 2; at < count; at++) {
                open += is_mark(&list[at], '(') ? 1 : 0;
                if (is_mark(&list[at], ')') && --open == 0) {
                    break;
                }
                if (open == 1 && is_mark(&list[at], ',') && which + 1 < most_parameters) {
                    inner.lists[++which] = &list[at + 1];
                } else {
                    inner.counts[which]++;
                }
            }
            replace(macro->body, macro->count, &inner, depth + 1);
        } else if (token_count + 1 < token_room) {
            tokens[token_count++] = *token;
        } else {
            fail(TEXT("The file is too long for the compiler."), (struct text){});
        }
    }
}

void tokens_read(struct text folder, struct text name) {
    uint64_t index = source_of(folder, name);
    macros = nullptr;
    unit_folder = folder;
    raw_room = 120000;
    raw = lend(raw_room * sizeof *raw);
    raw_count = 0;
    if (index < most_sources) {
        read_source(index, 0);
    }
    token_room = raw_count * 2 + 4096;
    tokens = lend(token_room * sizeof *tokens);
    token_count = 0;
    replace(raw, raw_count, nullptr, 0);
    tokens[token_count] = (struct token){.kind = token_end, .file = (uint16_t)index};
    tokens[token_count].line = token_count > 0 ? tokens[token_count - 1].line : 1;
}
