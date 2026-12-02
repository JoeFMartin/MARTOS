# How a module reaches the core (spec section 9). The runtime library's other assembly
# is bytes.s.

.intel_syntax noprefix
.text

# uint64_t core_trap(enum trap operation, uint64_t first, uint64_t second,
#                    uint64_t third, uint64_t fourth)
# Why not C: a module reaches the core only through the INT instruction. The arguments
# are already in rdi, rsi, rdx, rcx and r8, and the core leaves the result in rax.
.global core_trap
core_trap:
    int 0x80
    ret
