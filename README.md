# CatFishOS — bare-metal OS scaffold for PMB8815 / XMM2150 (GT-S5222)

Рабочая база для постепенного написания своей ОС: драйверы добавляются
по одному слоями (`docs/ARCHITECTURE.md`), проверка — только RAM-boot
с хоста, без записи во flash. UART нет и не планируется: единственный
вывод — USB bulk-IN логгер (DWC2, EP1).

## Документация

| Файл | Что |
|---|---|
| `docs/ARCHITECTURE.md` | слои и папки, карта файлов, правила зависимостей, как добавлять драйвер, карта памяти и унаследованное от агента состояние |
| `docs/BRINGUP.md` | журнал железных запусков: словарь строк лога, где система встаёт сейчас, что доказано по пробнику ICU, а что нет |

Аппаратные ограничения всего репозитория: `AGENTS.md` в корне (разделы 1, 7).

## Как запускать (ram-boot)

```bash
make -C dwdtoolsrc/CatFishOS            # сборка (чистые логи), артефакт build/CatFishOS.bin
make -C dwdtoolsrc/CatFishOS DEBUG=1    # сборка с verbose-логами (klog_dbg + heartbeat)
make -C dwdtoolsrc/CatFishOS check      # + скан запрещённых инструкций (AGENTS §1/§7)

# терминал 1 (лог, или с -i для интерактивной оболочки): ждёт 058b:0041
python3 dwdtoolsrc/CatFishOS/host/usb_log_reader.py -i

# терминал 2 (загрузка и запуск ОС в SDRAM):
openifwd ram-boot -p usb -i dwdtoolsrc/CatFishOS/build/CatFishOS.bin \
    --addr 0x60000000 --entry 0x60000000
```

Цепочка: Boot ROM `0x30` → `open_psi_ram` (SYSRAM, SDRAM проинициализирована
`board.c` агента) → `RAM_WRITE` в SDRAM → `RAM_EXEC`: D-cache off, I-cache
inval, USB soft-disconnect, прыжок в `_start` (`0x60000000`). После этого
USB заново поднимает сама ОС (cold-init DWC2/PHY из `open_psi`) и
переэнумерируется тем же `058b:0041`.

## Структура (кратко; полностью — ARCHITECTURE.md)

```
src/arch/arm1176/   start.S, exc_handlers.S (ITCM-таблица + [EXC]), aeabi_div.S
src/platform/       mmio.h — аксессоры MMIO/CP15, cpu_wfi, базы блоков
src/drivers/usb/    dwc2.{c,h} — DWC2 device, EP0 enumeration, bulk-IN EP1 (лог), bulk-OUT EP2 (shell)
src/drivers/icu/    icu.{c,h}, icu_dispatch.S — ICU: ITCM 0xFFFF0000, таблица, EOI +0x480=1
src/drivers/timer/  timer.{c,h} — polling-счётчик 0xE4500000, CAPCOM0 T0/ch7
src/drivers/lcd/    lcd.{c,h} — LCD ILI9341 (MIPI DBI 0xE1000000, backlight PCL 0x84,
                                battery guard PCL 0x90), по умолчанию LCD_BRINGUP_STEP=6
                    fbcon.{c,h} — 8x8 ASCII консоль (30x40) поверх фреймбуфера
src/drivers/kpd/    kpd.{c,h} — клавиатура 0xE4200000 (2x2 матрица, ICU 71 -> IPC_PORT_INPUT)
src/kernel/         main.c, ipc.{c,h}, shell.{c,h}, log.{c,h}, time.{c,h}, mm.{c,h}, irq.h, panic.{c,h}
host/               usb_log_reader.py — хост-ридер лога (EP 0x81) и shell-консоль (-i, EP 0x02)
```

Зависимости — только вниз: `kernel → drivers → platform/arch`;
драйверы между собой не связаны, взаимодействие идёт через `kernel/ipc.{c,h}`
и `kernel/main.c` (poll-циклы в `kmain` запрещены, `AGENTS.md` §7.11).

## Текущее состояние железа

- **Векторы исключений и диспетчер IRQ в ITCM (`0xFFFF0000`, `SCTLR.V=1`, подтверждено на железе `2026-12-14`):**
  в секцию `.itcm` (`VMA 0xFFFF0000`, `LMA` в SDRAM) помещены 64-байтная таблица
  `vector_table`, `icu_dispatcher` (`0xFFFF0040..0xFFFF0140`) и зарезервирован
  `.itcm.text*` для критического по задержке кода; загрузка (`vec=ffff0000`),
  CAPCOM 100 Гц IRQ в `msleep()`, LCD/`fbcon` и IPC отработали на живом телефоне.
- **ICU (`0xE0000000`) очищен и доставляет реальные IRQ:** `0xE0000000..+0x14` —
  SW-триггер, включение/отключение — только приоритетом `0xE0000050 + src*4`,
  EOI — `*0xE0000480 = 1`. Каналы `0..7` CAPCOM0 используют `src=51` (`cc00..07lisr`).
- **CAPCOM (`0xE4000000`) откалиброван на железе:** во внутреннем режиме
  (`T0M=0`, `T0I=7`) счётчик `+0x40` идёт ровно с шагом `1/64` от polling-таймера
  (`poll/cap40 = 64.0000`, при 26 МГц это `406.25 кГц`); при `delta=254`
  измерено ровно `dcap40 = 254.00/тик` (`dpoll = 16256.00/тик`, `~1.6 кГц`).
  Выставлен `CAPCOM_TICK_DELTA = 4063` (~`100.0 Гц`, `10 мс` системный тик).
- **LCD + консоль `fbcon` (подтверждено на железе 2026-12-12):** DBI TX
  (`0xE1000000`) и вывод изображения `SMD`, 1-wire подсветка `PCL 0x84`,
  датчик батареи `PCL 0x90` (без батареи подсветка блокируется) и консоль
  `fbcon` (30×40) работают на железе; DBI RX (`reg04/D3/09`) пока читает нули.
- **Клавиатура `kpd` (`0xE4200000`, 2026-12-13):** драйвер и ICU `71`
  собраны и подключены, но на прогоне 2026-12-13 нажатия кнопок в логах
  пока не появляются (диагностика отложена).
  Детали — в `docs/BRINGUP.md`.

## Правила кода (кратко)

- Только `-mcpu=arm1176jzf-s -marm -march=armv6zk -mfloat-abi=soft`, жёстко
  `-Wall -Wextra -Werror`; запрещённые инструкции ловит `make check`;
- векторы в ITCM `0xFFFF0000` (`SCTLR.V=1`, как в стоке) без включения кэшей
  вслепую; перед DMA — drain write buffer (`c7,c10,4`);
- MMIO — только через аксессоры `platform/mmio.h`, с именем и ссылкой на
  источник факта в комменте; догадки — `/* HYPOTHESIS */` / `TODO(имя)`;
- постоянные буферы драйверов (фреймбуферы и т.п.) — через `kmalloc_aligned()`
  (`kernel/mm.h`); ISR тонкий, лог — кольцевой буфер с выводом из thread context;
- блоки OneNAND 978–1023 не трогать никогда; тест — только через ram-boot;
  `open_psi` (агент/recovery) под нужды ОС не модифицировать.
