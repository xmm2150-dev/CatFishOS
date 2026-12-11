/* open_os - linker script for RAM-boot payload in SDRAM.
 *
 * Loaded by open_psi_ram via OFLS4 RAM_WRITE/RAM_EXEC (see README.md):
 * entry _start at 0x60000000, called as a plain C function from the agent
 * after it has initialized SDRAM, disabled D-cache and soft-disconnected
 * USB.  This link therefore only describes our own image + stacks.
 */
ENTRY(_start)

SECTIONS
{
    . = 0x60000000;

    .text.boot : {
        KEEP(*(.text.boot))
    }

    /* VBAR (CP15 c12,c0,0) requires 32-byte alignment (bits[4:0] == 0). */
    .vectors : ALIGN(32) {
        KEEP(*(.vectors))
    }

    .text : ALIGN(4) {
        *(.text*)
    }

    .rodata : ALIGN(4) {
        *(.rodata*)
    }

    .data : ALIGN(4) {
        *(.data*)
    }

    . = ALIGN(4);
    __bss_start__ = .;
    .bss (NOLOAD) : {
        *(.bss*)
        *(COMMON)
    }
    . = ALIGN(4);
    __bss_end__ = .;

    /* Per-mode stacks carved right above .bss (tops are the symbols
     * start.S loads into sp). Single section, symbols mark each top. */
    .stacks (NOLOAD) : {
        . = ALIGN(8);
        . += 0x1000;
        _stack_fiq_top = .;
        . += 0x2000;
        _stack_irq_top = .;
        . += 0x1000;
        _stack_abt_top = .;
        . += 0x1000;
        _stack_und_top = .;
        . += 0x2000;
        _stack_sys_top = .;
        . += 0x8000;
        _stack_svc_top = .;
    }

    /* M0 budget: keep the whole image inside the first 512 KiB of SDRAM
     * (leaves the rest free for future segments / scatter-like copies). */
    ASSERT(_stack_svc_top <= 0x60080000, "open_os image exceeds its 512KiB SDRAM budget")

    /DISCARD/ : {
        *(.ARM.exidx*)
        *(.ARM.extab*)
        *(.comment)
        *(.note*)
    }
}
