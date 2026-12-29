/*
 * diskio.c - FatFs low-level block device glue for CatFishOS.
 *
 * Bridges FatFs physical drive 0 to a registered struct blk_dev (SDMMC1 on
 * hardware, in-memory image in host unit tests).
 */
#include "ff.h"
#include "diskio.h"
#include "fs.h"

#include <stddef.h>

#ifndef CATFISHOS_HOST_TEST
/* Minimal freestanding helpers required by FatFs ff.c. */
int memcmp(const void *a, const void *b, size_t n) {
    const unsigned char *pa = (const unsigned char *)a;
    const unsigned char *pb = (const unsigned char *)b;
    for (size_t i = 0U; i < n; i++) {
        if (pa[i] != pb[i]) {
            return (int)pa[i] - (int)pb[i];
        }
    }
    return 0;
}

char *strchr(const char *s, int c) {
    unsigned char ch = (unsigned char)c;
    while (*s != '\0') {
        if ((unsigned char)*s == ch) {
            return (char *)s;
        }
        s++;
    }
    return (ch == 0U) ? (char *)s : NULL;
}
#endif

static struct blk_dev s_dev;
static int s_has_dev;

void fatfs_set_blkdev(const struct blk_dev *dev) {
    if (dev != NULL) {
        s_dev = *dev;
        s_has_dev = 1;
    } else {
        s_dev.block_count = 0U;
        s_dev.read = NULL;
        s_dev.write = NULL;
        s_has_dev = 0;
    }
}

DSTATUS disk_status(BYTE pdrv) {
    if (pdrv != 0 || !s_has_dev || s_dev.read == NULL) {
        return STA_NOINIT;
    }
    return 0;
}

DSTATUS disk_initialize(BYTE pdrv) {
    return disk_status(pdrv);
}

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count) {
    if (pdrv != 0 || buff == NULL || !s_has_dev || s_dev.read == NULL || count == 0) {
        return RES_PARERR;
    }
    if (s_dev.block_count > 0U &&
        ((uint32_t)sector > s_dev.block_count ||
         (uint32_t)count > s_dev.block_count - (uint32_t)sector)) {
        return RES_PARERR;
    }
    return (s_dev.read((uint32_t)sector, (uint32_t)count, buff) == 0)
               ? RES_OK
               : RES_ERROR;
}

#if FF_FS_READONLY == 0
DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count) {
    if (pdrv != 0 || buff == NULL || !s_has_dev || s_dev.write == NULL || count == 0) {
        return RES_PARERR;
    }
    if (s_dev.block_count > 0U &&
        ((uint32_t)sector > s_dev.block_count ||
         (uint32_t)count > s_dev.block_count - (uint32_t)sector)) {
        return RES_PARERR;
    }
    return (s_dev.write((uint32_t)sector, (uint32_t)count, buff) == 0)
               ? RES_OK
               : RES_ERROR;
}
#endif

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff) {
    if (pdrv != 0 || !s_has_dev) {
        return RES_PARERR;
    }
    switch (cmd) {
    case CTRL_SYNC:
        return RES_OK;
    case GET_SECTOR_COUNT:
        if (buff == NULL) return RES_PARERR;
        *(LBA_t *)buff = (LBA_t)s_dev.block_count;
        return RES_OK;
    case GET_SECTOR_SIZE:
        if (buff == NULL) return RES_PARERR;
        *(WORD *)buff = FS_SECTOR_SIZE;
        return RES_OK;
    case GET_BLOCK_SIZE:
        if (buff == NULL) return RES_PARERR;
        *(DWORD *)buff = 1U;
        return RES_OK;
    default:
        return RES_PARERR;
    }
}
