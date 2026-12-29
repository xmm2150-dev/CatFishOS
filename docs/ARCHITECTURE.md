# Architecture

Short map of the codebase and memory layout. Build and run instructions are in [`../README.md`](../README.md).

## Layers

Dependencies point downward only: `kernel -> drivers -> platform / arch`.

- `src/arch/arm1176/` — `start.S`, `ctx_switch.S`, `exc_handlers.S` (ITCM vector template), `aeabi_div.S`
- `src/platform/` — `mmio.h`, `arch_irq.h`, `delay.{c,h}`, `board_power.{c,h}`, `usif_hw.h`, `onenand_ro.{c,h}`, `build_info.{c,h}`
- `src/drivers/` — hardware drivers, no cross-driver includes (communicate via IPC or `main.c`):
  - `usb/dwc2.{c,h}` — DWC2 device (`EP0`, bulk-IN `EP1` log, bulk-OUT `EP2` shell, `ICU 9`)
  - `icu/icu.{c,h}`, `icu_dispatch.S` — ICU dispatcher in ITCM (`0xFFFF0040+`)
  - `timer/timer.{c,h}` — polling counter (`0xE4500000`) + CAPCOM0 T0/ch7 (`0xE4000000`, `406.25 kHz`, `250 Hz` tick)
  - `lcd/lcd.{c,h}`, `fbcon.{c,h}` — ILI9341 MIPI DBI (`0xE1000000`) + GRA DMA + 8x8 console
  - `rtc/rtc.{c,h}` — RTC (`0xE4300000`) and OSC32K bring-up
  - `kpd/kpd.{c,h}` — keypad matrix (`0xE4200000`, `ICU 71`)
  - `i2c/i2c.{c,h}` — GPIO bit-bang I2C (TSP, PMU)
  - `tsp/tsp.{c,h}` — touchscreen (`0x20`, `EINT9` / `ICU 30`)
  - `pmu/pmu.{c,h}` — MAX8985 PMIC (`0x25`) + ADC VBAT
  - `audio/audio.{c,h}`, `audio_nand.c` — TeakLite DSP (`0xE3300000`) + AFE
  - `fmr/fmr.{c,h}` — FM radio (`0xE1600000`)
  - `wifi/wifi.{c,h}`, `wifi_hw.{c,h}`, `wifi_wpa.{c,h}`, `ath6kl_proto.h` — AR6005G over USIF2 SPI
  - `bt/` — CSR8810 over USIF3 (optional, `CONFIG_BT=1`, WIP)
- `src/kernel/` — `main.c`, `ipc.{c,h}`, `thread.{c,h}`, `syscall.{c,h}`, `cred.h`, `mm.{c,h}`, `mmu.{c,h}`, `time.{c,h}`, `pm.{c,h}`, `log.{c,h}`, `panic.{c,h}`, `shell*.c`, `net.{c,h}`, `wifi_svc.{c,h}`, `ui_abi.h`, `ui_host.{c,h}`, `usrtest.{c,h}`
- `src/ui/` — USR32 CyanogenMod 13.0 / Material Design 1 UI (`gfx.{c,h}`, packed-A4 `ui_assets.{c,h}`, shell, lockscreen, shade, launcher, and apps: `settings`, `sysmon`, `console`, `clock`, `calc`, `touch`, `fmradio`, `audio`)
- `tests/` — host ASan/UBSan tests (`mm`, `mmu`, `irq_storm`, `pmu`, `pm`, `rtc`, `kernel_edge`, `audio`, `wifi`, `bt`, `sd`, `fs`, `net`, `shell`, `ui_host`)
- `host/usb_log_reader.py` — host USB log reader and interactive shell client
- `vendor/` — gitignored local directory for optional proprietary firmware blobs (`audio`, `fmr`, `wifi`, `bt`)

## Memory map (via `open_psi` `RAM_EXEC`)

| Region | Use |
|---|---|
| `0x60000000..0x603FFFFF` | Kernel image, stacks, L1 table, and USR32 UI (`.user` `AP=10`, `.user.data`/`.user.bss` `AP=11` in UI AS only) |
| `0x60400000..0x63CFFFFF` | Cached WB heap (57 MiB, `kmalloc_aligned`; UI framebuffer mapped 1:1 `AP=11` in UI AS) |
| `0x63D00000..0x63DFFFFF` | Guarded kernel thread stacks (1 MiB, unmapped page 0 per 32 KiB slot) |
| `0x63E00000..0x63EFFFFF` | Uncached DMA pool (1 MiB, `kmalloc_dma`) |
| `0x63F00000..0x63FFFFFF` | Reserved for `open_psi` staging |
| `0x20000000..0x20010FFF` | Per-task USR32 window (4 KiB guard + 8 KiB stack + 4 KiB data, or 64 KiB stack for UI AS) |
| `0x00080000..0x000BFFFF` | SYSRAM (`open_psi`, do not overwrite) |
| `0xFFFF0000` | ITCM high vectors + `icu_dispatcher` (`SCTLR.V=1`) |

On entry to `_start`, `open_psi` has already initialized SDRAM and ITCM, turned D-cache off, invalidated I-cache, drained the write buffer, and soft-disconnected USB. `icu_install_vector()` copies `.itcm` from SDRAM LMA into `0xFFFF0000`.

## Notes for contributors

- Keep CPU flags compatible with ARM1176JZF-S (`-mcpu=arm1176jzf-s -marm -march=armv6zk -mfloat-abi=soft`). No VFP, no ARMv6T2/ARMv7 instructions (`dmb`/`dsb`/`isb`, `movw`/`movt`, `sdiv`/`udiv`, etc.), no `float`/`double`, no 64-bit division.
- Use ARMv5 MMU section/coarse descriptors (`SCTLR.XP=0`, bit 4 = `1`). Drain the write buffer (`c7,c10,4`) before DMA.
- Use `ipc_run()` / `ipc_send_from_isr()` / `ipc_timer_add()` instead of polling loops in `kmain`.
- `src/ui/` must not access MMIO or include kernel/driver headers; hardware access goes through `SWI` syscalls (`ui_host.c`).
- `src/drivers/` must not include kernel/UI/net headers or call `panic()`.
- `make check` enforces ISA, float, 64-bit div, layer, and `.user` branch isolation rules.
