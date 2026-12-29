/* CatFishOS - linker script for RAM-boot payload in SDRAM.
 *
 * Loaded by open_psi_ram via OFLS4 RAM_WRITE/RAM_EXEC:
 * entry _start at 0x60000000.  Kernel image + stacks + L1 table + USR32
 * UI (.user/.user.data/.user.bss) sit inside the first 4 MiB of SDRAM
 * (0x60000000..0x603FFFFF); the cached kernel heap occupies 0x60400000..0x63CFFFFF.
 */
ENTRY(_start)

MEMORY
{
    SDRAM (rwx) : ORIGIN = 0x60000000, LENGTH = 4096K
    ITCM  (rx)  : ORIGIN = 0xFFFF0000, LENGTH = 4K
}

SECTIONS
{
    .text.boot : {
        KEEP(*(.text.boot))
    } > SDRAM

    .text : ALIGN(4) {
        *(EXCLUDE_FILE(*build/ui/*.o *build/ui/apps/*.o) .text*)
    } > SDRAM

    .rodata : ALIGN(4) {
        *(EXCLUDE_FILE(*build/ui/*.o *build/ui/apps/*.o) .rodata*)
    } > SDRAM

    .data : ALIGN(4) {
        *(EXCLUDE_FILE(*build/ui/*.o *build/ui/apps/*.o) .data*)
    } > SDRAM

    /* ITCM resident code (0xFFFF0000, 4 KiB budget): exception vectors and
     * icu_dispatcher.  LMA sits contiguously after .data in CatFishOS.bin. */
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

    /* Page-aligned shared USR32 read-only code/rodata window (AP=10 USR RO).
     * Includes pure stateless aeabi_div/mem helpers plus src/ui. */
    . = ALIGN(__itcm_load_start__ + SIZEOF(.itcm), 4096);
    __user_start__ = .;
    .user __user_start__ : ALIGN(4096) {
        KEEP(*(.user.text*))
        KEEP(*(.user.rodata*))
        *build/ui/*.o(.text* .rodata*)
        *build/ui/apps/*.o(.text* .rodata*)
        . = ALIGN(4096);
    } > SDRAM
    __user_end__ = .;
    ASSERT(__user_start__ >= 0x60000000 && __user_end__ < 0x60400000 && __user_end__ > __user_start__, ".user out of SDRAM")
    ASSERT(__user_start__ >= __itcm_load_start__ + SIZEOF(.itcm), ".user overlaps .itcm load image")

    /* Page-aligned UI USR32 initialized data (AP=01 in kernel/other user AS,
     * mapped 1:1 AP=11 only inside the UI task address space). */
    . = ALIGN(4096);
    __user_data_start__ = .;
    .user.data : ALIGN(4096) {
        KEEP(*(.user.data*))
        *build/ui/*.o(.data*)
        *build/ui/apps/*.o(.data*)
        . = ALIGN(4096);
    } > SDRAM
    __user_data_end__ = .;

    .bss (NOLOAD) : ALIGN(4) {
        __bss_start__ = .;
        *(EXCLUDE_FILE(*build/ui/*.o *build/ui/apps/*.o) .bss*)
        *(EXCLUDE_FILE(*build/ui/*.o *build/ui/apps/*.o) COMMON)
        . = ALIGN(4096);
        __user_bss_start__ = .;
        KEEP(*(.user.bss*))
        *build/ui/*.o(.bss* COMMON)
        *build/ui/apps/*.o(.bss* COMMON)
        . = ALIGN(4096);
        __user_bss_end__ = .;
        __bss_end__ = .;
    } > SDRAM
    ASSERT(__bss_start__ >= __user_data_end__, ".bss overlaps .user.data")
    ASSERT(__bss_end__ <= 0x60400000, ".bss out of SDRAM budget")
    ASSERT((__user_data_start__ & 0xFFF) == 0 && (__user_data_end__ & 0xFFF) == 0 && (__user_bss_start__ & 0xFFF) == 0 && (__user_bss_end__ & 0xFFF) == 0, ".user.data/.user.bss must be 4 KiB aligned")

    /* Per-mode stacks carved right above .bss (tops loaded into sp by start.S). */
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
        . += 0x8000;
        _stack_svc_top = .;
    } > SDRAM

    /* 16 KiB-aligned L1 page table placed above .stacks within the 4 MiB
     * kernel window (mmu_build_tables() zeroes every entry explicitly). */
    .mmu_l1 (NOLOAD) : ALIGN(16384) {
        __mmu_l1_start__ = .;
        *(.mmu_l1)
        . = ALIGN(4);
        __mmu_l1_end__ = .;
    } > SDRAM

    ASSERT(_stack_svc_top <= 0x60400000 && __mmu_l1_end__ <= 0x60400000, "CatFishOS image exceeds its 4MiB SDRAM budget")

    __heap_start__ = 0x60400000;
    __heap_end__   = 0x63D00000;

    /DISCARD/ : {
        *(.ARM.exidx*)
        *(.ARM.extab*)
        *(.comment)
        *(.note*)
    }
}
