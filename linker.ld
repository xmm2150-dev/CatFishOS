/* CatFishOS - linker script for RAM-boot payload in SDRAM.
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

    /* Public API sections are link-time roots.  --gc-sections otherwise
     * silently drops a documented module interface (icu_read_*,
     * timer_poll_*, capcom_*, kmalloc*, msleep/udelay, log_*,
     * dwc2_ep0_*) as soon as the current build has no caller for it,
     * contradicting the "drivers expose their public .h, kernel wires
     * them" contract in docs/ARCHITECTURE.md.  With -ffunction-sections
     * each function is its own .text.<name> section, so the prefixes
     * below pin exactly the documented API (one-shot keep-all of
     * .text.* would defeat --gc-sections entirely). */
    .text : ALIGN(4) {
        KEEP(*(.text.icu_*))
        KEEP(*(.text.timer_*))
        KEEP(*(.text.capcom_*))
        KEEP(*(.text.usb_*))
        KEEP(*(.text.dwc2_*))
        KEEP(*(.text.mm_*))
        KEEP(*(.text.kmalloc*))
        KEEP(*(.text.kzalloc*))
        KEEP(*(.text.log_*))
        KEEP(*(.text.klog*))
        KEEP(*(.text.kvlog*))
        KEEP(*(.text.ipc_*))
        KEEP(*(.text.time_*))
        KEEP(*(.text.uptime_*))
        KEEP(*(.text.lcd_*))
        KEEP(*(.text.fbcon_*))
        KEEP(*(.text.kpd_*))
        KEEP(*(.text.udelay))
        KEEP(*(.text.msleep))
        KEEP(*(.text.panic*))
        KEEP(*(.text.exc_report))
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

    /* Keep kernel image + stacks inside the first 512 KiB of SDRAM.
     * Kernel heap uses 0x60100000..0x63E00000 (61 MiB), leaving
     * 0x63F00000..0x63FFFFFF reserved for open_psi OFLS staging. */
    ASSERT(_stack_svc_top <= 0x60080000, "CatFishOS image exceeds its 512KiB SDRAM budget")

    __heap_start__ = 0x60100000;
    __heap_end__   = 0x63E00000;

    /DISCARD/ : {
        *(.ARM.exidx*)
        *(.ARM.extab*)
        *(.comment)
        *(.note*)
    }
}
