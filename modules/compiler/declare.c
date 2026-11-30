#include "declare.h"

// Takes the next word off the front of text: what comes before a space.
static struct text word(struct text *rest) {
    struct text found = {rest->bytes, 0};
    while (rest->length > 0 && rest->bytes[0] == ' ') {
        rest->bytes++;
        rest->length--;
        found.bytes++;
    }
    while (found.length < rest->length && rest->bytes[found.length] != ' ') {
        found.length++;
    }
    rest->bytes += found.length;
    rest->length -= found.length;
    return found;
}

// Adds to the line being written: the pattern, each mark in it replaced by the next
// of the texts given: % as it is, ^ in small letters, $ written out as a struct text,
// and @ by how long it is.
static void more(struct builder *to, struct text pattern, const struct text *with) {
    for (uint64_t at = 0; at < pattern.length; at++) {
        uint8_t byte = pattern.bytes[at];
        if (byte == '%') {
            build_text(to, *with++);
        } else if (byte == '^') {
            for (uint64_t index = 0; index < with->length; index++) {
                uint8_t letter = with->bytes[index];
                letter = letter >= 'A' && letter <= 'Z' ? letter + 32 : letter;
                build_text(to, (struct text){&letter, 1});
            }
            with++;
        } else if (byte == '$') {
            build_text(to, TEXT("{(const uint8_t *)\""));
            build_text(to, *with);
            build_text(to, TEXT("\", "));
            build_number(to, 0, with++->length);
            build_text(to, TEXT("}"));
        } else if (byte == '@') {
            build_number(to, 0, with++->length);
        } else {
            build_text(to, (struct text){&byte, 1});
        }
    }
}

// Begins a new line of the C being written, and adds to it as more does.
static void line(struct builder *to, struct text pattern, const struct text *with) {
    if (to->length == 0) {
        build_record(to, (struct text){});
    } else {
        build_text(to, (struct text){&field_mark, 1});
    }
    more(to, pattern, with);
}

static void add_parameter(struct builder *records, struct text name, struct text kind,
                          struct text least, struct text most, struct text starts) {
    build_record(records, TEXT("parameter"));
    build_field(records, name);
    build_field(records, kind);
    build_field(records, least);
    build_field(records, most);
    build_field(records, starts);
    build_field(records, TEXT("live"));
}

// Each record of the declaration with a key, in turn.
static bool next(struct text *rest, struct text key, struct text *record) {
    while (set_next(rest, record)) {
        if (text_same(record_part(*record, 0, 0, 0), key)) {
            return true;
        }
    }
    return false;
}

bool declare(struct text lines, struct text library,
             struct text (*embedded)(struct text file, struct text record), struct builder *records,
             struct builder *header, struct builder *code, struct text *why) {
    struct text name = {};
    struct text level = TEXT("normal");
    struct text memory = TEXT("65536");
    struct text record = {};
    struct text rest = {};
    bool events = false;
    // The records: one for each line, then what every module has besides.
    while (lines.length > 0) {
        struct text one = {lines.bytes, 0};
        while (one.length < lines.length && lines.bytes[one.length] != field_mark) {
            one.length++;
        }
        lines.bytes += one.length < lines.length ? one.length + 1 : one.length;
        lines.length -= one.length < lines.length ? one.length + 1 : one.length;
        struct text key = {one.bytes, 0};
        while (key.length + 1 < one.length &&
               (one.bytes[key.length] != ':' || one.bytes[key.length + 1] != ' ')) {
            key.length++;
        }
        struct text value = {one.bytes + key.length + 2, one.length - key.length - 2};
        if (one.length == 0) {
            continue;
        }
        if (key.length + 1 >= one.length) {
            *why = TEXT("A line of the declaration is not a key, a colon, a space and a value.");
            return false;
        }
        build_record(records, key);
        if (text_same(key, TEXT("job"))) {
            build_field(records, value);
        }
        for (struct text words = value; !text_same(key, TEXT("job")) && words.length > 0;) {
            build_field(records, word(&words));
        }
        struct text first = word(&value);
        name = text_same(key, TEXT("name")) ? first : name;
        level = text_same(key, TEXT("priority")) ? first : level;
        memory = text_same(key, TEXT("memory")) ? first : memory;
        events = events || text_same(key, TEXT("event"));
    }
    bool core = text_same(name, TEXT("CORE"));
    if (name.length == 0) {
        *why = TEXT("The declaration does not say the module's name.");
        return false;
    }
    build_record(records, TEXT("library"));
    build_field(records, library);
    if (events) {
        add_parameter(records, TEXT("LOWEST"), TEXT("TEXT"), TEXT("-"), TEXT("-"), TEXT("NOTE"));
    }
    if (!core) {
        add_parameter(records, TEXT("PRIORITY"), TEXT("TEXT"), TEXT("-"), TEXT("-"), level);
        add_parameter(records, TEXT("MEMORY"), TEXT("NUMBER"), TEXT("64"), TEXT("16777216"),
                      memory);
    }

    // The C. First the operations: their functions, and the table that ties a
    // request's name to one. The core's requests do not come in the way a module's do.
    line(header, TEXT("// Made from the module's declaration."), nullptr);
    line(header, TEXT("#include \"module.h\""), nullptr);
    line(code, TEXT("#include \"declared.h\""), nullptr);
    if (!core) {
        uint64_t count = 0;
        line(code, TEXT("const struct text module_name = $;"), &name);
        line(code, TEXT("const struct operation_entry module_operations[] = {"), nullptr);
        for (rest = built(records); next(&rest, TEXT("operation"), &record); count++) {
            struct text operation = record_part(record, 1, 0, 0);
            struct text settings = TEXT("false");
            for (uint64_t field = 2; record_part(record, field, 0, 0).length > 0; field++) {
                settings = text_same(record_part(record, field, 0, 0), TEXT("SETTINGS"))
                               ? TEXT("true")
                               : settings;
            }
            line(header, TEXT("operation do_^;"), &operation);
            line(code, TEXT("    {$, do_^, %},"), (struct text[]){operation, operation, settings});
        }
        line(code, TEXT("};"), nullptr);
        line(code, TEXT("const uint64_t module_operation_count = "), nullptr);
        build_number(code, 0, count);
        more(code, TEXT(";"), nullptr);
    }
    if (events) {
        line(header, TEXT("enum event {"), nullptr);
        line(code, TEXT("void event(enum event which, struct text detail) {"), nullptr);
        line(code, TEXT("    static const struct text said[][2] = {"), nullptr);
        for (rest = built(records); next(&rest, TEXT("event"), &record);) {
            struct text event = record_part(record, 1, 0, 0);
            more(header, TEXT(" event_^,"), &event);
            line(code, TEXT("        {$, $},"),
                 (struct text[]){event, record_part(record, 2, 0, 0)});
        }
        more(header, TEXT(" };"), nullptr);
        line(header,
             TEXT("// Records one of the events the declaration lists, with a line of detail."),
             nullptr);
        line(header, TEXT("void event(enum event which, struct text detail);"), nullptr);
        line(code, TEXT("    };"), nullptr);
        line(code,
             TEXT("    module_record(said[which][0], said[which][1], parameter_lowest, detail);"),
             nullptr);
        line(code, TEXT("}"), nullptr);
    }
    // The parameters: a variable for each, with the value kept while a request sets
    // another for one run; then what sets one, and what puts the kept values back.
    for (uint64_t pass = 0; pass < 3; pass++) {
        if (pass == 1) {
            line(code,
                 TEXT("bool module_setting(struct text name, struct text value, bool keep) {"),
                 nullptr);
        } else if (pass == 2) {
            line(code, TEXT("void module_settings_restore(void) {"), nullptr);
        }
        for (rest = built(records); next(&rest, TEXT("parameter"), &record);) {
            struct text parameter = record_part(record, 1, 0, 0);
            struct text least = record_part(record, 3, 0, 0);
            struct text most = record_part(record, 4, 0, 0);
            struct text starts = record_part(record, 5, 0, 0);
            bool number = text_same(record_part(record, 2, 0, 0), TEXT("NUMBER"));
            const struct text twice[] = {parameter, parameter, starts};
            const struct text thrice[] = {parameter, parameter, parameter};
            if (pass == 0 && number) {
                line(header, TEXT("extern uint64_t parameter_^;"), &parameter);
                line(code, TEXT("uint64_t parameter_^ = %;"), (struct text[]){parameter, starts});
                line(code, TEXT("static uint64_t kept_^ = %;"), (struct text[]){parameter, starts});
            } else if (pass == 0) {
                line(header, TEXT("extern struct text parameter_^;"), &parameter);
                line(code, TEXT("static uint8_t bytes_^[2][64] = {\"%\", \"%\"};"),
                     (struct text[]){parameter, starts, starts});
                line(code, TEXT("struct text parameter_^ = {bytes_^[0], @};"), twice);
                line(code, TEXT("static uint64_t kept_^ = @;"), (struct text[]){parameter, starts});
            } else if (pass == 1 && number) {
                line(code, TEXT("    if (text_same(name, (struct text)$)) {"), &parameter);
                line(code, TEXT("        uint64_t number = text_number(value);"), nullptr);
                line(code,
                     TEXT("        if (value.length == 0 || value.bytes[0] < '0' || value.bytes[0] "
                          "> '9'"),
                     nullptr);
                if (!text_same(least, TEXT("-")) && !text_same(least, TEXT("0"))) {
                    more(code, TEXT(" || number < %"), &least);
                }
                if (!text_same(most, TEXT("-"))) {
                    more(code, TEXT(" || number > %"), &most);
                }
                more(code, TEXT(") {"), nullptr);
                line(code, TEXT("            return false;"), nullptr);
                line(code, TEXT("        }"), nullptr);
                line(code, TEXT("        parameter_^ = number;"), &parameter);
                line(code, TEXT("        kept_^ = keep ? number : kept_^;"), twice);
                line(code, TEXT("        return true;"), nullptr);
                line(code, TEXT("    }"), nullptr);
            } else if (pass == 1) {
                line(code, TEXT("    if (text_same(name, (struct text)$)) {"), &parameter);
                line(code, TEXT("        if (value.length > 64) {"), nullptr);
                line(code, TEXT("            return false;"), nullptr);
                line(code, TEXT("        }"), nullptr);
                line(code, TEXT("        memcpy(bytes_^[0], value.bytes, value.length);"),
                     &parameter);
                line(code, TEXT("        parameter_^.length = value.length;"), &parameter);
                line(code, TEXT("        if (keep) {"), nullptr);
                line(code, TEXT("            memcpy(bytes_^[1], value.bytes, value.length);"),
                     &parameter);
                line(code, TEXT("            kept_^ = value.length;"), &parameter);
                line(code, TEXT("        }"), nullptr);
                line(code, TEXT("        return true;"), nullptr);
                line(code, TEXT("    }"), nullptr);
            } else if (number) {
                line(code, TEXT("    parameter_^ = kept_^;"), twice);
            } else {
                line(code, TEXT("    memcpy(bytes_^[0], bytes_^[1], kept_^);"), thrice);
                line(code, TEXT("    parameter_^.length = kept_^;"), twice);
            }
        }
        if (pass == 1) {
            line(code, TEXT("    (void)name;"), nullptr);
            line(code, TEXT("    (void)value;"), nullptr);
            line(code, TEXT("    (void)keep;"), nullptr);
            line(code, TEXT("    return false;"), nullptr);
        }
        if (pass > 0) {
            line(code, TEXT("}"), nullptr);
        }
    }
    // The records it embeds: the bytes, written out as numbers.
    for (rest = built(records); next(&rest, TEXT("embed"), &record);) {
        const struct text named[] = {record_part(record, 1, 0, 0),
                                     record_part(record, 2, 0, 0),
                                     record_part(record, 1, 0, 0),
                                     record_part(record, 2, 0, 0),
                                     {}};
        struct text bytes = embedded(named[0], named[1]);
        if (bytes.length == 0) {
            *why = TEXT("The declaration embeds a record that is not there.");
            return false;
        }
        line(header, TEXT("extern const struct text ^_^;"), named);
        line(code, TEXT("static const uint8_t ^_^_bytes[] = {"), named);
        for (uint64_t at = 0; at < bytes.length; at++) {
            build_number(code, 0, bytes.bytes[at]);
            more(code, TEXT(","), nullptr);
        }
        more(code, TEXT("};"), nullptr);
        line(code, TEXT("const struct text ^_^ = {^_^_bytes, "), named);
        build_number(code, 0, bytes.length);
        more(code, TEXT("};"), nullptr);
    }
    if (records->full || header->full || code->full) {
        *why = TEXT("The declaration is too long.");
        return false;
    }
    return true;
}
