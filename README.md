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

Система доходит до строки `[ICU] high-vector IRQ slot installed` и встаёт
на регистрации источника 49 (запись в регистр приоритетов ICU — главная
гипотеза, не доказана). Детали, словарь лога и следующие шаги диагностики —
в `docs/BRINGUP.md`. CAPCOM-период и EOI `0xF2800014` — открытые TODO там же.

## Правила кода (кратко)

- Только `-mcpu=arm1176jzf-s -marm -march=armv6zk -mfloat-abi=soft`, жёстко
  `-Wall -Wextra -Werror`; запрещённые инструкции ловит `make check`;
- без VBAR (CP15 c12) и без включения кэшей вслепую; перед DMA — drain
  write buffer (`c7,c10,4`);
- MMIO — только через аксессоры `platform/mmio.h`, с именем и ссылкой на
  источник факта в комменте; догадки — `/* HYPOTHESIS */` / `TODO(имя)`;
- без malloc в ядре, ISR тонкий (только счётчик/маскировка), лог — кольцевой
  буфер с выводом из главного цикла;
- блоки OneNAND 978–1023 не трогать никогда; тест — только через ram-boot;
  `open_psi` (агент/recovery) под нужды ОС не модифицировать.
