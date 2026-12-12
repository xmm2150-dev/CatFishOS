# open_os - bare-metal OS scaffold for PMB8815 / XMM2150 (GT-S5222).
# RAM-boot payload: loaded into SDRAM by open_psi_ram (RAM_WRITE/RAM_EXEC),
# run via: openifwd ram-boot -p usb -i build/open_os.bin --addr 0x60000000
#
# Build: make -C dwdtoolsrc/open_os        (from repo root)
# Check: make -C dwdtoolsrc/open_os check  (forbidden-instruction scan)
# Layout rules: docs/ARCHITECTURE.md (layers, folder map, dependency rules).

CROSS_COMPILE ?= arm-none-eabi-
CC      := $(CROSS_COMPILE)gcc
AS      := $(CROSS_COMPILE)as
LD      := $(CROSS_COMPILE)ld
OBJCOPY := $(CROSS_COMPILE)objcopy
OBJDUMP := $(CROSS_COMPILE)objdump

# Core: ARM1176JZF-S ARMv6KZ (r0p7, MIDR=0x410FB767) - hardware confirmed.
# Same flags as open_psi, plus -Werror (clean-build rule for this tree).
ARCH_FLAGS := -mcpu=arm1176jzf-s -marm -march=armv6zk
CPUFLAGS  := $(ARCH_FLAGS) -mfloat-abi=soft
INCDIRS   := -Isrc -Isrc/platform -Isrc/kernel \
             -Isrc/drivers/usb -Isrc/drivers/icu -Isrc/drivers/timer \
             -Isrc/drivers/lcd
# Verbose debug logs & bring-up diagnostics (0=clean kernel logs, 1=verbose)
DEBUG ?= 0
CFLAGS    := $(CPUFLAGS) -O2 -Wall -Wextra -Werror -ffreestanding -fno-builtin \
             -nostdlib -fno-stack-protector -ffunction-sections -fdata-sections \
             -DOPEN_OS_DEBUG=$(DEBUG) \
             $(INCDIRS) -MMD -MP
ASFLAGS   := $(CPUFLAGS) $(INCDIRS) -MMD -MP
LDFLAGS   := -T linker.ld -nostdlib --gc-sections --no-warn-rwx-segments

BUILD_DIR := build

# Layered sources (docs/ARCHITECTURE.md): arch -> platform -> drivers -> kernel.
# Flat objects in build/ (basenames unique across layers); VPATH finds sources.
VPATH := src/arch/arm1176 src/kernel src/drivers/usb src/drivers/icu \
         src/drivers/timer src/drivers/lcd
SRCS_S := src/arch/arm1176/start.S \
          src/arch/arm1176/aeabi_div.S \
          src/arch/arm1176/exc_handlers.S \
          src/drivers/icu/icu_dispatch.S
SRCS_C := src/kernel/main.c src/kernel/log.c \
          src/kernel/time.c src/kernel/mm.c src/kernel/panic.c \
          src/drivers/usb/dwc2.c \
          src/drivers/icu/icu.c \
          src/drivers/timer/timer.c \
          src/drivers/lcd/lcd.c
OBJS := $(BUILD_DIR)/start.o $(BUILD_DIR)/aeabi_div.o $(BUILD_DIR)/exc_handlers.o \
        $(BUILD_DIR)/main.o $(BUILD_DIR)/log.o $(BUILD_DIR)/time.o \
        $(BUILD_DIR)/mm.o $(BUILD_DIR)/panic.o \
        $(BUILD_DIR)/dwc2.o $(BUILD_DIR)/icu.o $(BUILD_DIR)/icu_dispatch.o \
        $(BUILD_DIR)/timer.o $(BUILD_DIR)/lcd.o

all: $(BUILD_DIR)/open_os.bin

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/%.o: %.S | $(BUILD_DIR)
	$(CC) $(ASFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: %.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/open_os.elf: $(OBJS) linker.ld
	$(LD) $(LDFLAGS) $(OBJS) -o $@

$(BUILD_DIR)/open_os.bin: $(BUILD_DIR)/open_os.elf
	$(OBJCOPY) -O binary $< $@

# AGENTS.md §1/§7 forbidden ARMv6T2/ARMv7 mnemonics must never appear in the
# image.  This is a blunt grep over objdump output; a hit fails the build.
check: $(BUILD_DIR)/open_os.elf
	@$(OBJDUMP) -d $< | grep -Eiq '\b(movw|movt|bfc|bfi|ubfx|sbfx|rbit|mls|dmb|dsb|isb|sdiv|udiv|ldrexb|strexb|ldrexh|strexh)\b' \
		&& { echo "[-] forbidden instruction found in open_os.elf (see AGENTS.md §1/§7)"; \
		     $(OBJDUMP) -d $< | grep -Ei '\b(movw|movt|bfc|bfi|ubfx|sbfx|rbit|mls|dmb|dsb|isb|sdiv|udiv|ldrexb|strexb|ldrexh|strexh)\b' | head -n 20; exit 1; } \
		|| echo "[+] check: no forbidden ARMv6T2/ARMv7 instructions"
	@size $<

dis: $(BUILD_DIR)/open_os.elf
	$(OBJDUMP) -d $<

clean:
	rm -rf $(BUILD_DIR)

DEPS := $(shell find $(BUILD_DIR) -name '*.d' 2>/dev/null)
-include $(DEPS)

.PHONY: all check dis clean
