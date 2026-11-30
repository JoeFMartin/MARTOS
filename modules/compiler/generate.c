// Machine code for this processor from a function's tree. The code is plain: every
// value is worked out into the register rax, with the stack holding whatever must
// wait, and every variable lives in the function's frame on the stack.
//
// How one function calls another is the compiler's own business, since it compiles
// everything in a module: the arguments are pushed in order, each in eight bytes, a
// struct as where it is; the caller takes them off again; the result is in rax, a
// struct's as where it is, in room the caller gave the address of as a first argument.
#include "compiler.h"

static void bytes(struct text code) { code_bytes(code); }

static bool in_place(const struct type *type) {
    return type->kind == type_array || type->kind == type_struct || type->kind == type_function;
}

// Makes rax hold a whole value of a type: what does not fit the type cut off, and
// the rest of the register filled as the type's sign says.
static void fit(const struct type *type) {
    if (type->kind == type_bool) {
        bytes(TEXT("\x48\x85\xc0\x0f\x95\xc0\x0f\xb6\xc0")); // test rax,rax; setne al; movzx eax,al
    } else if (type->kind != type_integer || type->size == 8) {
        return;
    } else if (type->size == 4) {
        bytes(type->is_signed ? TEXT("\x48\x63\xc0")
                              : TEXT("\x89\xc0")); // movsxd rax,eax; mov eax,eax
    } else if (type->size == 2) {
        bytes(type->is_signed ? TEXT("\x48\x0f\xbf\xc0") : TEXT("\x0f\xb7\xc0")); // movsx/movzx ax
    } else {
        bytes(type->is_signed ? TEXT("\x48\x0f\xbe\xc0") : TEXT("\x0f\xb6\xc0")); // movsx/movzx al
    }
}

// Replaces the address in rax with the value there.
static void load(const struct type *type) {
    if (in_place(type)) {
        return;
    }
    if (type->size == 8) {
        bytes(TEXT("\x48\x8b\x00")); // mov rax,[rax]
    } else if (type->size == 4) {
        bytes(type->is_signed ? TEXT("\x48\x63\x00")
                              : TEXT("\x8b\x00")); // movsxd rax,[rax]; mov eax,[rax]
    } else if (type->size == 2) {
        bytes(type->is_signed ? TEXT("\x48\x0f\xbf\x00") : TEXT("\x0f\xb7\x00"));
    } else {
        bytes(type->is_signed ? TEXT("\x48\x0f\xbe\x00") : TEXT("\x0f\xb6\x00"));
    }
}

// Puts rax where rcx says: a value, or, for what is used in place, a copy of what
// rax says the place of. rax is left as the value, or as where the copy is.
static void store(const struct type *type, uint64_t size) {
    if (in_place(type)) {
        bytes(TEXT("\x48\x89\xcf\x48\x89\xc6\x48\x89\xc8\xb9")); // mov rdi,rcx; mov rsi,rax; mov
                                                                 // rax,rcx; mov ecx,
        code_number(size, 4);
        bytes(TEXT("\xf3\xa4")); // rep movsb
    } else if (type->size == 8) {
        bytes(TEXT("\x48\x89\x01"));
    } else if (type->size == 4) {
        bytes(TEXT("\x89\x01"));
    } else if (type->size == 2) {
        bytes(TEXT("\x66\x89\x01"));
    } else {
        bytes(TEXT("\x88\x01"));
    }
}

// A jump whose distance is not known yet: returns where the distance goes.
static uint64_t jump(struct text instruction) {
    bytes(instruction);
    code_number(0, 4);
    return code_at() - 4;
}

static void land(uint64_t at) { code_patch(at, (uint32_t)(code_at() - (at + 4))); }

static void jump_back(struct text instruction, uint64_t to) {
    bytes(instruction);
    code_number(to - (code_at() + 4), 4);
}

static const struct text jump_always = {(const uint8_t *)"\xe9", 1};
static const struct text jump_if_not = {(const uint8_t *)"\x48\x85\xc0\x0f\x84",
                                        5}; // test rax,rax; je
static const struct text jump_if = {(const uint8_t *)"\x48\x85\xc0\x0f\x85",
                                    5}; // test rax,rax; jne

// The jumps out of the loops being written: a break's or a continue's, with how
// deep its loop is, waiting to be told where to land.
constexpr uint64_t most_leaving = 1024;
static struct {
    uint64_t at, depth;
    bool again;
} leaving[most_leaving];
static uint64_t leaving_count, depth;

// Lands the innermost loop's jumps of one kind here.
static void land_leaving(bool again) {
    uint64_t kept = 0;
    for (uint64_t index = 0; index < leaving_count; index++) {
        if (leaving[index].depth == depth && leaving[index].again == again) {
            land(leaving[index].at);
        } else {
            leaving[kept++] = leaving[index];
        }
    }
    leaving_count = kept;
}

static void value(const struct node *node);

// Leaves in rax where something is.
static void place(const struct node *node) {
    if (node->kind == node_local) {
        bytes(TEXT("\x48\x8d\x85")); // lea rax,[rbp+
        code_number(node->value, 4);
    } else if (node->kind == node_global || node->kind == node_string) {
        bytes(TEXT("\x48\xb8")); // mov rax,
        code_refer(node->symbol, 0, false);
    } else if (node->kind == node_member) {
        place(node->left);
        bytes(TEXT("\x48\x05")); // add rax,
        code_number(node->value, 4);
    } else if (node->kind == node_deref) {
        value(node->left);
    } else if (node->kind == node_comma) {
        value(node->left);
        place(node->right);
    } else if (in_place(node->type) && (node->kind == node_call || node->kind == node_assign ||
                                        node->kind == node_conditional)) {
        value(node);
    } else {
        fail(TEXT("That is not something with a place in memory."), (struct text){});
    }
}

// Both sides of an operation: the left in rax, the right in rcx.
static void sides(const struct node *node) {
    value(node->left);
    bytes(TEXT("\x50")); // push rax
    value(node->right);
    bytes(TEXT("\x48\x89\xc1\x58")); // mov rcx,rax; pop rax
}

// One of the two-sided operations, on rax and rcx, into rax.
static void operate(uint8_t mark, const struct type *type) {
    bool is_signed = type->kind == type_integer && type->is_signed;
    if (mark == '+') {
        bytes(TEXT("\x48\x01\xc8"));
    } else if (mark == '-') {
        bytes(TEXT("\x48\x29\xc8"));
    } else if (mark == '*') {
        bytes(TEXT("\x48\x0f\xaf\xc1"));
    } else if (mark == '/' || mark == '%') {
        // rdx:rax over rcx: the answer in rax and what is left over in rdx.
        bytes(is_signed ? TEXT("\x48\x99\x48\xf7\xf9") : TEXT("\x31\xd2\x48\xf7\xf1"));
        bytes(mark == '%' ? TEXT("\x48\x89\xd0") : TEXT(""));
    } else if (mark == '&') {
        bytes(TEXT("\x48\x21\xc8"));
    } else if (mark == '|') {
        bytes(TEXT("\x48\x09\xc8"));
    } else if (mark == '^') {
        bytes(TEXT("\x48\x31\xc8"));
    } else if (mark == '<') {
        bytes(TEXT("\x48\xd3\xe0")); // shl rax,cl
    } else {
        bytes(is_signed ? TEXT("\x48\xd3\xf8") : TEXT("\x48\xd3\xe8")); // sar or shr rax,cl
    }
    fit(type);
}

static void value(const struct node *node) {
    if (failure.length > 0 || node == nullptr) {
        return;
    }
    if (node->kind == node_number) {
        if (node->value <= UINT32_MAX) {
            bytes(TEXT("\xb8")); // mov eax,
            code_number(node->value, 4);
        } else {
            bytes(TEXT("\x48\xb8")); // mov rax,
            code_number(node->value, 8);
        }
    } else if (node->kind == node_string || node->kind == node_local || node->kind == node_global ||
               node->kind == node_member) {
        place(node);
        load(node->type);
    } else if (node->kind == node_deref) {
        value(node->left);
        load(node->type);
    } else if (node->kind == node_address) {
        place(node->left);
    } else if (node->kind == node_cast) {
        const struct type *from = node->left->type;
        value(node->left);
        if (from->kind != node->type->kind || from->size != node->type->size ||
            from->is_signed != node->type->is_signed) {
            fit(node->type);
        }
    } else if (node->kind == node_negate || node->kind == node_invert) {
        value(node->left);
        bytes(node->kind == node_negate ? TEXT("\x48\xf7\xd8") : TEXT("\x48\xf7\xd0"));
        fit(node->type);
    } else if (node->kind == node_not) {
        value(node->left);
        bytes(TEXT("\x48\x85\xc0\x0f\x94\xc0\x0f\xb6\xc0")); // test rax,rax; sete al; movzx eax,al
    } else if (node->kind == node_binary) {
        sides(node);
        operate(node->mark, node->type);
    } else if (node->kind == node_compare) {
        // The second byte of "set al if": equal, not, less, greater, at most, at
        // least; for numbers with a sign and for those without.
        static const char marks[] = "=!<>[]";
        static const uint8_t with_sign[] = {0x94, 0x95, 0x9c, 0x9f, 0x9e, 0x9d};
        static const uint8_t without[] = {0x94, 0x95, 0x92, 0x97, 0x96, 0x93};
        const struct type *type = node->left->type;
        uint64_t which = 0;
        while (which < 5 && (uint8_t)marks[which] != node->mark) {
            which++;
        }
        sides(node);
        bytes(TEXT("\x48\x39\xc8\x0f")); // cmp rax,rcx; set..
        code_number(
            type->kind == type_integer && type->is_signed ? with_sign[which] : without[which], 1);
        bytes(TEXT("\xc0\x0f\xb6\xc0")); // ..al; movzx eax,al
    } else if (node->kind == node_and || node->kind == node_or) {
        // The right side is worked out only if the left has not settled it.
        struct text leave = node->kind == node_and ? jump_if_not : jump_if;
        value(node->left);
        uint64_t settled = jump(leave);
        value(node->right);
        uint64_t settled_too = jump(leave);
        bytes(node->kind == node_and ? TEXT("\xb8\x01\x00\x00\x00") : TEXT("\x31\xc0"));
        uint64_t done = jump(jump_always);
        land(settled);
        land(settled_too);
        bytes(node->kind == node_and ? TEXT("\x31\xc0") : TEXT("\xb8\x01\x00\x00\x00"));
        land(done);
    } else if (node->kind == node_assign) {
        // Bytes put into an array of them are no more than either holds.
        uint64_t size = node->left->type->size < node->right->type->size ? node->left->type->size
                                                                         : node->right->type->size;
        place(node->left);
        bytes(TEXT("\x50"));
        value(node->right);
        bytes(TEXT("\x59")); // pop rcx
        store(node->left->type, size);
    } else if (node->kind == node_assign_with) {
        // The place is worked out once. The right side has the type the operation is
        // done in; the left's value is taken to it, and the answer brought back.
        place(node->left);
        bytes(TEXT("\x50"));
        load(node->left->type);
        bytes(node->after ? TEXT("\x50") : TEXT(""));
        fit(node->right->type);
        bytes(TEXT("\x50"));
        value(node->right);
        bytes(TEXT("\x48\x89\xc1\x58"));
        operate(node->mark, node->right->type);
        fit(node->left->type);
        bytes(node->after ? TEXT("\x5a\x59") : TEXT("\x59")); // pop rdx (what it was); pop rcx
        store(node->left->type, 0);
        bytes(node->after ? TEXT("\x48\x89\xd0") : TEXT("")); // mov rax,rdx
    } else if (node->kind == node_conditional || node->kind == node_if) {
        value(node->left);
        uint64_t otherwise = jump(jump_if_not);
        value(node->right);
        uint64_t done = jump(jump_always);
        land(otherwise);
        value(node->third);
        land(done);
    } else if (node->kind == node_comma) {
        value(node->left);
        value(node->right);
    } else if (node->kind == node_call) {
        uint64_t pushed = 0;
        if (node->type->kind == type_struct) {
            bytes(TEXT("\x48\x8d\x85")); // lea rax,[rbp+
            code_number(node->value, 4);
            bytes(TEXT("\x50"));
            pushed++;
        }
        for (const struct node *argument = node->right; argument != nullptr;
             argument = argument->next) {
            value(argument);
            bytes(TEXT("\x50"));
            pushed++;
        }
        if (node->left->kind == node_global && node->left->type->kind == type_function) {
            bytes(TEXT("\xe8")); // call
            code_refer(node->left->symbol, 0, true);
        } else {
            value(node->left);
            bytes(TEXT("\xff\xd0")); // call rax
        }
        bytes(TEXT("\x48\x81\xc4")); // add rsp,
        code_number(pushed * 8, 4);
    } else if (node->kind == node_zero) {
        place(node->left);
        bytes(TEXT("\x48\x89\xc7\x31\xc0\xb9")); // mov rdi,rax; xor eax,eax; mov ecx,
        code_number(node->left->type->size, 4);
        bytes(TEXT("\xf3\xaa")); // rep stosb
    } else if (node->kind == node_block) {
        for (const struct node *statement = node->left; statement != nullptr;
             statement = statement->next) {
            value(statement);
        }
    } else if (node->kind == node_loop) {
        // after: the body is done once before the condition is first looked at.
        uint64_t top = code_at();
        uint64_t out = 0;
        depth++;
        if (node->left != nullptr && !node->after) {
            value(node->left);
            out = jump(jump_if_not);
        }
        value(node->right);
        land_leaving(true);
        value(node->third);
        if (node->after) {
            value(node->left);
            jump_back(jump_if, top);
        } else {
            jump_back(jump_always, top);
        }
        if (out != 0) {
            land(out);
        }
        land_leaving(false);
        depth--;
    } else if (node->kind == node_break || node->kind == node_continue) {
        if (depth == 0 || leaving_count == most_leaving) {
            fail(TEXT("There is no loop here to leave, or too many ways out of one."),
                 (struct text){});
            return;
        }
        leaving[leaving_count].at = jump(jump_always);
        leaving[leaving_count].depth = depth;
        leaving[leaving_count++].again = node->kind == node_continue;
    } else if (node->kind == node_return) {
        value(node->left);
        bytes(TEXT("\x48\x89\xec\x5d\xc3")); // mov rsp,rbp; pop rbp; ret
    }
}

void generate(struct symbol *function, const struct node *body, uint64_t frame) {
    function->section = section_code;
    function->at = code_at();
    leaving_count = depth = 0;
    bytes(TEXT("\x55\x48\x89\xe5\x48\x81\xec")); // push rbp; mov rbp,rsp; sub rsp,
    code_number((frame + 15) / 16 * 16, 4);
    value(body);
    bytes(TEXT("\x48\x89\xec\x5d\xc3"));
    function->size = code_at() - function->at;
}

// uint64_t core_trap(enum trap operation, uint64_t first, uint64_t second,
//                    uint64_t third, uint64_t fourth)
// A module reaches the core only through the INT instruction, with the arguments in
// rdi, rsi, rdx, rcx and r8; the core leaves the result in rax (runtime/abi.h).
void generate_trap(struct symbol *function) {
    function->section = section_code;
    function->at = code_at();
    bytes(TEXT("\x48\x8b\x7c\x24\x28" // mov rdi,[rsp+40]: the first argument was pushed first
               "\x48\x8b\x74\x24\x20" // mov rsi,[rsp+32]
               "\x48\x8b\x54\x24\x18" // mov rdx,[rsp+24]
               "\x48\x8b\x4c\x24\x10" // mov rcx,[rsp+16]
               "\x4c\x8b\x44\x24\x08" // mov r8,[rsp+8]
               "\xcd\x80\xc3"));      // int 0x80; ret
    function->size = code_at() - function->at;
}
