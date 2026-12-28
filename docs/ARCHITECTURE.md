# CatFishOS — architecture

Project map for continuing development without reading every source file.
Build and run rules are in `../README.md`; the hardware and diagnostics log
is `BRINGUP.md` in this directory. Repository-wide hardware constraints are
in root `AGENTS.md` (sections 1 and 7 apply here without exceptions).

**Cross-checked: 2026-12-23.** Status: the kernel/driver scaffold works, the
`kmain` loop uses the **event-driven IPC model (`src/kernel/ipc.{c,h}`,
`ipc_run()`)**, exception vectors and `icu_dispatcher` run from **ITCM
`0xFFFF0000` (`SCTLR.V=1`)**, MMU + WB D-Cache + preemptive threads + `kfree`/DMA
pool are active (`mmu=1, dc=1, sched=on`), and all brought-up peripherals are
**hardware-verified on GT-S5222 (`ram-boot`)**: CAPCOM tick IRQ (`TIME_HZ = 250U`,
`4 ms`), USB log + interactive shell, GRA RGB565 LCD DMA + `fbcon`, `RTC` / `OSC32K` (`32.768 kHz`),
pure-IRQ 4-key `KPD` (`ICU 71`), pure-IRQ `TSP` (`ICU 30`), and TeakLite `AUDIO` DSP v3 + AFE. The CAPCOM
period in absolute timer ticks is confirmed (`406.25 kHz`, `TIME_CAPCOM_DELTA = 1625`); the
divider source is marked `TODO` in `timer.c`. A 4-stage refactoring (`2026-12-23`)
reclaimed `.bss` alignment holes, eliminated audio probe bloat and `src/drivers/` -> `time.h`
coupling, fixed `sched_wake_thread()` / orphaned IPC timers, converted `shell.c` to table dispatch,
split `ui.c`, removed `ui_shade.c` `__aeabi_idivmod` and the `4.6 KiB` battery-history stack chain,
and used a `1 MiB` SDRAM kernel window (`0x60000000–0x600FFFFF`). Later on
`2026-12-23`, Voice Recorder (`app_recorder.c`, ISR RX capture), authentic
Apache 2.0 Android 4.x icons (`SoundRecorder`/`FM Radio`), and on-die FM Radio
(`src/drivers/fmr/{fmr.c,h}` + `vendor/fmr/fmr_fw.c`, LZSS `12 KiB -> 7,374 B` FW,
`LOG_RING_BYTES` `16 KiB -> 8 KiB`, `4.0 KiB` headroom) were added and confirmed
playing live stations (`docs/FMR.md`).

## Tree and layers

```
CatFishOS/
  Makefile            # build (CONFIG_*, TOOLCHAIN, LTO) + check
  linker.ld           # SDRAM image at 0x60000000, stacks, 1 MiB budget
  README.md           # quick start
  docs/
    ARCHITECTURE.md   # this file: layers, file map, how to add drivers
    BRINGUP.md        # run log: log glossary, current stop point, hypotheses
  host/
    usb_log_reader.py # host USB log reader (EP 0x81) and shell client (-i, EP 0x02)
  src/
    arch/arm1176/
      start.S         # entry point: mode stacks, BSS, jump to kmain
      ctx_switch.S    # SVC32 context switch (72B frame shared with .Licu_preempt)
      exc_handlers.S  # 64-byte ITCM template (.vectors) and Und/SWI/PAbt/DAbt/FIQ handlers
      aeabi_div.S     # RTABI division __aeabi_uidivmod/__aeabi_uidiv/__aeabi_umod
    platform/
      arch_irq.h      # CPSR.I critical sections (irq_save/irq_restore; host-test stubs)
      delay.{c,h}     # shared busy-wait delay helpers for drivers & kernel
      onenand_ro.{c,h}# strictly read-only OneNAND page/stream helper (guard block < 978)
      build_info.{c,h}# compile-time build type, timestamp, compiler & flags
      mmio.h          # rd32/wr32/rd16/wr16/rd8/wr8, cpu_wfi, CP15 helpers, SoC bases
    drivers/
      usb/  dwc2.{c,h}        # DWC2 device: PHY/core init, EP0, EP1 bulk-IN (log), EP2 bulk-OUT (shell RX), ICU 9 IRQ
      icu/  icu.{c,h}         # ICU: ITCM 0xFFFF0000, table, registration, enable/global
            icu_dispatch.S    # IRQ dispatcher in .itcm.irq (VMA 0xFFFF0040+, EOI +0x480=1)
      timer/ timer.{c,h}      # polling counter 0xE4500000 + CAPCOM0 T0/ch7
      lcd/  lcd.{c,h}         # LCD ILI9341 (MIPI DBI 0xE1000000): probe + DBI_CLC +
                              # seq A/F + 78 MHz PLL5 GRA DMA (83 FPS), dirty_bands (0 FPS idle)
            fbcon.{c,h}       # 8x8 ASCII console (30x40) over the LCD framebuffer
      rtc/  rtc.{c,h}         # RTC 0xE4300000 & OSC32K (32.768 kHz crystal startup, shared with KPD)
      kpd/  kpd.{c,h}         # keypad matrix 0xE4200000 (HOME/POWER/VOL_UP/VOL_DN, ICU 71)
      i2c/  i2c.{c,h}         # GPIO bit-bang I2C master (TSP PCL 4/5, PMU PCL 8/44)
      tsp/  tsp.{c,h}         # capacitive touch (0x20), PMU VTOUCH_2.9V (0x25), EINT id=9 (ICU 30)
      pmu/  pmu.{c,h}         # MAX8985 charger/PMIC (0x25) + PMB8815 ADC VBAT, pmu_battery_present/pmu_chg_name
      audio/audio.{c,h}       # TeakLite DSP (0xE3300000) & AFE SPK/RCV/HS/MIC1/MIC2 + PCM
            audio_nand.c      # optional read-only OneNAND part_3 DSP v3 & filter table loader
      fmr/  fmr.{c,h}         # PMB8815 FM radio (0xE1600000): RF mode/EMI/DCDC spur tables, VCO SAR, LO auto-select
      wifi/ wifi.{c,h}, wifi_hw.{c,h}, wifi_wpa.{c,h}, ath6kl_proto.h # AR6005G SPI + WPA2-PSK
  vendor/                     # separate git repo (branch star3, gitignored from CatFishOS)
      audio/audio_dsp_v3.c    # proprietary TeakLite DSP v3 binary (12366 B) & 163-word filter table
      fmr/  fmr_fw.c          # proprietary FM radio LZSS FW (7,374 B) & v25/v23 RF curves
      wifi/ wifi_fw.{c,h}     # proprietary AR6005G athwlan, hw3_0 patch & Cal_6003_V3 board data
    kernel/
      main.c          # kmain: kernel/driver init, IPC/syscall wiring, sched_start(), ipc_run()
      cred.h          # uid/gid and least-privilege capability bitmasks (CAP_*)
      ipc.{c,h}       # IPC bus: ports, 32-byte msg, RPC, soft timers, cap checks, worker blocking
      thread.{c,h}    # preemptive SVC32/USR32 threads, guarded kstacks, TTBR0 switching
      syscall.{c,h}   # ARM EABI SWI trap dispatcher, copy_{from,to}_user, USR32 abort hook
      usrtest.{c,h}   # .user USR32 isolation, SWI IPC, and fault-containment self-test
      shell.{c,h}     # table-driven shell core + shell_priv.h, shell_{media,wifi,bt}.c
      log.{c,h}       # ring log + klog_{err,info,dbg} levels + USB/fbcon idle hook
      time.{c,h}      # 250 Hz system tick (+ IPC tick hook), uptime_ms, msleep, udelay
      mm.{c,h}        # coalescing kfree allocator (60 MiB cached heap + 1 MiB uncached DMA pool), aligned copy/zero
      mmu.{c,h}       # ARMv5 AP=01/10/11 MMU, guarded kstacks, per-task USR32 TTBR0, D-Cache + BP
      irq.h           # thin compatibility alias including platform/arch_irq.h
      panic.{c,h}     # panic(), KASSERT(), exc_report/exc_set_stage/icu_set_usr_fault_handler
    ui/
      gfx.{c,h}       # clipped RGB565 + A4 2D primitives, dirty_bands tracking
      ui_assets.{c,h} # generated AOSP Apache 2.0 Roboto A4 fonts (11..22px) + icons
      ui_priv.h       # compositor/theme/screen vtable & internal UI module declarations
      ui_widgets.{c,h}# ActionBar, TabBar, Switch/Radio/SeekBar, AnalogClock, kinetic ListView
      ui_kit.{c,h}    # unified App Toolkit (ui_page gesture/scroll controller, tiles, keys)
      ui_shade.{c,h}  # AOSP 4.2 Quick Settings pull-down shade + live brightness SeekBar (div-free)
      ui_apps.c       # launcher app & screen ops dispatch table
      ui_wallpaper.c  # photo-only BC1 (0.5 B/px) wallpaper decoder, cover scaler & cache
      ui_wallpaper_assets.c # generated photo wallpaper BC1 arrays (tools/gen_wallpaper.py)
      ui_notify.c     # dynamic notification store & system notification sync
      ui_services.c   # ui_srv_* kernel/driver facade (zero-copy battery history)
      ui.{c,h}        # SVC32 compositor core, back stack, transitions, Toast timer, 0 FPS idle
      sys/sys_*.c     # SystemUI screens (home, drawer, recents, lock, wallpaper)
      apps/app_*.c    # isolated modular apps (settings + settings_wifi, clock, sysmon, console, calc, touch, recorder, fmradio)
  tests/
    test_mm.c         # host ASan/UBSan coalescing allocator & DMA pool tests
    test_mmu.c        # host ASan/UBSan ARMv5 MMU descriptor & user-range tests
    test_audio.c      # host ASan/UBSan TeakLite DSP, OneNAND guard, tone & mic PCM tests
    test_pm.c         # host ASan/UBSan power-management state & timeout tests
    test_pmu.c        # host ASan/UBSan MAX8985 PMIC & OCV curve tests
    test_rtc.c        # host ASan/UBSan RTC calendar, midnight & leap-year tests
    test_irq_storm.c  # host ASan/UBSan DWC2/TSP IRQ-storm & I2C recovery tests
    test_kernel_edge.c# host ASan/UBSan scheduler, timer & orphaned IPC timer tests
    test_shell.c      # host ASan/UBSan table-driven shell parser & dispatch tests
    test_ui_host.c    # host UI compositor tests + PPM screenshot generator
```

**Dependency direction (downward only):**
`kernel -> drivers -> platform/arch`. Specifically:

- `arch/` depends on nothing (only linker symbols, `kmain`, `exc_report`, `icu_dispatcher`);
- `platform/` only includes `<stdint.h>`, no drivers;
- drivers (`drivers/*`) depend on `platform/` and, for logging/events, on
  `kernel/log.h` and `kernel/ipc.h`; **drivers do not include each other's
  headers** — links between them go through IPC ports (`IPC_PORT_*`) or
  `kernel/main.c`;
- `kernel/` depends on all drivers through their public `.h` files;
- `host/` is host code and is not part of the image.

## Memory and inherited state (entry via RAM_EXEC from open_psi)

| Region | Owner | Allowed use |
|---|---|---|
| SDRAM `0x60000000–0x600FFFFF` | CatFishOS (image + stacks + L1 <=1 MiB, L2 `0x55E` / `.user` `0xAAE`) | kernel code/data/stacks (`AP=01`), `.user` RO window (`AP=10`) |
| SDRAM `0x60100000–0x63CFFFFF` | CatFishOS (`kernel/mm`, 60 MiB, cached WB `0x41E` `AP=01`) | `kmalloc_aligned` (framebuffers, per-task AS backing; DMA uses `dcache_*_range`) |
| SDRAM `0x63D00000–0x63DFFFFF` | CatFishOS (`mmu_kstack_map`, 1 MiB, L2 `0x55E` `AP=01`) | guarded kernel thread stacks (page 0 unmapped guard per 32 KiB slot) |
| USR32 `0x20000000–0x20003FFF` | Per-task isolated `TTBR0` (`mmu_user_as`, L2 `0xFFE` `AP=11`) | 4 KiB unmapped stack guard + 8 KiB user stack + 4 KiB private user data |
| SDRAM `0x63E00000–0x63EFFFFF` | CatFishOS (`MMU_DMA_UNCACHED_BASE`, 1 MiB, uncached `0x412` `AP=01`) | dedicated uncached DMA aperture |
| SYSRAM `0x00080000–0x000BFFFF` | open_psi agent | **do not write** (agent code/stacks/buffers) |
| ITCM `0xFFFF0000` | CatFishOS (`SCTLR.V=1`, `.itcm` <=4 KiB) | `icu_install_vector()` copies from `__itcm_load_start__` to `0xFFFF0000`: 64 B `vector_table` + `icu_dispatcher` + `.itcm.text*` |
| SDRAM staging `0x63F00000` | agent (OFLS batch buffers) | do not use |
| `0x60070000` | legacy open_psi MIDR stash (overwritten by CatFishOS `.text`/`.rodata` under 1 MiB image) | do not rely on after kmain |

On entry to `_start`, the agent guarantees: SDRAM is initialized, D-cache is
off, I-cache is invalidated, the write buffer is drained, USB is
soft-disconnected, the CPU is in SVC with IRQ/FIQ masked, and ITCM
(`0xFFFF0000`) is already configured and enabled by the agent (`board.c`,
`SCTLR.V=1`) and holds agent stubs until `icu_install_vector()`, which copies
the `.itcm` section (`vector_table` + `icu_dispatcher` + `.itcm.text*`, linked
at VMA `0xFFFF0000`) from SDRAM LMA to `0xFFFF0000` (preserving `SCTLR.V=1`,
as in stock, without writing unstudied bits of `CP15 c9,c2,0`). Own board
init (TCM/SDRAM) is **not needed and is not done** on this path — standalone
boot is a separate future milestone (see BRINGUP.md).

## How to add a new driver (checklist)

1. Create `src/drivers/<name>/` with `<name>.{c,h}`; in the file header state
   what it is, register addresses, and the source of each fact (doc/vendor
   code address).
2. Access registers only through `platform/mmio.h`; define the block map as
   `struct` + `_Static_assert(sizeof/offset)` where layout matters.
3. Keep the public API minimal (`<name>_init()`, required operations); expose
   no global state except documented state. Events and requests go through
   `kernel/ipc.h` (`struct ipc_msg`), without a separate event queue.
4. Add it to `Makefile` (`SRCS_C`/`OBJS` + `VPATH` + `-I...`) and wire it via
   IPC in `kernel/main.c` (`ipc_port_bind()` / `ipc_port_alloc()`, ISR ->
   `ipc_send_from_isr()`, periodic work -> `ipc_timer_add()`), **without
   `<name>_poll()` polling calls in `kmain`**.
5. Add a row to the file table in this document, create/update the block spec
   in root `docs/` (and register it in root `docs/README.md`), and record a
   fact/hypothesis in `BRINGUP.md` if the driver touches unstudied hardware.
   Build: `make -C ... clean all check`.

## Target architecture: Unix-like protected OS

CatFishOS is designed to evolve into a Unix-like protected operating system. Do
not add kernel, driver, or application designs that block or contradict this
migration:

- **Privilege separation (`SVC32` / `USR32`):** the kernel and hardware drivers
  execute in `SVC32`; application code and unprivileged services execute in
  `USR32`.
- **System calls via `SWI`:** `USR32` invokes kernel services strictly through
  `SWI` (`exc_swi`), with boundary checks on user pointers, lengths, and
  handles (`copy_from_user` / `copy_to_user`).
- **Address-space and MMU protection:** kernel memory and all MMIO regions
  enforce kernel-only `AP` bits in L1/L2 MMU descriptors; user address spaces
  are isolated and task stacks are bounded by unmapped / no-access MMU stack
  guard pages.
- **Security model (`uid`/`gid` + `capabilities`):** each task/process carries
  `uid`, `gid`, and a capability bitmask enforced on `IPC` operations (port
  bind, send/RPC, device access) and the future `VFS`.
- **Prohibited patterns:** never grant application or user-service code direct
  MMIO access, direct kernel memory access, or raw pointer sharing into
  another task's buffers bypassing `SWI` syscalls, `IPC` services, and
  capability checks.
- **Implemented baseline (`2026-12-16`, `../../docs/SECURITY.md`):**
  `SVC32`/`USR32` 72-byte frame (`ctx_switch.S`, `icu_dispatch.S`, `exc_swi`),
  `mmu.{c,h}` `AP=01/10/11` + guarded kstacks + per-task `TTBR0` windows,
  `syscall.{c,h}` (`SYS_EXIT..SYS_IPC_RECV` with `copy_from_user`/`copy_to_user`),
  `cred.h` (`uid`/`gid`/`caps`) enforcement in `ipc.{c,h}`, and `USR32` fault
  containment (`exc_user_trampoline` -> `thread_exit(-11)`). Remaining long-term
  work: `VFS` capability integration and ELF user-binary loader.

## Code rules and zero architectural debt

- **Respect the Unix-like protected OS boundary (`AGENTS.md` §7.13):** keep
  MMIO inside `SVC32` drivers and expose device/service functionality through
  clean `IPC` / `SWI`-ready boundaries without raw cross-space buffer pointers;
- **Keep code minimal and compact (`AGENTS.md` §7.14):** avoid bloated
  implementations, speculative abstractions, one-use wrappers, and redundant
  branches; collapse repeated register/logic sequences into small helpers or
  data tables to minimize both source size and binary footprint;
- **UI design & compositor rules (`AGENTS.md` §7.15, `../../docs/UI.md`):**
  Android 2.3 Gingerbread / 3.x Holo Dark layout on `240x320` (`#99CC00` /
  `#33B5E5` accents, `4 px` grid, `20 px` StatusBar, `36 px` ActionBar, `>= 44 px`
  touch targets, `A4` smooth proportional fonts, AOSP Apache 2.0 icons in
  `A4`/`RGB565+A4`), hardware bezel button navigation (no on-screen navbar),
  and event-driven `0 FPS` idle rendering inside the `SVC32` compositor via
  `dirty_bands`;
- **Hardware-aware `ARM1176JZF-S` (`ARMv6KZ`) hot-path discipline (`AGENTS.md` §7.16):**
  keep animations, scrolling physics, and 2D rendering strictly integer /
  fixed-point (`Q8`/`Q12`/`Q16`) with zero `float`/`double`, hoist any
  reciprocal division outside pixel/tick loops (no `SDIV`/`UDIV` on
  `ARMv6KZ`), use 32-bit aligned `RGB565` SDRAM fills where contiguous, keep
  `TIME_HZ = 250U` (`TIME_TICK_MS = 4 ms` exact shift-friendly tick) for
  jitter-free `>= 60 FPS` (`16 ms`) bursts, and audit hot `.o` files with
  `objdump` for `__aeabi_f*`/`__aeabi_*div`;

- **Use only the IPC event model (`kernel/ipc.{c,h}`), with no poll loops in `kmain`:**
  do not add `<drv>_poll()` polling loops or manual `time_ticks()` checks in
  `main.c`; periodic tasks use `ipc_timer_add()`, drivers and services
  exchange 32-byte `struct ipc_msg` messages, and when there is no work
  `ipc_run()` puts the CPU into `cpu_wfi()`;
- strict ban on architectural debt: leave no "later" stubs, duplication, dead
  API, or inconsistent comments; `--gc-sections` drops unreferenced symbols
  automatically (only `.text.boot`, `.vectors`, `.itcm.irq`, and `.user.*` are
  pinned in `linker.ld`);
- shared board/SoC helpers live in `src/platform/`: `board_power.{c,h}`
  (idempotent bitmask arbiter for MAX8985 reg `0x0B`) and `usif_hw.h`
  (shared USIF CLC CONFIG/RUN state machine);
- optional subsystems are gated in `Makefile` via `CONFIG_WIFI`,
  `CONFIG_FMR`, `CONFIG_AUDIO` (default `1`), `CONFIG_BT`, `CONFIG_SELFTEST`,
  `CONFIG_DEVMEM`, and `CONFIG_AUDIO_NAND` (default `0`).
- **Pure render & snapshot symmetry:** `render()` callbacks must never mutate
  app state, refresh caches, sync list rows, or trigger scans/I/O. Refresh
  snapshots in `on_enter()`, `on_tick_1s()`, `on_act()`, or IPC handlers.
  Whenever adding/removing a UI row, update row count, hit-test, clip bounds,
  and `tests/test_ui_host.c` in the same commit.
- **Per-frame stats cache:** `ui_render_all()` brackets each frame with
  `ui_srv_stats_begin_frame()` / `ui_srv_stats_end_frame()`; `ui_srv_get_stats()`
  reuses one snapshot inside a frame and invalidates on `ui_srv_set_*()`
  mutators (no repeated `thread_list()` scans per frame).
- **USB / DMA / IRQ hygiene:** disable `DEPCTL.EPENA` before rewriting DWC2
  `TSIZ`/`DMA`, wait for `INEPNAKEFF` before IN `EPDIS`, handle
  `CLEAR_FEATURE(ENDPOINT_HALT)`, clear `s_tx_armed`/`s_rx_armed` on
  reset/disconnect, protect shared ISR/thread flags with `irq_save()`, and keep
  host `EP_IN` bulk reads at `>= 250 ms` with a dedicated TX thread.
- **Module sizing & dual-toolchain checks:** keep hand-written `.c` modules
  cohesive (split screens/domains once a file grows past `~1200` lines, as done
  with `app_settings_wifi.c`). Verify changes affecting `Makefile`, `linker.ld`,
  `mm.c`, or AEABI helpers with both `TOOLCHAIN=gcc OPT_FLAG=-Os LTO=1` and
  `TOOLCHAIN=clang OPT_FLAG=-O2 LTO=1` (`Clang -Wunused-but-set-global` catches
  dead globals GCC misses).
- **Automated gates (`make check`):** forbidden ARMv6T2/ARMv7 instructions, no
  `__aeabi_f*`/`__aeabi_d*`, no 64-bit division `__aeabi_(u)ldivmod`, no
  direct `mmio.h`/`rd32`/`wr32` in `src/ui/`, no forbidden headers in
  `src/ui/apps/`, and no forbidden kernel/UI/net/`panic()` refs in
  `src/drivers/`.
- a companion technical document for every new driver/subsystem is mandatory
  in the project root `docs/` (not only in the nested repo);
- use open_psi flags plus `-Werror`; `make check` catches forbidden
  ARMv6T2/ARMv7 instructions (objdump over the ELF);
- do not enable D-cache/MMU blindly; drain the write buffer before DMA
  (`c7,c10,4`, DSB does not exist on ARMv6KZ);
- driver buffers (framebuffers, DMA) come from `kmalloc_aligned()` / `kmalloc_dma()`
  in `kernel/mm` (`0x60100000..0x63CFFFFF` cached heap + `0x63E00000` DMA pool, with `kfree`/coalescing);
- ISRs print and allocate nothing: only counter/ack in hardware; log output
  and heavy work happen in thread context;
- hardware fact = address/doc reference in a comment; guess =
  `/* HYPOTHESIS */` or `TODO(name)` in code + a line in BRINGUP.md;
- never touch OneNAND blocks 978-1023; test only via `ram-boot`, not flash.
