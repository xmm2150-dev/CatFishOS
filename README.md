# open_os — bare-metal OS scaffold for PMB8815 / XMM2150 (GT-S5222)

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
make -C dwdtoolsrc/open_os            # сборка, артефакт build/open_os.bin
make -C dwdtoolsrc/open_os check      # + скан запрещённых инструкций (AGENTS §1/§7)

# терминал 1 (лог): ждёт устройство 058b:0041, переживает переподключения
python3 dwdtoolsrc/open_os/host/usb_log_reader.py

# терминал 2 (загрузка и запуск ОС в SDRAM):
openifwd ram-boot -p usb -i dwdtoolsrc/open_os/build/open_os.bin \
    --addr 0x60000000 --entry 0x60000000
```

Цепочка: Boot ROM `0x30` → `open_psi_ram` (SYSRAM, SDRAM проинициализирована
`board.c` агента) → `RAM_WRITE` в SDRAM → `RAM_EXEC`: D-cache off, I-cache
inval, USB soft-disconnect, прыжок в `_start` (`0x60000000`). После этого
USB заново поднимает сама ОС (cold-init DWC2/PHY из `open_psi`) и
переэнумерируется тем же `058b:0041`.

## Структура (кратко; полностью — ARCHITECTURE.md)

```
src/arch/arm1176/   start.S — стеки мод, BSS, вызов kmain
src/platform/       mmio.h — аксессоры MMIO/CP15, базы блоков
src/drivers/usb/    dwc2.{c,h} — DWC2 device, EP0 enumeration, bulk-IN EP1 (лог)
src/drivers/icu/    icu.{c,h}, icu_dispatch.S — ICU: таблица, регистрация, диспетчер
src/drivers/timer/  timer.{c,h} — polling-счётчик 0xE4500000, CAPCOM ch0
src/kernel/         main.c (порядок инициализации, главный цикл), log.{c,h} (кольцевой лог)
host/               usb_log_reader.py — хост-ридер лога (pyusb)
```

Зависимости — только вниз: `kernel → drivers → platform/arch`;
драйверы между собой не связаны, связи проводит `kernel/main.c`.

## Текущее состояние железа

- VBAR (`CP15 c12,c0,0`) проверен на железе (`VBAR_PROBE=2`, `swi_hits=1`);
  `open_os` переведён на собственную таблицу `vector_table` в SDRAM при
  `SCTLR.V=0` (ITCM-слоты агента больше не патчатся).
- ICU + диспетчер (`icu_dispatch.S`) доходят до доставки IRQ источника 49
  (`capcom_timer0`) и `[TICK]`.
- В предыдущем прогоне регистры CAPCOM читались нулями (`post regs 80=0 ...`),
  т.к. не был включён тактовый гейт `CAPCOM_CLC` (`0xE4000000 = 0x100`).
  Добавлены `capcom_clc_enable()` и диагностика `clc`/`SCU+0x10B4`;
  реальная частота CAPCOM после включения CLC подлежит проверке на железе.
  Детали — в `docs/BRINGUP.md`.

## Правила кода (кратко)

- Только `-mcpu=arm1176jzf-s -marm -march=armv6zk -mfloat-abi=soft`, жёстко
  `-Wall -Wextra -Werror`; запрещённые инструкции ловит `make check`;
- векторы через VBAR (`c12,c0,0`, проверено на железе) без включения кэшей
  вслепую; перед DMA — drain write buffer (`c7,c10,4`);
- MMIO — только через аксессоры `platform/mmio.h`, с именем и ссылкой на
  источник факта в комменте; догадки — `/* HYPOTHESIS */` / `TODO(имя)`;
- без malloc в ядре, ISR тонкий (только счётчик/маскировка), лог — кольцевой
  буфер с выводом из главного цикла;
- блоки OneNAND 978–1023 не трогать никогда; тест — только через ram-boot;
  `open_psi` (агент/recovery) под нужды ОС не модифицировать.
