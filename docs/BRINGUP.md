# CatFishOS (formerly open_os) — bring-up and diagnostics log

What has already been observed on hardware, where the system currently stops,
and what is **not** proved. Append an entry after every hardware run: log
line, date, conclusion. Mark hypotheses explicitly — this file must not lie.

## Log glossary (by prefix, not verbatim)

> **Exact line text is defined in code** (`src/kernel/main.c`, drivers) and
> **changes** when code is edited (CatFishOS is under active rewrite). The
> glossary therefore uses prefixes/key tokens. In the current build:
> `[BOOT] CatFishOS ready (vec=…, …Hz tick, ipc=on, heap=… MiB)`, `[BOOT] entry cpsr=…
> sctlr=… …` (only with `DEBUG=1`/`CATFISHOS_DEBUG`), `[HB] …` (`DEBUG=1`),
> `[LOG] wedged chunk dropped …`, `[EXC] kind=… lr=… spsr=… far=…`,
> `[PANIC] …`, `[USB] EP0 transfer timeout`. Lines `[VBAR]`/`[ICU]`/`[CAPCOM]`/
> `[TICK]`/`[TIMER]` below are from **diagnostic builds**; they are not in
> the current `main.c`; check `src/`.

| Line (prefix/token) | Meaning | Status |
|---|---|---|
| `[BOOT]` | `start.S` ran (stacks/BSS), `kmain` started; prints the vector base (`vec=ffff0000`)/tick rate/heap (and, with `DEBUG=1`, entry `CPSR/SCTLR`). `vbar=…` / `…kmain, log ring ready` are historical texts | current |
| `[USB]` | `EP0 transfer timeout` — EP0 timeout (diagnostic); `dwc2 cold init done` / `host configured` — historical DWC2 bring-up and SET_CONFIGURATION stages | current (timeout) / historical |
| `[VBAR]`, `[VBAR1]` | `CP15 c12,c0,0` probe/install: `V=0 set`, `phase2 swi_hits=… restored sctlr=… vbar=…`; `[VBAR1]` — phases of `VBAR_PROBE=…` | diagnostic |
| `[TIMER]` | polling timer `0xE4500000` / sync; `poll sync skipped` is historical (sync was deliberately removed from the ram-boot path) | diagnostic |
| `[ICU]` | bring-up stages: `status…`, `table registered`, `prio written`, `mask …`, `global …`, `ready rc=…`, `stage N`; `high-vector IRQ slot installed` is historical (pre-VBAR) | diagnostic |
| `[CAPCOM]` / `[TICK]` | CAPCOM (`0xE4000000`) start/configure and IRQ source 51 arrival (`hits=…`, `sys=…`) | diagnostic |
| `[LOOP]` | main loop alive, EP0 polled, heartbeat (`iter=… ticks=… cfg=1`) | historical (replaced by `[HB]`) |
| `[HB]` | main-loop heartbeat: uptime, ticks, `irq_hits`, EP0 counters, heap (`DEBUG=1`) | current |
| `[LOG]` | logger watchdog dropped a wedged bulk-IN chunk (`wedged chunk dropped …`) | current |
| `[EXC]` / `[PANIC]` | our exception handler (`kind/lr/spsr/far`, spin) / `kmain` panic | current |

**Historical lines** (`…kmain, log ring ready`, `[TIMER] poll sync skipped`,
`[ICU] high-vector IRQ slot installed`, `[ICU] registered src=49 prio=5`)
belong to builds before the VBAR/CODE-dispatcher switch: their meaning is in
the log entries below; they are absent from current code.

## Current state (summary; hardware, 2026-12-11)

The current summary is in `../README.md`, section "Current hardware state".
In brief: **VBAR (`CP15 c12,c0,0`) works** in the main image;
**ICU (`0xE0000000`) is clean and delivers real IRQs** (CAPCOM0 channels
`0..7` = source `51`, EOI `*0xE0000480 = 1`); **CAPCOM T0 is calibrated**
(`T0M=0`, `T0I=7`, `CAPCOM_TICK_DELTA=4063` -> `~100 Hz`). Early stops at
`[ICU] high-vector…`/ICU registration are **closed**: they were bugs in our
code (VBAR probe, `blx` on the wrong register, `__aeabi_uidivmod`), not
hardware.

Below is the **run log in chronological order** (append at the bottom).
Early entries describe already-closed blockers and remain as history; log
lines in them may have changed — check `src/` (see "Log glossary" above).

**At the time of that entry** the system consistently reached the line
`[ICU] high-vector IRQ slot installed` and did not proceed. The next code
after that line in `kmain` (that version):

1. `icu_register(49, handler, 5)` — write to the RAM table, then
   `wr32(0xE0000050 + 49*4, 5)` (ICU priority register);
2. `flush_lines()` — 200k EP0/flush polls (all loops inside are bounded).

The `registered` line never appears => hang inside step 1 or its flush.
Ranked hypotheses (none proved):

- **H1 (main): a write to the ICU priority register hangs/aborts the bus**
  in our context (after RAM_EXEC, D-cache off). The probe context (see below)
  gives no counterevidence: hardware **has not confirmed** that such writes
  succeed.
- H2: hang inside `flush_lines()` after step 1 (all loops there are bounded
  by timeouts and should bail out by themselves — unlikely).
- H3: corruption of the `icu_table[49]` table by an out-of-bounds write
  (checked in source: index 49 < 128, write is in bounds).

**Update after the diagnostic run:** ICU reads work —
`[ICU] status474=0 active=0` was obtained on hardware, i.e. reads of `+0x474`/
`+0x484` do not hang. The stop is now between the status line and
`table-register`: the priority write was **not reached** in this run, H1 is
neither confirmed nor refuted. The main suspect narrowed to the USB flush
between those lines: `flush_lines()` called `usb_poll_ep0()` *before*
`log_flush_poll()`, and `open_psi/src/usb.c` documents (verified on hardware)
exactly this anti-pattern — polling EP0 first can break a just-started bulk
transfer via ENUMDONE/USBRST handling (FIFO reconfiguration), "corrupts
multi-packet payloads with live short replies". Fix: DIEPINT->EP0 order (as
in the agent) + watchdog in `log_flush_poll` (abort a wedged transfer through
`dwc2_bulk_in_abort()`, drop the chunk, continue logging). Waiting for a
hardware rerun.

**Rerun with this fix (2026-12-11):** behaviour did not change — last line
is the same (`status474=0 active=0`), wait >60 s. A 5M-poll watchdog did not
fire in that time => either every poll inside blocks for a long time (EP0
handlers with 5M timeouts in `ep0_send_data`/`ep0_status_out`), or the CPU is
stuck on a single MMIO operation. Next diagnostics: 200k watchdog + line
`[LOG] wedged chunk dropped …`, CPSR/SCTLR on the BOOT line, early flush exit
on an empty ring. If lines still do not advance after that — the hang is on
one MMIO operation inside flush (DWC2 registers), not on loop timeouts.

Localization method (one MMIO step between logs per run; the next run only
after the owner decides): (a) registration without hardware write (RAM table
only) -> reach `registered`; (b) priority write as a separate step with
logs before/after; (c) then mask/global/unmask one at a time. An MMIO write
that hangs the bus cannot be cured by a CPU timeout — only by omitting the
step for one run.

Implemented in a diagnostic build (commit after `c4f17a9` in the open_os
repository): status read -> table-register -> priority write -> mask ->
bounded status wait -> global/unmask, log+flush before and after every MMIO
step. Expected lines are in the glossary above (`status474=…`,
`table registered`, `prio written`, `mask enabled`, `ready rc=…`).
Hardware run is with the owner; append the result here afterwards.

**Next run (200k-watchdog diagnostics):** the same stop after
`status474=0 active=0`, >60 s wait, no watchdog drop line appeared.

**Host dmesg analysis (2026-12-11):** the kernel log alternates two connect
types: agent (`bcdDevice=0.00`, short, ~2.5 s — `open_psi` sessions during
ram-boot) and ours (`bcdDevice=1.00`, `Product: XMM2150 LOG`). Successful OS
sessions lasted 79-1357 s. The last three attempts produced only agent
connects — the OS after the jump never reaches connect (`lsusb` empty).
Suspect: cold-init `usb_phy_init` in the retry loop
`while(usb_log_init()!=0)` — the PHY bit was checked with a single sample
right after the pulse, racing with PLL lock; in the agent context the
cold path may never have run for real (the agent does warm init). Fix: PHY
bit polled with a bound; main path is warm re-arm (the core is already
brought up by ROM+agent): mask IRQs, endpoints idle, flush FIFO, configure
FIFOs, drop soft-disconnect, arm EP0 — cold init remains a fallback. Waiting
for rerun.

**Analysis of no-connect after `f40bdf2` (2026-12-11, hardware):**
the original `usb_log_reader.py` during ram-boot caught the agent CDC device
(`058b:0041` shared by ROM/agent/OS) and printed EBUSY against
`openifwd`/`cdc_acm` — a transient reader race, not the root cause: `sudo
dmesg` shows five consecutive cycles of only agent sessions
`bcdDevice=0.00, Mfr=0, Product=0` (~2.5 s) and disconnect; there is no OS
connect after RAM_EXEC at all. Trying "cold first + warm fallback + bounded
SET_CONFIGURATION wait" also gave no connect (which of the three elements
broke was not separated). Decisive A/B on the same hardware the same day:
the binary of exactly the first commit `c4f17a9` worked normally —
`[BOOT] open_os kmain, log ring ready`, `[USB] dwc2 cold init done`,
`[USB] host configured`, `[TIMER] poll sync skipped`,
`[ICU] high-vector IRQ slot installed` (then the known ICU-registration
hang). **Final change:** warm re-arm removed completely (together with
`dwc2_ep_force_idle`), cold-init restored verbatim as in `c4f17a9`,
including the single-sample PHY bit check and the unbounded
SET_CONFIGURATION wait; the reader reverted to the original. Tree check:
`git diff c4f17a9 -- src/drivers/usb/dwc2.c` now shows only
`dwc2_bulk_in_abort` from `20fc4cf` (bulk-IN recovery after configuration).
Waiting for rerun of the current build; expected stop is the old one at ICU
registration.

**Interleaved A/B (2026-12-11, hardware):** the exact `c4f17a9` binary
connects again (3rd time that day, `[BOOT]…log ring ready`), while a stage-1
build with disassembly-identical `usb_log_init` (190 instructions,
address-normalized) does not (`lsusb` empty right after ram-boot). Hardware
time drift is ruled out by interleaving. The remaining variable is the timing
of the single PHY bit sample after a fixed delay loop. Change: poll
`USB_PHY+0x144.0` up to 1M reads as the only cold-path change versus
`c4f17a9` (warm not restored). Waiting for rerun of stage-1+poll: if it
connects, the hypothesis is closed; if not, the next candidate is the
delay loop/layout around the sample.

**Expert analysis (2026-12-11):** polling up to 1M reads did not help => it is
not the sample moment. Two remaining points: (a) control never reaches
`usb_log_init` (abort/stack in pre-USB `kmain` code), (b) `usb_phy_init`
returns -1 because bit `+0x144` sticks at 1 and cold-init exits before
connect (pull-up is never asserted). The agent's 6 KiB `RAM_WRITE` boundary
is not confirmed (limit 128 KiB, staging `0x63F00000`, CRC before copy).
Check (b) with one change: PHY pulse best-effort, sample result does not gate
connect (in ram-boot context PHY is already up via ROM+agent). If connect
appears, (b) was the cause; if not, the next test is a pullup-first minimal
image at the start of `kmain` (only clear SftDiscon and spin), separating
(a) from late cold gates (GRSTCTL waits).
**Stage 5 (first attempt):** `mask words at reset=0 0 0 0` (no foreign
armed sources), all readbacks as in stage 3, `ready rc=0`,
`global readback=0` — and hang exactly at CPU unmask (line `global on…` never
appeared). Only src49 could fire (prio=5, mask set). Candidates: (i) active
prio reads 0 -> dispatcher prio==0 branch returns with I=0 in SPSR -> level
source fires infinitely; (ii) handler aborts on CAPCOM ack (`0xE400008C`).
Anti-storm in the prio0 branch did not help (same stop) — the cause was not
(only) the storm. Analysis of the real CODE dispatcher
(part_3 VA `0x405BDC30`): prio comes from the RAM table (byte+5), HW `+0x488`
is not read, threshold = prio without +1, EOI is `*0xE0000480 = 1` on exit.
The PSI dispatcher (`psi_ram.bin+0xE05C`) in our context (per-mode stacks in
`start.S`) is broken on exit: after `msr CPSR_c` back to the interrupted
mode, entry-frame pops read from the wrong (not IRQ) stack. The PSI/EBL
dispatcher is dead anyway (global is not set, delivery not exercised); the
CODE dispatcher is structured differently (stub + function without
mode-switch). **Rewrote `icu_dispatch.S` to CODE semantics:** prio from the
table, src==0 spurious, prio==0 -> clear mask, EOI `+0x480=1`, exit: pop
saved CPSR (SVC stack) -> `msr CPSR_c,#0xD2` -> pop entry-frame (IRQ stack) ->
`ldm {pc}^`. Stage-5 with this dispatcher (sha `4fe38c03…`) is the next run;
**Stage 7 (handler without ack, r5/r6 fix):** same stop — ack ruled out a
second time. Next isolation: handler = only `ticks++`, mask cleared by the
dispatcher after the call (stage<8); if it still hangs — blx/push-pop
mechanics; if alive — `icu_disable` from IRQ context.
**Stage 6 (threshold-only) — works**, but with a one-time artifact
`[TICK] hits=0`: the dispatcher wrote r5/r6 before the push around the
handler (callee-saved thread registers were clobbered). Fixed by remapping to
r0-r4 (as in stock); stage-7 with this fix is the next run.
**Stage 7 (handler+ack+CAPCOM start, r5/r6 fix):** same stop after
`global readback=0`. Before unmask a snapshot was added
(src/actprio/thr/glob, table[49], CAPCOM regs `+0x80/+0x84/+0x8C` — each
with flush): if the CAPCOM line disappears, CAPCOM reads abort (block not
clocked) before any IRQ; if the snapshot is complete, pending state at
unmask is known exactly.
**Stage-7 snapshot (2026-12-11):** `pre-unmask src=31 actprio=5 thr=0
glob=0`, `table49 handler=600000d4 prio=5`, CAPCOM `80=0 84=0 8c=0` (reads
do not hang). Clarification for the next build: `31` is printed in hex —
it is 49 decimal, i.e. the pending source is CAPCOM; `raw484=0` in the status
read before the mask write, `srcraw=31` already in pre-global (after
prio+mask) — the pending latch existed, the mask opened it. Stage 7 redefined:
handler call without ack and without CAPCOM start; stage 8 = full chain
(ack + CAPCOM start).
if it still hangs — candidate (ii) CAPCOM ack in the handler.
**Stage 5 + CODE dispatcher — result:** same stop after `global readback=0`
(sha `4fe38c03…`). The prio0 storm is not (the only) cause. Next diagnostic:
handler without CAPCOM ack at stage<6 (counter + mask clear only). If it
comes alive with `[TICK]` — ack was aborting; if it still hangs — isolate the
dispatcher itself (threshold/EOI/stack) with a minimal version: counter +
correct return without threshold/EOI.
**Real mechanism of the unmask stop (found while analyzing the next hang):**
`icu_cpu_irq_unmask` was a leaf function returning via `bx lr`. An IRQ taken
between `msr CPSR_c` (clearing bit I) and `bx lr` returns with SPSR in `lr`
— the return used the CPSR value as an address. Fix: return via the stack
(`stmfd {lr}` / `msr` / `ldmfd {pc}`) in `icu.c`; disassembly checked. The
variant without CAPCOM ack remains valid (stage<6).
**Stage 5 + lr fix — same stop.** So return via `lr` was not (the only)
cause: either dispatcher entry/exit itself or the threshold/EOI region
stops. Next diagnostic — minimal dispatcher at stage<6: counter
`icu_dbg_hits[src]` (increments before any work), guard src>127, then
immediate mask-off + EOI + return; threshold and handler call only at
stage>=6. The status line is expanded to 6 mask words (src128+ are not
read yet). Stage-5 minimal binary: sha `69858b7e…`.
**Stage 5 minimal — works:** `global on…`, `[LOOP]` alive; mask words at
reset are all zero (6 words). Entry/exit/EOI/mask-off proved; fault is in
the threshold/handler segment. Stage 6 = threshold without handler call;
stage 7 = full chain (handler+ack+CAPCOM start).
**Stage 4 (new, global only):** `ready rc=0`, `global readback=0`, then
`[LOOP]` heartbeat alive — global write is harmless, readback=0 is register
semantics (write-only strobe). The combined-build hang is localized to
unmask/first IRQ (stage 5). Added a reset read of all mask words to the
status block — shows which sources ROM/agent left armed.

**Summary of the A/B incident "c4 works, later builds do not"
(2026-12-11, current; hardware/cable/hub 1-8.2/openifwd+agent from 10.12
constant, A/B interleaved the same day):**

| Binary | Size / SHA-256 (prefix) | Result |
|---|---|---|
| exact `c4f17a9` (`/tmp/open_os_c4.bin`) | 6108 / `4827dfb7…` | works 3/3: LOG connect ~190 ms after agent disconnect, log up to `[ICU] high-vector IRQ slot installed` (then the known ICU-registration stop) |
| stage-1 (ICU_STAGE=1) | 6324 / `c457cea0…` | no connect 3/3 (only agent cycles in dmesg) |
| stage-1 + PHY bit polling 1M reads | 6348 / `623bcdc9…` | no connect |
| stage-1 + polling + PHY gate removed (best-effort) | 6340 / `fe76f6d7…` | no LOG enumeration (preliminary: `lsusb` right after ram-boot shows cached ROM descriptors — race with disconnect handling ~190 ms; fresh `dmesg` for this run not captured yet) |
| stage-1 + aeabi_div.S v2 (caller-saved only) | 6340 / `c4db8189…` | **works**: LOG enumeration, stage-1 chain up to heartbeat |

Facts that constrain the search:

- `usb_log_init` (with inlined phy_init/PMU) between c4 and stage-1 is
  disassembly-identical (190 instructions, address-normalized); in `kmain`
  before USB the only difference is CPSR/SCTLR reads and the `%x` format of
  the BOOT line (`__aeabi_uidivmod`).
- Polling bit `+0x144.0` up to 1M reads and removing the PHY gate did not
  help => stuck sample/sample moment is not the cause (expert, 2026-12-11).
  In stock (PSI `FUN_0008b2fc`, EBL `FUN_600879d8`) the bit is read
  **once** after a `FUN_00082aac(1)` pause (1 system timer unit; ours is
  100k volatile iterations from SDRAM without D-cache, orders of magnitude
  longer) and in the working context it is already 0 on the first read;
  reading the `0xE4800000` window does not break the session
  (mmio_scan_2026-11-27).
- The 6 KiB agent `RAM_WRITE` boundary is not confirmed (limit 128 KiB,
  staging `0x63F00000`, CRC before copy); the size coincidence
  6108/6348 around 6144 is probably accidental.
- Measurement protocol: **one** reader, started after ram-boot; two
  simultaneous readers give false `connected`/EIO/EBUSY (artifact already
  observed). The truth about connect is only dmesg; `lsusb` right after
  ram-boot may show stale ROM.

Hypotheses (H1 confirmed in refined form and closed by the aeabi fix;
H2-H4 were not needed — cold works in the stage-1 build):
H1. ✅ Control in B never reached `usb_log_init`: death in BOOT `klogf`
(%x) due to the `__aeabi_uidivmod` ABI (see "Root cause found" above), not
because of `start.S`/stack/BSS as such.
H2. Cold GRSTCTL waits (`CSFTRST`/bit1/`AHBIDLE`/`RXFFLSH`) return -1
forever in context B — connect is never reached.
H3. The SCU+0x900 pulse duration (our 100k loop versus stock 1 timer-unit)
breaks the PHY in certain states.
H4. SDRAM code layout changes the delay-loop duration and the PHY/PMU latch
moment after soft-disconnect.

Open questions (for the expert): semantics/capture time of
`USB_PHY+0x144.0` and read effects; safety/length of the `SCU+0x900` pulse
after a foreign `SftDiscon`; observability of stages without USB/UART
(SCU+0x78?); expected dmesg signature of pullup-first minimal; pitfalls of
`__aeabi_uidivmod` before USB init; can `GRSTCTL.AHBIDLE` fail to set with
a gated core.

Next test: pullup-first minimal (clear `SftDiscon` first thing in `kmain`,
spin) — separates H1 (silence in dmesg) from H2/H3 (connect event exists,
enumeration fails).

**Root cause found (expert 2, ELF disassembly, 2026-12-11) — ABI
incompatibility of `__aeabi_uidivmod`:** RTABI requires
`r0=numerator, r1=denominator -> r0=quotient, r1=remainder`.
Our C implementation in `log.c` returned an 8-byte struct, so the compiler
generated a hidden result pointer in `r0`: inside the function the numerator
was read from `r1`, the denominator from `r2` (garbage), and the result was
written with `strd` to the numerator address. In c4 the BOOT line had no
`%x` — `__aeabi_uidivmod` was not called before USB (the first `%u` was
after the ICU prio write, which c4 never reached). In later builds BOOT
`cpsr=%x` in `kmain` before `usb_log_init` -> write to the CPSR address ->
Data Abort in the agent stub -> pull-up is never asserted. This explains
everything: identical cold-path disassembly, uselessness of PHY polling and
gate removal, determinism by binary.
**Fix:** `__aeabi_uidivmod/__aeabi_uidiv/__aeabi_umod` rewritten in
assembly per RTABI in `src/arch/arm1176/aeabi_div.S` (denominator 0 -> 0,0
as in the C version), C definitions removed from `log.c`. Check: symbol
disassembly (ARM, r0=quot/r1=rem, no `strd`), `make check` clean, algorithm
checked on 100k random pairs against `//`,`%` in simulation.
**Hardware-confirmed (2026-12-11):** stage-1 with asm fix v2
(6340 B, `c4db8189…`) worked: `lsusb` — `bcdDevice=1.00,
open_os / XMM2150 LOG`, reader — `[BOOT] open_os kmain
cpsr=600001d3 sctlr=457178`, `[USB] host configured`,
`[ICU] status474=0 active=0`, `[ICU] table registered`,
`[ICU] stage 1: heartbeat loop…`, then live heartbeat
`[LOOP] iter=5000000 ticks=0 cfg=1`, `iter=10000000` (ticks 0 expected:
CAPCOM/IRQ gated off on stage 1). **Stage 2** (the only new action versus
stage 1 is the prio write `0xE0000114 = 5`): `prio written` + live `[LOOP]`
— the write hangs neither CPU nor bus; the old hypothesis "prio register
aborts" is removed.
Readback confirmed: `actprio=0`, `prio readback=5` — the block is clocked in
ram-boot context, the write really lands in the register (details:
`docs/icu_0xE0000000.md` §9).
**Stage 3** (mask): `mask word+4 readback=20000` — exactly bit 17 (src 49),
no other bits; heartbeat alive.
**Stage 4 (first version, combined):** `ready rc=0 reg=0`,
`global readback=0` after writing `|=1` (vendor writes the same RMW,
`sub_40188146` — the bit is apparently not stored/read-as-zero), then hang at
CPU unmask (line `global on…` never appeared). Separated: stage 4 = global
only without unmask, stage 5 = +CPU unmask, stage 6 = +CAPCOM.
Retrospectively: in c4 the hang after `[ICU] high-vector…` was not on the
prio write but on the next `klogf` with `%u` via the broken C
`__aeabi_uidivmod`. The CPSR value `0x600001d3` also confirms the mechanism
of the old failure: the C `__aeabi_uidivmod` wrote the result with `strd` to
the numerator's address, i.e. into SDRAM at `0x600001d3` (inside
`.text.boot`).

**After the aeabi fix (2026-12-11, hardware):** stage-1 run with the assembly
`__aeabi_uidivmod` (6356 B, `e75d23be…`) gave no LOG connect (dmesg cycle
9805: agent only). Either the cause is deeper (before/inside cold), or there
is a second death point in pre-USB code B. Prepared pullup-first variants
(`PULLUP_TEST=1` — pull-up in the first line of `kmain`, 136 B, `90593245…`;
`=2` — after BOOT `klogf`, 1648 B, `73874cd3…`): signal is the appearance of
`new full-speed USB device` + descriptor errors in dmesg.

**Pullup-first runs 1-2 (2026-12-11, hardware):**
`PULLUP_TEST=1` (pull-up in first line of `kmain`, 136 B): agent disconnect
was **not registered** in dmesg — device 52 stayed on the bus until physical
disconnect after ~72 s. Conclusion: `start.S`/BSS/entry to `kmain` and the
DCTL write work; the pull-up was raised before hub debounce, so the host did
not reset. `PULLUP_TEST=2` (after BOOT `klogf`, 1648 B): disconnect
registered, no connect — the pull-up point was not reached. Between points
1 and 2 there are only `mrs CPSR`/`mrc SCTLR`, `log_init`, and BOOT `klogf`
(%x). Prepared `PULLUP_TEST=3` (after `log_init`, before `klogf`, 236 B,
`79d660d5…`) and `=4` (after `mrs/mrc`, before `log_init`, 144 B,
`ffee5989…`): binary signature of point reachability — the device remains
in `lsusb` after 3 s (disconnect does not register in time), or
disconnect+connect descriptor errors in dmesg; empty `lsusb` after disconnect
= point not reached.

**Pullup points 3-4 and the second bug in the aeabi fix (2026-12-11):**
`PULLUP_TEST=3` (after `log_init`, before BOOT `klogf`) — point reached:
agent disconnect registered, after ~195 ms `new full-speed device` (device
55), then `device descriptor read/64, error -110` — pull-up raised, EP0
spins unserviced. `PULLUP_TEST=2` (after BOOT `klogf`) — not reached. So
entry/`start.S`/BSS/`log_init` are alive; death is inside BOOT `klogf`.
Cause: the first `aeabi_div.S` version used r4-r7 without saving; under
AAPCS these are callee-saved, and `ring_put_u32` keeps base and value in
them — after return the base became zero and the formatting loop ran
forever (the Python simulation of the algorithm did not catch it: the logic
was correct, register discipline was not).
**Fix v2:** `__aeabi_uidivmod` body rewritten using only caller-saved
r0-r3/ip (no stack); disassembly checked, algorithm checked on 100k random
pairs. Hardware run of stage-1 with v2 succeeded (see "Hardware-confirmed"
above): incident closed.

**Stage 7 — victory (2026-12-11, hardware):** ticks advance
(`[TICK] capcom0 hits=28226+`, rate at main-loop speed — without ack this is
re-fire on re-enable, not the CAPCOM period). Root cause of all hangs in the
full dispatcher path found: in `icu_dispatch.S` before `blx r0` there was
`mov r0, r4` (the argument), and the jump went to address 49. Fix (second
agent): handler pointer in `r1`, `blx r1`.
Stage-8 (ack + CAPCOM start) was built next.
**VBAR phase 1 (2026-12-11, hardware):** `orig=0`,
`readback=60070020 match=1`, `restored=0` — CP15 c12 register is writable/
readable, reset value 0 with V=1. Phase 2 (own table in SDRAM `0x60070000`,
V=0, SWI test, restore) built as `VBAR_PROBE=2`. **Phase 2 (c12,c0,0) —
hangs** on SWI after switching V=0 (no phase2 lines); the sequence
disassembly is correct. Suspect: VBAR encoding on this silicon is c12,c0,1.
Phase 3 (`VBAR_PROBE=3`, read/write/readback c0,1 only, no switch) built,
waiting for a run.
**Phase-3 result:** `[VBAR1] orig=0 readback=60070020 match=1 restored=0` —
the c0,1 encoding behaves like c0,0 on read/write; only a fetch test can
distinguish them. Phase 4 (`VBAR_PROBE=4`): the same SWI fetch test via
c0,1, built, waiting for a run. If it also hangs — VBAR fetch on this
silicon/configuration is unavailable; close the topic and stay on ITCM slots.
We are not enabling MMU yet: flat physical + I-cache already give speed;
D-cache is deliberately off (DMA coherency); MMU goes with protection/user
mode design, not for speed.
**Stage-8 ch7 first run:** stop after `[CAPCOM] hw init ch7 + delta=41 done`
(before `global on`) — IRQ on unmask with handler ack+advance and without a
subsequent mask clear by the dispatcher. Fix: the dispatcher always clears
the source mask after the call (as in stage 6/7); ack effectiveness is then
separated by whether reticks appear after the main loop re-enables it.
Added `+0x88` (pending-dual) and compare `+0x6C` to the post-config
snapshot.
**CAPCOM ch7 implemented (2026-12-11, second agent):** c0t0 = hw channel
**7** (group0), compare/deadline = `0xE400006C`, ack = `0x80` in `+0x8C`,
irq-en bit7 + master bit8 in `+0x84`, mode nibble=4 in `+0x18[15:12]`,
16-bit counter extended 4096 Hz (CODE conversions). Our write to `+0x50`
(channel 0) had no effect. In the handler: ack + advance deadline
(+=41 ≈ 99.9 Hz), without mask clear. Vector table: no own VBAR — the IRQ
slot is patched in ITCM `0xFFFF0018` (V=1 from agent), per-mode stacks are
already in `start.S`; VBAR per AGENTS §1/§7 — only after a hardware probe.
**Stage-8 run (period=10000000):** speed did not change (poll delta ~415/tick
versus ~391 before) — the write to `0xE4000050` (the assumption hwchan=0)
does not affect frequency: either c0t0's hw channel is not 0, or compare
semantics differ. Tick printing changed to sys-ticks (every 100 sys ≈ 1 s
at divider 667 from raw ~66.7 kHz — wall calibration).
**CAPCOM period decode (CODE, 2026-12-11):** hw-init `sub_401419F8`
(`+0x84[8:0]=0`, `+0x10` bit3, `+0x04` bit4, `+0x10[2:0]=1`,
`+0x40/+0x44` low16=0, `+0x10` bit6), channel mode nibble=4 in `+0x14`
(`sub_40141A5C`), period in `0xE4000050+chan*4` (`sub_40141B64`), master
bit8 in `+0x84`. Implemented in `timer.c`
(`capcom_hw_init`/`capcom_channel0_configure`), called before unmask at
stage>=8, period currently `CAPCOM_TICK_PERIOD=100000` (calibrated from
`[TICK] poll=`).

**Stage 8 — full chain works (2026-12-11, hardware):**
`global on…` -> `[CAPCOM] starting ch0…` -> `start bit set` ->
`[TICK] capcom0 hits=1000,2000,…` (printing throttled every 1000 ticks,
re-arm every tick). Ack write to CAPCOM and channel start do not abort — the
block is clocked in ram-boot context. Tick frequency with zero period
registers was not measured (looks like an extremely fast compare-match);
channel period configuration is a separate CODE decoding task
`FUN_4014183C` (channel regs `+0x50+n*4`, TODO in `timer.c`).

**Stage 8 with CAPCOM hw-init — works (2026-12-11):**
`[CAPCOM] hw init + period=100000 done` -> `global on` ->
`starting ch0` -> `start bit set` -> `[TICK] hits=1000..4000`
(printing every 1000, (printing throttled every 1000, poll delta stable
~391 poll-units/tick)). The poll/CAPCOM ratio ≈ 100000/391 ≈ 256 (suspect
prescaler ×256). Absolute tick frequency calibrated by wall time: ~100k
ticks in ~1.5 s => ~66.7 kHz at period 100000; poll delta 391.14/tick is
stable (implies poll ≈ 26 MHz). Next build: period 10000000 (×100) — check
scale linearity, expect ~667 Hz and poll delta ~39100/tick; final for 100 Hz
from measured proportion.

**Lesson about vectors (2026-12-11):** we do not make our own VBAR
(AGENTS §1/§7: CP15 c12 — only after a hardware probe;
`tools/armv6_probe` does not try VBAR yet). The working project path is
patching slots in ITCM `0xFFFF0000` (V=1 from agent). Our own
Und/PAbort/DAbort handlers are placed there too (`exc_handlers.S` +
`exc_report` in `icu.c`): on abort — `[EXC] kind/lr/spsr/far` to the log +
spin (far is DFAR/IFAR), instead of the agent retry stub `subs pc,lr,#8`,
which turned every early bug into a silent hang. Hardware registers
(prio/mask/global/threshold/ack/period) are not made irrelevant by VBAR;
their semantics are decoded from firmware in any case.

**VBAR works on PMB8815 (update 2026-12-11, hardware):** the earlier
conclusion "fetch unavailable" was caused by a bug in the probe itself
(`probe_swi_handler` clobbered `r2`, which held the saved `SCTLR`, and the
returning `cp15_write_c1` accidentally enabled MMU without tables). After
saving `{r2, r3}` in the handler and fixing IFAR (`c6,c0,2` in
`exc_pabort`), the `VBAR_PROBE=2` run on hardware confirmed: `ID_PFR1=0x11`
(Security Extensions), `SCR=0` (Secure),
`[VBAR] V=0 set (sctlr=455178), taking svc #0...` ->
`[VBAR] phase2 swi_hits=1 restored sctlr=457178 vbar=0`.
`open_os` switched to its own 32-byte aligned `vector_table`
(`.section .vectors`) in SDRAM via `CP15 VBAR` (`c12,c0,0`) and
`SCTLR.V=0`; ITCM `0xFFFF0000` is no longer patched.

**CAPCOM CLC and zero registers (update 2026-12-11):** in the `ICU_STAGE=8`
run the chain reached `[TICK] sys=100..800`, but
`[CAPCOM] post regs 80=0 84=0 88=0 8c=0 6c=0` — all CAPCOM registers read as
zero, and the period did not hold (`poll` delta ~`440` units/tick — the
main-loop polling rate, where the dispatcher masked `src=49` and the loop
re-enabled it again). From CODE reverse engineering
(`sub_40130564` -> `sub_40130414(0xE4000000, 0)` -> `sub_40209288`): the
module needs `CAPCOM_CLC` enabled (`*(0xE4000000) = 0x100`, wait for
`((rd32 >> 8) & 0xFF) != 0`). Also in `CODE`
(`sub_401416CC`/`sub_401419B4`): bit 8 in `+0x84` is the timer
**overflow** interrupt enable (cleared by `+0x8C |= 0x100`), and counter
start does `+0x10 |= 0x40`. Added `capcom_clc_enable()` to `timer.c`,
split `capcom_channel7_configure()` / `capcom_channel7_start(delta)`,
removed bit 8 from `+0x84` (only `1 << 7` left), and logged
`clc_rc`, `clc`, and `SCU+0x10B4` (in dump `scan_000` it is `0x00000003`;
if after `CAPCOM_CLC=0x100` the `clc` register still reads `0`, a clock gate
in SCU/CGU will also be needed — verify on hardware).

**ICU: known boundaries and plan (2026-12-11, from CODE/PSI code):**
vendor enable (`sub_4018805C`) = `registered=1` -> prio in
`0xE0000050+src*4` -> spin while bits 1:0 of `+0x474` are nonzero (we
checked bits 31:30 — fixed) -> global bit `+0x480`. Mask registers `+0x00..`
are **not written** by vendor enable (our mask write comes from PSI
`FUN_00085624`, bit direction not confirmed in CODE); CPU IRQ unmask is not
done here by the vendor. Main suspect for the hang on prio write is
clocking: ICU/CAPCOM are enabled only by application board init in CODE (SCU
`0xE49020xx`); it is absent in ram-boot context. Next steps in order: (1)
run `make ICU_STAGE=1` — reach `[LOOP]` heartbeat without any ICU write;
(2) `ICU_STAGE=2` (prio only) — if the stop after `prio written` is absent
and stage 1 heartbeat stayed alive, the prio write is at fault and next
trace CGU bits of ICU from enable calls in CODE; (3) then mask/global/CPU
unmask stage by stage; (4) separately decode CAPCOM period (`FUN_4014183C`,
channel registers) and EOI `*0xF2800014 = 1` from the stock dispatcher
(omitted by us).

## Vendor ICU enable sequence (CODE, from two decompilations)

Taken from `FUN_401881f8` / `FUN_4018805c` / `FUN_401880e4` / `FUN_40188146` /
`FUN_401882f4` (Ghidra + IDA full CODE exports, literals from the binary):

1. `FUN_401881f8(src, handler, &old)`: only replaces the handler word in the
   table (`0x6006BC74`, 8-byte entries), **without** hardware writes;
2. `FUN_401882f4(src, prio, &old)`: priority byte `entry+5 = prio`, then
   enable (`prio != 0`) or disable (`prio == 0`);
3. enable (`FUN_4018805c`): flag `entry+4 = 1` -> write priority to hardware
   `*(0xE0000050 + src*4) = prio` -> spin on status `0xE0000474` -> if RAM
   flag `0x6023DB54` is still 0: global enable (`+0x480` bit0) and flag = 1.
   Disable (`FUN_40187FF8`) is the mirror: flag 0, priority 0 to hardware,
   same spin.
4. There is no separate "clock enable for ICU" in these functions — clocking
   of the whole block is entirely the responsibility of stock CODE board/CGU
   initialization.

Decompiler disagreement on status `+0x474`: Ghidra shows `& 3` (bits 1:0),
IDA shows `<< 30` (bits 31:30). The spin structure is the same; the bit mask
is not clarified; our diagnostics logs the raw value.

Our implementation (`drivers/icu`) deliberately follows this order:
table-register (RAM) -> priority write -> mask -> status wait -> global.
Mask is not written by the vendor enable function (written by the probe/agent
layer); we set the mask bit ourselves.

## About the ICU probe in open_psi — what is really in the repository

Correction to early chat phrasing ("the agent wrote to the same registers
successfully"): **that was an exaggeration**. Sources:

- `reverse_samsungstar3/code/README.md` section "Hardware: dev ICU probe":
  the first version (with an EOI store to `0xF2800014` in the dispatcher)
  died before the response; without the store the probe "lives while the
  DWC2 gate GAHBCFG.0 is closed"; with IRQ delivery enabled the agent dies on
  the first chain — "bug in our dispatcher (entry/return path), cause not
  localized".
- `dwdtoolsrc/open_psi/src/icu_probe_asm.S:55-60`: "First hardware run
  hung at icu_probe_start before the response: suspect that store
  aborting…" — the EOI store is named a **suspect**, not a proven cause.

Bottom line: the success of the probe's writes to prio/mask/global
individually is not proven on hardware (start hung before the response; it
was alive only without IRQ delivery). Our current stop on the priority write
is consistent with this and contradicts no source.

**CAPCOM CLC, ICU SW trigger `0xE0000000` and T0 mode (update 2026-12-11, hardware):**
- **VBAR and `CAPCOM_CLC` confirmed:** `[VBAR] vector_table=60000080 vbar=60000080 sctlr=455178`,
  `[CAPCOM] clc_rc=0 clc=100 scu10b4=3`, CAPCOM registers latch
  (`ctrl 04=10 10=49 18=4000`, `started 84=80 6c=29`). The CAPCOM bus is
  already clocked in `ram-boot` (`SCU+0x10B8 = 0x0a0a0a0a`).
- **`0xE0000000..+0x14` is an IRQ SW trigger, not an enable mask:** without
  writing `0x20000` to `0xE0000004` the log showed `swirq word+4=0`,
  `pre-global srcraw=0`, `pre-unmask srcraw=0` (previously writing to
  `0xE0000004` instantly raised `srcraw=31`, and the main loop forced it
  again every tick at ~475 poll/tick). Normal enable/disable in `CODE`
  (`sub_4018805C`/`7FF8`) is only via writing priority to
  `0xE0000050 + src*4`. `icu_enable()`/`icu_disable()` and
  `icu_dispatch.S` were switched to the `CODE` model (EOI = `*0xE0000480 = 1`,
  no write to `0xE0000000..+0x14`).
- **ch7 source = `51`, not `49`:** per table `0x60076294` (`cc00lisr`..`cc07lisr`)
  and handler `sub_40133CC0` in `CODE`, CAPCOM0 channels `0..7` use
  `ICU src=51` (`0x33`), while `src=49` (`c0t0lisr`) is only T0 overflow
  (bit 8).
- **Why `cap40=0` stayed at zero at `iter=10000000`:** `sub_401419F8` put T0
  into external counter mode (`+0x10` bit 3 `T0M=1`, `+0x04` bit 4 = `1` for
  input from the PCL `0x50` pin). Per `sub_40138BDC`, internal clocking needs
  `T0M=0` (`+0x10 &= ~8`) and `+0x04 &= ~0x10` with divider `T0I` in
  `+0x10[2:0]`. Internal mode is now enabled (`T0M=0`, `T0I=7`, `delta=254`)
  with storm cut-off in `on_capcom_timer0()` at `20000` ticks.

**CAPCOM T0 in internal mode calibrated on hardware (2026-12-11):**
with `T0M=0`, `T0I=7` (`ctrl 04=0 10=47 18=4000`, `delta=254`) a continuous
stream of real source `51` interrupts was obtained (`[TICK] sys=1..1801`):
- `post regs ... 40=a9` -> `started 84=80 6c=297 40=199` -> `cap40=29f..fc8e`
  (wraps all 16 bits without glitches).
- Over 10 intervals of 100 ticks (`sys=1..1001` and `1001..1801`):
  `dcap40 = 254.00 / tick` (exactly equal to `delta=254`, deadline not
  missed), `dpoll = 16256.00 / tick`, ratio `poll / cap40 = 64.0000`
  (exact integer `64`).
- With polling timer ~26.0 MHz (`round3_running`), the `+0x40` frequency at
  `T0I=7` is `26,000,000 / 64 = 406,250 Hz`.
- For a **`100.0 Hz` (`10.00 ms`)** system tick, `CAPCOM_TICK_DELTA = 4063U`
  is set (`406250 / 4063 = 99.988 Hz`, `[TICK]` printed every `100` ticks
  ≈ `1.00 s`); the temporary storm limiter at `20000` ticks was removed.
  **Hardware-confirmed (2026-12-11, `sys=1..801`):** `dcap40 = 4063.00 / tick`,
  `dpoll = 26 003 200` per `100` ticks = **`1.00012 s` per 100 ticks**
  (exact `64:1` match).

## Unverified items (do not state as fact)

- EOI `*0xF2800014 = 1` (boot stages) is not used; the CODE tail
  `*0xE0000480 = 1` is used.
- The polling timer `0xE4500000` frequency (~26 MHz per `round3_running`) was
  not calibrated separately in `open_os`.

## LCD (ILI9341 / MIPI DBI) — stage 1: read-only probe (2026-12-12)

Driver `src/drivers/lcd/{lcd.c,lcd.h}`, invoked in `kmain` right after the
`[BOOT]` line, before the main loop. **Not yet run on hardware** — this is
the owner's next run.

**Why the stage is read-only.** This log (above, ICU history) shows that a
single MMIO access to an unclocked block hangs AHB, the CPU does not return,
and a timeout cannot cure it — only isolating one step per run. LCD-path
blocks (`0xE1000000` DBI, CGU array) have never been checked in ram-boot
context, so the first stage makes **no** hardware writes.

**What the probe prints** (three stages, each preceded by `log_flush_sync`):

| Stage | Lines | What it captures |
|---|---|---|
| board | `[LCD] board scu=… pin=… pad=… panel=… mode=…` | SCU `+0x00`, `0xE49020A8/AC/B0/B4`, PMU `0xE4A00220/224`, SYSRAM `0x9F638/0x9F604/0x9F608` |
| clocks | `[LCD] cgu …` ×2 | 14 CGU words from `0xE4800020 + 4*idx` |
| dbi | `[LCD] dbi ctrl=… pre=… fifo …` ×3 + `[LCD] dbi b828 …` | `0xE1000000` `+0x10/20/24/28/2C/30/34/38/50..64/78/7C/90/9C/A0/A8/B4/B8` |

Every register the probe reads is also printed — including the B828 pattern
(`+0x50..+0x64`, 6 words, purpose not established, §9.3 of `docs/LCD.md`),
so the log contains its reset snapshot too.

The last line that appears identifies the block where it hung.

**Found while cross-checking IDA (2026-12-12) — an error in `docs/LCD.md` §8.**
Section §8 names the DBI CGU registers as SCU `0xE490007C..0xE49000B8`.
This is wrong:

- disassembly of `sub_401ECEB8` (writer) computes `0xE4800000 + 4*idx`,
  write is `str r1,[r2,#32]` -> address `+0x20`; reader `sub_401ECC58` reads
  the same expression via `ldr r0,[r0,#32]`;
- raw hardware dump `reverse_samsungstar3/dumps/mmio/scan_all/scan_019_0xE4800000_0x1000.bin`
  shows a regular 4-byte array of clock words starting exactly at `0xE4800020`
  (`A300/A100/C100/…`), while SCU `0xE4900090..0xE49000BC` reads as
  `FFFFFFFF` (unmapped) in
  `reverse_samsungstar3/dumps/mmio/scan_all/scan_000_0xE4900000_0x2000.bin`.

> **Note on file names (fixed 2026-12-12).** The repository contains **two
> different sets** of scans with the same `scan_NNN` prefix, and the same
> number means **different addresses** in them:
>
> | No. | `reg_dumps/` | `reverse_samsungstar3/dumps/mmio/scan_all/` |
> |---|---|---|
> | `scan_000` | `0xE49010A0_0x40` | `0xE4900000_0x2000` |
> | `scan_003` | **SCU** `0xE4900000_0x100` | **OneNAND** `0x4001E000_0x600` |
> | `scan_004` | OneNAND `0x4001E000_0x64` | `0xE2300000_0x1000` |
>
> Therefore a reference to "`scan_003`" without the set is ambiguous. The
> unmapped range `0xE4900090..0xE49000BC` is visible in **both** SCU scans:
> `reg_dumps/scan_003_0xE4900000_0x100.bin` (covers `0xE4900000..0xE49000FF`)
> and `scan_all/scan_000_0xE4900000_0x2000.bin` (covers
> `0xE4900000..0xE4901FFF`). The OneNAND scan `scan_003` has nothing to do
> with this range.
>
> Separately: `0xE49020A8/AC/B0/B4`, read by `lcd_probe_board()`, are
> **not in either scan** (`scan_all/scan_000` ends at `0xE4901FFF`) and are
> **not affected** by the correction — reading them is legitimate; vendor
> pin-group code really uses them (`sub_400B1AA4` and `sub_400B1C70`:
> `MEMORY[0xE49020A8] << 29`, `MEMORY[0xE49020B0] >> 30`, etc.). The probe
> of those remains correct.

In total the array lives in the CGU block `0xE4800020 + 4*idx`, not in SCU.
The `idx` values for the 14 DBI-path resources were taken from the img0 table
`VA 0x6348C564 + 14*reg` (record `{idx, ?, mode0, ?, mode1, 1, mode2}`) and
are in `lcd.c` (`s_cgu_res`); `mode0`/`mode2` values are kept for the future
write stage.

**Hypotheses the probe is meant to resolve:**

- H1: DBI `0xE1000000` responds at all in ram-boot (page-map marks
  `0xE1000000` as the USIF block base — with a wrong interpretation reads
  return garbage, but do not hang);
- H2: the CGU array reads without side effects (the write stage starts only
  after confirmation);
- H3: the `panel` word `0x9F638` equals 0 (SMD default) or 72/74. No writer
  was found statically (see `docs/LCD.md` §7), so the value is the first real
  fact about the glass;
- H4: `pad=…` shows pin14 (LCD_RST) state: bits[6:5]=3 (pad11 function),
  bits[8:7]=3 (released) even before our init.

**Next stage (after analyzing the log):** `lcd_init()` — CGU clocks
(mode0) -> `device_init` (§5.1) -> RST pulse via `0xE4A00220` ->
ID-oracle (reg `0x09` == `0x84`) -> panel seq A -> window F -> RAMWR.
Currently `lcd_init()` returns `LCD_ERR_NOT_IMPLEMENTED` and writes nothing
to hardware; `main.c` calls only the probe.

### Stage 1 — RUN on hardware (2026-12-12), result

Run log (ram-boot, `build/open_os.bin`):

```
[BOOT] open_os ready (vbar=60000080, 100Hz tick, heap=61 MiB)
[LCD] probe start (read-only, no MMIO writes)
[LCD] stage board: begin
[LCD] board scu=108 pin=0,0,c03f0000,ffffffff pad=3c0013,0 panel=264992ba mode=f7ecd277,a955e7b2
[LCD] stage board: done
[LCD] stage clocks: begin
[LCD] cgu c100 a300 c100 c100 c100 c100 c100
[LCD] cgu c100 a300 a300 a300 a300 c100 c100
[LCD] stage clocks: done
[LCD] stage dbi: begin
[LCD] dbi ctrl=0 mode=0 tim=0 ctrl2=0
[LCD] dbi pre=0,0 len=0 st=0 fl=0 dim=0
[LCD] dbi fifo rxc=2 rxs=0 txc=3 txl=0 irq=0,0
[LCD] dbi b828 14830820 2d4920e6 460f39ac 5ed55272 779b6b38 3fe
[LCD] stage dbi: done busy=0
[LCD] probe done
```

**The screen did not light up — and could not.** This is a read-only stage:
CGU clocks are off, `device_init` is not run, seq A is not sent, `LCD_RST`
is not released, the backlight is untouched. Below is what the run still
proved.

#### Proved (H1/H2 closed positively)

1. **`0xE1000000` really is the DBI controller (H1 ✅).**
   All six B828 words matched the documented arithmetic progression in
   `docs/LCD.md` §4: `0x14830820 + n*0x18C618C6` for n=0..4
   (`14830820 2D4920E6 460F39AC 5ED55272 779B6B38`) and `+0x64 = 0x3FE`.
   A random window does not look like that — block identity is proved; the
   page-map label "USIF" was false (it was a page-map slice, not semantics).
2. **The CGU array reads without side effects (H2 ✅).**
   All 14 words `0xE4800020 + 4*idx` read back and **matched byte-for-byte
   the independent 2026-11-28 dump** (`scan_all/scan_019_0xE4800000_0x1000.bin`)
   — 14/14. The corrected address from §8 is confirmed twice (IDA + hardware).
3. **DBI is not busy**: `st=0` -> `bit31=0`, the `if not busy` gate in
   `device_init` (§5.1) will pass. `txl=0` -> TX FIFO empty, push allowed.
   `fifo rxc=2 txc=3` — FIFO registers are alive.

#### Why "all zeros" is correct

`device_init` (`sub_4017CA38`) first does
`E1000010 = 2*(reg>>1)` (clears `ctrl.bit0`) and
`E1000024 = 2*(reg>>1) | 1` (sets `timing.bit0=1`).
Before init the vendor state is indeed `ctrl=0, tim=0, ctrl2=0` — exactly
what was read. Zeros here mean "block is in reset state, our code has not
configured anything yet", not "block is dead".

#### H3 CLOSED NEGATIVELY — `0x9F638` must not be read in ram-boot

`panel=264992ba` — not 0, not 72 (`SMD`), not 74 (`BOE`). Check:

* in the `sram_256k.bin` dump the same address holds a **different** value
  `0x36498AFA`, and neighboring words differ by 1-2 bits
  (`0x9F604`: `F7ECD277` versus `F7E8D277`; `0x9F608`: `A955E7B2`
  versus `A955E5B2`);
* `0x9F638` lies **inside the agent stack**: `start_ram.S:21`
  `ldr sp, =0x0009FFF0`, the stack grows down -> `0x9F638` is 2488 bytes
  below the top; the same value `0x0009FFF0` is recorded in `AGENTS.md` §1.

So `0x9F638` on this path is live `open_psi_ram` stack data, not ROM board
configuration; it changes between runs (stack noise).
**Conclusion: `docs/LCD.md` §7/§10.1 ("read `0x9F638` in ram-boot") is
unworkable.** Panel selection must be done differently: try SMD (vendor
default) and, if there is no image, BOE; or find the board word on
standalone boot (own board init, without the agent).

#### Key fact for the next stage — `LCD_RST` is in reset

`pad=3c0013` (`0xE4A00220`) decodes per §8:

| Field | Value | Meaning |
|---|---|---|
| bits[6:5] | `0` | pin14 is **not muxed** to pad11 function (needs `3`) |
| bits[8:7] | `0` | level `0` -> **panel is held in reset** |
| bits[21:18] | `0xF` | USB-PHY mux (`dwc2.c` mask `0x003C0000`) — used by USB |

So before the write stage: set bits[6:5]=3 **and** bits[8:7]=3. Level `0`
now is not "broken", it is "nobody released it": ROM/agent did not touch the
panel.

`0xE49020A8/AC` read `0,0` — normal: those registers belong to other pin
groups (vendor `sub_400B1AA4` takes only individual bits from them).
`0xE49020B0 = 0xC03F0000`, `0xE49020B4 = 0xFFFFFFFF` — the last reads as
all-ones; it is not used for pin14 (only `+0xA8/AC/B0` are needed), so this
does not affect the probe.

#### What next (write stage, one step per run)

1. CGU clocks: write `mode0` to 14 indices (§8, table corrected).
   Check — readback == written, log before/after.
2. `device_init` (§5.1): `E1000010 &= ~1`, `E1000024 = (r&~1)|1`.
3. `LCD_RST`: `0xE4A00220` bits[6:5]=3, then bits[8:7]=0 -> pause ~50 ms ->
   bits[8:7]=3. **Release RST last**, after clocks.
4. **ID-oracle**: read reg `0x09` (§5.4) -> expect `0x84`.
   This is a ready success criterion: the vendor uses it as an ESD check.
   Until it gives `0x84`, sending seq A is pointless.
5. Only after `0x84`: seq A (SMD from Appendix B) -> window F -> RAMWR.
6. Backlight (BL_EN) — separately, not traced statically to the pin.

### Stage 2 — write stage: code ready, stepped (2026-12-12)

Based on stage-1 results (DBI block confirmed, busy=0, clocks off, `LCD_RST`
in reset), the write stage was written. It does **not enable itself**: the
step is selected by a build variable, one step per run (this log's method).

```bash
make -C dwdtoolsrc/open_os clean all check LCD_BRINGUP_STEP=N
# N=0 (default) — read-only probe only, does NOT write to the panel
# N=1 — CGU clocks (mode0) + readback
# N=2 — 1 + DBI device_init (§5.1)
# N=3 — 2 + LCD_RST release via 0xE4A00220 (§8)
# N=4 — 3 + ID-oracle: read reg 0x09, expect 0x84 (§5.4)
```

All five steps build cleanly (`-Werror`, 0 diagnostics), `make check` passes
for each; the images differ (different SHA-256).
`_stack_svc_top=0x60016da0` is within the `0x60080000` budget.

**Order rationale.** `LCD_RST` is released **last** before the ID read:
clocks must be in place, `device_init` done, otherwise the panel goes into
reset without clocks and the first ID request returns garbage.
`pad=3c0013` from stage 1 showed bits[6:5]=0 (no pad11 function) and
bits[8:7]=0 (in reset) — both fields are set in step 3, RMW only on those
fields, `bits[21:18]` (USB-PHY mux) are not touched.

#### Found and fixed while analyzing §4: busy is NOT bit31

`docs/LCD.md` §4 stated "`+0x38` bit31 = busy". Disassembly of
`sub_4017C524`/`sub_4017C404` shows otherwise:

```
ldr  r0,[r6,#56]   ; [0xE1000038]
lsls r0,r0,#30     ; b31..b2 dropped, b1->b31, b0->b30
bne  <retry>       ; retry while result != 0
```

So **busy = (STATUS & 0x3) != 0**, bit0 OR bit1. Waiting on bit31 would skip
real busy (with `STATUS=0x2` the bit31 mask gives 0) and could stick forever
if bit31 never clears. `lcd.c` uses `LCD_DBI_STATUS_BUSY_MASK = 0x3`; §4 is
fixed. The stage-1 conclusion ("`st=0` -> gate passes") remains correct:
both bits were zero.

#### Other items accounted for in code

- **TX FIFO gate**: push only when `TX_LEVEL & 0x1F < 3` (as vendor
  `sub_4017CAF4`), not "always write to the port".
- **All waits are bounded** (`LCD_SPIN_BUSY=100000`, `LCD_SPIN_RX=1000`):
  an unclocked block must not hang the CPU — per ICU history this is the
  main way to lose a run.
- **`fifo_configure`** repeats §4 (`CTRL.bit0=0`, then
  `FIFO_RX_CFG = 0x10202` / `FIFO_TX_CFG = 0x203` for size=2).
- **Preload templates** come from §5.2: read `0x00031500/0x12031302`,
  write `0x00010700/0x05020601`.
- **Delays without violating layers**: the driver does not include
  `kernel/time.h` (`docs/ARCHITECTURE.md`: drivers may include only
  `kernel/log.h`). `main.c` sets `lcd_set_delay_hook(msleep)`; without the
  hook — bounded busy-wait. This follows dependency rules and gives exact
  `msleep`.

#### Expected log lines for each step

| N | Expected lines | Continue criterion |
|---|---|---|
| 1 | `[LCD] step1 clocks: begin` / `done bad=0` | `bad=0` — all 14 written and read back |
| 2 | `[LCD] step2 device_init: done ctrl=… tim=…` | `tim` bit0 = 1 |
| 3 | `[LCD] step3 reset: begin pad=…` / `done pad=…` | `done pad` bits[6:5]=3, [8:7]=3 |
| 4 | `[LCD] step4 read_id: done val=…` | **`val=0x84`** — panel alive |

Until step 4 gives `0x84`, sending `seq A` is pointless. If `read_id`
returned `0xFFFF` — that is our timeout sentinel (not a panel reply): look at
the previous line, which names the failed substep. After `0x84` — `seq A`
(Appendix B, SMD), window F, RAMWR; backlight separately (not traced
statically to the pin).

**Risk to keep in mind:** steps 1-4 touch blocks where our code has not
worked before. If a run hangs — the last log line names the step; fall back
to the previous `N`, do not rebuild blindly.

### Stage 2 / step 1 (CGU clocks) — RUN on hardware (2026-12-12)

```
[LCD] lcd_init: bringup step=1
[LCD] step1 clocks: begin
[LCD] cgu rb mismatch reg=16 idx=32 want=11 got=211
[LCD] cgu rb mismatch reg=12 idx=41 want=10 got=210
[LCD] cgu rb mismatch reg=21 idx=42 want=10 got=210
[LCD] cgu rb mismatch reg=1f idx=43 want=10 got=210
[LCD] cgu rb mismatch reg=13 idx=40 want=10 got=210
[LCD] step1 clocks: done bad=5
[LCD] lcd_init: stopped at clocks
```

**Conclusion: step 1 actually SUCCEEDED; the "error" was our readback test.**
All 5 mismatches are exactly `want | 0x200`, nothing else:

| idx | want | got | got^want |
|---|---|---|---|
| 32 (reg 0x16) | `0x0011` | `0x0211` | `0x200` |
| 41 (reg 0x12) | `0x0010` | `0x0210` | `0x200` |
| 42 (reg 0x21) | `0x0010` | `0x0210` | `0x200` |
| 43 (reg 0x1F) | `0x0010` | `0x0210` | `0x200` |
| 40 (reg 0x13) | `0x0010` | `0x0210` | `0x200` |

#### bit9 (`0x200`) is hardware-owned and stays at 1

Three independent confirmations:

1. **The set matches.** The indices with a mismatch (32, 40, 41, 42, 43) are
   exactly those whose value **before** the write already had bit9=1
   (`0xA300` in the stage-1 probe). Where it was `0xC100` (bit9=0) — no
   mismatch. 5/5 without exception.
2. **Control case.** `idx=46` was written with `0x700`, which **already
   contains** `0x200`, and returned exactly `0x700`. So bit9 is written to 1
   normally — the problem is only writing it to 0.
3. **The vendor does the same.** The ESD helper `sub_401ECCF2` does RMW
   **only** on `0x200` and only when `(v & 0x100) && (v & 0x400)`, i.e. it
   treats the bit as a controller clock line, not as a field from the
   `mode0`/`mode2` table.

`0xA300` differs from `0xC100` in bits `[8,9,13,15]` versus `[8,14,15]` —
i.e. `0xA300` is "the same configuration + bit9". For us `clk_running` is a
**good** sign: the clock is really running.

#### Fixed in code

`lcd_clocks_enable()` no longer compares the word exactly: mask
`LCD_CGU_HW_OWNED_BITS = 0x200`, check `((got ^ want) & ~0x200) != 0`.
Separately counted and printed is `clk_running` — how many resources report
"clock running" (5 of 14 in the run; now 6 expected: 5 stuck + `idx=46` with
`0x700`). Verified against the values from this log: false `bad` = 0; real
errors (`want=0x0011 got=0x0010`, `0x0700->0x0300`, etc.) are still caught.

**It would have been worse** to keep the exact comparison: it would fail
every subsequent step-1 run with a false failure, and we would look for a
non-existent addressing problem. Conversely, the match between the set of
"stuck" indices and the set of "already set" bits is itself proof that the
array address is correct.

#### Next run

`LCD_BRINGUP_STEP=2` (step 1 + `device_init`). Expected:
`[LCD] step1 clocks: done bad=0 clk_running=6`, then
`[LCD] step2 device_init: done ctrl=… tim=…` with `tim` bit0 = 1.

### Analysis after the step-1 run: table base PROVED, order was wrong

The step-1 run gave 5 "mismatches" and `stopped at clocks`. Analysis
(2026-12-12) from disassembly, not guesses.

#### Table base is correct (suspicion removed)

Key point: `sub_401ECDD8` looks like `nullsub_93` in IDA, which suggested the
write index depends on something unknown. Disassembly:

```
401ecdd8:  4770   bx lr     ; identity: returns r0 AS IS
```

This is not "constant 0", it is a pass-through stub. So
`sub_401ECBDC` = `14*reg + 0x6348C564` — the table record is exactly for
`reg`, and `sub_401ECB8C(reg,mode)` takes `value = record[2*mode+2]` and
passes it to `sub_401ECEB8`, which writes `0xE4800000 + 4*idx + 0x20`.
**Our address and `idx` computation was correct.**

Additionally: the vendor skips slot `idx=73` (`idx>72 -> idx+1`), so the
array does not reach the USB PHY region. Our `idx` are 31..46, all below.
Code now rejects `idx > 71` (`LCD_CGU_MAX_IDX`) so we cannot accidentally
run past the array into the PHY region.

#### Real error: mode=2 pass was skipped

The vendor in `sub_4017C5C8` does:

```
sub_4017CCB8();        // mode=2 -> 0x4100 to ALL 12 resources  <- SKIPPED
v3 = sub_4017CA38();   // device_init
sub_4017BC7C(0);
```

The first version of `lcd_clocks_enable()` wrote `mode0` values
(16/17/1/0x700) immediately, skipping `mode=2`. That is, the clock was first
requested with the final divider value, without the intermediate "request
clock" step. Also the vendor validates parameters in `sub_401EC144` before
writing (`a1<0x3B`, `a2<0xB9`, `a3 in {0,2,4}` + ready check via
`sub_401EC350`) — we do not have that check.

**Fixed:** two passes — first `mode2` (0x4100) to all resources, then
`mode0`. Plus an `idx` guard.

#### Separately: what is NOT proof of hardware damage

During analysis I first concluded that the write "reset USB PHY and killed
enumeration". **That turned out to be wrong.** Check of all sessions that
day:

| start | end | duration |
|---|---|---|
| 15:48:34 | 15:48:48 | 14 s |
| 16:44:55 | 16:45:11 | 16 s |
| 17:02:30 | 17:02:41 | 11 s |
| 17:03:00 | 17:03:08 | 8 s |

The first two were read-only runs, the last two step 1. **Every session
ends with a disconnect**, including read-only: that is the normal end of
ram-boot (the payload finished, USB went away). The 8-16 s spread is within
normal, and after any run the device is absent from the bus — as it always
was. The "we broke USB" conclusion was hasty and is withdrawn.

Nevertheless, writes to `0xE480009C..0xD8` touch the USB PHY/pinmux block
per `docs/BOOTROM_RE_NOTES.md:401`, and the `open_psi` agent **deliberately
forbids** writes to `0xE4800000..0xE4900000` (`ofls4.c:1675`,
`mmio_write_protected`). We bypassed that ban because we write from the OS
image itself, not through an agent MMIO command. Remember this: **the zone
is marked forbidden for a reason.**

#### EBUSY in the reader log

`[!] device present but interface busy (EBUSY)` is a known reader artifact
(described in its header: do not call `set_configuration()` in a retry
loop). It is **not** a sign of failure; in those minutes `dmesg` showed that
`058b:0041` was already absent from the bus.

### Control run after power-cycle (2026-12-12): hardware alive, baseline reproduced

Read-only run (`LCD_BRINGUP_STEP=0`) after a power cycle:

```
[BOOT] open_os ready (vbar=60000080, 100Hz tick, heap=61 MiB)
[LCD] board scu=108 pin=0,0,c03f0000,ffffffff pad=3c0013,0 panel=264b8aba mode=f7e8d2b7,a955e7b2
[LCD] cgu c100 a300 c100 c100 c100 c100 c100
[LCD] cgu c100 a300 a300 a300 a300 c100 c100
[LCD] dbi ... st=0 ... busy=0
[LCD] probe done
```

Three conclusions, each important.

**1. Hardware was not damaged.** USB returned after power-cycle and the image
ran the whole experiment to the end. So the step-1 write damaged nothing
permanent — the earlier "broke USB PHY" diagnosis is confirmed wrong.
Writes went only to runtime registers; ROM sets them again.

**2. The CGU baseline reproduces byte-for-byte.**
Before and after power-cycle — identical:

```
0xC100 0xA300 0xC100 0xC100 0xC100 0xC100 0xC100
0xC100 0xA300 0xA300 0xA300 0xA300 0xC100 0xC100
```

This is the stable state ROM+agent set on every boot, and the same state is
seen in the 2026-11-28 `scan_019` dump. Our write changed it (readback gave
`0x11`/`0x10`/`0x700`), so **the write really lands**, and the baseline is
known and comparable between runs.

**3. No overlap with ROM pinmux (alarm cleared).** Our addresses are
`0xE480009C..0xE48000D8`, while ROM pinmux/pinmux registers are
`0x64..0x88`, `0xDC`, `0xE0`, `0xEC`, `0xF0`, `0x138`. Ours lie between
`0x88` and `0xDC`; we did not touch `+0x144` (PHY ready, slot `idx=73`,
which the code skips). The agent's ban on `0xE4800000..0xE4900000` remains a
general rule, but our specific addresses do not overlap pinmux.

#### `0x9F638` — closed for good, now with a third value

| source | value |
|---|---|
| run 1 | `0x264992BA` |
| run 2 | `0x36498AFA` |
| run 3 | `0x264B8ABA` |
| `sram_256k.bin` dump | `0x36498AFA` |

Three runs — three different values. Board configuration would be stable,
so this is not it: `0x9F638` lies inside the agent stack (`start_ram.S:21`,
`ldr sp,=0x0009FFF0`). Panel selection via this word on ram-boot is
impossible — only the SMD default or BOE manually.

#### Next step

Step 1 rewritten (two passes `mode2` -> `mode0`, guard `idx>71`).
`LCD_BRINGUP_STEP=1` should now give `bad=0` and fill `clk_running`.
Baseline for comparison — the three `cgu` lines above.

### Step 1 — PASSED on hardware (2026-12-12, after rewrite)

```
[LCD] lcd_init: bringup step=1
[LCD] step1 clocks: begin
[LCD] step1 clocks: done bad=0 clk_running=5
[LCD] lcd_init: stopped after step 1
[LCD] panel bring-up step complete
```

**`bad=0`** — all 14 `mode0` values landed and read back (accounting for
hardware bit9). The two-pass order `mode2 -> mode0` fixed what failed in the
first version.

#### `clk_running=5` instead of predicted 6 — analyzed, not an error

The model "bit9 stays at 1" was simplified. In reality:

* pass `mode2 = 0x4100` **does not contain** bit9 (its bits are `[8,14]`),
  so it **clears** bit9 on all resources;
* afterwards bit9 remains only where hardware holds it (5 resources: idx 32,
  40, 41, 42, 43 — the same ones that had `0xA300` before the write);
* on `idx=46` (`mode0=0x700`, which itself contains `0x200`) bit9 was cleared
  by the mode2 pass — otherwise the counter would give 6.

Bottom line: `bit9` is not "sticky in 1", it is the state of a clock line
controlled by both the controller and our `mode2` pass. For step 1 this is
not an error (`bad=0`), but it matters for step 2.

#### Why `gate46` and per-index log were added

`docs/LCD.md` §8 names `reg 0x2C` -> `idx 46` -> `0xE48000D8` bit `0x200` =
**DBI clock gate**, i.e. clocking of the DBI block itself. If bit9 on
`idx=46` is cleared after our passes, DBI may be unclocked, and step 2
(`device_init`) will fail or hang.

The aggregate counter `clk_running=5` **does not distinguish** two cases:

* case A — 5 "stuck" resources work, while the DBI gate (`idx46`) is
  cleared -> step 2 is dangerous;
* case B — `idx46` is in the counter and one of the "stuck" ones cleared —
  all is fine.

So added: `gate46=%x` in the summary line and per-index
`[LCD] cgu idx=… b9=…` (under `DEBUG=1`). One run with `DEBUG=1` closes the
question. Build: `LCD_BRINGUP_STEP=1 DEBUG=1`, sha256 `5d3c9aa1…`.

#### What counts as success for step 2

`gate46` should show `0x700 | 0x200` (or `0x700` itself if the controller
does not raise bit9), and `step2 device_init: done` — `tim` with bit 0 = 1.
If the run hangs at `step2 device_init: begin` — DBI is unclocked and we must
return to the clock order (§8 has a variant "only final mode0 first", and
also the full `CCB8(mode2)+CBE0` with `sub_401EC350` check).

### Step 2 — `tim=0` failure, cause found: wrong ORDER of mode0/device_init

```
[LCD] step1 clocks: done bad=0 clk_running=5 gate46=700
[LCD] step2 device_init: begin
[LCD] step2 device_init: done ctrl=0 tim=0
[LCD] lcd_init: stopped at device_init
```

`TIMING` was written to 1 and read as 0 — the store was not accepted. But
the log closed three questions and narrowed the cause to one.

#### What was confirmed (useful)

1. **The CGU write lands.** Per-index log: `want=11 got=11`,
   `want=10 got=210`, `want=700 got=700` — values really change, `bad=0`.
   The array at `0xE4800020+4*idx` is written correctly.
2. **The DBI clock gate is enabled:** `gate46=700`, `b9=1` on `idx=46`.
   The "DBI unclocked" variant from the previous analysis is **excluded**.
3. **The DBI block is alive:** all registers read meaningfully, `b828`
   matches the formula, `st=0`.

So the cause is neither a dead block nor missing clocks.

#### Cause: mode0 was written BEFORE device_init

Disassembly of `sub_4017CA38` (`0x4017CA54`.., Thumb, base literal
`0xE1000000` checked at `0x4017CABC`):

```
ldr  r1,[r0,#16] ; CTRL      lsrs/lsls -> clear bit0 ; str
ldr  r1,[r0,#36] ; TIMING    lsrs/lsls -> clear bit0 ; orr #1 ; str
bl   sub_4017CBE0            ; mode=0 pass  <- INSIDE device_init
```

Vendor order:

```
CCB8  (mode=2, 0x4100)        <- separate call BEFORE device_init
CA38  device_init:
        CTRL.bit0 = 0
        TIMING    = (TIMING & ~1) | 1
        CBE0 (mode=0, 16/17/1/0x700)   <- already AFTER TIMING
```

Our previous order was `mode2 -> mode0` (step 1), then `CTRL/TIMING`
(step 2). That is, `TIMING` was programmed while clocks were already in the
final `mode0` state, whereas the vendor writes it in the `mode2` state.
This is the only difference — and it explains why the store did not land.

#### Fixed

The split was rearranged so step 2 itself reproduces the full vendor order:

| step | what it does |
|---|---|
| 1 | `mode2` (0x4100) to all 14; readback checks **mode2** |
| 2 | `CTRL.bit0=0` -> `TIMING.bit0=1` -> **`mode0`** (CBE0) -> readback `TIMING` + `gate46` |

Build `LCD_BRINGUP_STEP=2 DEBUG=1`, sha256 `6ecfb2a1…`.

#### Success criterion for step 2

`step2 device_init: done ctrl=… tim=…` with **`tim` bit0 = 1**.

If it is `tim=0` again — the order hypothesis is wrong, and the next
candidate (per §10.2): the block does not accept a write to `+0x24` at all
until an additional access (e.g. `MODE +0x20` or `CTRL2`), or the full path
`CCB8(mode2)+CBE0` with `sub_401EC350` readiness check is needed. Then a
separate probe makes sense: write a clearly different value (`0xFFFF`) to
`TIMING` and see if readback changes at all — this separates "write not
accepted" from "accepted but clears bit0".

### Step 2, second attempt — order hypothesis REFUTED (2026-12-12)

```
[LCD] step1 clocks: done bad=0 clk_running=1 gate46=4100
[LCD] step2 device_init: done ctrl=0 tim=0 gate46=700
[LCD] lcd_init: stopped at device_init
```

**Prediction:** if `mode0` runs after `TIMING`, then `tim` becomes 1.
**Fact:** `mode0` did arrive after `TIMING` (`gate46` changed `4100 -> 700`),
and `tim` is still `0`.

So the order `mode2 -> CTRL/TIMING -> mode0` is **not** the cause. The
hypothesis is honestly refuted, not "explained after the fact".

Also confirmed once more: CGU write works (`bad=0`, `gate46=700`), `mode2`
also landed (`want=4100 got=4100`, except `idx43` with hardware bit9).

#### Flaw in my success criterion

Before writing `TIMING` it read `0`; after writing `1` it reads `0`. This
observation **does not distinguish** two defects:

* **(A)** the block does not accept a write to `+0x24` (needs clock/enable);
* **(B)** the register always reads 0 (write-only, or read not implemented) —
  then `TIMING` was a bad criterion from the start.

Two runs in a row I measured success with a bad instrument. Before changing
code further, a **separating probe** is needed.

#### Diagnostic step 9 added

`LCD_BRINGUP_STEP=9` -> `lcd_probe_timing_writable()`:

1. reads `+0x00..+0x0C` — these registers were **never** captured (possible
   CLC/enable analogous to `USIF0_CLC` `0xE0400000`, `AGENTS.md` §2, where
   bit2 = module clock enable);
2. writes a distinct `0x3F` to `TIMING` and reads it back;
3. control experiment on `CTRL`: `|1` and readback (`CTRL` is known-writable —
   `device_init` uses it);
4. restores the previous `TIMING` value.

Interpretation:

| readback after writing `0x3F` | conclusion |
|---|---|
| `0x3F` | write works, bit0 not observable -> **(B)**, change criterion, prove state only via ID-oracle |
| `0` | write not accepted -> **(A)**, look for enable/CLC |

Step 9 is destructive to the DBI configuration (writes `0x3F`), so it is
available only on explicit request and is not part of the normal chain 0..4.

Build: `LCD_BRINGUP_STEP=9`, sha256 `0ada34d8…`, `-Werror` clean, `make check`
passes; default (`step=0`) remains safe.

### Step 9, first run — two bugs in the diagnostic itself (2026-12-12)

```
[LCD] lcd_init: bringup step=9
[LCD] diag: +%02x = 0        <- offset not printed
[LCD] diag: +%02x = c
[LCD] diag: TIMING before = 0
[LCD] diag: TIMING wrote 3f read 0
[LCD] diag: CTRL 0 -> wrote|1 -> 0
[LCD] diag: TIMING store NOT accepted (readback 0)
```

The conclusion "TIMING store NOT accepted" is **invalid**: the probe had two
bugs.

#### Bug 1: the probe ran WITHOUT clocks enabled

`#if LCD_BRINGUP_STEP == 9` called `lcd_probe_timing_writable()` directly,
bypassing `lcd_clocks_enable()`. That is, DBI could be unclocked, and an
unclocked block rejects **any** write — the failure proves nothing. Fixed:
step 9 enables clocks first (like the normal path), and only then tries the
write.

#### Bug 2: `%02x` is not supported by klogf

`klogf` understands only `%s %d %i %u %x %X %c %%` — **without field width**
(see `src/kernel/log.c`). So `"[LCD] diag: +%02x = %x"` printed `+%02x`
literally, and register offsets were not visible in the log. Fixed to
`"[LCD] diag: low%u = %x"`.

#### What is still valid from that run

* **Low registers `+0x00..+0x0C` returned exactly their own offset**:
  `0->0`, `4->4`, `8->8`, `c->c` (despite the `%02x` failure, values `0,4,8,c`
  are visible). This is the signature of an unmapped window / default slave,
  not registers. **The "CLC in `+0x00..+0x0C`" hypothesis is rejected** — no
  registers there.
* **DBI reads work even without our clocks**: `probe` (b828, fifo, `st=0`)
  matched documentation even before `clocks_enable`. So ROM/agent already
  brought up read access; CGU configuration is needed for writes.

#### Probe rewritten into a write-scan

Checking one register cannot distinguish "TIMING is special" from "the whole
block is not writable". Now step 9 writes `0x3F` to seven registers that the
vendor definitely writes and reads back (`CTRL 0x10`, `MODE 0x20`,
`TIMING 0x24`, `CTRL2 0x28`, `LEN 0x34`, `FLAGS 0x78`, `STATUS2 0xB8`), and
prints `before/after` for each plus the total `writable=N of 7`.

Build: `LCD_BRINGUP_STEP=9`, sha256 `d0adbed7…`, `-Werror` clean.

#### What the next run will tell

| `writable=` | conclusion |
|---|---|
| `0 of 7` | block accepts no writes at all -> look for enable (not in `+0x00..+0x0C`) |
| `1..6 of 7` | some registers are writable -> build the protocol on writable ones |
| `7 of 7`, and `TIMING` in the list | write works, the `tim` criterion was bad -> go to ID-oracle |

The `tim` criterion is no longer used as the only one: if `writable` shows
that `TIMING` is writable, step 2 gets the "done" status based on the write,
not on readback.


---

## LCD bring-up: solving `writable=0 of 7` and the full driver (2026-12-12)

### Why `step=9` gave `writable=0 of 7` and hid `+0x00..+0x0C`

1. **The `klogf` formatter bug hid `+0x00..+0x0C`:** the old `step=9`
   printed `+[%]02x`, but `klogf` (`src/kernel/log.c`) does not support
   `%02x` width — this printed the offset `off` (`0, 4, 8, c`) instead of
   MMIO values. The real dump `docs/mmio_page_map.md` for `0xE1000000` shows:
   `+0x00 = 0x00000003` (`DISR=1, DISS=1, RMC=0`), `+0x08 = 0xF7034301`
   (Infineon CLC + Module ID).
2. **Vendor DBI CLC enable found (`0x405A45FC`):** in `code_image0_full.bin`
   `sub_40085284()` registers `0x405A45FC(rmc, disr)` as callback `6`
   (`0x637A45FD`), called from `sub_4015C374` -> `sub_400850C4(0, 0)` ->
   `sub_4016D154(0, 1, 0)` -> `sub_400A6E88`. It writes `RMC=1` (`0x100`) and
   `DISR=0` to `0xE1000000`; while `DISS` is not set, resource 12
   (`sub_4020A798`) sets `SCU+0x10B4 |= 0x40`.
3. **Two more bugs in the previous `lcd.c` found:**
   - In `lcd_fifo_configure()` the `dir=0` and `dir=1` directions were
     inverted relative to `sub_4017C524` (`0` = TX `+0xA0`, `1` = RX `+0x90`),
     and `lcd_read_id()` did not set `CTRL.bit0=1` and `MODE=2` in the
     command phase.
   - `reg 0x09 == 0x84` (`sub_4015CAC4` -> `sub_4015F134`) is an ESD check
     **after** `seq A` (`SLPOUT` + `MADCTL` + `DISPON`), reading the second
     response byte.

### Implemented in `src/drivers/lcd/{lcd.c,lcd.h}` and `kernel/main.c`

- `lcd_dbi_clc_enable()`: unlock `0xE1000000` (`RMC=1, DISR=0`, wait for
  `DISS==0` with fallback `0xE49010B4 |= 0x40`), plus logging of
  `+0x00/+0x08` in `lcd_probe_dbi()`.
- Fixed `lcd_fifo_configure(0=TX / 1=RX)` + `lcd_tx_begin()` / `lcd_xfer_end()` +
  `lcd_read_reg_seq()` + pre/post-init diagnostics (`0x04`, `0xD3`, `0x09`).
- Full `seq A` tables (`SMD` 101 entries, `BOE` 170 entries, compared bitwise
  with `code_image0_full.bin` `0x6348BDF0` / `0x6348B4F4`) + `lcd_init_panel()`
  (SMD selected by default; `LCD_PANEL_BOE=1` for `BOE`).
- Graphics PIO pipeline (`seq F`: `CASET 0x2A`, `PASET 0x2B`, `RAMWR 0x2C`,
  RGB565 MSB-first): `lcd_write_cmd/data8/reg`, `lcd_set_window`,
  `lcd_fill_rect`, `lcd_fill`, `lcd_blit_rgb565`, `lcd_draw_test_pattern`,
  `lcd_display_on`, `lcd_sleep`, and SDRAM framebuffer binding via
  `kmalloc_aligned(LCD_FRAMEBUFFER_BYTES, 32)` -> `lcd_attach_framebuffer()`
  in `main.c`.
- `LCD_BRINGUP_STEP ?= 6` by default (full startup up to the test pattern on
  screen); steps `1..5` and diagnostic `9` (with fixed `%x`) still build.

### What remains to verify on hardware

1. Build and run:
   ```bash
   make -C dwdtoolsrc/CatFishOS clean all check
   python3 dwdtoolsrc/CatFishOS/host/usb_log_reader.py
   sudo ./openifwd ram-boot -p usb -i dwdtoolsrc/CatFishOS/build/CatFishOS.bin --addr 0x60000000 --entry 0x60000000
   ```
2. Confirm from the log: `dbi clc: before=3 after=100`,
   `step2 device_init: done ... tim=1`, `reg04/regD3/reg09`,
   `step5 seq A: done`, `ESD check OK (84)`,
   `step6 draw test pattern: done`.
3. **Backlight `LCD_BL_EN` and `PCL 0x2C` pulse (`2026-12-12`, hardware-verified):**
   - On hardware (run `step=6`) `DBI CLC` (`after=100`), `CTRL2.bit1=1`
     (`ctrl2=2`), and the `CTRL.bit0 -> LEN` order fully eliminated the
     `rx timeout`; with no backlight a vertical stripe of the pattern was
     barely visible on the glass, but reading `reg04/D3/09` still returned
     `0,0,0,0`.
   - From `CODE` (`sub_40118220`, `sub_40052938`, `sub_400529D4`,
     `0x6348C564` slot `0x84`, `0x6349E494`) direct control of `LCD_BL_EN`
     was found: `PCL 0x84` = `0xE4800118` (`0x4500` LOW / `0x4700` HIGH,
     1-wire pulse-dimming: `7` pulses for 100%). After adding it to
     `lcd_set_backlight()` the panel lit up and correctly displayed color
     bars, a gradient, and a checkerboard (`SMD` by default).
   - **Battery detection and backlight protection (`PCL 0x90`, hardware-verified 2026-12-12):**
     without a battery, enabling the backlight boost causes a supply sag
     and SoC reboot (`Errno 5`). Measurement of `PCL 0x90` (`0xE4800148`):
     with battery `bat_pcl=2001` (`bit9=0`), without battery `bat_pcl=2201`
     (`bit9=1`, matching `CODE` `BMBATDRV_PCL`
     `sub_40119458`/`sub_40118F40`). Added guard `lcd_battery_present()`:
     when `bit9=1`, `lcd_set_backlight()` fails (`LCD_ERR_NO_BATTERY`),
     keeping `PCL 0x84` at `0x4500`.
   - **On-screen console (`fbcon`) and rename to `CatFishOS`:** added an
     8x8 ASCII `fbcon` console (`30x40`) bound to the `log.c` ring; the
     detailed bring-up log is hidden under `DEBUG=1`. Remaining: analyze DBI
     RX if needed (`reg04/D3/09` reads zeros).
4. **Keypad driver `kpd` (`0xE4200000`, `2026-12-12`, verified against `CODE` `key.c`):**
   - Added `src/drivers/kpd/kpd.{c,h}`: ID check `0x00004600`, clocks
     `SCU+0x10C0[14:13]=0` (`13 MHz`), PCL pinmux `0x42/0x43/0x48/0x4C`
     (`0xE4800020/24/38/3C`), timings `+0x10`, active-LOW `2x2` matrix
     (`HOME`, `POWER`, `VOL_UP`, `VOL_DN`), and ICU `71` handler with
     fallback polling in `kmain`.
   - **Kernel and build fixes (`2026-12-13`):**
     - `src/kernel/irq.h`: fixed `irq_save()` — the original `CPSR` and
       masked value were separated into different registers (previously
       `irq_restore()` returned the already-masked `CPSR` after the first
       `klog_info()`/`kmalloc()` and disabled IRQs).
     - `src/kernel/main.c`: removed the infinite USB-host wait at startup
       (`usb_log_init()` and configuration wait are time-bounded;
       reconnection runs from the main loop).
     - `Makefile` (`build/config.stamp`), `host/usb_log_reader.py`
       (interface filter `0xFF` / EP `0x81` and `iProduct`),
       `src/drivers/lcd/fbcon.c` (`\t` wrapping at line edge).
   - **`kpd` hardware run (`2026-12-13`):** after the `irq_save()` fix,
     physical button presses still produce no events/logs (`[KPD]` does not
     appear); cause analysis deferred.
5. **Moving the `CatFishOS` kernel from a poll loop to event-driven IPC (`2026-12-14`, `docs/IPC.md`):**
   - Added `src/kernel/ipc.{c,h}`: static ports
     (`IPC_PORT_KERNEL..IPC_PORT_INPUT`) + dynamic `8..23`, 32-byte
     `struct ipc_msg`, `ipc_send_from_isr()`, synchronous RPC
     `ipc_call()`/`ipc_reply()` with active-port bitmask `s_dispatching_mask`
     (re-entry and `A->B->A` cycle protection), round-robin ready-port
     selection, software timers `ipc_timer_add()` on top of the 100 Hz
     CAPCOM tick, and the `ipc_run()` dispatcher with `cpu_wfi()`.
   - The `for (;;)` poll loop was completely removed from `kmain`: `kpd`
     moved to port `kpd_svc` (`IPC_MSG_IRQ_EVENT` from ISR with safe storm
     branch — 50 ms fallback timer cancelled only on clean `MIS == 0` and
     re-armed during storm — and publication of `IPC_MSG_KEY_DOWN`/`UP` to
     `IPC_PORT_INPUT`; dead `kpd_poll()` removed), `log_has_pending()` does
     not hold the CPU when USB is not configured, and USB retry/heartbeat
     became IPC timers.
   - **Hardware run (`2026-12-14`):** startup reached a working screen and
     `ipc_run()`: `[BOOT] CatFishOS ready (vbar=60000080, 100Hz tick, ipc=on, heap=61 MiB)`,
     `[LCD] pwr bat_pcl=2001 pmu200=4 pmu208=4`, `[LCD] ready (SMD, bl=100%)`,
     `[FBCON] 30x40 console active`,
     `[KPD] probe id=4600 scu10c0=81e11492->81e11492 ctrl=64a0->2a1 pcl=2201,2201,10,1010 post=ffffffff,ffffffff mask=0`.
     The screen lights up and there are no hangs; analysis of missing key
     press events remains deferred.
6. **Switching exception vectors from VBAR to ITCM `0xFFFF0000` (`2026-12-14`):**
   - `icu_install_vector()` (`src/drivers/icu/icu.c`) no longer writes
     `CP15 c12` (`VBAR`): relying on ITCM `0xFFFF0000`, already enabled by
     the `open_psi` agent, it copies the 64-byte `vector_table` to
     `0xFFFF0000..0xFFFF003C`, drains the write buffer, invalidates I-cache,
     and sets `SCTLR.V=1` as in stock `CODE`/`PSI`. The boot log prints
     `vec=ffff0000`.
   - **Hardware run (`2026-12-14`):** works — boot, CAPCOM 100 Hz IRQ
     (`msleep()` during LCD init), `fbcon`, and `ipc_run()` run normally
     through ITCM `0xFFFF0000` vectors.
7. **Moving `icu_dispatcher` to ITCM and the `.itcm` section (`2026-12-14`):**
   - `linker.ld` switched to `MEMORY` (`SDRAM` + `ITCM 4K @ 0xFFFF0000`): the
     `.itcm` section (`KEEP(*(.vectors)) KEEP(*(.itcm.irq)) *(.itcm.text*)`)
     links at VMA `0xFFFF0000` with LMA in SDRAM (`LOADADDR(.itcm)`), with a
     conservative 4 KiB `ASSERT` and `.bss` boundary check.
   - `icu_dispatch.S` moved to `.section .itcm.irq, "ax"` with `.ltorg`:
     `vector_table` (`0xFFFF0000..0xFFFF003C`) and `icu_dispatcher`
     (`0xFFFF0040..0xFFFF0144`, `324` bytes total) are copied entirely to
     ITCM by `icu_install_vector()` without writing `CP15 c9,c2,0` (the
     semantics of `c9,c2,0` — `BOOTROM.md:121` versus `open_psi board.c:91` —
     were not studied separately). IRQ entry/dispatch/EOI run from ITCM
     without accessing SDRAM until the registered C handler is called.
   - **Hardware run (`2026-12-14`):** works — `[BOOT] CatFishOS ready (vec=ffff0000, 100Hz tick, ipc=on, heap=61 MiB)`,
     `[LCD] ready (SMD, bl=100%)`, `[FBCON] 30x40 console active`,
     `[KPD] probe id=4600`.
8. **KPD no-events fix (`2026-12-14`, cross-verified by an independent subagent review, two rounds):** root cause is missing scan clocks. Stock `sub_4008F3C8`/`sub_4008F214(1)` enables CGU consumers 48/49 around every KPD register access (lowisr wrappers included); CatFishOS enabled nothing, so scan registers stayed static (`0xFFFFFFFF`) and both IRQ and fallback-poll paths were silent. Fix in `kpd.c`: `kpd_clocks_on()` (RMW `SCU+0x10B8[21:19]=3,[18:16]=0`; `SCU+0x10C0[14:13]=0` unconditional) at init, IRQ-handler entry, scan entry, and `kpd_pressed_mask()`; init reordered to stock (clocks -> IMSC=0 -> CTRL -> ICR -> PCL); fallback 50 ms timer no longer cancelled on first clean IRQ; `main.c` logs ICU prio/mask readbacks for src 71. Ruled out: PCL values, CTRL fields, ICU mask-word mechanism, matrix map. The last gate bit is in stock image1 clock machinery, not traced in image0; decisive test is section 5 of root `docs/KEYPAD.md` (now in English per AGENTS §7.12). Hardware retest pending. Update (independent review): `kpd_clocks_on()` also sets `SCU+0x10B4` bit 24 (32768 Hz gate, stock setter `sub_40209C44`); frequency-field writes alone are not an enable. Consumer-48 -> bit-24 mapping is not statically proven; the hardware test decides. Second hardware run: all SCU/PCL writes stick, poll fires (240x), still `mis=0 raw=ffffffff irq=0`; module-CLC writes to `KPD+0x00` tested and removed (scan unchanged). Added discriminators E0 (read-only +0x00/+0x04, SCU+0x10A0/10C8 log), E1 (SW-trigger MIS test), E2 (mode2 `0x4100` first-touch before mode0 on PCL pins); hardware retest pending. Third/fourth iterations via the USB shell `wr`/`rd` (no rebuilds): E1 positive (`swtrig mis=0->1`, MIS latch alive); clock-id 6 alone dead; clock-id 5 full (gates+mux) dead; CTRL stock-aligned (`0x6601`) dead; PCL mode1 dead; bit9 write does not stick on idx6/7. Remaining untested: PCL mode2 as resting state, CGU idx8 words, sustained `SCU+0x10B8` (1,2) pattern (needs driver change), full image1/SLB trace. Full exclusion list: root `docs/KEYPAD.md` section 5.
9. **USB EP2 Bulk-OUT + interactive IPC shell (`2026-12-14`, root `docs/USB.md`):** added DWC2 `EP2 Bulk-OUT (0x02)` alongside `EP1 Bulk-IN (0x81)` (`dwc2.c`, reusing the `open_psi` B1 safe endpoint disable/arm flow), `IPC_PORT_SHELL (5)` / `IPC_MSG_USB_RX (7)`, `src/kernel/shell.{c,h}` (`help`, `info`, `ipc`, `icu`, `kpd`, `rd`, `wr`, `lcd`, `fb`), `ICU_SRC_USB = 9U` (per stock `CODE`/`PSI`), and `-i`/`--shell` interactive mode in `host/usb_log_reader.py`. Build/check (`-Werror`, zero forbidden instructions) and host ASan/UBSan parser tests pass; live hardware interactive run pending (`-i` + `ram-boot`).
10. **GPIO I2C + capacitive touchscreen (`2026-12-15`, root `docs/TOUCH.md`):** added `src/drivers/i2c/i2c.{c,h}` (TSP bus on PCL 4/5 `0xE4800030/34`, PMU bus on PCL 8/44 `0xE4800040/D0`, 9-clock recovery), `src/drivers/tsp/tsp.{c,h}` (`VTOUCH_2.9V` via PMU `0x25` regs `0x0B/0x0D`, touch slave `0x20` packet parser `0x0080`/`0x0003`, `EINT id=9` `PCL 0xA2` / `SCU+0x2100/210C` bit 5 `0x20` / `ICU_SRC_EINT9 = 30U`, `IPC_MSG_TOUCH_DOWN/MOVE/UP` -> `IPC_PORT_INPUT`), and `i2c`/`tsp` shell diagnostics (`i2c scan`, `i2c rd/wr`, `tsp`, `tsp pwr`, `tsp read`). **Hardware run 1 (`2026-12-15`):** `i2c scan pmu` found `0x25`; after `tsp pwr 1`, live touches streamed (`DOWN x=198 y=157 st=902` .. `UP x=162 y=208 st=9`, `raw: 9 0 0 0 a2 0 d0 0 0 8`, `smp=1125 err=0`). **Hardware run 2 (`2026-12-15`):** automatic boot power-on confirmed (`[TSP] ready at I2C 0x20 fw=9 int_pcl=205`, live `DOWN`/`UP` without `tsp pwr 1`). **Hardware run 3 (`2026-12-15`):** `irq=0` persisted even with `0xE4900500` programmed at shift 18; exact `__scatter_decompress1` (`rep + 2`) of `0x6006B750` proved `sub_40206F6C(9)` searches by `entry.id == 9` and selects **array index 5** (`0x6006B7A0`: `id=9, mask=0x00000020 bit 5, shift=10, flags=1, icu=30`), whereas index 9 (`0x6006B7E0`) is unrelated `id=20 / flags=0 / icu=35`. Updated `icu.h` (`ICU_SRC_EINT9 = 30U`), `tsp.c` (bit 5, shift 10, `0xE4900500` bits `[11:10] = 2`), `shell.c` (`icu30`), and removed the polling fallback timer completely (pure IRQ-driven IPC). **Hardware run 4 (`2026-12-15`):** pure IRQ-driven touch confirmed on device without any fallback timer (`[TSP] ready at I2C 0x20 fw=9 int_pcl=205`, `[TSP] DOWN x=122 y=203 st=902 irq=1` .. `[TSP] UP x=68 y=188 st=9 irq=52`).
11. **MMU + L1 D-Cache + Branch Prediction (`2026-12-15`, root `docs/MMU.md`):** added `src/kernel/mmu.{c,h}` (1:1 ARMv5 L1 section table `s_l1_table[4096]` + section-0 L2 coarse table `s_l2_mb0[256]`: unmapped `0x00000000..0x0007FFFF` NULL guard, uncached SYSRAM `0x00080000..0x000BFFFF`, Write-Back `0xC1E` SDRAM `0x60000000..0x63DFFFFF`, uncached `0xC12` `0x63E00000` DMA aperture, MMIO `0xE0000000..0xE8FFFFFF`, ITCM `0xFFF00000`; `TTBCR=0`, `DACR=1`, `ACTLR|=7`, `SCTLR.M|C|Z|I` with `XP=0`), added 32-byte ARMv6 `dcache_{clean,inval,flush}_range()` in `src/platform/mmio.h`, aligned and guarded DWC2/log DMA buffers (`ep0_setup_buf`, `ep0_data_buf`, `s_rx_dma_buf`, `s_dma_buf`), wired `mmu_init()` after `icu_init()` in `main.c`, and added the `mmu` shell command. **Hardware run (`2026-12-15`):** confirmed on device — `[BOOT] CatFishOS ready (vec=ffff0000, mmu=1, dc=1, 100Hz tick, ...)`, LCD/fbcon, USB shell, and pure-IRQ touchscreen (`irq=1..36`) run cleanly with Write-Back cache active.
12. **Coalescing `kfree` heap & uncached DMA pool (`2026-12-15`, root `docs/MM.md`):** replaced the bump allocator in `src/kernel/mm.{c,h}` with a first-fit O(1)-coalescing physical block allocator supporting arbitrary alignments (`kmalloc`, `kmalloc_aligned`, `kzalloc_aligned`, `krealloc`, `kfree`) across both the 61 MiB cached SDRAM heap and the 1 MiB uncached `0x63E00000` DMA aperture (`kmalloc_dma`/`kzalloc_dma`/`kfree_dma`), guarded `irq.h` with `CATFISHOS_HOST_TEST` stubs, kept `kfree*`/`krealloc` in `linker.ld`, and surfaced `allocs`/`dma_free` in shell `info`. Verified via host ASan/UBSan (`test_mm`) and ARMv6KZ `DEBUG=1`/`0` `-Werror` + `check`; hardware re-run pending.
13. **Preemptive threads & priority scheduler (`2026-12-15`, root `docs/THREADS.md`):** added `src/kernel/thread.{c,h}` and `src/arch/arm1176/ctx_switch.S`, extended `.Licu_preempt` in `src/drivers/icu/icu_dispatch.S` (total `.itcm = 428 B`) using a unified 64-byte `[CPSR, r0..r12, lr, pc]` SVC32 stack frame, connected 100 Hz quantum expiry/timer wakeup in `time.c`, added blocking wait/wakeup for worker `ipc_recv()`/`ipc_enqueue()` and `msleep()`/`thread_sleep_ms()`, initialized `"main"` + `"idle"` threads in `main.c`, and added `ps` / `ps test` shell commands in `shell.c`. Verified via host ASan/UBSan (`test_thread`) and ARMv6KZ `DEBUG=1`/`0` `-Werror` + `check`; hardware verification pending.
14. **LCD GRA hardware DMA (`2026-12-15`, root `docs/LCD.md` §12):** implemented `lcd_dma_blit_rgb565()` (`0xE1000000` GRA bridge `CTRL2.bit7`, `dcache_clean_range()`, crossbar `sub_4017C05C(56, 32)`, `0x14`/`0x17`/`0x13` GRA command words on `+0x8000`, `+0xC0 bit 9` completion poll, `B828` restore, and automatic PIO fallback on bounded timeout), wired `lcd_blit_rgb565()` + `lcd_draw_test_pattern()` (`s_framebuffer` -> `lcd_present()`), added `ICU_SRC_DCC_ERR/CMD/FRM = 93/98/99` in `icu.h`, and added `lcd dma [0|1|swap0|swap1|test]` to `shell.c`. Build (`DEBUG=1`/`0` `-Werror` + `check`) passes; hardware verification (`lcd dma test`) pending.
15. **KPD `CODE` audit, `SCU+0x10B0/10C4` init, and `kpd gpio` probe (`2026-12-15`, root `docs/KEYPAD.md`):** full `SCU`/`PMU`/`SLB`/schematic audit showed `sub_40132FDC` sets `SCU+0x10C4` bits `5 | 17 | 24` (`scan_000` has `0x01000000`, missing bits `5` and `17`) and clears `SCU+0x10B0` bit 19; also removed the spurious `0x4100` pull-down pre-touch in `kpd_init()` (which caused `PCL[0/1]` readback to drop `0x2201 -> 0x2001`), expanded `shell` `kpd` telemetry (`+0x00/04/80`, `PCL`, `SCU 10b0/10c4`), and added transient `kpd gpio` matrix diagnostic (`kpd_diag_gpio_scan()`) to verify electrical key presses on `PCL[0/1/6/7]` independently of `0xE4200000`. Build/check passes; hardware verification pending.
16. **First hardware run of Steps 12–15 (`2026-12-15`) + fixes for USB wedge and LCD GRA 2:1 squash:**
   - **Observed on device:** boot log truncated at 64 B (`[BOOT] CatFishOS ready (vec=ffff0000, mmu=1, dc=1, 100Hz tick, i`), `EP2 OUT` timed out (`Errno 110` on `help`), and on-screen `fbcon` showed `[LCD] ready`, `[KPD] ctrl=64a0->2a1 pcl=2201,2201,10,1010` (`PCL[0/1]` `0x2201` fix confirmed, `scu10c4=1000000->1020020`), and repeating `[LOG] wedged chunk dropped` rendered in doubled 120 px columns (`y=0..159`, cyan).
   - **USB root causes fixed:** (1) `idle_thread_fn()` (`src/kernel/thread.c`) did not call `log_ipc_idle_step()`, starving `EP0`/`EP1`/`EP2` for ~300 ms during `lcd_init()` `msleep()`; (2) with `dc=1`, spin-based `LOG_BUSY_POLL_LIMIT = 200000` fired in ~10 ms mid-packet and called `dwc2_bulk_in_abort()`, which omitted `dwc2_flush_tx_fifo()` and forced `DEPCTL_SETD0PID` mid-session (desynchronizing `DATA0/DATA1` with Linux). Fixed `idle_thread_fn()`, switched `log.c` to `uptime_ms()` (`LOG_BUSY_TIMEOUT_MS = 1000` with `2000000` poll fallback), and fixed `dwc2_bulk_in_abort()` (`SNAK | EPDIS` + `dwc2_flush_tx_fifo()`, preserving data toggle).
   - **LCD GRA root cause fixed:** `lcd_dma_blit_impl()` applied `sub_4017C05C(56, 32)` (32-bit `XRGB8888 -> RGB565`), whereas `CODE sub_4017BCFC(32, 32)` keeps `s_b828_default` for `RGB565 -> RGB565`. Switched `swap0` to `s_b828_default` and set boot `s_dma_enabled = 0` so `fbcon` stays on working PIO until `lcd dma test` is verified on hardware.
17. **Second hardware run (`2026-12-15`) + preemption/fault-diagnostic hardening:**
   - **Observed on device:** USB streaming (`[BOOT] ... ipc=on, sched=on, heap=60 MiB`), LCD, `fbcon`, and `shell` initialization completed cleanly, then `kpd_init()` took Data Abort `[EXC] kind=3 lr=60008e48 spsr=60000053 far=0` (`0x60008e40`: `ldr r0, [r6, #176]` for `SCU+0x10B0`, immediately after `log_flush_sync` and pre-clock `KPD_CLC`/`SCU` reads, with `DFAR=0`). Shell became unresponsive afterward because `exc_report()` halts intentionally in an ABT-mode loop.
   - **Fixed / hardened:** (1) Added `cp15_read_dfsr()` / `cp15_read_ifsr()` (`mmio.h`) and extended `exc_report()` (`icu.c`) to record/log `dfsr=... ifsr=...` so an imprecise external abort vs precise fault is immediately distinguishable on hardware; (2) added `sched_preempt_disable()` / `sched_preempt_enable()` (`thread.{c,h}`) around `log_flush_poll()` and `log_ipc_idle_step()` (`log.c`) so `idle` and `main` can no longer interleave on `s_dma_busy`, `fbcon`, or `DWC2` if `main` wakes mid-drain, and raised the `"idle"` thread stack from `2048 B` to `THREAD_DEFAULT_STACK` (`4096 B`). Next: re-run on hardware (`DEBUG=0` `CatFishOS.bin`).

18. **Exact `KPD+0x00` `SLVERR` isolation and full core/GPIO-matrix hardware verification (`2026-12-15`, root `docs/{MM,THREADS,LCD,KEYPAD,README}.md`):**
   - **Fault isolated on hardware (`stage=4b500002`, `dfsr=1406`, `far=0`):** adding `exc_set_stage()` (`icu.{c,h}`) + `cp15_drain_write_buffer()` (`DSB`) around each pre-clock read in `kpd_init()` pinpointed `[EXC] kind=3 lr=60008ffc spsr=60000053 far=0 dfsr=1406 ifsr=0 stage=4b500002`, i.e. AXI `SLVERR` (Imprecise External Abort) on reading unimplemented `KPD+0x00` (`0xE4200000`, which `mmio_page_map.md` already maps as `FFFFFFFF FFFFFFFF 00004600 FFFFFFFF` and stock `CODE` never reads).
   - **Fixed:** removed all `+0x00`/`+0x04`/`+0x80` accesses from `kpd.c` and `shell.c` (`kpd`), and ordered `kpd_clocks_on()` before `KPD_ID`/`KPD_SCAN_*` reads.
   - **Verified cleanly on hardware (`2026-12-15`, `DEBUG=0`):**
     - Full boot & shell responsiveness: `[BOOT] CatFishOS ready (vec=ffff0000, mmu=1, dc=1, 100Hz tick, ipc=on, sched=on, heap=60 MiB)`
     - Memory & DMA (`info`): `up=27820ms ticks=2782`, `sctlr=45797d`, `heap used=157728B free=63805408B total=63963136B allocs=2 dma_free=1048576B`, `usb_rx pkts=3 drop=0 ep0_to=0 ep0_ovr=0 log_drop=0`, `ipc sent=563 isr=25 disp=563 drop=0`.
     - Preemptive threads (`ps test`): `ps test: send=0 join=0 code=42 allocs=2->2`.
     - LCD GRA DMA (`lcd dma test`): `rc=0 dt=47521us stat=0 c0=481 b4=0`; subsequent visual check of `lcd dma 1` showed the 2:1 horizontal squash remains even with `s_b828_default` (two side-by-side 120 px copies in the top half, stale bottom half), so `s_dma_enabled = 0` (PIO) stays the working boot default until GRA packing/B828/CMD0x14 width is resolved.
     - Touchscreen (`tsp`): pure-IRQ `DOWN`/`UP` events (`irq=1..146`).
     - Keypad matrix electrical verification (`kpd` + `kpd gpio`): `kpd` in `mode0` showed column lines pulling LOW on button press (`pcl=2001,2201` then `2201,2001`), and `kpd gpio` detected all 4 physical buttons cleanly (`VOL_UP` -> `r5=2100,2300` `mask=8`; idle -> `mask=0`; `POWER` -> `r0=2300,2100` `mask=4`; `VOL_DN` -> `r5=2300,2100` `mask=10`; `HOME` -> `r0=2100,2300` `mask=2`). Hardware KPD scan engine (`0xE4200018/1C` `scan=ffffffff,ffffffff`, `irq=0`) still does not latch key presses despite `scu10a0=71313->71b1b`, `scu10b4=400043->1400043`, `scu10b8=a0a0a0a`, `scu10c0=81e11492`, `scu10c4=1000000->1020020`; next suspect for `0xE4200000` scan clock is CGU clock 5 (`SCU+0x10AC` + `SCU+0x10A0` bits `2+10`).

19. **LCD GRA DMA fixed (`56->32` + `CTRL2[6:4]=3`), hardware-verified, and made sole blit path (`2026-12-15`, root `docs/LCD.md` §12):**
    - **Root cause from `entry11` (`0x6006aed4`):** exact `__scatter_rt2` decompression (`mlen + 2`) recovered `0x600A6D7C` (SMD) and `0x600A6CFC` (BOE) showing `byte[52] = 56` (`XRGB8888`, 1 pixel/word from GRA) and `byte[53] = 32` (`RGB565` on DBI). Thus vendor `sub_4017C05C(56, 32, a3)` sets **`CTRL2[6:4] = 3`** (2 bytes/word) + the `56->32` `B828` crossbar (`a3[1]=1` `{0x56933DCD, 0x18A40EF6, 0x460C2D47, ...}`). (`CTRL2[6:4]=0` emitted 1B/word = half height; `CTRL2[6:4]=7` emitted 4B/word = `2x` stretched glyphs + `[31:24]=0xFF` alpha leaked as blue.)
    - **Hardware verification (`2026-12-15`):** `lcd dma 1` + `lcd dma swap1` rendered full `240x320` (`30x40` `fbcon`, `lcd fill f800/07e0/001f` exact RGB565 colors, `lcd dma test` `rc=0 dt=94777us stat=0 c0=481 b4=0`).
    - **PIO fallback removed (`lcd.{c,h}`, `shell.c`, `main.c`):** made GRA DMA with `s_b828_gra_56_32` (`a3[1]=1`) and `CTRL2[6:4]=3` the sole unconditional path in `lcd_blit_rgb565()` and `lcd_fill_rect()` (aligned `s_line_buf` fallback only when no SDRAM framebuffer is attached); removed PIO pixel streaming (`lcd_stream_*`) and temporary `lcd dma 0/1/swap0/swap1` toggles (`shell.c` retains `lcd dma [test]`).

20. **KPD clock/MMIO diagnostic runs 1–3 and decompressed CGU/SLB audit (`2026-12-15`, root `docs/KEYPAD.md` Update 7):**
    - **Hardware runs (`kpd probe` 1–3, `HOME` held throughout):** `scan_mmio` mapped `KPD` (`+0x08=0x4600`, `+0x10` R/W, `+0x14/24/40..48/80/94` RAZ/WI, `+0x18/1C/20=0xFFFFFFFF`, `+0x00/04/0C` AXI `SLVERR` abort), `SPCU`, and `SCU0`; baseline `clk_chk` showed `rtc_clc=3, adc_clc=3, t45_clc=100, spcu48=1d4b->1d4b, rtc10=0`. All tested `clk2`/`opm`/`SPCU unlock`/`KPD+0x10`/`PCL mode1`/`res*` pokes and `SCU+0x10C4/10B4/10C0` bitscans stayed `scan=ffffffff,ffffffff,ffffffff mis=0`. Setting `SCU+0x10A0` bits `6+14` (`10a0_p6`) crashed DBI (`[EXC] dfsr=1406 lr=6000717c`) — **never touch `SCU+0x10A0[7:5],[15:13]` or `SCU+0x10AC`**.
    - **`CODE`/`SLB` audit (`0x6006aed4` decompressed):** `cid=48` (`KPD 32kHz`) maps to `dom=35` (`sub_40209BE0`), writing **only RAM (`0x6006C41C`)**; `SCU+0x10B4` bit 24 (`dom=15`) belongs to `cid=111`, not KPD; no code outside `key.c` accesses `0xE42000xx` in `CODE` or `SLB`.

21. **`RTC`/`OSC32K` root-cause resolution and pure-IRQ 4-key `KPD` (`2026-12-15`, root `docs/RTC.md`, `docs/KEYPAD.md` Update 7):**
    - **Root cause proven on hardware (`kpd probe` `rtc_osc32k`):** tracing `CODE` `sub_401FCA78` -> `sub_401FC38C(1)` -> `sub_401FC000` revealed that `OSC32K` (`32.768 kHz`, `dom=35`) is powered and started inside the RTC block (`0xE4300010` bits `14` -> `1 s` -> `13|15` after `SCU+0x64=0xAA` and `SCU+0x18` bit 1 reset). Running that sequence immediately started `0xE4300020` at exact `32768 Hz` (`r20=8004->a004` in `250 ms`, `+8192` ticks, `r14=0->0`), unblocked hardware `KPD` scan (`scan=fffffffe,ffffffff` on `HOME`), and triggered `ICU 71` IRQs (`irq=4..7`).
    - **Clean implementation & zero-debt cleanup:** added `src/drivers/rtc/rtc.{c,h}` (`RTC_BASE 0xE4300000`, warm fast-path + cold `sub_401FC38C(1)`/`sub_401FC000`), called `rtc_init()` in `main.c` prior to `kpd_init()`, switched `kpd_pressed_mask()` back to hardware `KPD_SCAN_LO/HI` (`0xE4200018/1C`), removed `kpd_gpio_sample()` / `kpd_diag_*` / `diag_safe_read32` (`exc_handlers.S`, `icu.h`) / periodic `KPD_FALLBACK_POLL_MS` timer (`KPD` is now purely `ICU 71` event-driven with a one-shot storm-recovery guard), and added shell `rtc`.
    - **Hardware verification (`2026-12-15`, cold `CatFishOS` boot, no probes):**
      - `[RTC] ready (osc32k started sub=8002->80a5 sec=964)`
      - `[KPD] ready id=4600 ctrl=64a2 pcl=2201,2201,10,1010 mask=0`
      - All 4 physical buttons delivered clean 1:1 `ICU 71` events (`irq=1..16`): `POWER` (`mask=4`), `VOL_UP` (`mask=8`), `VOL_DN` (`mask=10`), `HOME` (`mask=2`), alongside pure-IRQ touch (`[TSP] DOWN/UP ... irq=13/19`).

22. **Event-driven DWC2 USB over `ICU_SRC_USB = 9` + `EP0` startup stall fix (`2026-12-15`, root `docs/USB.md`):**
    - **Implementation (`dwc2.{c,h}`, `log.c`, `main.c`, `shell.c`):** enabled `GINTMSK` (`USBRST | ENUMDONE | IEPINT | OEPINT`), `DAINTMSK` (`EP0/1 IN`, `EP0/2 OUT`), `DIEPMSK` (`XFERCOMPL`), `DOEPMSK` (`XFERCOMPL | SETUP`), and `GAHBCFG.GLBLINTR`. `usb_irq_handler()` masks `GLBLINTR` (preventing level-triggered `IEPINT`/`OEPINT` storms) and posts `IPC_MSG_IRQ_EVENT` to `IPC_PORT_USB`; `on_usb_event()` services `EP0`, `EP2 OUT` (512 B ring), and `EP1 IN`, then re-enables `GLBLINTR` via `dwc2_irq_service_complete()`. While `dwc2_irq_is_enabled()` is active, `log_ipc_idle_step()` omits idle `EP0`/`EP2` polling and returns `0` during in-flight `EP1` DMA so `ipc_run()` sleeps in `cpu_wfi()`. `USBRST` disables `EP1`/`EP2`, preserves unsent log bytes on detach, and restores IRQ masks; `shell` `info` reports `usb_rx ... irq=...(...)` and `wfi=...`.
    - **First hardware run fault isolated & fixed:** `[BOOT]` printed `usb_irq=1`, then `usb_log_reader.py` threw `ValueError: The device has no langid` (1000 ms `get_string` timeout) and the screen showed `[USB] EP0 transfer timeout (first)` + repeated `[LOG] wedged chunk dropped` (because the host script had exited). Root causes: (1) `rtc_init()` blocked for `1000 ms` inside `udelay()` without servicing `IPC_PORT_USB`/`EP0`, and (2) `log_flush_sync()` did not service `EP0`/`dwc2_irq_service_complete()` after `ICU 9` masked `GLBLINTR`.
    - **Fixes verified (`2026-12-15`):** added `rtc_set_delay_hook(msleep)` (`rtc.{c,h}`, `main.c`), added `usb_poll_ep0()` / `dwc2_poll_rx()` / `dwc2_irq_service_complete()` inside `log_flush_sync()`, and caught `(usb.core.USBError, ValueError)` in `host/usb_log_reader.py`. Re-run on hardware succeeded per user confirmation (exact `info`/`icu 9` counter output not captured).
23. **LCD `PLL5` `78 MHz` (`83 FPS` datasheet-safe DMA), horizontal `dirty_bands`, and startup clear (`2026-12-15/16`, root `docs/LCD.md` §13):**
    - **`CODE` root-cause (`sub_4015C374` -> `sub_400852F0(0,7,7)` -> `sub_400A7290(12, ...)` -> `sub_4020ABEC`/`sub_4020C578`):** DBI/GRA uses `dom=19` (`SCU+0x10C0[12:11]=2`, `PLL5`), not `SCU+0x10B4[6:0]`. `open_psi` already configures `SCU+0x10AC = 0x11210A0D` (`78 MHz`) and `SCU+0x10C0 = 0x81E11492`; only `SCU+0x10A0` bits `2 | 10` (`0x404`) remained clear (`26 MHz` bypass).
    - **Hardware runs & constraints:** writing `SCU+0x10AC = 0x1121100D` or `SCU+0x10A0` bit `2` alone (`0x71b1f`) hangs the bus; enabling `0x404` before `mode0` CGU setup and initial GRA clear wedges `GRA_STAT` (`0xE10000C0 == 0`, `rc=-3`). Moving `SCU+0x10A0 |= 0x404` to the end of `lcd_init_panel()` fixed bring-up.
    - **`PRELOAD` & `TE` hardware characterization:** `0x00010200 / 0x01010201` (`7163–8183 us`, `122–139 fps`, `46.6–53.3 ns/byte` < `66 ns`) degraded to horizontal blue stripes at `7163 us`, and `0x00010400 / 0x01010301` (`10073 us`, `99 fps`, `65.6 ns/byte` + `R[13]=1`) froze the display; **`0x00010500 / 0x02010401`** ran cleanly at **`12028 us` (`83 fps`, `78.3 ns/byte` > ILI9341 `tWC >= 66 ns` and `R[13]=2` = `25.6 ns` > `tWRL/tWRH >= 15 ns`)** across `lcd fill f800/0000` and `fb ok`. Hardware `TE` (`FLAGS=0x15`) measured `16437–26381 us` (`37–60 fps`, clean visual output on `10300/2010201`), but stays off (`FLAGS=0`) at runtime to prevent up to `16.6 ms` synchronous VSYNC stall latency.
    - **Final clean driver (`lcd.{c,h}`, `fbcon.c`, `shell.c`):** locked `LCD_DBI_PRELOAD_DMA0/1 = 0x00010500 / 0x02010401` (`83 fps`, `FLAGS=0`), zero-copy `dirty_bands` (`<= 3` Y-bands, `<= 16`-row merge, `>= 208`-row collapse, `0 FPS` static no-op) replacing `fbcon` span tracking, removed `lcd_draw_test_pattern()` and temporary shell debug knobs. Both `DEBUG=1` and release builds pass `make -C dwdtoolsrc/CatFishOS clean all check` (`59690 B` text, zero forbidden instructions).
24. **Unix-like protected OS foundation (`2026-12-16`, root `docs/SECURITY.md`):**
    - **MMU hardening & stack guards (`mmu.{c,h}`, `linker.ld`):** cleared `SCTLR.XP|S|R`, applied `AP=01` across kernel SDRAM, SYSRAM, DMA, ITCM, and MMIO (`0xE0000000..0xE8FFFFFF`), isolated `.user` at `0x60011000` (`4 KiB`, `AP=10` RO), moved `__heap_end__` to `0x63D00000` reserving `0x63D00000..0x63DFFFFF` for per-slot guarded kernel stacks (`mmu_kstack_map`/`unmap`), and added per-task isolated `USR32` address spaces (`0x20000000` `4K` guard + `8K` stack + `4K` data via `TTBR0` switch).
    - **`USR32` context, `SWI` syscalls, creds & fault containment (`ctx_switch.S`, `icu_dispatch.S`, `exc_handlers.S`, `icu.{c,h}`, `cred.h`, `syscall.{c,h}`, `thread.{c,h}`, `ipc.{c,h}`, `usrtest.{c,h}`, `shell.c`):** moved to a unified 72-byte (18-word) frame saving/restoring banked `SP_usr`/`LR_usr`, added `SYS_EXIT..SYS_IPC_RECV` (`r7` ARM EABI) with `copy_from_user`/`copy_to_user` bounds checks, added `uid/gid/caps` (`CAP_*`) enforcement and port-ownership cleanup on IPC, added `exc_user_trampoline` so `USR32` aborts kill only the offending task (`-11`), surfaced `USR`/`SVC`/`uid`/`caps` in `ps`, and added `usrtest`. Fixed `mmu_kstack_unmap()` MVA cache flush only over mapped pages (fixing an initial `far=63d12000 dfsr=807` abort on `ps test`) and marked `usys_*` wrappers `always_inline`.
    - **Hardware verified (`2026-12-16`, `ram-boot`):**
      - `info` / `mmu`: `sctlr=45787d`, `kstk=6001c011 dma=63e00412 mmio=e0000412 itcm=fff00412` (`AP=01`).
      - `ps` / `ps test`: `SVC uid=0 caps=3f`, `ps test: send=0 join=0 code=42 allocs=1->1`.
      - `usrtest`: `[EXC] user fault tid=5 far=e0400000 dfsr=d`, `tid=6 far=60000000 dfsr=f`, `tid=7 far=20000800 dfsr=807`, `[SHELL] usrtest: ipc=77 rx=1 mmio=-11 kern=-11 guard=-11 iso=(11,22) allocs=1->1`; post-test `TSP` (`irq=1..16`) and `KPD` (`irq=1..6`) remained live. Host ASan/UBSan + ARMv6KZ `check` pass (`70278 B` text, `.itcm = 460 B`).
25. **`ICU_SRC_DCC_FRM = 99` GRA DMA WFI completion + `ipc_recv()` busy guard (`2026-12-16`, root `docs/LCD.md`, `docs/IPC.md`):**
    - Wired `ICU_SRC_DCC_FRM = 99` (`lcd_dcc_frm_irq_handler()` clearing `LCD_DBI_GRA_CLR`/`GRA_CTRL` bit 10, `lcd_wait_dcc_irq()` using `cpu_wfi()` instead of ~12 ms DMA polling, bounded `STATUS` safety fallback) per `CODE sub_4015623C` / `sub_405A5198`; added `IPC_ERR_BUSY` check in `ipc_recv()` if called directly on an active `s_dispatching_mask` port inside `ipc_pump()`.
    - **Hardware verified (`2026-12-16`, `ram-boot`):** `lcd dma test` (`rc=0 dt=12031us (83fps) irq=5(1) wfi=6`), `icu 99` (`prio=6 mask=0 hits=6`), `lcd fill f800/0000` (`rc=0`), and concurrent `TSP` IRQs (`irq=1..9`). ARMv6KZ `DEBUG=1`/`0` `clean all check` (`71094 B` text) and `openIFWD test` pass.
26. **Lower capacitive bezel buttons via `I2C 0x20` reg `0xA0` (`2026-12-16`, root `docs/TOUCH.md`):**
    - Confirmed from schematic + `CODE sub_402288C8` that GT-S5222 has no extra `KPD` matrix keys; both lower capacitive buttons share `I2C 0x20` (`status & 0x8000U` -> 2-byte read from reg `0xA0`, `EINT9 / ICU 30`). Added `IPC_MSG_TOUCHKEY_DOWN/UP` (`11`/`12`, `ipc.h`), `TSP_KEY_LEFT/RIGHT` (`tsp.{c,h}`), and `[TKEY]` logging in `main.c`.
    - **Hardware verified (`2026-12-16`, `ram-boot`):** `[TKEY] DOWN key=1 raw=1 irq=29` / `UP key=1 raw=100 irq=31` (left) and `DOWN key=2 raw=2 irq=33` / `UP key=2 raw=200 irq=35` (right).
27. **Android 2.3 Gingerbread / 3.x Holo Dark UI (`libgfx` + `ui`) & RTC bitfield decode fix (`2026-12-16`, root `docs/UI.md`, `docs/RTC.md`):**
    - Generated `src/ui/ui_assets.{c,h}` (~30.8 KiB) via `tools/gen_ui_assets.py` from sparse AOSP Apache 2.0 `android-4.0.4_r2.1` resources: Roboto proportional A4 fonts (`11/13/14 px`), **native 1:1 `drawable-ldpi` status bar A4 icons** (`11x19` battery, `15x19` signal, `8x19` USB — zero scaling), `20x20` ActionBar/`32x32` All-Apps A4 icons, and `36x36` (`ldpi` target) `RGB565+A4` launcher icons (`Phone`, `Contacts`, `Messages`, `Browser`, `Settings`, `Clock`).
    - **RTC time-register fix (`rtc.{c,h}`, `CODE sub_401FBB08`/`sub_401FBD40`):** hardware run 1 exposed a `16 -> 33 -> 50` min/min jump because `RTC_SEC` (`0xE4300028`) is a packed up-counting bitfield (`bits[9:0]` sec base `964 = 1024-60`, `bits[15:10]` min base `4 = 64-60`, `bits[21:16]` hr base `40 = 64-24`), not linear seconds — carrying `1` into bit 10 added `1024 / 60 = 17` displayed minutes every 60 s. Fixed `rtc_init()` (`0x002813C4` + days `65171` on `+0x2C/+0x34`) and added `rtc_get_hms()` + decoded `rtc_seconds()`, plus signed `__aeabi_idiv`/`__aeabi_idivmod` in `aeabi_div.S`.
    - Upgraded `src/ui/gfx.{c,h}` (rounded rects, vertical alpha gradients, hoisted reciprocal bokeh, 32-bit span fills, zero-div `gfx_blend565_a4`) and `src/ui/ui.{c,h}`: icon-only `20 px` StatusBar + clean `"Search"` pill (no OS naming), static cached Nexus/Holo wallpaper (zero idle wallpaper animation overhead), 2-page horizontal Home swipe with Quick Controls widget, `62.5 FPS` (`16 ms` via `TIME_HZ=250` `1625` CAPCOM delta -> `0 FPS` idle) transitions/kinetic scroll/fling + `234`-row partial list redraw + overscroll glow + draggable Backlight SeekBar, user-facing `THEME | DEVICE | ABOUT` Settings (no developer/spec text), and bezel mapping `TSP_KEY_RIGHT=Back/Exit`, `KPD_KEY_HOME=Home`, `TSP_KEY_LEFT=Menu`. Verified via `CatFishOS` `DEBUG=1`/`0` `-Werror` + `check`, `openIFWD test`, and host ASan/UBSan; **live hardware verification (`ram-boot`) pending**.
28. **Idle / Screen-off Hang & IRQ-Storm Hardening (`2026-12-16`, `dwc2.c`, `tsp.c`, `i2c.c`, `lcd.c`, `ui.c`):**
    - Investigated user report of long-standing silent lockup after lying idle with screen off (dead USB, no `POWER` wake, no long-press reset until battery pull). Identified and fixed three concrete lockup/IRQ-storm vectors:
      1. **`dwc2.c` USB suspend/disconnect race & IRQ storm (`ICU_SRC_USB = 9`):** `usb_is_configured()` previously cleared `g_configured = 0U` on `DSTS_SUSPSTS` before `usb_poll_ep0()` ran, causing `usb_poll_ep0()` to skip `dwc2_handle_disconnect()`, `dwc2_poll_rx()` to exit early without clearing `DOEPINT(2)`, and `dwc2_irq_service_complete()` (which cleared only `EP0`) to re-enable `GAHBCFG.GLBLINTR` with `IEPINT`/`OEPINT` still asserted. Made `usb_is_configured()` side-effect-free, tracked `s_tx_armed`/`s_rx_armed`/`s_irq_pending`, cleared stale `EP1`/`EP2` and W1C `GINTSTS`/`GOTGINT` bits in `dwc2_irq_service_complete()`, added IN TX FIFO flush fallback in `dwc2_ep_disable()`, added disconnect/suspend early exit in `ep0_send_data()`/`ep0_status_out()`, and added a progress-gated 32-cycle `dwc2_irq_storms()` mask guard (preserves active sessions and `USBRST`/`ENUMDONE`).
      2. **`tsp.c` + `i2c.c` level-LOW `EINT9` storm & stuck-SDA recovery:** `tsp_svc_handler()` previously ignored `tsp_sample_once()` errors and unconditionally unmasked level-LOW `EINT9` (`ICU 30`), while `i2c_ensure_idle()` failed permanently once `SDA` was held LOW. Extracted `i2c_recover_bus()` (9 SCL pulses + STOP) into `i2c_ensure_idle()`, masked `EINT9` with `50..500 ms` exponential timer backoff exclusively on `tsp_sample_once()` failures (`TSP_ERR_IO`) while keeping immediate `EINT9` unmask on `TSP_OK` (so active dragging never lags), and disabled/re-enabled `TSP` (`tsp_irq_enable(0/1)`) cleanly on display sleep/wake (`ui_sleep_display()` / `ui_wake_display()`).
      3. **`lcd.c` + `ui.c` panel sleep guard:** added `s_panel_sleeping` around `lcd_sleep(1/0)` so `lcd_present()`/`lcd_dma_blit_impl()` never issue DBI/GRA traffic while the panel is in `SLPIN` or mid-`SLPOUT` (`120 ms`), and deferred `s_display_off = 0` in `ui_wake_display()` until after `lcd_sleep(0)`.
    - **Verification:** `tests/test_irq_storm.c` + `tests/test_ui_host.c` pass under ASan/UBSan (`make -C dwdtoolsrc/CatFishOS test`); `DEBUG=1`/`0` ARMv6KZ builds + `check` and `make -C openIFWD test` pass; **live GT-S5222 idle/screen-off soak test pending**.
29. **MAX8985 PMIC Charger & 12-bit ADC Battery Gauge (`2026-12-16`, root `docs/PMU.md`):**
    - **Driver (`src/drivers/pmu/pmu.{c,h}`):** decoupled MAX8985 (`0x25`) charger driver wired via `struct pmu_ops` in `kernel/main.c` (`pmu_init()` + 2000 ms `KERNEL_TIMER_COOKIE_PMU` poll). Supports `chip_id` variants (`0x80`/`0x88`/`0x90`/default) from `CODE`, preserves USB mux (`0x02`/`0x13`) and `VTOUCH` (`0x0B`/`0x0D`), refuses charging when `!battery_present` or `OVP`, and tracks `EOC` and user pause.
    - **Battery Voltage & OCV (`0xE4400000`):** bounded-spin single-shot 12-bit ADC readout (`CODE sub_40051FD6` + `0xE4A00220 |= 0x600`) with 4-sample moving average (`2500..4600 mV` filter) and binary search over the stock 101-entry GT-S5222 OCV curve (`3300..4200 mV` from `0x6349DA30+16`).
    - **Shell & UI (`shell.c`, `ui.c`, `ui_shade.c`, `app_lock.c`, `app_settings.c`):** added `pmu [status|regs|chg <on|off>|adc|ch <0..15>]`, StatusBar proportional battery fill & charging bolt, Quick Settings battery tile/header, Lockscreen `"Charging (XX%)"`, and `Settings -> Battery` live level/source/toggle.
    - **Verification:** `tests/test_pmu.c` + `tests/test_ui_host.c` under ASan/UBSan (`make -C dwdtoolsrc/CatFishOS test`), ARMv6KZ `DEBUG=1`/`0` `check`, and `make -C openIFWD test`; **live `ram-boot` `pmu adc` channel check & charging test pending**.
