# Copying and filling memory, for the core and every module the build makes (spec
# section 9). The system's own compiler, and the tests on the development computer,
# use the versions in C instead (record.c).

.intel_syntax noprefix
.text

# void *memcpy(void *to, const void *from, size_t count)
# Why not C: the processor copies a run of memory by an instruction of its own, eight
# bytes at a time, many times faster than a loop written in C moves it; and everything
# shown on the screen is memory copied.
.global memcpy
memcpy:
    mov rax, rdi
    mov rcx, rdx
    shr rcx, 3
    rep movsq
    mov rcx, rdx
    and rcx, 7
    rep movsb
    ret

# void *memset(void *to, int byte, size_t count)
# Why not C: as above, for filling.
.global memset
memset:
    mov r8, rdi
    movzx eax, sil
    mov r9, 0x0101010101010101
    imul rax, r9
    mov rcx, rdx
    shr rcx, 3
    rep stosq
    mov rcx, rdx
    and rcx, 7
    rep stosb
    mov rax, r8
    ret
