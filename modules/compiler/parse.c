// Reads a source file's tokens as C: what its declarations name, and what its
// functions say, as trees for generate.c. It reads the C this system is written in;
// what it does not know it says, and the compile stops.
#include "compiler.h"

static uint64_t at; // which token is being read

static const struct token *now(void) {
    static const struct token end = {.kind = token_end};
    return failure.length > 0 ? &end : &tokens[at];
}

static void wrong(struct text why, struct text what) {
    place_at(&tokens[at]);
    fail(why, what);
}

static bool is(struct text spelling) {
    const struct token *token = now();
    return (token->kind == token_name || token->kind == token_mark) &&
           text_same(token->text, spelling);
}

static bool more(void) { return now()->kind != token_end; }

static void step(void) { at += more() ? 1 : 0; }

static bool take(struct text spelling) {
    bool taken = is(spelling);
    at += taken ? 1 : 0;
    return taken;
}

static void expect(struct text spelling) {
    if (!take(spelling)) {
        wrong(TEXT("The compiler expected "), spelling);
    }
}

// Types. The plain ones are made once; the rest as the source describes them.
static struct type void_type = {.kind = type_void, .size = 1, .align = 1};
static struct type bool_type = {.kind = type_bool, .size = 1, .align = 1};
static struct type integer_types[2][4] = {
    {{.kind = type_integer, .size = 1, .align = 1},
     {.kind = type_integer, .size = 2, .align = 2},
     {.kind = type_integer, .size = 4, .align = 4},
     {.kind = type_integer, .size = 8, .align = 8}},
    {{.kind = type_integer, .size = 1, .align = 1, .is_signed = true},
     {.kind = type_integer, .size = 2, .align = 2, .is_signed = true},
     {.kind = type_integer, .size = 4, .align = 4, .is_signed = true},
     {.kind = type_integer, .size = 8, .align = 8, .is_signed = true}},
};

static struct type *integer(uint64_t size, bool is_signed) {
    return &integer_types[is_signed ? 1 : 0][size == 1 ? 0 : size == 2 ? 1 : size == 4 ? 2 : 3];
}

static struct type *type_new(enum type_kind kind, uint64_t size, uint64_t align, struct type *of) {
    struct type *type = keep(sizeof *type);
    *type = (struct type){.kind = kind, .size = size, .align = align, .of = of};
    return type;
}

static struct type *pointer_to(struct type *type) { return type_new(type_pointer, 8, 8, type); }

static bool in_place(const struct type *type) {
    return type->kind == type_array || type->kind == type_struct || type->kind == type_function;
}

static bool is_number(const struct type *type) {
    return type->kind == type_integer || type->kind == type_bool;
}

// A value as a type holds it: cut to the type's size, and its sign carried up.
static uint64_t fitted(uint64_t value, const struct type *type) {
    if (type->kind == type_bool) {
        return value != 0 ? 1 : 0;
    }
    if (type->kind != type_integer || type->size == 8) {
        return value;
    }
    uint64_t bits = type->size * 8;
    uint64_t mask = ((uint64_t)1 << bits) - 1;
    value &= mask;
    return type->is_signed && (value >> (bits - 1)) != 0 ? value | ~mask : value;
}

// What the source has named so far, innermost last: objects and functions, types,
// numbers (an enum's), and the tags of structs and enums, which are names apart.
enum entry_kind { entry_object, entry_type, entry_number, entry_tag };
struct entry {
    struct text name;
    enum entry_kind kind;
    struct type *type;
    struct symbol *symbol; // an object or function with a place in the image
    bool is_local;         // an object in the function's frame, at value
    bool known;            // an object whose value, value, never changes
    uint64_t value;
};
constexpr uint64_t most_entries = 16384;
static struct entry entries[most_entries];
static uint64_t entry_count;

static struct entry *find(struct text name, bool tag) {
    for (uint64_t index = entry_count; index-- > 0;) {
        if ((entries[index].kind == entry_tag) == tag && text_same(entries[index].name, name)) {
            return &entries[index];
        }
    }
    return nullptr;
}

static struct entry *add(struct text name, enum entry_kind kind, struct type *type) {
    if (entry_count == most_entries) {
        wrong(TEXT("The source names more things than the compiler has room for."),
              (struct text){});
        entry_count = 0;
    }
    entries[entry_count] = (struct entry){.name = name, .kind = kind, .type = type};
    return &entries[entry_count++];
}

// What every source file of the module can name: found by name from any of them.
static struct symbol *shared;

static struct symbol *shared_named(struct text name) {
    struct symbol *symbol = shared;
    while (symbol != nullptr && !text_same(symbol->name, name)) {
        symbol = symbol->next;
    }
    if (symbol == nullptr) {
        symbol = symbol_new(name);
        symbol->next = shared;
        shared = symbol;
    }
    return symbol;
}

struct symbol *parse_shared(struct text name) { return shared_named(name); }

// The function being read: how much of its frame is taken, what it returns, and
// where it finds the place for a struct it returns.
static bool in_function;
static bool measuring; // what is being read is only measured, by sizeof
static uint64_t frame;
static struct type *returns;
static uint64_t result_at;

// Takes room in the frame, and returns where: so far below the frame's base.
static uint64_t local(const struct type *type) {
    frame += (type->size + 7) / 8 * 8;
    return (uint64_t)0 - frame;
}

static struct node *node_new(enum node_kind kind, struct type *type, struct node *left,
                             struct node *right) {
    struct node *node = lend(sizeof *node);
    node->kind = kind;
    node->type = type;
    node->left = left;
    node->right = right;
    return node;
}

static struct node *number(uint64_t value, struct type *type) {
    struct node *node = node_new(node_number, type, nullptr, nullptr);
    node->value = fitted(value, type);
    return node;
}

static struct node *local_node(uint64_t where, struct type *type) {
    struct node *node = node_new(node_local, type, nullptr, nullptr);
    node->value = where;
    return node;
}

static struct node *marked(enum node_kind kind, uint8_t mark, struct type *type, struct node *left,
                           struct node *right) {
    struct node *node = node_new(kind, type, left, right);
    node->mark = mark;
    return node;
}

// A value as another type.
static struct node *cast(struct node *node, struct type *type) {
    if (node->kind == node_number && type->kind != type_void) {
        return number(node->value, type);
    }
    return node_new(node_cast, type, node, nullptr);
}

// What something is worth where a value is wanted: an array is where it starts, and
// a function where it is.
static struct node *worth(struct node *node) {
    if (node->type->kind == type_array) {
        return node_new(node_address, pointer_to(node->type->of), node, nullptr);
    }
    if (node->type->kind == type_function) {
        return node_new(node_address, pointer_to(node->type), node, nullptr);
    }
    return node;
}

// Small numbers are worked with as int.
static struct node *widened(struct node *node) {
    node = worth(node);
    return node->type->kind == type_bool ||
                   (node->type->kind == type_integer && node->type->size < 4)
               ? cast(node, integer(4, true))
               : node;
}

// The type two numbers are both taken to before an operation on them.
static struct type *common(const struct type *one, const struct type *other) {
    uint64_t size = one->size > 4 || other->size > 4 ? 8 : 4;
    bool is_signed =
        !((one->size == size && !one->is_signed) || (other->size == size && !other->is_signed));
    return integer(size, is_signed);
}

static struct node *times(struct node *node, uint64_t size) {
    node = cast(node, integer(8, true));
    return size == 1 ? node
           : node->kind == node_number
               ? number(node->value * size, node->type)
               : marked(node_binary, '*', node->type, node, number(size, node->type));
}

// One of the two-sided operations. Adding to a pointer moves it by whole things of
// the kind it points to, and the difference of two pointers is counted in them.
static struct node *combine(uint8_t mark, struct node *left, struct node *right) {
    left = worth(left);
    right = worth(right);
    bool left_points = left->type->kind == type_pointer;
    bool right_points = right->type->kind == type_pointer;
    if ((mark == '+' || mark == '-') && left_points && right_points) {
        struct type *count = integer(8, true);
        return marked(node_binary, '/', count, marked(node_binary, '-', count, left, right),
                      number(left->type->of->size, count));
    }
    if ((mark == '+' || mark == '-') && (left_points || right_points)) {
        struct node *pointer = left_points ? left : right;
        return marked(node_binary, mark, pointer->type, pointer,
                      times(left_points ? right : left, pointer->type->of->size));
    }
    left = widened(left);
    right = widened(right);
    if (!is_number(left->type) || !is_number(right->type)) {
        wrong(TEXT("That operation needs numbers on both sides."), (struct text){});
        return left;
    }
    if (mark == '<' || mark == '>') {
        return marked(node_binary, mark, left->type, left, right);
    }
    struct type *type = common(left->type, right->type);
    return marked(node_binary, mark, type, cast(left, type), cast(right, type));
}

static struct node *comparison(uint8_t mark, struct node *left, struct node *right) {
    left = widened(left);
    right = widened(right);
    struct type *type = is_number(left->type) && is_number(right->type)
                            ? common(left->type, right->type)
                            : integer(8, false);
    return marked(node_compare, mark, integer(4, true), cast(left, type), cast(right, type));
}

static struct node *assign(struct node *left, struct node *right) {
    right = worth(right);
    return node_new(node_assign, left->type, left,
                    in_place(left->type) ? right : cast(right, left->type));
}

// left mark= right. The right side is given the type the operation is done in.
static struct node *assign_with(uint8_t mark, struct node *left, struct node *right, bool after) {
    right = worth(right);
    if (left->type->kind == type_pointer) {
        right = times(right, left->type->of->size);
    } else {
        struct node *as_left = widened(node_new(node_cast, left->type, nullptr, nullptr));
        right = widened(right);
        right = cast(right, mark == '<' || mark == '>' ? as_left->type
                                                       : common(as_left->type, right->type));
    }
    struct node *node = marked(node_assign_with, mark, left->type, left, right);
    node->after = after;
    return node;
}

static struct node *expression(void);
static struct node *assignment(void);
static struct node *conditional(void);
static struct node *unary(void);
static struct type *type_name(void);
static struct type *specifiers(bool *is_static, bool *is_extern, bool *is_typedef,
                               bool *is_constant);
static struct type *declarator(struct type *base, struct text *name);
static struct node *block(void);

bool constant(const struct node *node, uint64_t *value, struct symbol **symbol) {
    uint64_t left = 0;
    uint64_t right = 0;
    struct symbol *left_symbol = nullptr;
    struct symbol *right_symbol = nullptr;
    *symbol = nullptr;
    *value = node->value;
    if (node->kind == node_number || (node->kind == node_global && node->after)) {
        return true;
    }
    if (node->kind == node_address) {
        const struct node *of = node->left;
        if (of->kind == node_global || of->kind == node_string) {
            *symbol = of->symbol;
            *value = 0;
            return true;
        }
        if (of->kind == node_deref) {
            return constant(of->left, value, symbol);
        }
        if (of->kind == node_member) {
            struct node inner = {.kind = node_address, .left = of->left};
            bool known = constant(&inner, value, symbol);
            *value += of->value;
            return known;
        }
        return false;
    }
    if (node->kind == node_cast) {
        bool known = constant(node->left, value, symbol);
        *value = *symbol == nullptr ? fitted(*value, node->type) : *value;
        return known;
    }
    if (node->kind == node_conditional) {
        return constant(node->left, &left, &left_symbol) && left_symbol == nullptr &&
               constant(left != 0 ? node->right : node->third, value, symbol);
    }
    if (node->kind != node_negate && node->kind != node_not && node->kind != node_invert &&
        node->kind != node_binary && node->kind != node_compare && node->kind != node_and &&
        node->kind != node_or) {
        return false;
    }
    if (!constant(node->left, &left, &left_symbol) ||
        (node->right != nullptr && !constant(node->right, &right, &right_symbol))) {
        return false;
    }
    if (left_symbol != nullptr || right_symbol != nullptr) {
        // A place and a number: only so far past the place, or before it.
        *symbol = left_symbol != nullptr ? left_symbol : right_symbol;
        *value = node->mark == '+' ? left + right : left - right;
        return node->kind == node_binary &&
               (node->mark == '+' || (node->mark == '-' && right_symbol == nullptr)) &&
               (left_symbol == nullptr || right_symbol == nullptr);
    }
    const struct type *type = node->kind == node_compare ? node->left->type : node->type;
    bool is_signed = type->kind == type_integer && type->is_signed;
    int64_t signed_left = (int64_t)left;
    int64_t signed_right = (int64_t)right;
    uint8_t mark = node->mark;
    if (node->kind == node_binary && (mark == '/' || mark == '%') && right == 0) {
        return false;
    }
    uint64_t worked =
        node->kind == node_negate   ? (uint64_t)0 - left
        : node->kind == node_not    ? (left == 0 ? 1 : 0)
        : node->kind == node_invert ? ~left
        : node->kind == node_and    ? (left != 0 && right != 0 ? 1 : 0)
        : node->kind == node_or     ? (left != 0 || right != 0 ? 1 : 0)
        : node->kind == node_compare
            ? (uint64_t)(mark == '='   ? left == right
                         : mark == '!' ? left != right
                         : mark == '<' ? (is_signed ? signed_left < signed_right : left < right)
                         : mark == '>' ? (is_signed ? signed_left > signed_right : left > right)
                         : mark == '[' ? (is_signed ? signed_left <= signed_right : left <= right)
                                       : (is_signed ? signed_left >= signed_right : left >= right))
        : mark == '+' ? left + right
        : mark == '-' ? left - right
        : mark == '*' ? left * right
        : mark == '/' ? (is_signed ? (uint64_t)(signed_left / signed_right) : left / right)
        : mark == '%' ? (is_signed ? (uint64_t)(signed_left % signed_right) : left % right)
        : mark == '&' ? left & right
        : mark == '|' ? left | right
        : mark == '^' ? left ^ right
        : mark == '<' ? left << (right & 63)
        : is_signed   ? (uint64_t)(signed_left >> (right & 63))
                      : left >> (right & 63);
    *value = fitted(worked, node->type);
    return true;
}

// A number the compiler must know as it reads: an array's length, an enum's value.
static uint64_t known_number(void) {
    uint64_t value = 0;
    struct symbol *symbol = nullptr;
    const struct node *node = conditional();
    if (failure.length == 0 && (!constant(node, &value, &symbol) || symbol != nullptr)) {
        wrong(TEXT("That must be a number known when the module is compiled."), (struct text){});
    }
    return value;
}

// Whether the token being read begins a type.
static bool at_type(void) {
    static const char *const words[] = {"void",    "bool",   "char",     "short",    "int",
                                        "long",    "signed", "unsigned", "struct",   "enum",
                                        "typeof",  "const",  "volatile", "static",   "extern",
                                        "typedef", "inline", "restrict", "constexpr"};
    const struct token *token = now();
    if (token->kind != token_name) {
        return is(TEXT("[")) && tokens[at + 1].kind == token_mark &&
               tokens[at + 1].text.bytes[0] == '[';
    }
    for (uint64_t index = 0; index < sizeof words / sizeof *words; index++) {
        uint64_t length = 0;
        while (words[index][length] != 0) {
            length++;
        }
        if (text_same(token->text, (struct text){(const uint8_t *)words[index], length})) {
            return true;
        }
    }
    const struct entry *entry = find(token->text, false);
    return entry != nullptr && entry->kind == entry_type;
}

static const struct member *member_named(const struct type *type, struct text name) {
    const struct member *member = type->kind == type_struct ? type->members : nullptr;
    while (member != nullptr && !text_same(member->name, name)) {
        member = member->next;
    }
    if (member == nullptr) {
        wrong(TEXT("The struct has no member called "), name);
    }
    return member;
}

// A value written out for something: for each part given, where in the thing it
// goes, the part's type, and the value.
struct part {
    uint64_t offset;
    struct type *type;
    struct node *value;
    struct part *next;
};

static void initializer(struct type *type, uint64_t offset, struct part ***tail) {
    if (!take(TEXT("{"))) {
        struct node *value = assignment();
        struct part *part = lend(sizeof *part);
        bool bytes = type->kind == type_array && value->kind == node_string;
        if (bytes && type->open) {
            type->count = value->type->count;
            type->size = type->count * type->of->size;
            type->open = false;
        }
        *part = (struct part){offset, type,
                              bytes || in_place(type) ? value : cast(worth(value), type), nullptr};
        **tail = part;
        *tail = &part->next;
        return;
    }
    const struct member *member = type->kind == type_struct ? type->members : nullptr;
    uint64_t index = 0;
    uint64_t most = 0;
    while (!is(TEXT("}")) && more()) {
        if (type->kind == type_array) {
            if (take(TEXT("["))) {
                index = known_number();
                expect(TEXT("]"));
                expect(TEXT("="));
            }
            initializer(type->of, offset + index++ * type->of->size, tail);
            most = index > most ? index : most;
        } else if (type->kind == type_struct) {
            if (take(TEXT("."))) {
                member = member_named(type, now()->text);
                step();
                expect(TEXT("="));
            }
            if (member == nullptr) {
                wrong(TEXT("There are more values than the struct has members."), (struct text){});
                return;
            }
            initializer(member->type, offset + member->offset, tail);
            member = member->next;
        } else {
            initializer(type, offset, tail);
        }
        if (!take(TEXT(","))) {
            break;
        }
    }
    expect(TEXT("}"));
    if (type->kind == type_array && type->open) {
        type->count = most;
        type->size = most * type->of->size;
        type->open = false;
    }
}

// Reads the value written for an object in the frame, and returns what gives it
// that value: the object cleared first if the value came in braces, then each part.
// The object has its place already, or is given one once its value has been read.
static struct node *local_value(struct type *type, uint64_t *where, bool placed) {
    struct part *parts = nullptr;
    struct part **tail = &parts;
    bool braced = is(TEXT("{"));
    initializer(type, 0, &tail);
    *where = placed ? *where : local(type);
    struct node *whole = local_node(*where, type);
    struct node *first = braced ? node_new(node_zero, &void_type, whole, nullptr) : nullptr;
    for (const struct part *part = parts; part != nullptr; part = part->next) {
        struct node *target = local_node(*where + part->offset, part->type);
        struct node *given = part->value->kind == node_string
                                 ? node_new(node_assign, part->type, target, part->value)
                                 : assign(target, part->value);
        first = first == nullptr ? given : node_new(node_comma, given->type, first, given);
    }
    return first;
}

// Gives an object its place in the image, with the value written for it if any.
static void define(struct entry *entry, bool is_constant) {
    struct part *parts = nullptr;
    struct part **tail = &parts;
    if (take(TEXT("="))) {
        initializer(entry->type, 0, &tail);
    }
    if (entry->type->open) {
        wrong(TEXT("The compiler cannot tell how long the array is: "), entry->name);
        return;
    }
    data_begin(entry->symbol, entry->type->size, entry->type->align, parts == nullptr);
    for (const struct part *part = parts; part != nullptr && failure.length == 0;
         part = part->next) {
        uint64_t value = 0;
        struct symbol *symbol = nullptr;
        if (part->value->kind == node_string) {
            struct text bytes = part->value->symbol->name;
            bytes.length = bytes.length < part->type->size ? bytes.length : part->type->size;
            data_put_bytes(entry->symbol, part->offset, bytes);
        } else if (!constant(part->value, &value, &symbol)) {
            wrong(TEXT("Its value must be known when the module is compiled: "), entry->name);
        } else if (symbol != nullptr) {
            data_refer(entry->symbol, part->offset, symbol, value);
        } else {
            data_put(entry->symbol, part->offset, value, part->type->size);
            entry->known = is_constant && part->offset == 0 && is_number(entry->type);
            entry->value = value;
        }
    }
}

static struct node *primary(void) {
    const struct token *token = now();
    uint64_t was = at; // where the token is, to point at if it is wrong
    if (take(TEXT("("))) {
        struct node *inside = expression();
        expect(TEXT(")"));
        return inside;
    }
    step();
    if (token->kind == token_number) {
        return number(token->number, integer(token->is_wide ? 8 : 4, !token->is_unsigned));
    }
    if (token->kind == token_text) {
        // Strings written one after another are one string. Its bytes go into the
        // image, with a zero after them, and the symbol's name is the bytes.
        uint64_t length = token->text.length;
        for (const struct token *also = now(); also->kind == token_text; also++) {
            length += also->text.length;
        }
        uint8_t *bytes = keep(length + 1);
        memcpy(bytes, token->text.bytes, token->text.length);
        for (length = token->text.length; now()->kind == token_text; step()) {
            memcpy(bytes + length, now()->text.bytes, now()->text.length);
            length += now()->text.length;
        }
        struct type *type = type_new(type_array, length + 1, 1, integer(1, true));
        type->count = length + 1;
        struct node *node = node_new(node_string, type, nullptr, nullptr);
        node->symbol = symbol_new((struct text){bytes, length + 1});
        if (!measuring) {
            data_begin(node->symbol, length + 1, 1, false);
            data_put_bytes(node->symbol, 0, node->symbol->name);
        }
        return node;
    }
    if (token->kind != token_name) {
        at = was;
        wrong(TEXT("The compiler expected a value, not "), token->text);
        return number(0, integer(4, true));
    }
    if (text_same(token->text, TEXT("true")) || text_same(token->text, TEXT("false"))) {
        return number(token->text.length == 4 ? 1 : 0, &bool_type);
    }
    if (text_same(token->text, TEXT("nullptr"))) {
        return number(0, pointer_to(&void_type));
    }
    const struct entry *entry = find(token->text, false);
    if (entry == nullptr || entry->kind == entry_type) {
        at = was;
        wrong(TEXT("Nothing here is called "), token->text);
        return number(0, integer(4, true));
    }
    if (entry->kind == entry_number) {
        return number(entry->value, entry->type);
    }
    if (entry->is_local) {
        return local_node(entry->value, entry->type);
    }
    struct node *node = node_new(node_global, entry->type, nullptr, nullptr);
    node->symbol = entry->symbol;
    node->after = entry->known;
    node->value = entry->value;
    return node;
}

static struct node *call(struct node *callee) {
    const struct type *function = callee->type;
    if (function->kind != type_function) {
        callee = worth(callee);
        function = callee->type->kind == type_pointer ? callee->type->of : function;
    }
    if (function->kind != type_function) {
        wrong(TEXT("Only a function can be called."), (struct text){});
        return callee;
    }
    struct node *node = node_new(node_call, function->of, callee, nullptr);
    struct node **tail = &node->right;
    const struct member *parameter = function->members;
    while (!take(TEXT(")")) && more()) {
        struct node *argument = worth(assignment());
        if (parameter == nullptr) {
            wrong(TEXT("The function is given more than it takes."), (struct text){});
            return node;
        }
        *tail = in_place(parameter->type) ? argument : cast(argument, parameter->type);
        tail = &(*tail)->next;
        parameter = parameter->next;
        if (!take(TEXT(","))) {
            expect(TEXT(")"));
            break;
        }
    }
    if (parameter != nullptr) {
        wrong(TEXT("The function is given less than it takes."), (struct text){});
    }
    if (node->type->kind == type_struct) {
        node->value = local(node->type);
    }
    return node;
}

static struct node *deref(struct node *pointer) {
    pointer = worth(pointer);
    if (pointer->type->kind != type_pointer) {
        wrong(TEXT("Only a pointer points to something."), (struct text){});
        return pointer;
    }
    return node_new(node_deref, pointer->type->of, pointer, nullptr);
}

static struct node *postfix(struct node *node) {
    for (;;) {
        if (take(TEXT("["))) {
            node = deref(combine('+', node, expression()));
            expect(TEXT("]"));
        } else if (take(TEXT("("))) {
            node = call(node);
        } else if (is(TEXT(".")) || is(TEXT("->"))) {
            node = take(TEXT("->")) ? deref(node) : (step(), node);
            const struct member *member = member_named(node->type, now()->text);
            step();
            if (member == nullptr) {
                return node;
            }
            node = node_new(node_member, member->type, node, nullptr);
            node->value = member->offset;
        } else if (is(TEXT("++")) || is(TEXT("--"))) {
            node = assign_with(now()->text.bytes[0], node, number(1, integer(4, true)), true);
            step();
        } else {
            return node;
        }
    }
}

// Whether a bracket here opens a type, not a value.
static bool at_bracketed_type(void) {
    bool opens = is(TEXT("("));
    at += opens ? 1 : 0;
    bool type = opens && at_type();
    at -= opens ? 1 : 0;
    return type;
}

static struct node *unary(void) {
    if (at_bracketed_type()) {
        // A type in brackets: a value written out as that type, or what follows
        // taken as that type.
        step();
        struct type *type = type_name();
        uint64_t where = 0;
        expect(TEXT(")"));
        if (!is(TEXT("{"))) {
            return cast(worth(unary()), type);
        }
        if (!in_function) {
            wrong(TEXT("A value written out with its type belongs inside a function."),
                  (struct text){});
        }
        struct node *given = local_value(type, &where, false);
        return postfix(node_new(node_comma, type, given, local_node(where, type)));
    }
    if (take(TEXT("sizeof"))) {
        uint64_t size = 0;
        if (at_bracketed_type()) {
            step();
            size = type_name()->size;
            expect(TEXT(")"));
        } else {
            // What follows is only looked at for its type: nothing it says is done,
            // and nothing of it is kept.
            uint64_t mark = lent();
            uint64_t frame_before = frame;
            bool before = measuring;
            measuring = true;
            size = unary()->type->size;
            measuring = before;
            frame = frame_before;
            hand_back(mark);
        }
        return number(size, integer(8, false));
    }
    if (take(TEXT("&"))) {
        struct node *of = unary();
        return node_new(node_address, pointer_to(of->type), of, nullptr);
    }
    if (take(TEXT("*"))) {
        return deref(unary());
    }
    if (take(TEXT("-")) || take(TEXT("~"))) {
        enum node_kind kind = tokens[at - 1].text.bytes[0] == '-' ? node_negate : node_invert;
        struct node *of = widened(unary());
        return node_new(kind, of->type, of, nullptr);
    }
    if (take(TEXT("+"))) {
        return widened(unary());
    }
    if (take(TEXT("!"))) {
        return node_new(node_not, integer(4, true), worth(unary()), nullptr);
    }
    if (is(TEXT("++")) || is(TEXT("--"))) {
        uint8_t mark = now()->text.bytes[0];
        step();
        return assign_with(mark, unary(), number(1, integer(4, true)), false);
    }
    return postfix(primary());
}

// The two-sided operations, loosest first; those on a line bind alike.
static const char *const levels[] = {"||",    "&&",        "|",     "^",   "&",
                                     "== !=", "< > <= >=", "<< >>", "+ -", "* / %"};

static struct node *binary(uint64_t level) {
    if (level == sizeof levels / sizeof *levels) {
        return unary();
    }
    struct node *left = binary(level + 1);
    for (;;) {
        // Is the token one of this level's operations?
        struct text token = now()->text;
        bool found = false;
        for (const char *word = levels[level]; now()->kind == token_mark && *word != 0 && !found;) {
            uint64_t length = 0;
            while (word[length] != 0 && word[length] != ' ') {
                length++;
            }
            found = text_same(token, (struct text){(const uint8_t *)word, length});
            word += length + (word[length] == ' ' ? 1 : 0);
        }
        if (!found) {
            return left;
        }
        step();
        struct node *right = binary(level + 1);
        uint8_t mark = token.bytes[0];
        if (level < 2) {
            left = node_new(level == 0 ? node_or : node_and, integer(4, true), worth(left),
                            worth(right));
        } else if (level == 5 || level == 6) {
            left = comparison(token.length == 2 ? (mark == '<'   ? '['
                                                   : mark == '>' ? ']'
                                                                 : mark)
                                                : mark,
                              left, right);
        } else {
            left = combine(mark, left, right);
        }
    }
}

static struct node *conditional(void) {
    struct node *node = binary(0);
    if (!take(TEXT("?"))) {
        return node;
    }
    struct node *first = worth(expression());
    expect(TEXT(":"));
    struct node *second = worth(conditional());
    struct type *type = first->type;
    if (is_number(first->type) && is_number(second->type)) {
        type = common(widened(first)->type, widened(second)->type);
    } else if (second->type->kind == type_pointer && first->type->kind != type_pointer) {
        type = second->type;
    }
    if (!in_place(type) && type->kind != type_void) {
        first = cast(first, type);
        second = cast(second, type);
    }
    node = node_new(node_conditional, type, worth(node), first);
    node->third = second;
    return node;
}

static struct node *assignment(void) {
    struct node *left = conditional();
    const struct token *token = now();
    if (take(TEXT("="))) {
        return assign(left, assignment());
    }
    if (token->kind == token_mark && token->text.length > 1 &&
        token->text.bytes[token->text.length - 1] == '=' &&
        (token->text.length == 3 || (token->text.bytes[0] != '=' && token->text.bytes[0] != '!' &&
                                     token->text.bytes[0] != '<' && token->text.bytes[0] != '>'))) {
        step();
        return assign_with(token->text.bytes[0], left, assignment(), false);
    }
    return left;
}

static struct node *expression(void) {
    struct node *node = assignment();
    while (take(TEXT(","))) {
        struct node *right = assignment();
        node = node_new(node_comma, right->type, node, right);
    }
    return node;
}

// What a function takes: (void) for nothing, or declarations with commas between. An
// array or a function given to a function is given as a pointer.
static struct member *parameters(void) {
    struct member *first = nullptr;
    struct member **tail = &first;
    if (is(TEXT("void")) && tokens[at + 1].kind == token_mark &&
        tokens[at + 1].text.bytes[0] == ')') {
        step();
    }
    while (!take(TEXT(")")) && more()) {
        struct member *parameter = keep(sizeof *parameter);
        struct type *type =
            declarator(specifiers(nullptr, nullptr, nullptr, nullptr), &parameter->name);
        parameter->type = type->kind == type_array      ? pointer_to(type->of)
                          : type->kind == type_function ? pointer_to(type)
                                                        : type;
        *tail = parameter;
        tail = &parameter->next;
        if (!take(TEXT(","))) {
            expect(TEXT(")"));
            break;
        }
    }
    return first;
}

// What comes after a name in a declaration: [length] for an array, (parameters) for
// a function.
static struct type *suffixes(struct type *base) {
    if (take(TEXT("("))) {
        struct type *function = type_new(type_function, 1, 1, base);
        function->members = parameters();
        return function;
    }
    if (take(TEXT("["))) {
        bool open = is(TEXT("]"));
        uint64_t count = open ? 0 : known_number();
        expect(TEXT("]"));
        struct type *of = suffixes(base);
        struct type *array = type_new(type_array, count * of->size, of->align, of);
        array->count = count;
        array->open = open;
        return array;
    }
    return base;
}

static void skip_qualifiers(void) {
    while (take(TEXT("const")) || take(TEXT("volatile")) || take(TEXT("restrict"))) {
    }
}

// The part of a declaration that says the name and what it is: a pointer to, an
// array of, a function returning the type the declaration began with.
static struct type *declarator(struct type *base, struct text *name) {
    while (take(TEXT("*"))) {
        base = pointer_to(base);
        skip_qualifiers();
    }
    if (is(TEXT("(")) && tokens[at + 1].kind == token_mark &&
        (tokens[at + 1].text.bytes[0] == '*' || tokens[at + 1].text.bytes[0] == '(')) {
        // Brackets around the middle: what follows them applies first, so read
        // that, then come back for the middle.
        uint64_t middle = ++at;
        for (uint64_t open = 1; open > 0 && more(); at++) {
            open += is(TEXT("(")) ? 1 : 0;
            open -= is(TEXT(")")) ? 1 : 0;
        }
        base = suffixes(base);
        uint64_t after = at;
        at = middle;
        struct type *type = declarator(base, name);
        at = after;
        return type;
    }
    if (now()->kind == token_name) {
        *name = now()->text;
        step();
    }
    return suffixes(base);
}

static struct type *type_name(void) {
    struct text name = {};
    return declarator(specifiers(nullptr, nullptr, nullptr, nullptr), &name);
}

// struct, with a tag or members in braces or both.
static struct type *struct_type(void) {
    struct text tag = now()->kind == token_name ? now()->text : (struct text){};
    struct entry *entry = tag.length > 0 ? find(tag, true) : nullptr;
    at += tag.length > 0 ? 1 : 0;
    if (!is(TEXT("{")) && entry != nullptr) {
        return entry->type;
    }
    // A struct named before its members were given is the same struct, now whole.
    struct type *type = entry != nullptr && entry->type->members == nullptr
                            ? entry->type
                            : type_new(type_struct, 0, 1, nullptr);
    if (tag.length > 0 && (entry == nullptr || entry->type != type)) {
        add(tag, entry_tag, type);
    }
    if (!take(TEXT("{"))) {
        return type;
    }
    struct member **tail = &type->members;
    while (!take(TEXT("}")) && more()) {
        struct type *base = specifiers(nullptr, nullptr, nullptr, nullptr);
        do {
            struct member *member = keep(sizeof *member);
            member->type = declarator(base, &member->name);
            type->align = member->type->align > type->align ? member->type->align : type->align;
            member->offset =
                (type->size + member->type->align - 1) / member->type->align * member->type->align;
            type->size = member->offset + member->type->size;
            *tail = member;
            tail = &member->next;
        } while (take(TEXT(",")));
        expect(TEXT(";"));
    }
    type->size = (type->size + type->align - 1) / type->align * type->align;
    return type;
}

// enum, with a tag or names in braces or both: each name a number, one more than
// the last unless it says.
static struct type *enum_type(void) {
    struct type *type = integer(4, true);
    uint64_t value = 0;
    if (now()->kind == token_name) {
        step();
    }
    if (take(TEXT("{"))) {
        while (!take(TEXT("}")) && more()) {
            struct text name = now()->text;
            step();
            value = take(TEXT("=")) ? known_number() : value;
            add(name, entry_number, type)->value = value++;
            if (!take(TEXT(","))) {
                expect(TEXT("}"));
                break;
            }
        }
    }
    return type;
}

// The start of a declaration: the type, and the words that say how the thing is kept.
static struct type *specifiers(bool *is_static, bool *is_extern, bool *is_typedef,
                               bool *is_constant) {
    struct type *type = nullptr;
    bool is_unsigned = false;
    bool plain = false;
    uint64_t size = 0;
    bool unused = false;
    for (;;) {
        const struct entry *entry = now()->kind == token_name ? find(now()->text, false) : nullptr;
        if (take(TEXT("static"))) {
            *(is_static != nullptr ? is_static : &unused) = true;
        } else if (take(TEXT("extern"))) {
            *(is_extern != nullptr ? is_extern : &unused) = true;
        } else if (take(TEXT("typedef"))) {
            *(is_typedef != nullptr ? is_typedef : &unused) = true;
        } else if (take(TEXT("constexpr"))) {
            *(is_constant != nullptr ? is_constant : &unused) = true;
        } else if (take(TEXT("const")) || take(TEXT("volatile")) || take(TEXT("inline")) ||
                   take(TEXT("restrict")) || take(TEXT("signed"))) {
            plain = plain || tokens[at - 1].text.bytes[0] == 's';
        } else if (is(TEXT("[")) && at_type()) {
            // An attribute, in double square brackets: nothing the compiler acts on.
            while (!take(TEXT("]")) && more()) {
                step();
            }
            expect(TEXT("]"));
        } else if (take(TEXT("unsigned"))) {
            is_unsigned = plain = true;
        } else if (take(TEXT("void"))) {
            type = &void_type;
        } else if (take(TEXT("bool"))) {
            type = &bool_type;
        } else if (take(TEXT("char"))) {
            size = 1;
        } else if (take(TEXT("short"))) {
            size = 2;
        } else if (take(TEXT("int"))) {
            plain = true;
        } else if (take(TEXT("long"))) {
            size = 8;
        } else if (take(TEXT("struct"))) {
            type = struct_type();
        } else if (take(TEXT("enum"))) {
            type = enum_type();
        } else if (take(TEXT("typeof"))) {
            expect(TEXT("("));
            if (at_type()) {
                type = type_name();
            } else {
                uint64_t mark = lent();
                type = expression()->type;
                hand_back(mark);
            }
            expect(TEXT(")"));
        } else if (entry != nullptr && entry->kind == entry_type && type == nullptr && size == 0 &&
                   !plain) {
            type = entry->type;
            step();
        } else {
            break;
        }
    }
    if (type == nullptr && size == 0 && !plain) {
        wrong(TEXT("The compiler expected a type, not "), now()->text);
        return integer(4, true);
    }
    return type != nullptr ? type : integer(size == 0 ? 4 : size, !is_unsigned);
}

// A declaration inside a function: returns what gives the things declared their
// values. One that is static or constexpr has its place in the image, not the frame.
static struct node *declaration(void) {
    bool is_static = false;
    bool is_extern = false;
    bool is_typedef = false;
    bool is_constant = false;
    struct type *base = specifiers(&is_static, &is_extern, &is_typedef, &is_constant);
    struct node *statements = node_new(node_block, &void_type, nullptr, nullptr);
    struct node **tail = &statements->left;
    while (!take(TEXT(";")) && more()) {
        struct text name = {};
        struct type *type = declarator(base, &name);
        if (is_typedef) {
            add(name, entry_type, type);
        } else if (is_extern || type->kind == type_function) {
            add(name, entry_object, type)->symbol = shared_named(name);
        } else if (is_static || is_constant) {
            struct entry *entry = add(name, entry_object, type);
            entry->symbol = symbol_new(name);
            define(entry, is_constant);
        } else {
            // The name means the new thing from here on, in its own value too. Only an
            // array whose length its value gives has no place until the value is read.
            bool placed = !type->open;
            uint64_t where = placed ? local(type) : 0;
            struct entry *entry = add(placed ? name : (struct text){}, entry_object, type);
            if (take(TEXT("="))) {
                *tail = local_value(type, &where, placed);
                tail = *tail != nullptr ? &(*tail)->next : tail;
            } else if (!placed) {
                wrong(TEXT("The compiler cannot tell how long the array is: "), name);
            }
            entry->name = name;
            entry->is_local = true;
            entry->value = where;
        }
        if (!take(TEXT(","))) {
            expect(TEXT(";"));
            break;
        }
    }
    return statements;
}

static struct node *statement(void) {
    if (is(TEXT("{"))) {
        return block();
    }
    if (take(TEXT(";"))) {
        return node_new(node_block, &void_type, nullptr, nullptr);
    }
    if (take(TEXT("if"))) {
        expect(TEXT("("));
        struct node *node = node_new(node_if, &void_type, worth(expression()), nullptr);
        expect(TEXT(")"));
        node->right = statement();
        node->third = take(TEXT("else")) ? statement() : nullptr;
        return node;
    }
    if (take(TEXT("while"))) {
        expect(TEXT("("));
        struct node *node = node_new(node_loop, &void_type, worth(expression()), nullptr);
        expect(TEXT(")"));
        node->right = statement();
        return node;
    }
    if (take(TEXT("do"))) {
        struct node *node = node_new(node_loop, &void_type, nullptr, statement());
        expect(TEXT("while"));
        expect(TEXT("("));
        node->left = worth(expression());
        node->after = true;
        expect(TEXT(")"));
        expect(TEXT(";"));
        return node;
    }
    if (take(TEXT("for"))) {
        // What the first part declares is known only inside the loop.
        uint64_t scope = entry_count;
        expect(TEXT("("));
        struct node *first = at_type() ? declaration() : nullptr;
        if (first == nullptr && !take(TEXT(";"))) {
            first = expression();
            expect(TEXT(";"));
        }
        struct node *loop =
            node_new(node_loop, &void_type, is(TEXT(";")) ? nullptr : worth(expression()), nullptr);
        expect(TEXT(";"));
        loop->third = is(TEXT(")")) ? nullptr : expression();
        expect(TEXT(")"));
        loop->right = statement();
        entry_count = scope;
        if (first == nullptr) {
            return loop;
        }
        first->next = loop;
        return node_new(node_block, &void_type, first, nullptr);
    }
    if (take(TEXT("return"))) {
        struct node *node = node_new(node_return, &void_type, nullptr, nullptr);
        if (!is(TEXT(";"))) {
            struct node *value = expression();
            // A struct is put where the caller said, and that place is the result.
            node->left = in_place(returns)
                             ? assign(node_new(node_deref, returns,
                                               local_node(result_at, pointer_to(returns)), nullptr),
                                      value)
                             : cast(worth(value), returns);
        }
        expect(TEXT(";"));
        return node;
    }
    if (take(TEXT("break")) || take(TEXT("continue"))) {
        struct node *node =
            node_new(tokens[at - 1].text.bytes[0] == 'b' ? node_break : node_continue, &void_type,
                     nullptr, nullptr);
        expect(TEXT(";"));
        return node;
    }
    if (at_type()) {
        return declaration();
    }
    struct node *node = expression();
    expect(TEXT(";"));
    return node;
}

// Statements in braces. What they declare is known only up to the closing brace.
static struct node *block(void) {
    struct node *node = node_new(node_block, &void_type, nullptr, nullptr);
    struct node **tail = &node->left;
    uint64_t scope = entry_count;
    expect(TEXT("{"));
    while (!take(TEXT("}")) && more()) {
        *tail = statement();
        tail = &(*tail)->next;
    }
    entry_count = scope;
    return node;
}

// A function's body follows: reads it and has its machine code made. The parameters
// were pushed in order, so the last is nearest the frame's base; a struct among them
// was given as where it is, and is copied into the frame first.
static void function(struct symbol *symbol, const struct type *type) {
    uint64_t scope = entry_count;
    uint64_t count = in_place(type->of) ? 1 : 0;
    uint64_t index = count;
    struct node *copies = node_new(node_block, &void_type, nullptr, nullptr);
    struct node **tail = &copies->left;
    for (const struct member *parameter = type->members; parameter != nullptr;
         parameter = parameter->next) {
        count++;
    }
    in_function = true;
    frame = 0;
    returns = type->of;
    result_at = 16 + 8 * (count - 1);
    for (const struct member *parameter = type->members; parameter != nullptr;
         parameter = parameter->next) {
        struct entry *entry = add(parameter->name, entry_object, parameter->type);
        entry->is_local = true;
        entry->value = 16 + 8 * (count - 1 - index++);
        if (in_place(parameter->type)) {
            struct node *given = local_node(entry->value, pointer_to(parameter->type));
            entry->value = local(parameter->type);
            *tail = assign(local_node(entry->value, parameter->type),
                           node_new(node_deref, parameter->type, given, nullptr));
            tail = &(*tail)->next;
        }
    }
    *tail = block();
    generate(symbol, copies, frame);
    entry_count = scope;
    in_function = false;
}

void parse(void) {
    // What the standard headers give, which the compiler knows without reading them:
    // the whole-number types by size, and the most each can hold.
    static const struct {
        const char *name;
        uint64_t size;
        bool is_signed;
        uint64_t most;
    } known[] = {{"uint8_t", 1, false, 0},
                 {"uint16_t", 2, false, 0},
                 {"uint32_t", 4, false, 0},
                 {"uint64_t", 8, false, 0},
                 {"int8_t", 1, true, 0},
                 {"int16_t", 2, true, 0},
                 {"int32_t", 4, true, 0},
                 {"int64_t", 8, true, 0},
                 {"size_t", 8, false, 0},
                 {"uintptr_t", 8, false, 0},
                 {"UINT8_MAX", 4, true, UINT8_MAX},
                 {"UINT16_MAX", 4, true, UINT16_MAX},
                 {"INT32_MAX", 4, true, INT32_MAX},
                 {"UINT32_MAX", 4, false, UINT32_MAX},
                 {"INT64_MAX", 8, true, INT64_MAX},
                 {"UINT64_MAX", 8, false, UINT64_MAX}};
    at = 0;
    entry_count = 0;
    for (uint64_t index = 0; index < sizeof known / sizeof *known; index++) {
        uint64_t length = 0;
        while (known[index].name[length] != 0) {
            length++;
        }
        add((struct text){(const uint8_t *)known[index].name, length},
            known[index].most == 0 ? entry_type : entry_number,
            integer(known[index].size, known[index].is_signed))
            ->value = known[index].most;
    }
    while (more()) {
        // One declaration at the file's top: types, objects with their values,
        // functions with their bodies.
        uint64_t mark = lent();
        bool is_static = false;
        bool is_extern = false;
        bool is_typedef = false;
        bool is_constant = false;
        struct type *base = specifiers(&is_static, &is_extern, &is_typedef, &is_constant);
        while (!take(TEXT(";")) && more()) {
            struct text name = {};
            struct type *type = declarator(base, &name);
            struct entry *entry = find(name, false);
            if (is_typedef) {
                add(name, entry_type, type);
            } else {
                if (entry == nullptr || entry->kind != entry_object) {
                    entry = add(name, entry_object, type);
                    entry->symbol =
                        is_static || is_constant ? symbol_new(name) : shared_named(name);
                }
                entry->type = type->kind == type_function && !is(TEXT("{")) ? entry->type : type;
                if (type->kind == type_function && is(TEXT("{"))) {
                    function(entry->symbol, type);
                    break;
                }
                if (type->kind != type_function && (!is_extern || is(TEXT("=")))) {
                    define(entry, is_constant);
                }
            }
            if (!take(TEXT(","))) {
                expect(TEXT(";"));
                break;
            }
        }
        hand_back(mark);
    }
}
