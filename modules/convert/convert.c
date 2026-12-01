// Bringing data in from outside, and sending it out (spec section 13). IMPORT turns a
// file on the storage device from outside into records of a file here; EXPORT writes
// the records of a file here to one there. The file's ending says what kind it is:
//     .CSV  .TSV   a table, a line to a record, its first line the columns' names
//     .JSON        a list of objects, or an object that holds one
//     .XML         an element for each record, with attributes or elements inside it
//     .SQL         a database's dump: CREATE TABLE and INSERT statements
// Whatever the kind, what is read becomes a table: columns with names, and rows. A
// column becomes a name of the file's dictionary, the one it has of that name or a new
// one; the column ID, if there is one, is the records' identifiers, and else they are
// numbered on from the greatest number there is. Several values in one place (a list
// in JSON, an element that comes again in XML, lines in one piece of text) become one
// field's values.
#include "declared.h"

constexpr uint64_t most_columns = 64;
constexpr uint64_t most_bytes = 4 << 20; // the biggest file the FAT module serves

static uint8_t source[most_bytes + 16]; // the file from outside, changed where it lies
static uint64_t length;
static uint64_t at;
static uint8_t pool_bytes[most_bytes]; // values put together from several pieces
static struct builder pool = {.bytes = pool_bytes, .capacity = sizeof pool_bytes};
static uint8_t table_bytes[8 << 20]; // the rows, as records: a field to a column
static struct builder table = {.bytes = table_bytes, .capacity = sizeof table_bytes};
static uint8_t request_bytes[5 << 20];
static uint8_t names_bytes[1 << 16];

static uint8_t column_bytes[most_columns][48];
static struct text columns[most_columns];
static bool numbers[most_columns]; // every entry of the column so far is a number
static uint64_t column_count;
static struct text cells[most_columns]; // the row being read
static uint64_t row_count;
static struct text why;

static bool space(uint8_t byte) {
    return byte == ' ' || byte == '\t' || byte == '\n' || byte == '\r';
}

static bool word_byte(uint8_t byte) {
    return (byte >= '0' && byte <= '9') || ((byte | 0x20) >= 'a' && (byte | 0x20) <= 'z') ||
           byte == '_';
}

// Says whether text is a number as records keep one: digits, with a sign or a point.
static bool is_number(struct text text) {
    uint64_t digits = 0;
    for (uint64_t index = 0; index < text.length; index++) {
        uint8_t byte = text.bytes[index];
        digits += byte >= '0' && byte <= '9' ? 1 : 0;
        if (!(byte >= '0' && byte <= '9') && !(byte == '-' && index == 0) && byte != '.') {
            return false;
        }
    }
    return digits > 0;
}

// Returns the column of a name, adding it if it is new: the name in capitals, letters
// and digits only, anything else between them an underline. Two names may be joined.
static uint64_t column(struct text first, struct text second) {
    uint8_t bytes[48];
    uint64_t named = 0;
    for (uint64_t part = 0; part < 2; part++) {
        struct text name = part == 0 ? first : second;
        for (uint64_t index = 0; index < name.length && named < sizeof bytes - 1; index++) {
            uint8_t byte = name.bytes[index];
            byte = byte >= 'a' && byte <= 'z' ? byte - 32 : byte;
            if (word_byte(byte) && byte != '_') {
                bytes[named++] = byte;
            } else if (named > 0 && bytes[named - 1] != '_') {
                bytes[named++] = '_';
            }
        }
        if (part == 0 && second.length > 0 && named > 0 && bytes[named - 1] != '_') {
            bytes[named++] = '_';
        }
    }
    while (named > 0 && bytes[named - 1] == '_') {
        named--;
    }
    if (named == 0) {
        memcpy(bytes, "COLUMN", 6);
        bytes[6] = (uint8_t)('0' + (column_count + 1) / 10);
        bytes[7] = (uint8_t)('0' + (column_count + 1) % 10);
        named = 8;
    }
    for (uint64_t index = 0; index < column_count; index++) {
        if (text_same(columns[index], (struct text){bytes, named})) {
            return index;
        }
    }
    if (column_count == most_columns) {
        return most_columns - 1; // more columns than can be kept share the last
    }
    memcpy(column_bytes[column_count], bytes, named);
    columns[column_count] = (struct text){column_bytes[column_count], named};
    numbers[column_count] = true;
    return column_count++;
}

// Gives the row being read a value in a column: one more value, if it has some there.
static void cell_add(uint64_t which, struct text value) {
    if (value.length == 0) {
        return;
    }
    if (cells[which].length > 0) {
        uint64_t start = pool.length;
        build_record(&pool, cells[which]);
        build_part(&pool, value_mark, value);
        value = (struct text){pool.bytes + start + 4, pool.length - start - 4};
    }
    cells[which] = value;
}

// The row is complete: it joins the table, unless it is empty.
static void row_end(void) {
    uint64_t last = 0;
    for (uint64_t index = 0; index < column_count; index++) {
        last = cells[index].length > 0 ? index + 1 : last;
    }
    if (last > 0) {
        build_record(&table, (struct text){});
        for (uint64_t index = 0; index < last; index++) {
            build_field(&table, cells[index]);
            for (uint64_t value = 1; record_part(cells[index], 0, value, 0).length > 0; value++) {
                numbers[index] =
                    numbers[index] && is_number(record_part(cells[index], 0, value, 0));
            }
        }
        row_count++;
    }
    memset(cells, 0, sizeof cells);
}

// Puts a byte into the source where text is being made plain. A line's end becomes a
// value mark, so that the lines of a piece of text are a field's values.
static uint64_t keep(uint64_t to, uint8_t byte) {
    if (byte != '\r') {
        source[to++] = byte == '\n' ? value_mark : byte;
    }
    return to;
}

// And a character, by its number, as UTF-8.
static uint64_t put(uint64_t to, uint32_t character) {
    if (character < 0x80) {
        return keep(to, (uint8_t)character);
    }
    if (character < 0x800) {
        source[to++] = (uint8_t)(0xc0 | character >> 6);
        source[to++] = (uint8_t)(0x80 | (character & 0x3f));
    } else if (character < 0x10000) {
        source[to++] = (uint8_t)(0xe0 | character >> 12);
        source[to++] = (uint8_t)(0x80 | (character >> 6 & 0x3f));
        source[to++] = (uint8_t)(0x80 | (character & 0x3f));
    } else {
        source[to++] = (uint8_t)(0xf0 | character >> 18);
        source[to++] = (uint8_t)(0x80 | (character >> 12 & 0x3f));
        source[to++] = (uint8_t)(0x80 | (character >> 6 & 0x3f));
        source[to++] = (uint8_t)(0x80 | (character & 0x3f));
    }
    return to;
}

static void skip_space(void) {
    while (at < length && space(source[at])) {
        at++;
    }
}

// A number written in sixteens: so many digits of it, at a place.
static uint32_t sixteens(uint64_t from, uint64_t digits) {
    uint32_t number = 0;
    for (uint64_t index = 0; index < digits && from + index < length; index++) {
        uint8_t byte = source[from + index] | 0x20;
        number = number * 16 + (byte >= 'a' ? byte - 'a' + 10u : byte - '0');
    }
    return number;
}

// ---- a table: values with commas, semicolons or tabs between them

static void read_table(void) {
    uint64_t counts[3] = {0, 0, 0};
    static const uint8_t marks[3] = {',', ';', '\t'};
    uint64_t placed[most_columns];
    uint64_t placed_count = 0;
    uint64_t along = 0;
    bool heading = true;
    // Whichever of the three the first line has most of parts its values.
    for (uint64_t index = 0; index < length && source[index] != '\n'; index++) {
        for (uint64_t mark = 0; mark < 3; mark++) {
            counts[mark] += source[index] == marks[mark] ? 1 : 0;
        }
    }
    uint8_t between = counts[2] > counts[0] && counts[2] >= counts[1] ? '\t'
                      : counts[1] > counts[0]                         ? ';'
                                                                      : ',';
    while (at < length) {
        uint64_t start = at;
        uint64_t end = at;
        if (source[at] == '"') {
            // In quotes: anything, a quote itself written twice.
            start = end = ++at;
            while (at < length &&
                   !(source[at] == '"' && (at + 1 == length || source[at + 1] != '"'))) {
                at += source[at] == '"' ? 1 : 0;
                end = keep(end, source[at++]);
            }
            at += at < length ? 1 : 0;
        } else {
            while (at < length && source[at] != between && source[at] != '\n' &&
                   source[at] != '\r') {
                at++;
            }
            end = at;
        }
        struct text value = {source + start, end - start};
        if (heading && placed_count < most_columns) {
            placed[placed_count++] = column(value, (struct text){});
        } else if (!heading && along < placed_count) {
            cell_add(placed[along], value);
        }
        along++;
        if (at < length && source[at] == between) {
            at++;
            continue;
        }
        at += at < length && source[at] == '\r' ? 1 : 0;
        at += at < length && source[at] == '\n' ? 1 : 0;
        if (!heading) {
            row_end();
        }
        heading = false;
        along = 0;
    }
}

// ---- JSON

// Reads text in quotes, making it plain where it lies.
static struct text json_text(void) {
    uint64_t start = ++at;
    uint64_t end = start;
    while (at < length && source[at] != '"') {
        if (source[at] != '\\') {
            end = keep(end, source[at++]);
            continue;
        }
        uint8_t escaped = at + 1 < length ? source[at + 1] : 0;
        at += 2;
        if (escaped == 'u') {
            uint32_t character = sixteens(at, 4);
            at += 4;
            if (character >= 0xd800 && character < 0xdc00 && at + 6 <= length &&
                source[at + 1] == 'u') {
                character = 0x10000 + ((character - 0xd800) << 10) + (sixteens(at + 2, 4) - 0xdc00);
                at += 6;
            }
            end = put(end, character);
        } else {
            end = put(end, escaped == 'n'                     ? '\n'
                           : escaped == 't'                   ? ' '
                           : escaped == 'r'                   ? '\r'
                           : escaped == 'b' || escaped == 'f' ? ' '
                                                              : escaped);
        }
    }
    at += at < length ? 1 : 0;
    return (struct text){source + start, end - start};
}

// Passes over one value, whatever it is, and returns it as it is written.
static struct text json_skip(void) {
    uint64_t start = at;
    uint64_t deep = 0;
    for (; at < length; at++) {
        uint8_t byte = source[at];
        if (byte == '"') {
            for (at++; at < length && source[at] != '"'; at++) {
                at += source[at] == '\\' ? 1 : 0;
            }
            if (deep == 0) {
                at++;
                break;
            }
        } else if (byte == '{' || byte == '[') {
            deep++;
        } else if (byte == '}' || byte == ']') {
            if (deep == 0) {
                break; // the end of what holds this value
            }
            if (--deep == 0) {
                at++;
                break;
            }
        } else if (deep == 0 && (byte == ',' || space(byte))) {
            break;
        }
    }
    return (struct text){source + start, at - start};
}

// Reads one value that is not a list or an object: text, or a number, or true or
// false as they are written; nothing, for null.
static struct text json_plain(void) {
    if (source[at] == '"') {
        return json_text();
    }
    struct text written = json_skip();
    while (written.length > 0 && space(written.bytes[written.length - 1])) {
        written.length--;
    }
    return text_same(written, TEXT("null")) ? (struct text){} : written;
}

// Reads an object into the row: each member a column, called by the names that lead
// to it. An object inside is read the same way; a list gives several values, unless it
// is of lists or objects, which is kept as it is written.
static void json_object(struct text leading, uint64_t deep) {
    at++;
    for (skip_space(); at < length && source[at] != '}'; skip_space()) {
        if (source[at] != '"') {
            at++; // a comma, or what should not be there
            continue;
        }
        struct text name = json_text();
        skip_space();
        at += at < length && source[at] == ':' ? 1 : 0;
        skip_space();
        uint64_t before = column_count;
        uint64_t which = column(leading, name);
        if (at < length && source[at] == '{' && deep < 3) {
            // The object's own name is no column: only what it holds is.
            uint8_t bytes[48];
            struct text both = {bytes, columns[which].length};
            memcpy(bytes, columns[which].bytes, both.length);
            column_count = before;
            json_object(both, deep + 1);
        } else if (at < length && source[at] == '[') {
            uint64_t start = at++;
            skip_space();
            if (at < length && (source[at] == '{' || source[at] == '[')) {
                at = start;
                cell_add(which, json_skip());
            } else {
                for (; at < length && source[at] != ']'; skip_space()) {
                    if (source[at] == ',') {
                        at++;
                    } else {
                        cell_add(which, json_plain());
                    }
                }
                at += at < length ? 1 : 0;
            }
        } else {
            cell_add(which, at < length && source[at] == '{' ? json_skip() : json_plain());
        }
    }
    at += at < length ? 1 : 0;
}

// Reads a list: each object in it a row.
static void json_rows(void) {
    at++;
    for (skip_space(); at < length && source[at] != ']'; skip_space()) {
        if (source[at] == '{') {
            json_object((struct text){}, 0);
            row_end();
        } else if (source[at] == ',') {
            at++;
        } else {
            cell_add(column(TEXT("VALUE"), (struct text){}), json_plain());
            row_end();
        }
    }
}

static void read_json(void) {
    skip_space();
    if (at < length && source[at] == '[') {
        json_rows();
        return;
    }
    // An object: if it holds a list of objects, those are the rows; else it is one.
    uint64_t start = at++;
    for (skip_space(); at < length && source[at] != '}'; skip_space()) {
        if (source[at] != '"') {
            at++;
            continue;
        }
        json_skip();
        skip_space();
        at += at < length && source[at] == ':' ? 1 : 0;
        skip_space();
        uint64_t value = at;
        if (at < length && source[at] == '[') {
            at++;
            skip_space();
            if (at < length && source[at] == '{') {
                at = value;
                json_rows();
                return;
            }
            at = value;
        }
        json_skip();
    }
    at = start;
    json_object((struct text){}, 0);
    row_end();
}

// ---- XML

enum piece { xml_end, xml_open, xml_close, xml_text };

// The document is read twice: once to see which elements are the rows, when nothing
// in it may be changed, and once for what they hold.
static bool counting;

// Makes text plain where it lies: &amp; and its kind become the characters they stand for.
static struct text xml_plain(uint64_t start, uint64_t end) {
    uint64_t to = start;
    if (counting) {
        return (struct text){source + start, end - start}; // it will be read again
    }
    for (uint64_t from = start; from < end;) {
        uint64_t stop = from + 1;
        while (source[from] == '&' && stop < end && stop < from + 10 && source[stop] != ';') {
            stop++;
        }
        struct text named = {source + from + 1, stop - from - 1};
        uint32_t character = 0;
        if (source[from] != '&' || stop >= end || source[stop] != ';') {
            to = keep(to, source[from++]);
            continue;
        }
        if (named.length > 1 && named.bytes[0] == '#') {
            bool sixteen = (named.bytes[1] | 0x20) == 'x';
            character =
                sixteen ? sixteens(from + 3, named.length - 2)
                        : (uint32_t)text_number((struct text){named.bytes + 1, named.length - 1});
        } else {
            character = text_same(named, TEXT("amp"))    ? '&'
                        : text_same(named, TEXT("lt"))   ? '<'
                        : text_same(named, TEXT("gt"))   ? '>'
                        : text_same(named, TEXT("quot")) ? '"'
                        : text_same(named, TEXT("apos")) ? '\''
                                                         : '?';
        }
        to = put(to, character);
        from = stop + 1;
    }
    while (to > start && (space(source[to - 1]) || source[to - 1] == value_mark)) {
        to--;
    }
    while (start < to && (space(source[start]) || source[start] == value_mark)) {
        start++;
    }
    return (struct text){source + start, to - start};
}

// Says whether the source has these bytes at the place being read.
static bool here(const char *bytes) {
    uint64_t index = 0;
    while (bytes[index] != 0 && at + index < length &&
           source[at + index] == (uint8_t)bytes[index]) {
        index++;
    }
    return bytes[index] == 0;
}

// Passes over what is not the document itself, as far as the bytes that end it.
static void xml_pass(const char *ending) {
    while (at < length && !here(ending)) {
        at++;
    }
    for (uint64_t index = 0; ending[index] != 0 && at < length; index++) {
        at++;
    }
}

// Reads the next piece: an element's opening, with its name and what follows the name
// inside the brackets, and whether it closes at once; its closing; or text.
static enum piece xml_next(struct text *name, struct text *inside, bool *closed) {
    for (;;) {
        if (at >= length) {
            return xml_end;
        }
        if (here("<!--")) {
            xml_pass("-->");
        } else if (here("<?")) {
            xml_pass("?>");
        } else if (here("<![CDATA[")) {
            uint64_t start = at + 9;
            xml_pass("]]>");
            *name = (struct text){source + start, at - 3 > start ? at - 3 - start : 0};
            return xml_text;
        } else if (here("<!")) {
            xml_pass(">");
        } else if (source[at] != '<') {
            uint64_t start = at;
            while (at < length && source[at] != '<') {
                at++;
            }
            *name = xml_plain(start, at);
            if (name->length > 0) {
                return xml_text;
            }
        } else {
            bool closing = at + 1 < length && source[at + 1] == '/';
            uint64_t start = at += closing ? 2 : 1;
            while (at < length && !space(source[at]) && source[at] != '>' && source[at] != '/') {
                at++;
            }
            *name = (struct text){source + start, at - start};
            start = at;
            uint8_t quote = 0;
            for (; at < length && (quote != 0 || source[at] != '>'); at++) {
                quote = quote == 0 && (source[at] == '"' || source[at] == '\'') ? source[at]
                        : quote == source[at]                                   ? 0
                                                                                : quote;
            }
            *closed = at > start && source[at - 1] == '/';
            *inside = (struct text){source + start, at - start - (*closed ? 1 : 0)};
            at += at < length ? 1 : 0;
            return closing ? xml_close : xml_open;
        }
    }
}

// Gives the row a value for each attribute of an element: name="value".
static void xml_attributes(struct text leading, struct text inside) {
    uint64_t from = (uint64_t)(inside.bytes - source);
    uint64_t end = from + inside.length;
    while (from < end) {
        while (from < end && !word_byte(source[from])) {
            from++;
        }
        uint64_t name = from;
        while (from < end && source[from] != '=' && !space(source[from])) {
            from++;
        }
        struct text called = {source + name, from - name};
        while (from < end && source[from] != '"' && source[from] != '\'') {
            from++;
        }
        uint8_t quote = from < end ? source[from++] : 0;
        uint64_t value = from;
        while (from < end && source[from] != quote) {
            from++;
        }
        if (called.length > 0 && from <= end && quote != 0) {
            cell_add(column(leading, called), xml_plain(value, from));
        }
        from++;
    }
}

static void read_xml(void) {
    struct text name = {};
    struct text inside = {};
    struct text first = {};  // the element just inside a row that is being read
    struct text second = {}; // and the column an element inside that one makes
    uint64_t counts[6] = {0, 0, 0, 0, 0, 0};
    uint64_t deep = 0;
    uint64_t rows = 1;
    bool closed = false;
    enum piece piece;
    // Which elements are the rows: those just inside the document's own; or, while
    // there is only one of those, the ones inside it, if they are several and all
    // called the same.
    struct text called[6];
    bool alike[6] = {true, true, true, true, true, true};
    uint64_t start = at;
    counting = true;
    while ((piece = xml_next(&name, &inside, &closed)) != xml_end) {
        if (piece == xml_open) {
            uint64_t level = deep < 5 ? deep : 5;
            alike[level] = alike[level] && (counts[level] == 0 || text_same(called[level], name));
            called[level] = name;
            counts[level]++;
            deep += closed ? 0 : 1;
        }
        deep -= piece == xml_close && deep > 0 ? 1 : 0;
    }
    while (rows < 4 && counts[rows] == 1 && counts[rows + 1] > 1 && alike[rows + 1]) {
        rows++;
    }
    at = start;
    deep = 0;
    counting = false;
    while ((piece = xml_next(&name, &inside, &closed)) != xml_end) {
        if (piece == xml_open) {
            deep++;
            if (deep == rows + 1) {
                xml_attributes((struct text){}, inside);
            } else if (deep == rows + 2) {
                first = name;
                xml_attributes(first, inside);
            } else if (deep == rows + 3) {
                second = columns[column(first, name)];
            }
        } else if (piece == xml_text && deep > rows) {
            cell_add(deep == rows + 1   ? column(TEXT("VALUE"), (struct text){})
                     : deep == rows + 2 ? column(first, (struct text){})
                                        : column(second, (struct text){}),
                     name);
        }
        if (piece == xml_close || (piece == xml_open && closed)) {
            if (deep == rows + 1) {
                row_end();
            }
            deep -= deep > 0 ? 1 : 0;
        }
    }
}

// ---- a database's dump

// Passes over space and what a dump says to people, not to a database.
static void sql_space(void) {
    for (;;) {
        skip_space();
        if (here("--") || here("#")) {
            xml_pass("\n");
        } else if (here("/*")) {
            xml_pass("*/");
        } else {
            return;
        }
    }
}

// Reads a word, or a name in quotes of any of the kinds databases use; of a name with
// points in it, the last part.
static struct text sql_word(void) {
    struct text word = {};
    for (;;) {
        sql_space();
        uint8_t quote = at < length ? source[at] : 0;
        uint8_t closing = quote == '[' ? ']' : quote;
        uint64_t start = at;
        if (quote == '`' || quote == '"' || quote == '[') {
            for (start = ++at; at < length && source[at] != closing; at++) {
            }
            word = (struct text){source + start, at - start};
            at += at < length ? 1 : 0;
        } else {
            while (at < length && word_byte(source[at])) {
                at++;
            }
            word = (struct text){source + start, at - start};
        }
        if (at >= length || source[at] != '.') {
            return word;
        }
        at++;
    }
}

static bool same_word(struct text word, struct text capitals) {
    uint8_t bytes[48];
    return text_same(text_capitals(word, bytes, sizeof bytes), capitals);
}

// Passes over the rest of a statement, to after its semicolon.
static void sql_rest(void) {
    for (; at < length && source[at] != ';'; at++) {
        if (source[at] == '\'') {
            for (at++; at < length && source[at] != '\''; at++) {
                at += source[at] == '\\' ? 1 : 0;
            }
        }
    }
    at += at < length ? 1 : 0;
}

// Reads the dump's statements. The table wanted is the one called as the file here
// is, if the dump has it, and else the first it names; its columns' names come from
// the INSERT, or else from the CREATE TABLE before it.
static void read_sql(struct text file) {
    static uint8_t table_name[48];
    static uint64_t made[most_columns];
    struct text wanted = {};
    uint64_t made_count = 0;
    uint64_t start = at;
    // Is there a table called as the file is?
    for (int looking = 0; looking < 2; looking++) {
        for (at = start; at < length; sql_rest()) {
            struct text word = sql_word();
            bool creates = same_word(word, TEXT("CREATE"));
            if (!creates && !same_word(word, TEXT("INSERT"))) {
                continue;
            }
            for (word = sql_word();
                 same_word(word, TEXT("TABLE")) || same_word(word, TEXT("INTO")) ||
                 same_word(word, TEXT("IF")) || same_word(word, TEXT("NOT")) ||
                 same_word(word, TEXT("EXISTS")) || same_word(word, TEXT("TEMPORARY"));) {
                word = sql_word();
            }
            bool right = wanted.length == 0 ? looking == 1 || same_word(word, file)
                                            : same_word(word, wanted);
            if (right && wanted.length == 0) {
                wanted = text_capitals(word, table_name, sizeof table_name);
            }
            if (looking == 0 || !same_word(word, wanted)) {
                continue;
            }
            sql_space();
            if (creates && at < length && source[at] == '(') {
                // Each piece between commas begins with a column's name, unless it
                // says something of the table as a whole.
                uint64_t deep = 0;
                bool begins = true;
                made_count = 0;
                for (at++; at < length && !(source[at] == ')' && deep == 0); at++) {
                    if (begins && deep == 0 && !space(source[at])) {
                        struct text named = sql_word();
                        begins = false;
                        if (!same_word(named, TEXT("PRIMARY")) && !same_word(named, TEXT("KEY")) &&
                            !same_word(named, TEXT("CONSTRAINT")) &&
                            !same_word(named, TEXT("UNIQUE")) &&
                            !same_word(named, TEXT("FOREIGN")) &&
                            !same_word(named, TEXT("INDEX")) && !same_word(named, TEXT("CHECK")) &&
                            made_count < most_columns) {
                            made[made_count++] = column(named, (struct text){});
                        }
                        at--;
                        continue;
                    }
                    deep += source[at] == '(' ? 1 : 0;
                    deep -= source[at] == ')' ? 1 : 0;
                    begins = begins || (deep == 0 && source[at] == ',');
                }
            } else if (!creates) {
                uint64_t given[most_columns];
                uint64_t given_count = 0;
                if (at < length && source[at] == '(') {
                    for (at++; at < length && source[at] != ')'; sql_space()) {
                        struct text named = sql_word();
                        if (named.length == 0) {
                            at++; // a comma, or what should not be there
                        } else if (given_count < most_columns) {
                            given[given_count++] = column(named, (struct text){});
                        }
                    }
                    at++;
                }
                sql_word(); // VALUES
                // Each pair of brackets is a row.
                for (sql_space(); at < length && source[at] != ';'; sql_space()) {
                    if (source[at] != '(') {
                        at++;
                        continue;
                    }
                    uint64_t along = 0;
                    for (at++, sql_space(); at < length && source[at] != ')'; sql_space()) {
                        uint64_t from = at;
                        uint64_t to = at;
                        if (source[at] == ',') {
                            at++;
                            continue;
                        }
                        if (source[at] == '\'') {
                            from = to = ++at;
                            // A quote is written twice, or after a backslash, as a line's end is.
                            while (at < length && !(source[at] == '\'' &&
                                                    (at + 1 == length || source[at + 1] != '\''))) {
                                bool escaped = source[at] == '\\' && at + 1 < length;
                                at += escaped || source[at] == '\'' ? 1 : 0;
                                to = keep(to, escaped && source[at] == 'n' ? '\n' : source[at]);
                                at++;
                            }
                            at += at < length ? 1 : 0;
                        } else {
                            while (at < length && source[at] != ',' && source[at] != ')') {
                                at++;
                            }
                            for (to = at; to > from && space(source[to - 1]); to--) {
                            }
                        }
                        struct text value = {source + from, to - from};
                        uint64_t which = given_count > 0
                                             ? (along < given_count ? given[along] : most_columns)
                                         : along < made_count ? made[along]
                                                              : most_columns;
                        if (which == most_columns && given_count == 0 && made_count == 0) {
                            uint8_t numbered[2] = {(uint8_t)('0' + (along + 1) / 10),
                                                   (uint8_t)('0' + (along + 1) % 10)};
                            which = column(TEXT("COLUMN"), (struct text){numbered, 2});
                        }
                        if (which < most_columns && !same_word(value, TEXT("NULL"))) {
                            cell_add(which, value);
                        }
                        along++;
                    }
                    at += at < length ? 1 : 0;
                    row_end();
                }
            }
        }
    }
}

// ---- what is common to them all

static struct text sent(struct text module, struct builder *request, struct text *answer) {
    struct text failure = {};
    *answer = module_call(module, built(request));
    return request->full                    ? TEXT("That is more than one request can hold.")
           : reply_failed(answer, &failure) ? failure
                                            : (struct text){};
}

// The ending of a file's name, in capitals: what kind of file it is.
static struct text ending_of(struct text name) {
    static uint8_t bytes[8];
    uint64_t dot = name.length;
    while (dot > 0 && name.bytes[dot - 1] != '.') {
        dot--;
    }
    return dot == 0 ? (struct text){}
                    : text_capitals((struct text){name.bytes + dot, name.length - dot}, bytes,
                                    sizeof bytes);
}

// IMPORT: what the verb IMPORT runs. The records clause names the file on the storage
// device from outside, and the target the file here, which is made if it is not there.
// If a record is sent along, it is read in place of the device's file: its identifier
// is the name and the rest is what the file holds.
void do_import(const struct request *request, struct builder *reply) {
    static uint8_t file_bytes[48];
    static uint8_t change_bytes[24];
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text name = record_part(request->record, clause_records, 1, 0);
    struct text file = text_capitals(record_part(request->record, clause_target, 1, 0), file_bytes,
                                     sizeof file_bytes);
    struct text given = request->records;
    struct text record = {};
    struct text answer = {};
    module_end();
    why = (struct text){};
    column_count = row_count = 0;
    table.length = pool.length = 0;
    table.full = pool.full = false;
    memset(cells, 0, sizeof cells);
    if (set_next(&given, &record)) {
        name = record_part(record, 0, 0, 0);
        record = record_raw(record);
    } else {
        build_record(&ask, TEXT("READ"));
        build_field(&ask, TEXT("OUTSIDE.RAW"));
        build_field(&ask, name);
        why = sent(TEXT("FAT"), &ask, &answer);
        record =
            why.length == 0 && set_next(&answer, &record) ? record_raw(record) : (struct text){};
        why =
            why.length > 0 || record.length > 0
                ? why
                : TEXT("There is no such file on the storage device from outside, or it is empty.");
    }
    if (why.length > 0 || record.length > most_bytes) {
        reply_error(reply, why.length > 0
                               ? why
                               : TEXT("A file of more than 4 megabytes cannot be brought in."));
        return;
    }
    memcpy(source, record.bytes, record.length);
    length = record.length;
    at = length >= 3 && source[0] == 0xef && source[1] == 0xbb && source[2] == 0xbf ? 3 : 0;
    struct text ending = ending_of(name);
    skip_space();
    if (text_same(ending, TEXT("JSON")) ||
        (ending.length == 0 && at < length && (source[at] == '{' || source[at] == '['))) {
        read_json();
    } else if (text_same(ending, TEXT("XML")) ||
               (ending.length == 0 && at < length && source[at] == '<')) {
        read_xml();
    } else if (text_same(ending, TEXT("SQL"))) {
        read_sql(file);
    } else {
        read_table();
    }
    if (row_count == 0 || table.full || pool.full) {
        reply_error(reply, row_count == 0
                               ? TEXT("Nothing in that file could be read as records.")
                               : TEXT("That file holds more than can be brought in at once."));
        return;
    }
    // The file here, made if need be; and its dictionary, for the fields the names it has stand
    // for.
    ask.length = 0;
    build_record(&ask, TEXT("CREATE"));
    build_field(&ask, (struct text){});
    build_field(&ask, file);
    module_call(TEXT("QUERY"), built(&ask));
    ask.length = 0;
    build_record(&ask, TEXT("SCAN"));
    build_field(&ask, TEXT("DICT."));
    build_text(&ask, file);
    why = sent(TEXT("STORAGE"), &ask, &answer);
    if (why.length > 0 || answer.length > sizeof names_bytes) {
        reply_error(reply,
                    why.length > 0 ? why : TEXT("The file's dictionary is too big to read."));
        return;
    }
    memcpy(names_bytes, answer.bytes, answer.length);
    struct text names = {names_bytes, answer.length};
    uint64_t fields[most_columns];
    uint64_t greatest = 0;
    uint64_t identifier = most_columns;
    for (struct text rest = names; set_next(&rest, &record);) {
        uint64_t field = text_number(record_part(record, 1, 0, 0));
        greatest = field > greatest ? field : greatest;
    }
    ask.length = 0;
    build_record(&ask, TEXT("WRITE"));
    build_field(&ask, TEXT("DICT."));
    build_text(&ask, file);
    build_field(&ask, (struct text){});
    build_field(&ask, TEXT("NONE"));
    uint64_t empty = ask.length;
    for (uint64_t index = 0; index < column_count; index++) {
        struct text had = set_find(names, columns[index]);
        if (text_same(columns[index], TEXT("ID"))) {
            identifier = index;
            fields[index] = 0;
        } else if (had.length > 0 && text_number(record_part(had, 1, 0, 0)) > 0) {
            fields[index] = text_number(record_part(had, 1, 0, 0));
        } else {
            fields[index] = ++greatest;
            build_record(&ask, columns[index]);
            build_number(&ask, field_mark, fields[index]);
            build_field(&ask, numbers[index] ? TEXT("NUMBER") : (struct text){});
        }
    }
    why = ask.length > empty ? sent(TEXT("STORAGE"), &ask, &answer) : (struct text){};
    // With no column of identifiers, the records are numbered on from the greatest
    // number the file has.
    uint64_t numbered = 0;
    uint8_t where[32];
    uint64_t where_length = 0;
    do {
        struct text status = {};
        ask.length = 0;
        build_record(&ask, TEXT("SCAN"));
        build_field(&ask, file);
        build_field(&ask, (struct text){where, where_length});
        if (identifier != most_columns || why.length > 0) {
            break;
        }
        answer = module_call(TEXT("STORAGE"), built(&ask));
        set_next(&answer, &status);
        struct text next = record_part(status, 2, 0, 0);
        where_length = next.length <= sizeof where ? next.length : 0;
        memcpy(where, next.bytes, where_length);
        while (set_next(&answer, &record)) {
            uint64_t number = text_number(record_part(record, 0, 0, 0));
            numbered = number > numbered ? number : numbered;
        }
    } while (where_length > 0);
    // The rows are written as records, some megabytes at a time, all as one change, so
    // that UNDO takes the whole of it back.
    struct text change = TEXT("NEW");
    struct text rows = built(&table);
    bool more = set_next(&rows, &record);
    while (why.length == 0 && more) {
        ask.length = 0;
        build_record(&ask, TEXT("WRITE"));
        build_field(&ask, file);
        build_field(&ask, (struct text){});
        build_field(&ask, change);
        for (; more && ask.length < (3 << 20); more = set_next(&rows, &record)) {
            struct text slots[4 * most_columns];
            uint64_t last = 0;
            memset(slots, 0, sizeof slots);
            for (uint64_t index = 0; index < column_count; index++) {
                struct text value = record_part(record, index + 1, 0, 0);
                if (fields[index] > 0 && fields[index] < 4 * most_columns && value.length > 0) {
                    slots[fields[index]] = value;
                    last = fields[index] > last ? fields[index] : last;
                }
            }
            struct text called = identifier == most_columns
                                     ? (struct text){}
                                     : record_part(record, identifier + 1, 1, 0);
            if (called.length > 0) {
                build_record(&ask, called);
            } else {
                build_record(&ask, (struct text){});
                build_number(&ask, 0, ++numbered);
            }
            for (uint64_t field = 1; field <= last; field++) {
                build_field(&ask, slots[field]);
            }
        }
        why = sent(TEXT("STORAGE"), &ask, &answer);
        struct text all = answer;
        struct text status = {};
        if (why.length == 0 && set_next(&all, &status) &&
            record_part(status, 1, 0, 0).length <= sizeof change_bytes &&
            record_part(status, 1, 0, 0).length > 0) {
            memcpy(change_bytes, record_part(status, 1, 0, 0).bytes,
                   record_part(status, 1, 0, 0).length);
            change = (struct text){change_bytes, record_part(status, 1, 0, 0).length};
        }
    }
    if (why.length > 0) {
        reply_error(reply, why);
        return;
    }
    build_record(reply, TEXT("OK"));
    build_field(reply, (struct text){});
    build_count(reply, row_count, TEXT("record"), TEXT(" brought into "));
    build_text(reply, file);
    build_text(reply, TEXT(", in "));
    build_count(reply, column_count, TEXT("column"), (struct text){});
}

// Adds text to what is being written out, with what must not stand as it is written
// another way: for a table and a dump, a quote twice; for JSON, after a backslash; for
// XML, by its name. A value mark, the end of a line of the text, goes as a line's end.
static void out_text(struct builder *out, struct text text, uint8_t kind) {
    for (uint64_t index = 0; index < text.length; index++) {
        uint8_t byte = text.bytes[index];
        if (byte == value_mark) {
            build_text(out, kind == 'J' ? TEXT("\\n") : TEXT("\n"));
        } else if (kind == 'X' && (byte == '&' || byte == '<' || byte == '>' || byte == '"')) {
            build_text(out, byte == '&'   ? TEXT("&amp;")
                            : byte == '<' ? TEXT("&lt;")
                            : byte == '>' ? TEXT("&gt;")
                                          : TEXT("&quot;"));
        } else {
            if ((kind == 'C' && byte == '"') || (kind == 'S' && byte == '\'')) {
                build_text(out, (struct text){&byte, 1});
            } else if (kind == 'J' && (byte == '"' || byte == '\\')) {
                build_text(out, TEXT("\\"));
            }
            build_text(out, (struct text){&byte, 1});
        }
    }
}

// EXPORT: what the verb EXPORT runs: writes the records chosen of a file here, with
// the names wanted or else every name its dictionary has, to the file on the storage
// device from outside that the target names. The query module chooses the records and
// gives each as its identifier and its value of each name (its SELECT, with names).
void do_export(const struct request *request, struct builder *reply) {
    static uint8_t out_bytes[most_bytes];
    static uint8_t wanted_bytes[4096];
    struct builder out = {.bytes = out_bytes, .capacity = sizeof out_bytes};
    struct builder wanted = {.bytes = wanted_bytes, .capacity = sizeof wanted_bytes};
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text file = record_part(request->record, clause_file, 0, 0);
    struct text path = record_part(request->record, clause_target, 1, 0);
    struct text asked = record_part(request->record, clause_names, 0, 0);
    struct text ending = ending_of(path);
    struct text answer = {};
    struct text record = {};
    uint8_t kind = text_same(ending, TEXT("JSON"))  ? 'J'
                   : text_same(ending, TEXT("XML")) ? 'X'
                   : text_same(ending, TEXT("SQL")) ? 'S'
                                                    : 'C';
    uint8_t between = text_same(ending, TEXT("TSV")) ? '\t' : ',';
    module_end();
    build_record(&wanted, (struct text){});
    if (asked.length == 0) {
        // Every name of the dictionary: those that stand for fields, in the order of
        // the fields, and then those that are worked out.
        for (int layer = 0; layer < 2 && wanted.length == 4; layer++) {
            struct text owner = layer == 0 ? record_part(file, 0, 2, 0) : TEXT("SYSTEM");
            ask.length = 0;
            build_record(&ask, TEXT("SCAN"));
            build_field(&ask, TEXT("DICT."));
            build_text(&ask, record_part(file, 0, 1, 0));
            build_part(&ask, owner.length > 0 ? value_mark : 0, owner);
            if (sent(TEXT("STORAGE"), &ask, &answer).length > 0 ||
                answer.length > sizeof names_bytes) {
                continue;
            }
            memcpy(names_bytes, answer.bytes, answer.length);
            for (uint64_t field = 1; field <= 2 * most_columns + 1; field++) {
                for (struct text rest = {names_bytes, answer.length}; set_next(&rest, &record);) {
                    bool worked_out = record_part(record, 9, 0, 0).length > 0;
                    if (field <= 2 * most_columns
                            ? !worked_out && text_number(record_part(record, 1, 0, 0)) == field
                            : worked_out) {
                        build_part(&wanted, wanted.length > 4 ? value_mark : 0,
                                   record_part(record, 0, 0, 0));
                    }
                }
            }
        }
        asked = (struct text){wanted_bytes + 4, wanted.length - 4};
    }
    ask.length = 0;
    build_record(&ask, TEXT("SELECT"));
    build_field(&ask, file);
    build_field(&ask, record_part(request->record, clause_records, 0, 0));
    build_field(&ask, record_part(request->record, clause_selection, 0, 0));
    build_field(&ask, record_part(request->record, clause_order, 0, 0));
    build_field(&ask, asked);
    why = asked.length == 0 ? TEXT("The file's fields have no names yet: HELP NAMES says how.")
                            : sent(TEXT("QUERY"), &ask, &answer);
    if (why.length > 0) {
        reply_error(reply, why);
        return;
    }
    uint64_t count = 0;
    struct text table_name = record_part(file, 0, 1, 0);
    if (kind == 'C') {
        build_record(&out, TEXT("ID"));
        for (uint64_t index = 1; record_part(asked, 0, index, 0).length > 0; index++) {
            build_text(&out, (struct text){&between, 1});
            build_text(&out, record_part(asked, 0, index, 0));
        }
        build_text(&out, TEXT("\n"));
    } else {
        build_record(&out, kind == 'J'   ? TEXT("[")
                           : kind == 'X' ? TEXT("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<")
                                         : TEXT("CREATE TABLE "));
        build_text(&out, kind == 'J' ? (struct text){} : table_name);
        build_text(&out, kind == 'X'   ? TEXT(">\n")
                         : kind == 'S' ? TEXT(" (ID TEXT")
                                       : (struct text){});
        for (uint64_t index = 1; kind == 'S' && record_part(asked, 0, index, 0).length > 0;
             index++) {
            build_text(&out, TEXT(", "));
            build_text(&out, record_part(asked, 0, index, 0));
            build_text(&out, TEXT(" TEXT"));
        }
        build_text(&out, kind == 'S' ? TEXT(");\n") : (struct text){});
    }
    for (; set_next(&answer, &record); count++) {
        struct text called = record_part(record, 0, 0, 0);
        if (kind == 'J') {
            build_text(&out, count > 0 ? TEXT(",\n {\"ID\":\"") : TEXT("\n {\"ID\":\""));
            out_text(&out, called, kind);
            build_text(&out, TEXT("\""));
        } else if (kind == 'X') {
            build_text(&out, TEXT(" <record ID=\""));
            out_text(&out, called, kind);
            build_text(&out, TEXT("\">\n"));
        } else if (kind == 'S') {
            build_text(&out, TEXT("INSERT INTO "));
            build_text(&out, table_name);
            build_text(&out, TEXT(" VALUES ('"));
            out_text(&out, called, kind);
            build_text(&out, TEXT("'"));
        } else {
            build_text(&out, called);
        }
        for (uint64_t index = 1; record_part(asked, 0, index, 0).length > 0; index++) {
            struct text name = record_part(asked, 0, index, 0);
            struct text field = record_part(record, index, 0, 0);
            uint64_t values = 0;
            while (record_part(field, 0, values + 1, 0).length > 0) {
                values++;
            }
            if (kind == 'J' && values > 0) {
                build_text(&out, TEXT(",\""));
                build_text(&out, name);
                build_text(&out, values > 1 ? TEXT("\":[") : TEXT("\":"));
                for (uint64_t value = 1; value <= values; value++) {
                    struct text one = record_part(field, 0, value, 0);
                    build_text(&out, value > 1 ? TEXT(",") : (struct text){});
                    build_text(&out, is_number(one) ? (struct text){} : TEXT("\""));
                    out_text(&out, one, kind);
                    build_text(&out, is_number(one) ? (struct text){} : TEXT("\""));
                }
                build_text(&out, values > 1 ? TEXT("]") : (struct text){});
            } else if (kind == 'X') {
                for (uint64_t value = 1; value <= values; value++) {
                    build_text(&out, TEXT("  <"));
                    build_text(&out, name);
                    build_text(&out, TEXT(">"));
                    out_text(&out, record_part(field, 0, value, 0), kind);
                    build_text(&out, TEXT("</"));
                    build_text(&out, name);
                    build_text(&out, TEXT(">\n"));
                }
            } else if (kind == 'S') {
                build_text(&out, values == 0        ? TEXT(", NULL")
                                 : is_number(field) ? TEXT(", ")
                                                    : TEXT(", '"));
                out_text(&out, field, kind);
                build_text(&out, values == 0 || is_number(field) ? (struct text){} : TEXT("'"));
            } else if (kind == 'C') {
                bool quoted = false;
                for (uint64_t byte = 0; byte < field.length; byte++) {
                    quoted = quoted || field.bytes[byte] == between || field.bytes[byte] == '"' ||
                             field.bytes[byte] == value_mark || field.bytes[byte] == '\n';
                }
                build_text(&out, (struct text){&between, 1});
                build_text(&out, quoted ? TEXT("\"") : (struct text){});
                out_text(&out, field, kind);
                build_text(&out, quoted ? TEXT("\"") : (struct text){});
            }
        }
        build_text(&out, kind == 'J'   ? TEXT("}")
                         : kind == 'X' ? TEXT(" </record>\n")
                         : kind == 'S' ? TEXT(");\n")
                                       : TEXT("\n"));
    }
    if (kind == 'J' || kind == 'X') {
        build_text(&out, kind == 'J' ? TEXT("\n]\n") : TEXT("</"));
        build_text(&out, kind == 'X' ? table_name : (struct text){});
        build_text(&out, kind == 'X' ? TEXT(">\n") : (struct text){});
    }
    ask.length = 0;
    build_record(&ask, TEXT("WRITE"));
    build_field(&ask, TEXT("OUTSIDE.RAW"));
    build_record(&ask, path);
    build_field(&ask, (struct text){out_bytes + 4, out.length - 4});
    why = out.full ? TEXT("That is more than the 4 megabytes one file from here may be.")
                   : sent(TEXT("FAT"), &ask, &answer);
    if (why.length > 0) {
        reply_error(reply, why);
        return;
    }
    build_record(reply, TEXT("OK"));
    build_field(reply, (struct text){});
    build_count(reply, count, TEXT("record"), TEXT(" written to "));
    build_text(reply, path);
}
