# CatFishOS

Bare-metal OS for the Samsung GT-S5222 (Infineon PMB8815 / XMM2150, ARM1176JZF-S, `MIDR 0x410FB767`). Tested via USB RAM-boot through `openIFWD` / `open_psi` — nothing writes to OneNAND.

Output goes over USB (`058b:0041`, Bulk IN `EP 0x81` logs, Bulk OUT `EP 0x02` shell) and to the LCD (`fbcon` / UI). There is no UART dependency.

## Status

Working on real hardware (`ram-boot`):
- ARMv6KZ kernel: MMU, WB D-cache, ITCM vectors (`0xFFFF0000`), SVC32/USR32 threads, `SWI` syscalls, heap + DMA pool, `cpu_wfi()` IPC dispatcher, `250 Hz` tick
- USB log + interactive shell (`host/usb_log_reader.py`)
- LCD (ILI9341 DBI + GRA DMA), backlight, battery guard, `fbcon`
- RTC / OSC32K, IRQ keypad (`ICU 71`), IRQ capacitive touch (`ICU 30`)
- MAX8985 PMIC, 10-bit ADC (`VBAT` `ch8`), charger control
- TeakLite audio DSP + AFE (optional `vendor/` blob)
- AR6005G Wi-Fi over USIF2 SPI (WPA2-PSK, `lwIP 2.2.1` dual-stack IPv4 + IPv6: DHCP/SLAAC, ICMP/ICMPv6, DNS A/AAAA, HTTP)
- microSD / SDMMC1 (4-bit / 48 MHz High Speed, PIO + SDMA + `ICU 96` IRQ) and `FatFs R0.16` (FAT16/32 + exFAT read/write)
- 240x320 UI compositor (launcher, settings, clock, sysmon, console, calculator, touch test, recorder, FM radio)

Not working / unfinished:
- FM radio works only partially — tunes a few stations weakly and misses others; root cause unknown.
- USB log can still hit a 64-byte cut / `EP 0x81` `EPIPE` loop on boot in some runs.
- Bluetooth (CSR8810, USIF3) is broken/paused — HCI responds over UART, but nothing goes out over the air (`CLKN` runs ~7.5% fast).
- Cellular modem (GSM) is partial / in development — RX works (scans GSM-900/DCS-1800 carriers, captures I/Q bursts, and decodes FCCH/SCH/BCCH SI4 on host); TX, SIM, calls, SMS, and EDGE are not implemented yet.
- Camera, proximity/accelerometer, and vibrator.
- OneNAND is read-only; persistent storage is on microSD only.
- LCD DBI readback returns `0,0,0,0`.
- Firmware blobs for audio, FM, Wi-Fi, BT, and GSM RF tables are not in this repo (they go in `vendor/`).

## Build and run

Requirements: `arm-none-eabi-gcc` (or `clang` + `lld`), `gcc` for host tests, Python 3 + `pyusb` for the host reader.

```bash
# Default build (gcc, DEFCONFIG=gt_s5222)
make all check test

# List available device profiles (configs/*_defconfig)
make list-configs

# Minimal vendor-free build for another PMB8815 board
make DEFCONFIG=pmb8815_minimal all check

# Clang + LTO build
make TOOLCHAIN=clang OPT_FLAG=-O2 LTO=1 all check test

# Optional CLI overrides (CLI > defconfig > Makefile fallback):
# DEBUG=1, CONFIG_WIFI=0, CONFIG_FMR=0, CONFIG_AUDIO=0, CONFIG_BT=1, CONFIG_GSM_RX=0,
# CONFIG_SELFTEST=1, CONFIG_DEVMEM=1, CONFIG_AUDIO_NAND=1, LCD_PANEL_BOE=1
```

Device profiles live in `configs/*_defconfig`. Copy `configs/pmb8815_minimal_defconfig` to add a new PMB8815/XMM2150 device.

`make check` verifies no forbidden ARMv6T2/ARMv7 instructions, no soft-float or 64-bit division helpers, and basic layer boundaries (`src/ui/`, `src/ui/apps/`, `src/drivers/`). `make test` runs the host ASan/UBSan test suite.

Running on hardware:

```bash
# Terminal 1: log reader + shell
python3 host/usb_log_reader.py -i

# Terminal 2: RAM-boot into SDRAM (does not flash OneNAND)
openifwd ram-boot -p usb -i build/CatFishOS.bin --addr 0x60000000 --entry 0x60000000
```

## Layout

See [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) for the directory layout, memory map, and layer rules.

## Safety

OneNAND access in this repo is strictly read-only (`src/platform/onenand_ro.c`), with a hard guard blocking blocks `>= 978` (`DYN_EEP`, `STATIC_EEP`/IMEI, BBM/XSR). Always test via `ram-boot`.

## License

GPL-3.0-or-later. See [LICENSE](LICENSE).
