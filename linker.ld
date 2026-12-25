/* CatFishOS - linker script for RAM-boot payload in SDRAM.
 *
 * Loaded by open_psi_ram via OFLS4 RAM_WRITE/RAM_EXEC (see README.md):
 * entry _start at 0x60000000, called as a plain C function from the agent
 * after it has initialized SDRAM, disabled D-cache and soft-disconnected
 * USB.  This link therefore only describes our own image + stacks.
 */
ENTRY(_start)

MEMORY
{
    /* Expand kernel SDRAM window from 512 KiB to 1 MiB (mmu.c already maps
     * 0x60000000..0x600FFFFF via L2 with AP=01/10; __heap_start__ stays at
     * 0x60100000). */
    SDRAM (rwx) : ORIGIN = 0x60000000, LENGTH = 1024K
    ITCM  (rx)  : ORIGIN = 0xFFFF0000, LENGTH = 4K
}

SECTIONS
{
    .text.boot : {
        KEEP(*(.text.boot))
    } > SDRAM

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
        KEEP(*(.text.mmu_*))
        KEEP(*(.text.dcache_*))
        KEEP(*(.text.kmalloc*))
        KEEP(*(.text.kzalloc*))
        KEEP(*(.text.krealloc))
        KEEP(*(.text.kfree*))
        KEEP(*(.text.ctx_switch))
        KEEP(*(.text.thread_*))
        KEEP(*(.text.sched_*))
        KEEP(*(.text.log_*))
        KEEP(*(.text.klog*))
        KEEP(*(.text.kvlog*))
        KEEP(*(.text.ipc_*))
        KEEP(*(.text.shell_*))
        KEEP(*(.text.time_*))
        KEEP(*(.text.uptime_*))
        KEEP(*(.text.lcd_*))
        KEEP(*(.text.fbcon_*))
        KEEP(*(.text.rtc_*))
        KEEP(*(.text.kpd_*))
        KEEP(*(.text.i2c_*))
        KEEP(*(.text.tsp_*))
        KEEP(*(.text.pmu_*))
        KEEP(*(.text.audio_*))
        KEEP(*(.text.fmr_*))
        KEEP(*(.text.udelay))
        KEEP(*(.text.msleep))
        KEEP(*(.text.panic*))
        KEEP(*(.text.exc_*))
        KEEP(*(.text.syscall_*))
        *(.text*)
    } > SDRAM

    .rodata : ALIGN(4) {
        *(.rodata*)
    } > SDRAM

    /* Page-aligned read-only user text/rodata window (AP=10 USR RO). */
    . = ALIGN(4096);
    __user_start__ = .;
    .user : ALIGN(4096) {
        KEEP(*(.user.text*))
        KEEP(*(.user.rodata*))
        . = ALIGN(4096);
    } > SDRAM
    __user_end__ = .;

    .data : ALIGN(4) {
        *(.data*)
    } > SDRAM

    /* ITCM resident code (0xFFFF0000, conservative 4 KiB budget): exception
     * vector table immediately followed by icu_dispatcher (and optional
     * .itcm.text* hot routines).  LMA sits contiguously in CatFishOS.bin after
     * .data and is copied to VMA 0xFFFF0000 by icu_install_vector(). */
    .itcm : ALIGN(4) {
        __itcm_start__ = .;
        KEEP(*(.vectors))
        KEEP(*(.itcm.irq))
        *(.itcm.text*)
        . = ALIGN(4);
        __itcm_end__ = .;
    } > ITCM AT > SDRAM
    __itcm_load_start__ = LOADADDR(.itcm);
    ASSERT(__itcm_start__ == 0xFFFF0000, "ITCM section must start at 0xFFFF0000")
    ASSERT(SIZEOF(.itcm) <= 0x1000, "ITCM payload exceeds 4KiB budget")

    .bss (NOLOAD) : ALIGN(4) {
        __bss_start__ = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        __bss_end__ = .;
    } > SDRAM
    ASSERT(__bss_start__ >= __itcm_load_start__ + SIZEOF(.itcm), ".bss overlaps .itcm load image")
    ASSERT(__bss_start__ < 0x60100000 && __bss_end__ <= 0x60100000, ".bss out of SDRAM budget")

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
    } > SDRAM

    /* 16 KiB-aligned L1 page table placed at the top of the 512 KiB window
     * to avoid wasting up to 16 KiB of alignment padding between .bss and
     * .stacks (mmu_build_tables() zeroes every entry explicitly). */
    .mmu_l1 (NOLOAD) : ALIGN(16384) {
        *(.mmu_l1)
        . = ALIGN(4);
        __mmu_l1_end__ = .;
    } > SDRAM

    /* Keep kernel image + stacks + L1 table inside the first 1 MiB of SDRAM.
     * Kernel heap uses 0x60100000..0x63D00000 (60 MiB); 0x63D00000..0x63DFFFFF
     * holds MMU-guarded kernel thread stacks (4 KiB unmapped guard below each);
     * 0x63E00000..0x63EFFFFF is the uncached DMA aperture; 0x63F00000..0x63FFFFFF
     * stays reserved for open_psi OFLS staging. */
    ASSERT(_stack_svc_top <= 0x60100000 && __mmu_l1_end__ <= 0x60100000, "CatFishOS image exceeds its 1MiB SDRAM budget")

    __heap_start__ = 0x60100000;
    __heap_end__   = 0x63D00000;

    /DISCARD/ : {
        *(.ARM.exidx*)
        *(.ARM.extab*)
        *(.comment)
        *(.note*)
    }
}
