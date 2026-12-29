# CatFishOS - bare-metal OS scaffold for PMB8815 / XMM2150 (GT-S5222).
# RAM-boot payload: loaded into SDRAM by open_psi_ram (RAM_WRITE/RAM_EXEC),
# run via: openifwd ram-boot -p usb -i build/CatFishOS.bin --addr 0x60000000
#
# Build: make -C dwdtoolsrc/CatFishOS        (from repo root)
# Check: make -C dwdtoolsrc/CatFishOS check  (forbidden-instruction & USR32 scan)

CROSS_COMPILE ?= arm-none-eabi-
TOOLCHAIN ?= clang
LTO ?= 1
OBJCOPY := $(CROSS_COMPILE)objcopy
OBJDUMP := $(CROSS_COMPILE)objdump
ifeq ($(TOOLCHAIN),clang)
CC      := clang
LD      := ld.lld
TARGET_FLAGS := --target=arm-none-eabi
else
CC      := $(CROSS_COMPILE)gcc
LD      := $(CROSS_COMPILE)ld
TARGET_FLAGS :=
endif

# Core: ARM1176JZF-S ARMv6KZ (r0p7, MIDR=0x410FB767) - hardware confirmed.
ARCH_FLAGS := -mcpu=arm1176jzf-s -marm -march=armv6zk
CPUFLAGS  := $(TARGET_FLAGS) $(ARCH_FLAGS) -mfloat-abi=soft
VENDOR_DIR ?= vendor
INCDIRS   := -Isrc -Isrc/platform -Isrc/kernel -Isrc/ui \
             -Isrc/drivers/usb -Isrc/drivers/icu -Isrc/drivers/timer \
             -Isrc/drivers/lcd -Isrc/drivers/rtc -Isrc/drivers/kpd \
             -Isrc/drivers/i2c -Isrc/drivers/tsp -Isrc/drivers/pmu \
             -Isrc/drivers/audio -Isrc/drivers/fmr -Isrc/drivers/wifi -Isrc/drivers/bt \
             -Isrc/drivers/sd -Isrc/drivers/gsm -Ithird_party/fatfs \
             -Ithird_party/lwip -Ithird_party/lwip/src/include \
             -I$(VENDOR_DIR)/wifi -I$(VENDOR_DIR)/bt
TARGET_INCDIRS := -Ithird_party/lwip/freestanding

# Device profile (configs/<name>_defconfig or explicit path).
DEFCONFIG ?= gt_s5222
ifneq ($(wildcard $(DEFCONFIG)),)
DEFCONFIG_FILE := $(DEFCONFIG)
else ifneq ($(wildcard configs/$(DEFCONFIG)),)
DEFCONFIG_FILE := configs/$(DEFCONFIG)
else
DEFCONFIG_FILE := configs/$(DEFCONFIG)_defconfig
endif
ifneq ($(filter-out clean list-configs test test-%,$(MAKECMDGOALS)),)
ifeq ($(wildcard $(DEFCONFIG_FILE)),)
$(error Missing defconfig '$(DEFCONFIG_FILE)'; run 'make list-configs')
endif
include $(DEFCONFIG_FILE)
else ifeq ($(MAKECMDGOALS),)
include $(DEFCONFIG_FILE)
endif

DEVICE_NAME ?= GT-S5222
DEVICE_MODEL ?= Samsung GT-S5222
DEBUG ?= 0
OPT_FLAG ?= -O2
CONFIG_WIFI ?= 1
CONFIG_FMR ?= 1
CONFIG_AUDIO ?= 1
CONFIG_BT ?= 0
CONFIG_SD ?= 0
CONFIG_GSM_RX ?= 1
CONFIG_SELFTEST ?= 0
CONFIG_DEVMEM ?= $(DEBUG)
CONFIG_AUDIO_NAND ?= 0
LCD_PANEL_BOE ?= 0
LCD_SKIP_BACKLIGHT ?= 0

GSM_VENDOR_SRC := $(wildcard $(VENDOR_DIR)/gsm/gsm_rf_tables.c)
ifneq ($(GSM_VENDOR_SRC),)
GSM_VENDOR_FLAG := -DCATFISHOS_HAS_GSM_VENDOR=1
else
GSM_VENDOR_FLAG := -DCATFISHOS_HAS_GSM_VENDOR=0
endif

ifeq ($(filter clean list-configs test test-%,$(MAKECMDGOALS)),)
ifeq ($(CONFIG_AUDIO),1)
ifeq ($(wildcard $(VENDOR_DIR)/audio/audio_dsp_v3.c),)
$(error Missing proprietary firmware blobs in $(VENDOR_DIR)/ (checkout branch star3))
endif
endif
ifeq ($(CONFIG_FMR),1)
ifeq ($(wildcard $(VENDOR_DIR)/fmr/fmr_fw.c),)
$(error Missing proprietary FM firmware blob in $(VENDOR_DIR)/fmr/ (checkout branch star3))
endif
endif
ifeq ($(CONFIG_WIFI),1)
ifeq ($(wildcard $(VENDOR_DIR)/wifi/wifi_fw.c),)
$(error Missing proprietary Wi-Fi firmware blob in $(VENDOR_DIR)/wifi/ (checkout branch star3))
endif
endif
ifeq ($(CONFIG_BT),1)
ifeq ($(wildcard $(VENDOR_DIR)/bt/bt_pskeys.c),)
$(error Missing proprietary BT PSKey blob in $(VENDOR_DIR)/bt/ (checkout branch star3))
endif
endif
endif

BASE_CFLAGS := $(CPUFLAGS) $(OPT_FLAG) -Wall -Wextra -ffreestanding -fno-builtin \
               -nostdlib -fno-stack-protector -ffunction-sections -fdata-sections \
               -DCATFISHOS_DEBUG=$(DEBUG) \
               -DCATFISHOS_CONFIG_WIFI=$(CONFIG_WIFI) \
               -DCATFISHOS_CONFIG_FMR=$(CONFIG_FMR) \
               -DCATFISHOS_CONFIG_AUDIO=$(CONFIG_AUDIO) \
               -DCATFISHOS_CONFIG_BT=$(CONFIG_BT) \
               -DCATFISHOS_CONFIG_SD=$(CONFIG_SD) \
               -DCATFISHOS_CONFIG_GSM_RX=$(CONFIG_GSM_RX) \
               $(GSM_VENDOR_FLAG) \
               -DCATFISHOS_CONFIG_SELFTEST=$(CONFIG_SELFTEST) \
               -DCATFISHOS_CONFIG_DEVMEM=$(CONFIG_DEVMEM) \
               -DCATFISHOS_CONFIG_AUDIO_NAND=$(CONFIG_AUDIO_NAND) \
               -DCATFISHOS_DEVICE_NAME=\"$(DEVICE_NAME)\" \
               '-DCATFISHOS_DEVICE_MODEL="$(DEVICE_MODEL)"' \
               -DCATFISHOS_COMPILER=\"$(notdir $(CC))\" \
               -DCATFISHOS_OPT=\"$(OPT_FLAG)\" \
               -DLCD_PANEL_BOE_DEFAULT=$(LCD_PANEL_BOE) \
               -DLCD_SKIP_BACKLIGHT=$(LCD_SKIP_BACKLIGHT) \
               $(INCDIRS) $(TARGET_INCDIRS) -MMD -MP

CFLAGS  := $(BASE_CFLAGS) -Werror
ASFLAGS := $(CPUFLAGS) $(INCDIRS) -MMD -MP

ifeq ($(LTO),1)
CFLAGS += -flto
endif
ifeq ($(TOOLCHAIN),clang)
LDFLAGS   := -T linker.ld -nostdlib --gc-sections
ifeq ($(LTO),1)
LDFLAGS   += -mllvm -mcpu=arm1176jzf-s
endif
LINK_CMD  = $(LD) $(LDFLAGS) $(OBJS) -o $@
else ifeq ($(LTO),1)
LDFLAGS   := $(CPUFLAGS) $(OPT_FLAG) -flto=auto -T linker.ld -nostdlib -ffreestanding \
             -fno-builtin -Wl,--gc-sections -Wl,--no-warn-rwx-segments
LINK_CMD  = $(CC) $(LDFLAGS) $(OBJS) -o $@
else
LDFLAGS   := -T linker.ld -nostdlib --gc-sections --no-warn-rwx-segments
LINK_CMD  = $(LD) $(LDFLAGS) $(OBJS) -o $@
endif

BUILD_DIR := build
BUILD_CFG := DEFCONFIG=$(DEFCONFIG) DEVICE_NAME=$(DEVICE_NAME) DEVICE_MODEL=$(DEVICE_MODEL) \
             TOOLCHAIN=$(TOOLCHAIN) LTO=$(LTO) DEBUG=$(DEBUG) OPT_FLAG=$(OPT_FLAG) \
             CONFIG_WIFI=$(CONFIG_WIFI) CONFIG_FMR=$(CONFIG_FMR) CONFIG_AUDIO=$(CONFIG_AUDIO) \
             CONFIG_BT=$(CONFIG_BT) CONFIG_SD=$(CONFIG_SD) CONFIG_SELFTEST=$(CONFIG_SELFTEST) \
             CONFIG_DEVMEM=$(CONFIG_DEVMEM) CONFIG_AUDIO_NAND=$(CONFIG_AUDIO_NAND) \
             LCD_PANEL_BOE=$(LCD_PANEL_BOE) LCD_SKIP_BACKLIGHT=$(LCD_SKIP_BACKLIGHT)
CFG_STAMP := $(BUILD_DIR)/config.stamp
_CFG_SYNC := $(shell mkdir -p $(BUILD_DIR); \
    if [ ! -f $(CFG_STAMP) ] || [ "$$(cat $(CFG_STAMP))" != "$(BUILD_CFG)" ]; then \
        printf '%s\n' "$(BUILD_CFG)" > $(CFG_STAMP); \
    fi)

VPATH := src/arch/arm1176 src/platform src/kernel src/ui src/ui/sys src/ui/apps src/drivers/usb src/drivers/icu \
         src/drivers/timer src/drivers/lcd src/drivers/rtc src/drivers/kpd \
         src/drivers/i2c src/drivers/tsp src/drivers/pmu src/drivers/audio src/drivers/fmr src/drivers/wifi src/drivers/bt \
         src/drivers/sd src/drivers/gsm third_party/fatfs \
         third_party/lwip third_party/lwip/src/core third_party/lwip/src/core/ipv4 third_party/lwip/src/core/ipv6 third_party/lwip/src/netif \
         $(VENDOR_DIR)/audio $(VENDOR_DIR)/fmr $(VENDOR_DIR)/wifi $(VENDOR_DIR)/bt $(VENDOR_DIR)/gsm

SRCS_LWIP := third_party/lwip/lwip_sys.c \
             third_party/lwip/src/core/def.c \
             third_party/lwip/src/core/dns.c \
             third_party/lwip/src/core/inet_chksum.c \
             third_party/lwip/src/core/init.c \
             third_party/lwip/src/core/ip.c \
             third_party/lwip/src/core/mem.c \
             third_party/lwip/src/core/memp.c \
             third_party/lwip/src/core/netif.c \
             third_party/lwip/src/core/pbuf.c \
             third_party/lwip/src/core/raw.c \
             third_party/lwip/src/core/stats.c \
             third_party/lwip/src/core/sys.c \
             third_party/lwip/src/core/tcp.c \
             third_party/lwip/src/core/tcp_in.c \
             third_party/lwip/src/core/tcp_out.c \
             third_party/lwip/src/core/timeouts.c \
             third_party/lwip/src/core/udp.c \
             third_party/lwip/src/core/ipv4/dhcp.c \
             third_party/lwip/src/core/ipv4/etharp.c \
             third_party/lwip/src/core/ipv4/icmp.c \
             third_party/lwip/src/core/ipv4/ip4.c \
             third_party/lwip/src/core/ipv4/ip4_addr.c \
             third_party/lwip/src/core/ipv4/ip4_frag.c \
             third_party/lwip/src/core/ipv6/dhcp6.c \
             third_party/lwip/src/core/ipv6/ethip6.c \
             third_party/lwip/src/core/ipv6/icmp6.c \
             third_party/lwip/src/core/ipv6/inet6.c \
             third_party/lwip/src/core/ipv6/ip6.c \
             third_party/lwip/src/core/ipv6/ip6_addr.c \
             third_party/lwip/src/core/ipv6/ip6_frag.c \
             third_party/lwip/src/core/ipv6/mld6.c \
             third_party/lwip/src/core/ipv6/nd6.c \
             third_party/lwip/src/netif/ethernet.c
LWIP_OBJS := $(patsubst %.c,$(BUILD_DIR)/lwip/%.o,$(notdir $(SRCS_LWIP)))
LWIP_CFLAGS := $(CFLAGS) -Wno-unused-parameter -Wno-sign-compare -Wno-missing-field-initializers -Wno-implicit-fallthrough

SRCS_UI := src/ui/gfx.c src/ui/ui_assets.c src/ui/ui_assets_aosp4.c src/ui/ui_widgets.c src/ui/ui_kit.c \
           src/ui/ui_shade.c src/ui/ui_apps.c src/ui/ui_wallpaper_assets.c src/ui/ui_wp_dec.c \
           src/ui/ui_wallpaper.c src/ui/ui_notify.c src/ui/ui_services.c src/ui/ui.c \
           src/ui/sys/sys_home.c src/ui/sys/sys_drawer.c \
           src/ui/sys/sys_recents.c src/ui/sys/sys_lock.c \
           src/ui/sys/sys_wallpaper.c \
           src/ui/apps/app_settings.c src/ui/apps/app_settings_wifi.c \
           src/ui/apps/app_clock.c \
           src/ui/apps/app_sysmon.c src/ui/apps/app_console.c \
           src/ui/apps/app_calc.c src/ui/apps/app_touch.c \
           src/ui/apps/app_recorder.c src/ui/apps/app_fmradio.c

SRCS_UI_USR := $(filter-out src/ui/ui_services.c src/ui/ui_wallpaper_assets.c src/ui/ui_wp_dec.c,$(SRCS_UI)) \
               src/ui/ui_services_usr.c src/ui/ui_usr_rt.c
UI_USR_OBJS := $(patsubst %.c,$(BUILD_DIR)/ui_usr/%.o,$(notdir $(SRCS_UI_USR)))
UI_USR_CFLAGS := $(filter-out -flto,$(CFLAGS)) -fno-lto -DCATFISHOS_UI_USR

OBJS := $(BUILD_DIR)/start.o $(BUILD_DIR)/ctx_switch.o $(BUILD_DIR)/aeabi_div.o $(BUILD_DIR)/exc_handlers.o \
        $(BUILD_DIR)/board_power.o $(BUILD_DIR)/build_info.o $(BUILD_DIR)/delay.o $(BUILD_DIR)/onenand_ro.o \
        $(BUILD_DIR)/main.o $(BUILD_DIR)/log.o $(BUILD_DIR)/ipc.o $(BUILD_DIR)/thread.o $(BUILD_DIR)/time.o $(BUILD_DIR)/pm.o \
        $(BUILD_DIR)/mm.o $(BUILD_DIR)/mmu.o $(BUILD_DIR)/panic.o \
        $(BUILD_DIR)/shell.o \
        $(BUILD_DIR)/syscall.o $(BUILD_DIR)/ui_host.o \
        $(BUILD_DIR)/ui_wallpaper_assets.o $(BUILD_DIR)/ui_wp_dec.o $(BUILD_DIR)/ui_usr.o \
        $(BUILD_DIR)/dwc2.o $(BUILD_DIR)/icu.o $(BUILD_DIR)/icu_dispatch.o \
        $(BUILD_DIR)/timer.o $(BUILD_DIR)/lcd.o $(BUILD_DIR)/lcd_dma.o $(BUILD_DIR)/fbcon.o \
        $(BUILD_DIR)/rtc.o $(BUILD_DIR)/kpd.o $(BUILD_DIR)/i2c.o $(BUILD_DIR)/tsp.o $(BUILD_DIR)/pmu.o
ifneq ($(filter 1,$(CONFIG_AUDIO) $(CONFIG_FMR)),)
OBJS += $(BUILD_DIR)/shell_media.o
endif
ifeq ($(CONFIG_AUDIO),1)
OBJS += $(BUILD_DIR)/audio.o $(BUILD_DIR)/audio_dsp.o $(BUILD_DIR)/audio_dsp_v3.o
ifeq ($(CONFIG_AUDIO_NAND),1)
OBJS += $(BUILD_DIR)/audio_nand.o
endif
endif
ifeq ($(CONFIG_FMR),1)
OBJS += $(BUILD_DIR)/fmr.o $(BUILD_DIR)/fmr_fw.o
endif
ifeq ($(CONFIG_WIFI),1)
OBJS += $(BUILD_DIR)/shell_wifi.o $(BUILD_DIR)/net.o $(LWIP_OBJS) $(BUILD_DIR)/wifi_svc.o \
        $(BUILD_DIR)/wifi.o $(BUILD_DIR)/wifi_bmi.o $(BUILD_DIR)/wifi_eapol.o \
        $(BUILD_DIR)/wifi_hw.o $(BUILD_DIR)/wifi_fw.o $(BUILD_DIR)/wifi_wpa.o
endif
ifeq ($(CONFIG_SELFTEST),1)
OBJS += $(BUILD_DIR)/usrtest.o
endif
ifeq ($(CONFIG_BT),1)
OBJS += $(BUILD_DIR)/shell_bt.o $(BUILD_DIR)/shell_bt_diag.o $(BUILD_DIR)/bt.o $(BUILD_DIR)/bt_bcsp.o \
        $(BUILD_DIR)/bt_bccmd.o $(BUILD_DIR)/bt_pskeys.o
endif
ifeq ($(CONFIG_SD),1)
OBJS += $(BUILD_DIR)/shell_sd.o $(BUILD_DIR)/shell_fs.o $(BUILD_DIR)/fs.o \
        $(BUILD_DIR)/sd.o $(BUILD_DIR)/sd_io.o \
        $(BUILD_DIR)/ff.o $(BUILD_DIR)/ffunicode.o $(BUILD_DIR)/diskio.o
endif
ifeq ($(CONFIG_GSM_RX),1)
OBJS += $(BUILD_DIR)/shell_gsm.o $(BUILD_DIR)/gsm_rx.o
ifneq ($(GSM_VENDOR_SRC),)
OBJS += $(BUILD_DIR)/gsm_rf_tables.o
endif
endif

all: $(BUILD_DIR)/CatFishOS.bin

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/ui_usr:
	mkdir -p $(BUILD_DIR)/ui_usr

$(BUILD_DIR)/lwip:
	mkdir -p $(BUILD_DIR)/lwip

$(CFG_STAMP):
	@mkdir -p $(BUILD_DIR)
	@printf '%s\n' "$(BUILD_CFG)" > $@

$(BUILD_DIR)/%.o: %.S | $(BUILD_DIR)
	$(CC) $(ASFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: %.c $(CFG_STAMP) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/lwip/%.o: %.c $(CFG_STAMP) | $(BUILD_DIR)/lwip
	$(CC) $(LWIP_CFLAGS) -c $< -o $@

$(BUILD_DIR)/ui_usr/%.o: %.c $(CFG_STAMP) | $(BUILD_DIR)/ui_usr
	$(CC) $(UI_USR_CFLAGS) -c $< -o $@

$(BUILD_DIR)/ui_usr.raw.o: $(UI_USR_OBJS) src/ui/ui_usr.ld
	$(CROSS_COMPILE)ld -r -T src/ui/ui_usr.ld $(UI_USR_OBJS) -o $@

$(BUILD_DIR)/ui_usr.o: $(BUILD_DIR)/ui_usr.raw.o
	$(OBJCOPY) --keep-global-symbol=ui_usr_entry $< $@

$(BUILD_DIR)/build_info.o: src/platform/build_info.c $(filter-out $(BUILD_DIR)/build_info.o,$(OBJS)) $(CFG_STAMP) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/CatFishOS.elf: $(OBJS) linker.ld
	$(LINK_CMD)

$(BUILD_DIR)/CatFishOS.bin: $(BUILD_DIR)/CatFishOS.elf
	$(OBJCOPY) -O binary $< $@

check: $(BUILD_DIR)/CatFishOS.elf $(BUILD_DIR)/CatFishOS.bin
	@$(OBJDUMP) -d $< | grep -Eiq '\b(movw|movt|bfc|bfi|ubfx|sbfx|rbit|mls|dmb|dsb|isb|sdiv|udiv|ldrexb|strexb|ldrexh|strexh)\b' \
		&& { echo "[-] forbidden instruction found in CatFishOS.elf"; \
		     $(OBJDUMP) -d $< | grep -Ei '\b(movw|movt|bfc|bfi|ubfx|sbfx|rbit|mls|dmb|dsb|isb|sdiv|udiv|ldrexb|strexb|ldrexh|strexh)\b' | head -n 20; exit 1; } \
		|| echo "[+] check: no forbidden ARMv6T2/ARMv7 instructions"
	@$(CROSS_COMPILE)nm $< | grep -Eq '__aeabi_(f|d)' \
		&& { echo "[-] soft-float helper found in CatFishOS.elf"; exit 1; } \
		|| echo "[+] check: no soft-float __aeabi_f*/__aeabi_d* symbols"
	@$(CROSS_COMPILE)nm $< | grep -Eq '__aeabi_u?ldivmod' \
		&& { echo "[-] 64-bit division helper found in CatFishOS.elf (use integer/Q-math)"; exit 1; } \
		|| echo "[+] check: no 64-bit division __aeabi_(u)ldivmod symbols"
	@grep -rnE '(#include\s+"(time|thread|mm|mmu|shell|panic|syscall|ui|ui_priv|ui_host|net|wifi_svc)\.h"|#include\s+"ui_|\bpanic\s*\()' src/drivers/ \
		&& { echo "[-] driver layer violation in src/drivers/"; exit 1; } \
		|| echo "[+] check: src/drivers/ layer isolation clean"
	@us=$$($(CROSS_COMPILE)nm $< | awk '$$3 == "__user_start__" { print "0x" $$1 }'); \
	 ue=$$($(CROSS_COMPILE)nm $< | awk '$$3 == "__user_end__" { print "0x" $$1 }'); \
	 test "$$((ue))" -gt "$$((us))" || { echo "[-] invalid .user range $$us..$$ue"; exit 1; }; \
	 usz=$$(( ue - us )); \
	 test "$$usz" -le 262144 || { echo "[-] .user exceeds 256 KiB budget ($$usz B)"; exit 1; }; \
	 echo "[+] check: .user size $$usz B / 262144 B budget"; \
	 bad=$$($(OBJDUMP) -d --start-address="$$us" --stop-address="$$ue" $< | awk -v us="$$((us))" -v ue="$$((ue))" '$$3 ~ /^(b|bl|blx)(eq|ne|cs|hs|cc|lo|mi|pl|vs|vc|hi|ls|ge|lt|gt|le|al)?$$/ && $$4 ~ /^[0-9a-fA-F]+$$/ { addr=strtonum("0x" $$4); if (addr < us || addr >= ue) print $$0 }' | head -n 10); \
	 if [ -n "$$bad" ]; then \
	     echo "[-] USR32 (.user) branches into SVC-only kernel .text:"; echo "$$bad"; exit 1; \
	 else \
	     echo "[+] check: USR32 .user ($$us..$$ue) has zero branches into SVC-only kernel .text"; \
	 fi
	@size $<
	@top=$$($(CROSS_COMPILE)nm $< | awk '$$3 == "__mmu_l1_end__" { print "0x" $$1 }'); \
	 l1s=$$($(CROSS_COMPILE)nm $< | awk '$$3 == "__mmu_l1_start__" { print "0x" $$1 }'); \
	 used=$$(( top - 0x60000000 )); \
	 free=$$(( 0x60400000 - top )); \
	 stk=$$($(CROSS_COMPILE)nm $< | awk '$$3 == "_stack_svc_top" { print "0x" $$1 }'); \
	 gap=$$(( l1s - stk )); \
	 printf "[+] check: SDRAM budget used=%d B / 4194304 B, headroom=%d B (%.1f KiB), pre-L1 gap=%d B (%.1f KiB)\n" "$$used" "$$free" "$$(awk -v f="$$free" 'BEGIN{print f/1024}')" "$$gap" "$$(awk -v g="$$gap" 'BEGIN{print g/1024}')"

dis: $(BUILD_DIR)/CatFishOS.elf
	$(OBJDUMP) -d $<

HOST_CC     ?= gcc
HOST_CFLAGS := -O2 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
               -DCATFISHOS_HOST_TEST -DCATFISHOS_DEBUG=$(DEBUG) \
               -DCATFISHOS_CONFIG_WIFI=1 -DCATFISHOS_CONFIG_FMR=1 \
               -DCATFISHOS_CONFIG_AUDIO=1 \
               -DCATFISHOS_CONFIG_BT=1 -DCATFISHOS_CONFIG_SD=1 -DCATFISHOS_CONFIG_GSM_RX=1 -DCATFISHOS_CONFIG_SELFTEST=1 \
               $(GSM_VENDOR_FLAG) \
               -DCATFISHOS_CONFIG_DEVMEM=1 -DCATFISHOS_CONFIG_AUDIO_NAND=1 \
               -DCATFISHOS_COMPILER=\"$(notdir $(HOST_CC))\" -DCATFISHOS_OPT=\"-O2\" \
               $(INCDIRS)
TEST_NAMES := mm mmu irq_storm pmu pm rtc kernel_edge audio wifi bt sd fs gsm net shell ui_host

$(BUILD_DIR)/test_mm: tests/test_mm.c src/kernel/mm.c | $(BUILD_DIR)
	$(HOST_CC) $(HOST_CFLAGS) tests/test_mm.c src/kernel/mm.c -o $@
$(BUILD_DIR)/test_mmu: tests/test_mmu.c src/kernel/mmu.c src/kernel/mm.c | $(BUILD_DIR)
	$(HOST_CC) $(HOST_CFLAGS) tests/test_mmu.c src/kernel/mmu.c src/kernel/mm.c -o $@
$(BUILD_DIR)/test_irq_storm: tests/test_irq_storm.c src/drivers/usb/dwc2.c src/drivers/tsp/tsp.c src/drivers/i2c/i2c.c src/platform/board_power.c src/platform/delay.c src/kernel/ipc.c src/kernel/mm.c | $(BUILD_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -DCATFISHOS_HOST_MMIO_HOOK tests/test_irq_storm.c src/drivers/usb/dwc2.c src/drivers/tsp/tsp.c src/drivers/i2c/i2c.c src/platform/board_power.c src/platform/delay.c src/kernel/ipc.c src/kernel/mm.c -o $@
$(BUILD_DIR)/test_pmu: tests/test_pmu.c src/platform/board_power.c src/drivers/pmu/pmu.c | $(BUILD_DIR)
	$(HOST_CC) $(HOST_CFLAGS) tests/test_pmu.c src/platform/board_power.c src/drivers/pmu/pmu.c -o $@
$(BUILD_DIR)/test_pm: tests/test_pm.c src/kernel/pm.c | $(BUILD_DIR)
	$(HOST_CC) $(HOST_CFLAGS) tests/test_pm.c src/kernel/pm.c -o $@
$(BUILD_DIR)/test_rtc: tests/test_rtc.c src/drivers/rtc/rtc.c src/platform/build_info.c src/platform/delay.c | $(BUILD_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -DCATFISHOS_HOST_MMIO_HOOK tests/test_rtc.c src/drivers/rtc/rtc.c src/platform/build_info.c src/platform/delay.c -o $@
$(BUILD_DIR)/test_kernel_edge: tests/test_kernel_edge.c src/kernel/ipc.c src/kernel/log.c src/kernel/mm.c | $(BUILD_DIR)
	$(HOST_CC) $(HOST_CFLAGS) tests/test_kernel_edge.c src/kernel/ipc.c src/kernel/log.c src/kernel/mm.c -o $@
$(BUILD_DIR)/test_audio: tests/test_audio.c src/platform/delay.c src/platform/onenand_ro.c src/drivers/audio/audio.c src/drivers/audio/audio_dsp.c src/drivers/audio/audio_nand.c $(VENDOR_DIR)/audio/audio_dsp_v3.c | $(BUILD_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -DCATFISHOS_HOST_MMIO_HOOK -DCATFISHOS_HOST_MMIO_HOOK_16 tests/test_audio.c src/platform/delay.c src/platform/onenand_ro.c src/drivers/audio/audio.c src/drivers/audio/audio_dsp.c src/drivers/audio/audio_nand.c $(VENDOR_DIR)/audio/audio_dsp_v3.c -o $@
$(BUILD_DIR)/test_wifi: tests/test_wifi.c src/platform/board_power.c src/drivers/wifi/wifi.c src/drivers/wifi/wifi_bmi.c src/drivers/wifi/wifi_eapol.c src/drivers/wifi/wifi_hw.c $(VENDOR_DIR)/wifi/wifi_fw.c src/drivers/wifi/wifi_wpa.c | $(BUILD_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -DCATFISHOS_HOST_MMIO_HOOK tests/test_wifi.c src/platform/board_power.c src/drivers/wifi/wifi.c src/drivers/wifi/wifi_bmi.c src/drivers/wifi/wifi_eapol.c src/drivers/wifi/wifi_hw.c $(VENDOR_DIR)/wifi/wifi_fw.c src/drivers/wifi/wifi_wpa.c -o $@
$(BUILD_DIR)/test_bt: tests/test_bt.c src/platform/board_power.c src/drivers/bt/bt.c src/drivers/bt/bt_bcsp.c src/drivers/bt/bt_bccmd.c $(VENDOR_DIR)/bt/bt_pskeys.c | $(BUILD_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -DCATFISHOS_HOST_MMIO_HOOK tests/test_bt.c src/platform/board_power.c src/drivers/bt/bt.c src/drivers/bt/bt_bcsp.c src/drivers/bt/bt_bccmd.c $(VENDOR_DIR)/bt/bt_pskeys.c -o $@
$(BUILD_DIR)/test_sd: tests/test_sd.c src/platform/delay.c src/drivers/sd/sd.c src/drivers/sd/sd_io.c | $(BUILD_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -DCATFISHOS_HOST_MMIO_HOOK tests/test_sd.c src/platform/delay.c src/drivers/sd/sd.c src/drivers/sd/sd_io.c -o $@
$(BUILD_DIR)/test_fs: tests/test_fs.c src/kernel/fs.c third_party/fatfs/ff.c third_party/fatfs/ffunicode.c third_party/fatfs/diskio.c | $(BUILD_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -DFF_USE_MKFS=1 tests/test_fs.c src/kernel/fs.c third_party/fatfs/ff.c third_party/fatfs/ffunicode.c third_party/fatfs/diskio.c -o $@
$(BUILD_DIR)/test_net: tests/test_net.c src/kernel/net.c $(SRCS_LWIP) | $(BUILD_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -Wno-unused-parameter -Wno-sign-compare -Wno-missing-field-initializers -Wno-implicit-fallthrough tests/test_net.c src/kernel/net.c $(SRCS_LWIP) -o $@
$(BUILD_DIR)/test_gsm: tests/test_gsm.c src/platform/delay.c src/drivers/gsm/gsm_rx.c $(GSM_VENDOR_SRC) | $(BUILD_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -DCATFISHOS_HOST_MMIO_HOOK -DCATFISHOS_HOST_MMIO_HOOK_16 tests/test_gsm.c src/platform/delay.c src/drivers/gsm/gsm_rx.c $(GSM_VENDOR_SRC) -o $@
$(BUILD_DIR)/test_shell: tests/test_shell.c src/kernel/shell.c src/kernel/shell_media.c src/kernel/shell_wifi.c src/kernel/shell_bt.c src/kernel/shell_bt_diag.c src/kernel/shell_sd.c src/kernel/shell_fs.c src/kernel/shell_gsm.c | $(BUILD_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -DCATFISHOS_HOST_MMIO_HOOK tests/test_shell.c src/kernel/shell.c src/kernel/shell_media.c src/kernel/shell_wifi.c src/kernel/shell_bt.c src/kernel/shell_bt_diag.c src/kernel/shell_sd.c src/kernel/shell_fs.c src/kernel/shell_gsm.c -o $@
$(BUILD_DIR)/test_ui_host: tests/test_ui_host.c src/platform/delay.c src/platform/build_info.c src/platform/onenand_ro.c src/drivers/fmr/fmr.c $(VENDOR_DIR)/fmr/fmr_fw.c $(SRCS_UI) | $(BUILD_DIR)
	$(HOST_CC) $(HOST_CFLAGS) tests/test_ui_host.c src/platform/delay.c src/platform/build_info.c src/platform/onenand_ro.c src/drivers/fmr/fmr.c $(VENDOR_DIR)/fmr/fmr_fw.c $(SRCS_UI) -o $@

$(addprefix test-,$(TEST_NAMES)): test-%: $(BUILD_DIR)/test_%
	./$<

test: $(addprefix test-,$(TEST_NAMES))

list-configs:
	@for f in configs/*_defconfig; do \
		name=$$(basename "$$f" _defconfig); \
		printf '%s\n' "$$name"; \
	done

clean:
	rm -rf $(BUILD_DIR)

DEPS := $(shell find $(BUILD_DIR) -name '*.d' 2>/dev/null)
-include $(DEPS)

.PHONY: all check dis test list-configs clean $(addprefix test-,$(TEST_NAMES))
