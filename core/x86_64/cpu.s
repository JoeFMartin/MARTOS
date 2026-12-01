# Processor control for x86-64. Every routine here exists because it needs an
# instruction that C has no way to express. Arguments arrive in rdi, rsi (System V).

.intel_syntax noprefix
.text

# [[noreturn]] void arch_halt(void)
# Why not C: stopping the processor takes the CLI and HLT instructions.
.global arch_halt
arch_halt:
    cli
1:  hlt
    jmp 1b

# uint8_t port_read8(uint16_t port)
# Why not C: x86 I/O ports are not memory; only the IN instruction reads one.
.global port_read8
port_read8:
    mov dx, di
    in al, dx
    movzx eax, al
    ret

# void port_write8(uint16_t port, uint8_t value)
# Why not C: x86 I/O ports are not memory; only the OUT instruction writes one.
.global port_write8
port_write8:
    mov dx, di
    mov al, sil
    out dx, al
    ret

# void port_write16(uint16_t port, uint16_t value)
# Why not C: as port_write8; the power registers take two bytes at once.
.global port_write16
port_write16:
    mov dx, di
    mov ax, si
    out dx, ax
    ret

# void cpu_rest(void), never returns; an interrupt is the only way out of it.
# Why not C: resting the processor until the next interrupt is the HLT instruction.
.global cpu_rest
cpu_rest:
    hlt
    jmp cpu_rest

# [[noreturn]] void arch_resume(const struct context *context)
# Why not C: taking up a whole saved context ends in the IRETQ instruction.
.global arch_resume
arch_resume:
    mov rsp, rdi
    jmp interrupt_return

# uint64_t cpu_space(void)
# Why not C: the memory space in use is named by control register 3.
.global cpu_space
cpu_space:
    mov rax, cr3
    ret

# void cpu_enter_space(uint64_t space)
# Why not C: as above; writing control register 3 changes the memory space.
.global cpu_enter_space
cpu_enter_space:
    mov cr3, rdi
    ret

# void cpu_forget(uint64_t address)
# Why not C: the processor remembers where pages are, and drops one page from that
# memory only on the INVLPG instruction.
.global cpu_forget
cpu_forget:
    invlpg [rdi]
    ret

# void cpu_register_set(uint32_t which, uint64_t value)
# Why not C: the processor's model-specific registers are written only by WRMSR.
.global cpu_register_set
cpu_register_set:
    mov ecx, edi
    mov eax, esi
    mov rdx, rsi
    shr rdx, 32
    wrmsr
    ret

# uint64_t cpu_register(uint32_t which)
# Why not C: the processor's model-specific registers are read only by RDMSR.
.global cpu_register
cpu_register:
    mov ecx, edi
    rdmsr
    shl rdx, 32
    or rax, rdx
    ret

# uint64_t cpu_fault_address(void)
# Why not C: the address a page fault tripped on is in control register 2.
.global cpu_fault_address
cpu_fault_address:
    mov rax, cr2
    ret

# void cpu_load_tables(const void *segments, uint64_t segments_bytes,
#                      const void *gates, uint64_t gates_bytes)
# Why not C: the processor is pointed at its tables by LGDT, LIDT and LTR, and takes up
# new segments only through segment-register moves and a far return.
# The selectors match tables.c: 0x08 core code, 0x10 core data, 0x28 task.
.global cpu_load_tables
cpu_load_tables:
    sub rsp, 16
    dec rsi
    mov [rsp + 6], si
    mov [rsp + 8], rdi
    lgdt [rsp + 6]
    dec rcx
    mov [rsp + 6], cx
    mov [rsp + 8], rdx
    lidt [rsp + 6]
    add rsp, 16
    mov eax, 0x10
    mov ds, eax
    mov es, eax
    mov ss, eax
    mov eax, 0x28
    ltr ax
    pop rax
    push 0x08
    push rax
    retfq

# interrupt_entries: where the processor goes for each of its 256 interrupt vectors.
# Why not C: an interrupt arrives with no warning, so every register must be saved
# before any C code runs, and the way back is the IRETQ instruction.
# Each entry is 16 bytes, so entry n is at interrupt_entries + 16 * n. It pushes a zero
# where the processor pushed no error code, then its vector number.
.balign 16
.global interrupt_entries
interrupt_entries:
.set vector, 0
.rept 256
    .balign 16
    .if (vector != 8) && ((vector < 10) || (vector > 14)) && (vector != 17) && (vector != 21) && (vector != 29) && (vector != 30)
    push 0
    .endif
    push vector
    jmp interrupt_common
    .set vector, vector + 1
.endr

# Saves the registers as a struct context (processor.h), calls
# interrupt_arrived(struct context *), then resumes whatever that context now describes.
interrupt_common:
    push rax
    push rbx
    push rcx
    push rdx
    push rsi
    push rdi
    push rbp
    push r8
    push r9
    push r10
    push r11
    push r12
    push r13
    push r14
    push r15
    mov rdi, rsp
    cld
    call interrupt_arrived
interrupt_return:
    pop r15
    pop r14
    pop r13
    pop r12
    pop r11
    pop r10
    pop r9
    pop r8
    pop rbp
    pop rdi
    pop rsi
    pop rdx
    pop rcx
    pop rbx
    pop rax
    add rsp, 16
    iretq
