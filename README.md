# CatFishOS

Bare-metal OS for the Samsung GT-S5222 (Infineon PMB8815 / XMM2150, ARM1176JZF-S, `MIDR 0x410FB767`). Tested via USB RAM-boot through `openIFWD` / `open_psi` — nothing writes to OneNAND.

Output goes over USB (`058b:0041`, Bulk IN `EP 0x81` logs, Bulk OUT `EP 0x02` shell) and to the LCD (`fbcon` / UI). There is no UART dependency.

## Status

Working on real hardware (`ram-boot`):
- ARMv6KZ kernel with MMU, write-back D-cache, ITCM high vectors (`0xFFFF0000`), preemptive SVC32/USR32 threads, `SWI` syscalls, coalescing heap + uncached DMA pool, IPC dispatcher (`cpu_wfi()` idle), `250 Hz` CAPCOM tick
- USB log + interactive shell (`host/usb_log_reader.py`)
- LCD (ILI9341 DBI + GRA DMA), 1-wire backlight, battery guard, `fbcon`
- RTC / OSC32K, pure-IRQ 4-key keypad (`ICU 71`), pure-IRQ capacitive touch (`ICU 30`)
- MAX8985 PMIC / ADC battery readout
- TeakLite audio DSP + AFE (with optional vendor firmware)
- On-die FM radio (with optional vendor firmware)
- AR6005G Wi-Fi over USIF2 SPI (WPA2-PSK, ICMP/DHCP/DNS/TCP; requires vendor firmware)
- 240x320 UI compositor with launcher, settings, clock, sysmon, console, calculator, touch test, recorder, FM radio

Known issues / unfinished:
- USB logging still hits a 64-byte cut / `EP 0x81` `EPIPE` loop on boot in some runs.
- microSD / SDMMC1 (`CONFIG_SD=1`, SDHCI at `0xE1400000`) works at 4-bit / 48 MHz High Speed with PIO, zero-copy SDMA (`22260 KiB/s` raw read), Auto-CMD12, ICU 96 IRQ mode, and FatFs R0.16 (FAT16/32 + exFAT verified on a 64 GiB card at `18285 KiB/s` read / `9142 KiB/s` write); card detect debounce and UI integration are not implemented yet.
- Bluetooth (`CONFIG_BT=1`, CSR8810 over USIF3) is experimental and silent over the air.
- Cellular modem / GSM / EDGE (SIM, voice calls, SMS, mobile data) is not implemented.
- Camera, sensors (proximity/accelerometer), and vibrator motor are not implemented.
- No writable filesystem or persistent user storage (OneNAND access is strictly read-only).
- LCD DBI readback returns `0,0,0,0`.
- Live hardware checks still pending: FM radio sensitivity re-test, PMU ADC channels and charging, UI visual pass, and sleep/wake IRQ-storm soak tests.
- Proprietary firmware blobs (`audio_dsp_v3`, `fmr_fw`, `wifi_fw`, BT PSKeys) are not included in this repository. They live in an untracked `vendor/` directory; the `Makefile` checks for them with `$(wildcard ...)`.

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
# DEBUG=1, CONFIG_WIFI=0, CONFIG_FMR=0, CONFIG_AUDIO=0, CONFIG_BT=1,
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
