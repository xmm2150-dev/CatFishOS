# CatFishOS — архитектура

Карта проекта для продолжения разработки без чтения всех исходников.
Правила запуска и сборки — `../README.md`, журнал железа и диагностики —
`BRINGUP.md` в этом каталоге. Аппаратные ограничения всего репозитория —
`AGENTS.md` корня (разделы 1, 7 обязательны здесь без исключений).

**Дата сверки: 2026-12-14.** Статус: каркас ядра/драйверов рабочий, цикл `kmain`
переведён с poll-цикла на **событийную модель IPC (`src/kernel/ipc.{c,h}`, `ipc_run()`)**,
а векторы исключений переведены на **ITCM `0xFFFF0000` (`SCTLR.V=1`)** как в стоке —
оба изменения **подтверждены на железе 2026-12-14** (`ram-boot`).
На железе подтверждены ITCM-векторы `0xFFFF0000` (`SCTLR.V=1`) + `icu_dispatcher` в `.itcm`, ICU, CAPCOM
timer0 (`~100 Гц` / `10 мс` тик откалиброван в `timer.h`), ядро на IPC (`ipc=on`,
`msleep` через `ipc_step_or_wfi()`), LCD DBI TX + подсветка `PCL 0x84` + защита
батареи `PCL 0x90` + `fbcon` — см. `BRINGUP.md`, `../README.md` и корневой
`docs/IPC.md`. Драйвер `kpd` инициализируется на железе (`id=4600`,
`ctrl=64a0->2a1`, `pcl=2201,2201,10,1010`), нажатия пока не приходят (разбор отложен).
Период CAPCOM в абсолютных тиках таймера подтверждён (`CAPCOM_TICK_DELTA = 4063`),
источник делителя помечен `TODO` в `timer.c`.

## Дерево и слои

```
CatFishOS/
  Makefile            # сборка + check (запрещённые инструкции)
  linker.ld           # образ в SDRAM 0x60000000, стеки, бюджет 512 КиБ
  README.md           # быстрый старт
  docs/
    ARCHITECTURE.md   # этот файл: слои, карта файлов, как добавлять драйверы
    BRINGUP.md        # журнал запуска: словарь лога, где висим, гипотезы
  host/
    usb_log_reader.py # хост-ридер USB-лога (EP 0x81) и shell-клиент (-i, EP 0x02)
  src/
    arch/arm1176/
      start.S         # точка входа: стеки мод, BSS, вызов kmain
      exc_handlers.S  # 64-Б ITCM-шаблон (.vectors) и обработчики Und/SWI/PAbt/DAbt/FIQ
      aeabi_div.S     # RTABI деление __aeabi_uidivmod/__aeabi_uidiv/__aeabi_umod
    platform/
      mmio.h          # rd32/wr32/rd16/wr16/rd8/wr8, cpu_wfi, CP15-хелперы, базы SoC
    drivers/
      usb/  dwc2.{c,h}        # DWC2 device: PHY/core init, EP0, EP1 bulk-IN (лог), EP2 bulk-OUT (shell RX)
      icu/  icu.{c,h}         # ICU: ITCM 0xFFFF0000, таблица, регистрация, enable/global
            icu_dispatch.S    # IRQ-диспетчер в .itcm.irq (VMA 0xFFFF0040+, EOI +0x480=1)
      timer/ timer.{c,h}      # polling-счётчик 0xE4500000 + CAPCOM0 T0/ch7
      lcd/  lcd.{c,h}         # LCD ILI9341 (MIPI DBI 0xE1000000): probe + DBI_CLC +
                              # seq A (SMD/BOE) + seq F + RGB565 PIO/FB driver
            fbcon.{c,h}       # 8x8 ASCII консоль (30x40) поверх LCD фреймбуфера
      kpd/  kpd.{c,h}         # матрица клавиатуры 0xE4200000 (HOME/POWER/VOL_UP/VOL_DN, ICU 71)
    kernel/
      main.c          # kmain: инициализация ядра/драйверов, IPC wiring и запуск ipc_run()
      ipc.{c,h}       # шина IPC: порты, 32-Б msg, RPC ipc_call/reply, таймеры, ipc_run()
      shell.{c,h}     # интерактивная оболочка поверх IPC_PORT_SHELL (help/info/ipc/icu/kpd/rd/wr/lcd/fb)
      log.{c,h}       # кольцевой лог + уровни klog_{err,info,dbg} + USB/fbcon idle hook
      time.{c,h}      # 100 Гц системный тик (+ IPC tick hook), uptime_ms, msleep, udelay
      mm.{c,h}        # физический аллокатор в SDRAM (0x60100000..0x63E00000)
      irq.h           # критические секции CPSR.I (irq_save/irq_restore)
      panic.{c,h}     # panic() + KASSERT(): дамп в USB и останов CPU
```

**Направление зависимостей (только вниз):**
`kernel → drivers → platform/arch`. Конкретно:

- `arch/` ни от кого не зависит (только символы линкера, `kmain`, `exc_report`, `icu_dispatcher`);
- `platform/` — только `<stdint.h>`, никаких драйверов;
- драйверы (`drivers/*`) зависят от `platform/` и, для лога/событий, от
  `kernel/log.h` и `kernel/ipc.h`; **драйверы не включают заголовки друг друга** —
  связи между ними проводятся через IPC-порты (`IPC_PORT_*`) или `kernel/main.c`;
- `kernel/` зависит от всех драйверов через их публичные `.h`;
- `host/` — хост-код, в образ не входит.

## Память и наследуемое состояние (вход через RAM_EXEC от open_psi)

| Область | Кто хозяин | Что можно |
|---|---|---|
| SDRAM `0x60000000–0x6007FFFF` | CatFishOS (образ + стеки ≤512 КиБ) | код, шаблон `.vectors`, данные, стеки |
| SDRAM `0x60100000–0x63E00000` | CatFishOS (`kernel/mm`, 61 МиБ) | `kmalloc_aligned` (фреймбуферы, DMA-буферы; D-cache выкл.) |
| SYSRAM `0x00080000–0x000BFFFF` | агент open_psi | **не писать** (код/стеки/буферы агента) |
| ITCM `0xFFFF0000` | CatFishOS (`SCTLR.V=1`, `.itcm` `≤4 КиБ`) | `icu_install_vector()` копирует из `__itcm_load_start__` в `0xFFFF0000`: 64 Б `vector_table` + `icu_dispatcher` + `.itcm.text*` |
| SDRAM staging `0x63F00000` | агент (батч-буферы OFLS) | не использовать |
| `0x60070000` | агент (MIDR stash, protocol.txt) | не писать |

На входе в `_start` гарантировано агентом: SDRAM уже инициализирована,
D-cache выключен, I-cache сброшен, write-buffer выдренен, USB
soft-disconnected, CPU в SVC с замаскированными IRQ/FIQ, ITCM (`0xFFFF0000`)
уже настроен и включён агентом (`board.c`, `SCTLR.V=1`) и содержит заглушки
агента до вызова `icu_install_vector()`, которая копирует секцию `.itcm`
(`vector_table` + `icu_dispatcher` + `.itcm.text*`, связанную на VMA
`0xFFFF0000`) из SDRAM LMA в `0xFFFF0000` (сохраняя `SCTLR.V=1`, как в стоке,
без записи неизученных битов `CP15 c9,c2,0`). Свой board-init (TCM/SDRAM)
на этом пути **не нужен и не делается** — standalone boot это отдельная
будущая веха (см. BRINGUP.md).

## Как добавить новый драйвер (чек-лист)

1. Создать `src/drivers/<имя>/` с `<имя>.{c,h}`; в заголовке файла:
   что это, адреса регистров и откуда каждый факт (док/адрес кода вендора).
2. Регистры — только через аксессоры `platform/mmio.h`; карта блока —
   `struct` + `_Static_assert(sizeof/offset)` там, где раскладка значима.
3. Публичный API минимальный (`<имя>_init()`, нужные операции); без
   глобального состояния наружу, кроме задокументированного. События и
   запросы передаются через `kernel/ipc.h` (`struct ipc_msg`), без собственных
   дублирующих очередей событий.
4. Подключить в `Makefile` (`SRCS_C`/`OBJS` + `VPATH` + `-I…`) и связать через
   IPC в `kernel/main.c` (`ipc_port_bind()` / `ipc_port_alloc()`, ISR →
   `ipc_send_from_isr()`, периодика → `ipc_timer_add()`), **без poll-вызовов
   `<имя>_poll()` в `kmain`**.
5. Добавить в этот файл строку в таблицу файлов, создать/обновить спеку
   блока в корневом `docs/` (и записать её в корневой `docs/README.md`),
   а в `BRINGUP.md` — факт/гипотезу, если драйвер трогает неисследованное
   железо. Собрать: `make -C … clean all check`.

## Правила кода и нулевого архитектурного долга

- **Только событийная модель на базе IPC (`kernel/ipc.{c,h}`), без poll-циклов в `kmain`:**
  запрещено добавлять опросные циклы `<drv>_poll()` или ручные проверки `time_ticks()`
  в `main.c`; периодические задачи делаются через `ipc_timer_add()`, драйверы и
  сервисы обмениваются 32-байтными сообщениями `struct ipc_msg`, а при отсутствии
  работы `ipc_run()` переводит CPU в `cpu_wfi()`;
- строгий запрет на архитектурный долг: не оставлять заглушек «на потом»,
  дублирования, мёртвого API или несогласованных комментариев; публичный
  `.h` каждого драйвера закрепляется через `KEEP(*(.text.<имя>_*))` в `linker.ld`;
- сопроводительный технический документ по каждому новому драйверу/подсистеме
  обязательно ведётся в корневом `docs/` проекта (не только во вложенном репо);
- флаги как у open_psi + `-Werror`; запрещённые ARMv6T2/ARMv7 инструкции
  ловит `make check` (objdump по ELF);
- без включения D-cache/MMU вслепую; перед DMA — drain write buffer
  (`c7,c10,4`, DSB не существует на ARMv6KZ);
- для буферов драйверов (фреймбуферы, DMA) — `kmalloc_aligned()` из
  `kernel/mm` (`0x60100000..0x63E00000`, без освобождения);
- ISR ничего не печатает и не аллоцирует: только счётчик/ack в железе;
  вывод логов и тяжёлая работа — в thread context;
- факт о железе = ссылка на адрес/доку в комменте; догадка = `/* HYPOTHESIS */`
  или `TODO(имя)` в коде + строка в BRINGUP.md;
- блоки OneNAND 978–1023 не трогать никогда; тест — только `ram-boot`, не flash.
