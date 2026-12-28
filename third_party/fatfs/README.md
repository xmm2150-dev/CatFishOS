# FatFs R0.16

Unmodified upstream sources from ChaN (`http://elm-chan.org/fsw/ff/arc/ff16.zip`,
1-clause BSD-style license in `LICENSE.txt`):

- `ff.c` (single local edit in `sync_fs()` to compute exFAT `PercInUse` with
  32-bit shift/divide instead of `__aeabi_uldivmod` on ARMv6)
- `ff.h`
- `diskio.h`
- `ffunicode.c`

CatFishOS integration files in this directory:

- `ffconf.h` (FAT12/16/32 + exFAT, LFN UTF-8, code page 437, RTC timestamps)
- `diskio.c` (bridges drive 0 to `struct blk_dev`, plus freestanding `memcmp`
  and `strchr` for non-host builds)
