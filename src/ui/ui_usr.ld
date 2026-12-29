/*
 * ui_usr.ld - Relocatable linker script grouping isolated UI objects into .user*.
 */
SECTIONS
{
    .user.text : {
        *(.text .text.* .text*)
    }
    .user.rodata : {
        *(.rodata .rodata.* .rodata* .data.rel.ro .data.rel.ro.*)
    }
    .user.data : {
        *(.data .data.* .data*)
    }
    .user.bss (NOLOAD) : {
        *(.bss .bss.* .bss* COMMON)
    }
}
