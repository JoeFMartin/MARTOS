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
