# CatFishOS — архитектура

Карта проекта для продолжения разработки без чтения всех исходников.
Правила запуска и сборки — `../README.md`, журнал железа и диагностики —
`BRINGUP.md` в этом каталоге. Аппаратные ограничения всего репозитория —
`AGENTS.md` корня (разделы 1, 7 обязательны здесь без исключений).

**Дата сверки: 2026-12-11.** Статус: каркас ядра/драйверов рабочий;
аппаратно подтверждены (ram-boot) VBAR `CP15 c12,c0,0`, регистрация ICU и
CAPCOM timer0 — см. `BRINGUP.md` и `../README.md`. Период CAPCOM не
расшифрован (TODO в `timer.c`).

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
    usb_log_reader.py # хост-ридер USB-лога (pyusb)
  src/
    arch/arm1176/
      start.S         # точка входа: стеки мод, BSS, вызов kmain
      exc_handlers.S  # таблица VBAR (.vectors) и обработчики Und/SWI/PAbt/DAbt/FIQ
      aeabi_div.S     # RTABI деление __aeabi_uidivmod/__aeabi_uidiv/__aeabi_umod
    platform/
      mmio.h          # rd32/wr32/rd16/wr16/rd8/wr8, cpu_wfi, CP15-хелперы, базы SoC
    drivers/
      usb/  dwc2.{c,h}        # DWC2 device: PHY/core init, EP0, bulk-IN EP1 (лог)
      icu/  icu.{c,h}         # ICU: VBAR, таблица, регистрация, enable/global
            icu_dispatch.S    # IRQ-диспетчер (CODE-семантика: порог, EOI +0x480=1)
      timer/ timer.{c,h}      # polling-счётчик 0xE4500000 + CAPCOM0 T0/ch7
      lcd/  lcd.{c,h}         # LCD ILI9341 (MIPI DBI 0xE1000000): probe + DBI_CLC +
                              # seq A (SMD/BOE) + seq F + RGB565 PIO/FB driver
            fbcon.{c,h}       # 8x8 ASCII консоль (30x40) поверх LCD фреймбуфера
    kernel/
      main.c          # kmain: инициализация ядра/драйверов и цикл WFI/USB
      log.{c,h}       # кольцевой лог + уровни klog_{err,info,dbg} + USB flush
      time.{c,h}      # 100 Гц системный тик, uptime_ms, msleep, udelay
      mm.{c,h}        # физический аллокатор в SDRAM (0x60100000..0x63E00000)
      irq.h           # критические секции CPSR.I (irq_save/irq_restore)
      panic.{c,h}     # panic() + KASSERT(): дамп в USB и останов CPU
```

**Направление зависимостей (только вниз):**
`kernel → drivers → platform/arch`. Конкретно:

- `arch/` ни от кого не зависит (только символы линкера, `kmain`, `exc_report`, `icu_dispatcher`);
- `platform/` — только `<stdint.h>`, никаких драйверов;
- драйверы (`drivers/*`) зависят от `platform/` и, для лога, от `kernel/log.h`;
  **драйверы не включают заголовки друг друга** — связи между ними
  проводит слой `kernel/` (`time.c`, `main.c`);
- `kernel/` зависит от всех драйверов через их публичные `.h`;
- `host/` — хост-код, в образ не входит.

## Память и наследуемое состояние (вход через RAM_EXEC от open_psi)

| Область | Кто хозяин | Что можно |
|---|---|---|
| SDRAM `0x60000000–0x6007FFFF` | CatFishOS (образ + стеки ≤512 КиБ) | код, `.vectors` (32-байт выровнен), данные, стеки |
| SDRAM `0x60100000–0x63E00000` | CatFishOS (`kernel/mm`, 61 МиБ) | `kmalloc_aligned` (фреймбуферы, DMA-буферы; D-cache выкл.) |
| SYSRAM `0x00080000–0x000BFFFF` | агент open_psi | **не писать** (код/стеки/буферы агента) |
| ITCM `0xFFFF0000` | заглушки агента при входе (`SCTLR.V=1`) | **не трогать** (`icu_init` переводит на `VBAR`, `SCTLR.V=0`) |
| SDRAM staging `0x63F00000` | агент (батч-буферы OFLS) | не использовать |
| `0x60070000` | агент (MIDR stash, protocol.txt) | не писать |

На входе в `_start` гарантировано агентом: SDRAM уже инициализирована,
D-cache выключен, I-cache сброшен, write-buffer выдренен, USB
soft-disconnected, CPU в SVC с замаскированными IRQ/FIQ, high-векторы
(ITCM) стоят заглушками `subs pc,lr,#8` до вызова `icu_install_vector()`,
который настраивает `VBAR` (`c12,c0,0`) на `vector_table` в SDRAM и
сбрасывает `SCTLR.V`. Свой board-init (TCM/SCTLR/SDRAM)
на этом пути **не нужен и не делается** — standalone boot это отдельная
будущая веха (см. BRINGUP.md).

## Как добавить новый драйвер (чек-лист)

1. Создать `src/drivers/<имя>/` с `<имя>.{c,h}`; в заголовке файла:
   что это, адреса регистров и откуда каждый факт (док/адрес кода вендора).
2. Регистры — только через аксессоры `platform/mmio.h`; карта блока —
   `struct` + `_Static_assert(sizeof/offset)` там, где раскладка значима.
3. Публичный API минимальный (`<имя>_init()`, нужные операции); без
   глобального состояния наружу, кроме задокументированного.
4. Подключить в `Makefile` (`SRCS_C`/`OBJS` + `VPATH` + `-I…`) и в
   `kernel/main.c` одной строкой wiring между драйверами.
5. Добавить в этот файл строку в таблицу файлов, в `BRINGUP.md` — факт/гипотезу,
   если драйвер трогает неисследованное железо. Собрать: `make -C … clean all check`.

## Правила кода (кратко; полный список — README.md)

- Флаги как у open_psi + `-Werror`; запрещённые ARMv6T2/ARMv7 инструкции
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
