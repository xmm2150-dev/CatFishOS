# CatFishOS — bare-metal OS scaffold for PMB8815 / XMM2150 (GT-S5222)

Working base for writing our own OS incrementally: drivers are added one
layer at a time (`docs/ARCHITECTURE.md`), and verification uses only host
RAM-boot, without writing to flash. UART is not present and is not planned:
the only output is the USB bulk-IN logger (DWC2, EP1).

## Documentation

| File | Contents |
|---|---|
| `docs/ARCHITECTURE.md` | layers and directories, file map, dependency rules, how to add a driver, memory map and agent-inherited state |
| `docs/BRINGUP.md` | hardware run log: log-line glossary, current stop point, what the ICU probe proved and what it did not |

Repository-wide hardware constraints: `AGENTS.md` in the repository root
(sections 1, 7).

## Running (ram-boot)

```bash
make -C dwdtoolsrc/CatFishOS            # build (quiet logs), artifact build/CatFishOS.bin
make -C dwdtoolsrc/CatFishOS DEBUG=1    # build with verbose logs (klog_dbg + heartbeat)
make -C dwdtoolsrc/CatFishOS check      # + forbidden-instruction scan (AGENTS §1/§7)
make -C dwdtoolsrc/CatFishOS test       # host ASan/UBSan unit tests (mm, mmu, ui + PPMs)

# terminal 1 (log, or -i for the interactive shell): waits for 058b:0041
python3 dwdtoolsrc/CatFishOS/host/usb_log_reader.py -i

# terminal 2 (load and run the OS in SDRAM):
openifwd ram-boot -p usb -i dwdtoolsrc/CatFishOS/build/CatFishOS.bin \
    --addr 0x60000000 --entry 0x60000000
```

Chain: Boot ROM `0x30` -> `open_psi_ram` (SYSRAM; SDRAM is already
initialized by the agent `board.c`) -> `RAM_WRITE` to SDRAM -> `RAM_EXEC`:
D-cache off, I-cache invalidate, USB soft-disconnect, jump to `_start`
(`0x60000000`). The OS then brings USB up again itself (cold DWC2/PHY init
from `open_psi`) and re-enumerates with the same `058b:0041`.

## Layout (brief; see ARCHITECTURE.md for the full map)

```
src/arch/arm1176/   start.S, exc_handlers.S (ITCM table + [EXC]), aeabi_div.S
src/platform/       mmio.h — MMIO/CP15 accessors, cpu_wfi, block bases
src/drivers/usb/    dwc2.{c,h} — DWC2 device, EP0 enumeration, bulk-IN EP1 (log), bulk-OUT EP2 (shell)
src/drivers/icu/    icu.{c,h}, icu_dispatch.S — ICU: ITCM 0xFFFF0000, table, EOI +0x480=1
src/drivers/timer/  timer.{c,h} — polling counter 0xE4500000, CAPCOM0 T0/ch7
src/drivers/lcd/    lcd.{c,h} — LCD ILI9341 (MIPI DBI 0xE1000000, backlight PCL 0x84,
                                battery guard PCL 0x90), default LCD_BRINGUP_STEP=6
                    fbcon.{c,h} — 8x8 ASCII console (30x40) over the framebuffer
src/drivers/rtc/    rtc.{c,h} — RTC 0xE4300000 & 32.768 kHz OSC32K bring-up
src/drivers/kpd/    kpd.{c,h} — keypad 0xE4200000 (2x2 matrix, pure ICU 71 -> IPC_PORT_INPUT)
src/drivers/i2c/    i2c.{c,h} — GPIO bit-bang I2C master (TSP PCL 4/5, PMU PCL 8/44)
src/drivers/tsp/    tsp.{c,h} — touchscreen (I2C 0x20, PMU VTOUCH_2.9V 0x25, EINT9/ICU 30 -> IPC_PORT_INPUT)
src/kernel/         main.c, ipc.{c,h}, shell.{c,h}, log.{c,h}, time.{c,h}, mm.{c,h}, irq.h, panic.{c,h}
src/ui/             gfx.{c,h}, ui_assets.{c,h}, ui_widgets.{c,h}, ui_apps.c, ui.{c,h}, ui_priv.h
tests/              test_mm.c, test_mmu.c, test_ui_host.c (host ASan/UBSan + PPM render)
host/               usb_log_reader.py — host log reader (EP 0x81) and shell client (-i, EP 0x02)
vendor/             separate git repo (branch star3, gitignored): proprietary DSP/FMR/Wi-Fi firmware blobs
```

Dependencies point downward only: `kernel -> drivers -> platform/arch`;
drivers do not depend on each other, interaction goes through
`kernel/ipc.{c,h}` and `kernel/main.c` (poll loops in `kmain` are forbidden,
`AGENTS.md` §7.11).

## Current hardware state

- **Exception vectors and IRQ dispatcher in ITCM (`0xFFFF0000`, `SCTLR.V=1`, hardware-verified `2026-12-14`):**
  the `.itcm` section (`VMA 0xFFFF0000`, `LMA` in SDRAM) holds the 64-byte
  `vector_table`, `icu_dispatcher` (`0xFFFF0040..0xFFFF0140`), and reserves
  `.itcm.text*` for latency-critical code; boot (`vec=ffff0000`), CAPCOM
  tick IRQ in `msleep()`, LCD/`fbcon`, and IPC worked on a live phone.
- **ICU (`0xE0000000`) is clean and delivers real IRQs:** `0xE0000000..+0x14`
  is the SW trigger; enabling/disabling uses only the priority register
  `0xE0000050 + src*4`; EOI is `*0xE0000480 = 1`. CAPCOM0 channels `0..7`
  use `src=51` (`cc00..07lisr`).
- **CAPCOM (`0xE4000000`) is calibrated on hardware:** in internal mode
  (`T0M=0`, `T0I=7`) counter `+0x40` advances at exactly `1/64` of the
  polling timer (`poll/cap40 = 64.0000`, which is `406.25 kHz` at 26 MHz);
  initially calibrated at `100 Hz` (`delta=4063`), currently set to
  `TIME_HZ = 250U` (`CAPCOM_TICK_DELTA = 1625`, `4.0 ms` exact tick).
- **LCD + `fbcon` console (hardware-verified 2026-12-12):** DBI TX
  (`0xE1000000`) and `SMD` image output, 1-wire backlight `PCL 0x84`,
  battery sensor `PCL 0x90` (without a battery the backlight is blocked),
  and the `fbcon` console (30x40) work on hardware; DBI RX
  (`reg04/D3/09`) still reads zeros.
- **RTC (`0xE4300000`) & Keypad `kpd` (`0xE4200000`, 2026-12-15):**
  `rtc_init()` brings up `OSC32K` (`32.768 kHz`, `CODE` `sub_401FC38C(1)` +
  `sub_401FC000`) with a warm fast-path; once `32.768 kHz` ticks, `kpd` scans
  the 2x2 matrix in hardware (`0xE4200018/1C`) and delivers 1:1 `ICU 71` IRQs
  for all 4 buttons (`POWER`, `VOL_UP`, `VOL_DN`, `HOME`) without polling.
  Details in root `docs/RTC.md`, `docs/KEYPAD.md`, and `docs/BRINGUP.md`.

## Code rules (brief)

- Use only `-mcpu=arm1176jzf-s -marm -march=armv6zk -mfloat-abi=soft`, with
  strict `-Wall -Wextra -Werror`; `make check` catches forbidden instructions.
- Vectors live in ITCM `0xFFFF0000` (`SCTLR.V=1`, as in stock), without
  blindly enabling caches; drain the write buffer before DMA (`c7,c10,4`).
- MMIO only through `platform/mmio.h` accessors, with a name and a source
  reference in comments; guesses are marked `/* HYPOTHESIS */` / `TODO(name)`.
- Persistent driver buffers (framebuffers, etc.) come from
  `kmalloc_aligned()` (`kernel/mm.h`); ISRs stay thin; logging uses a ring
  buffer drained from thread context.
- Never touch OneNAND blocks 978-1023; test only via ram-boot; do not modify
  `open_psi` (agent/recovery) for OS needs.
