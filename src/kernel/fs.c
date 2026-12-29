/*
 * fs.c - CatFishOS filesystem wrapper over upstream FatFs R0.16.
 *
 * Provides full FAT12/FAT16/FAT32 + exFAT + LFN (UTF-8) read/write compatibility
 * with hardware RTC timestamps (get_fattime()).
 */
#include "fs.h"
#include "arch_irq.h"
#include "ff.h"
#ifndef CATFISHOS_HOST_TEST
#include "rtc.h"
#include "thread.h"
#endif

#include <stddef.h>
#include <stdint.h>

extern void fatfs_set_blkdev(const struct blk_dev *dev);

static FATFS s_fatfs;
static FIL   s_fil;
static DIR   s_dir;
static FILINFO s_fno;
static struct fs_info s_info;
static int s_last_fr;
static uint8_t s_fs_busy;

static int fs_lock(void) {
    for (;;) {
        uint32_t flags = irq_save();
        if (s_fs_busy == 0U) {
            s_fs_busy = 1U;
            irq_restore(flags);
            return 0;
        }
        irq_restore(flags);
#ifndef CATFISHOS_HOST_TEST
        if (sched_is_running() && irq_enabled() && !sched_is_preempt_locked()) {
            thread_sleep_ms(1U);
            continue;
        }
#endif
        return -1;
    }
}

static void fs_unlock(void) {
    uint32_t flags = irq_save();
    s_fs_busy = 0U;
    irq_restore(flags);
}

static int fr_to_rc(FRESULT fr);

int fs_last_err(void) {
    return s_last_fr;
}

static void fs_zero(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0U; i < n; i++) {
        p[i] = 0U;
    }
}

static void fs_copy_str(char *dst, size_t dst_sz, const char *src) {
    if (dst_sz == 0U) {
        return;
    }
    size_t i = 0U;
    while (i + 1U < dst_sz && src[i] != '\0') {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static int fr_to_rc(FRESULT fr) {
    s_last_fr = (int)fr;
    switch (fr) {
    case FR_OK:                  return FS_OK;
    case FR_DISK_ERR:
    case FR_INT_ERR:
    case FR_NOT_READY:           return FS_ERR_IO;
    case FR_NO_FILE:
    case FR_NO_PATH:             return FS_ERR_NOENT;
    case FR_INVALID_NAME:
    case FR_INVALID_PARAMETER:   return FS_ERR_ARG;
    case FR_DENIED:              return FS_ERR_EXIST;
    case FR_EXIST:               return FS_ERR_EXIST;
    case FR_NO_FILESYSTEM:       return FS_ERR_UNSUP;
    case FR_INVALID_DRIVE:       return FS_ERR_NOMOUNT;
    default:                     return FS_ERR_IO;
    }
}

/* FatFs RTC hook: bitfield [31:25]=year-1980, [24:21]=mon, [20:16]=day,
 * [15:11]=hour, [10:5]=min, [4:0]=sec/2. */
DWORD get_fattime(void) {
#ifdef CATFISHOS_HOST_TEST
    uint16_t year = 2026U;
    uint8_t month = 12U, day = 28U, hh = 12U, mm = 0U, ss = 0U;
#else
    uint16_t year = 2026U;
    uint8_t month = 1U, day = 1U, wday = 0U, hh = 0U, mm = 0U, ss = 0U;
    rtc_get_datetime(&year, &month, &day, &wday, &hh, &mm, &ss);
    if (year < 1980U) {
        year = 2026U;
    }
    if (month < 1U || month > 12U) {
        month = 1U;
    }
    if (day < 1U || day > 31U) {
        day = 1U;
    }
#endif
    return ((DWORD)(year - 1980U) << 25) |
           ((DWORD)month << 21) |
           ((DWORD)day << 16) |
           ((DWORD)hh << 11) |
           ((DWORD)mm << 5) |
           ((DWORD)(ss >> 1));
}

int fs_mount(const struct blk_dev *dev) {
    if (fs_lock() != 0) {
        return FS_ERR_IO;
    }
    if (s_info.mounted) {
        (void)f_unmount("");
    }
    fatfs_set_blkdev(NULL);
    fs_zero(&s_info, sizeof(s_info));
    if (dev == NULL || dev->read == NULL || dev->write == NULL) {
        fs_unlock();
        return FS_ERR_ARG;
    }
    fatfs_set_blkdev(dev);
    FRESULT fr = f_mount(&s_fatfs, "", 1);
    if (fr != FR_OK) {
        fatfs_set_blkdev(NULL);
        fs_unlock();
        return fr_to_rc(fr);
    }

    fs_zero(&s_info, sizeof(s_info));
    s_info.mounted = 1U;
    switch (s_fatfs.fs_type) {
    case FS_FAT12:
    case FS_FAT16: s_info.type = FS_TYPE_FAT16; break;
    case FS_FAT32: s_info.type = FS_TYPE_FAT32; break;
    case FS_EXFAT: s_info.type = FS_TYPE_EXFAT; break;
    default:       s_info.type = FS_TYPE_NONE;  break;
    }
    s_info.part_lba = (uint32_t)s_fatfs.volbase;
    s_info.cluster_bytes = (uint32_t)s_fatfs.csize << 9;
    s_info.total_clusters = (s_fatfs.n_fatent > 2U) ? (uint32_t)(s_fatfs.n_fatent - 2U) : 0U;
    s_info.part_sectors = dev->block_count;

    DWORD free_clst = 0U;
    FATFS *fs_ptr = NULL;
    if (f_getfree("", &free_clst, &fs_ptr) == FR_OK) {
        s_info.free_clusters = (uint32_t)free_clst;
    }
#if FF_USE_LABEL
    static char lbl[48];
    DWORD vsn = 0U;
    fs_zero(lbl, sizeof(lbl));
    if (f_getlabel("", lbl, &vsn) == FR_OK && lbl[0] != '\0') {
        fs_copy_str(s_info.label, sizeof(s_info.label), lbl);
    } else {
        fs_copy_str(s_info.label, sizeof(s_info.label), fs_type_name(s_info.type));
    }
#else
    fs_copy_str(s_info.label, sizeof(s_info.label), fs_type_name(s_info.type));
#endif
    fs_unlock();
    return FS_OK;
}

void fs_unmount(void) {
    if (fs_lock() != 0) {
        return;
    }
    if (s_info.mounted) {
        (void)f_unmount("");
    }
    fatfs_set_blkdev(NULL);
    fs_zero(&s_info, sizeof(s_info));
    fs_unlock();
}

int fs_is_mounted(void) {
    return s_info.mounted ? 1 : 0;
}

void fs_get_info(struct fs_info *out) {
    if (out != NULL) {
        *out = s_info;
    }
}

const char *fs_type_name(uint8_t type) {
    switch (type) {
    case FS_TYPE_FAT16: return "FAT16";
    case FS_TYPE_FAT32: return "FAT32";
    case FS_TYPE_EXFAT: return "exFAT";
    default:            return "none";
    }
}

int fs_readdir(const char *path, struct fs_dirent *out,
               uint32_t max_entries, uint32_t *count_out) {
    if (!s_info.mounted) {
        return FS_ERR_NOMOUNT;
    }
    if (fs_lock() != 0) {
        return FS_ERR_IO;
    }
    if (!s_info.mounted) {
        fs_unlock();
        return FS_ERR_NOMOUNT;
    }
    const char *p = (path != NULL && path[0] != '\0') ? path : "/";
    FRESULT fr = f_opendir(&s_dir, p);
    if (fr != FR_OK) {
        fs_unlock();
        return fr_to_rc(fr);
    }
    uint32_t count = 0U;
    uint32_t written = 0U;
    for (;;) {
        fr = f_readdir(&s_dir, &s_fno);
        if (fr != FR_OK || s_fno.fname[0] == '\0') {
            break;
        }
        if (out != NULL && written < max_entries) {
            fs_copy_str(out[written].name, FS_NAME_MAX, s_fno.fname);
            out[written].size = (uint32_t)s_fno.fsize;
            out[written].is_dir = ((s_fno.fattrib & AM_DIR) != 0) ? 1U : 0U;
            out[written].attr = (uint8_t)s_fno.fattrib;
            written++;
        }
        count++;
    }
    (void)f_closedir(&s_dir);
    if (count_out != NULL) {
        *count_out = (out != NULL) ? written : count;
    }
    fs_unlock();
    return fr_to_rc(fr);
}

int fs_stat(const char *path, struct fs_dirent *out) {
    if (!s_info.mounted) {
        return FS_ERR_NOMOUNT;
    }
    if (path == NULL || out == NULL) {
        return FS_ERR_ARG;
    }
    if (path[0] == '\0' || (path[0] == '/' && path[1] == '\0')) {
        fs_copy_str(out->name, FS_NAME_MAX, "/");
        out->size = 0U;
        out->is_dir = 1U;
        out->attr = AM_DIR;
        return FS_OK;
    }
    if (fs_lock() != 0) {
        return FS_ERR_IO;
    }
    if (!s_info.mounted) {
        fs_unlock();
        return FS_ERR_NOMOUNT;
    }
    FRESULT fr = f_stat(path, &s_fno);
    if (fr != FR_OK) {
        fs_unlock();
        return fr_to_rc(fr);
    }
    fs_copy_str(out->name, FS_NAME_MAX, s_fno.fname);
    out->size = (uint32_t)s_fno.fsize;
    out->is_dir = ((s_fno.fattrib & AM_DIR) != 0) ? 1U : 0U;
    out->attr = (uint8_t)s_fno.fattrib;
    fs_unlock();
    return FS_OK;
}

int fs_read(const char *path, uint32_t offset, void *buf,
            uint32_t len, uint32_t *bytes_read) {
    if (bytes_read != NULL) {
        *bytes_read = 0U;
    }
    if (!s_info.mounted) {
        return FS_ERR_NOMOUNT;
    }
    if (path == NULL || (buf == NULL && len > 0U)) {
        return FS_ERR_ARG;
    }
    if (fs_lock() != 0) {
        return FS_ERR_IO;
    }
    if (!s_info.mounted) {
        fs_unlock();
        return FS_ERR_NOMOUNT;
    }
    FRESULT fr = f_open(&s_fil, path, FA_READ);
    if (fr != FR_OK) {
        fs_unlock();
        return fr_to_rc(fr);
    }
    if (offset > 0U) {
        fr = f_lseek(&s_fil, (FSIZE_t)offset);
        if (fr != FR_OK) {
            (void)f_close(&s_fil);
            fs_unlock();
            return fr_to_rc(fr);
        }
    }
    UINT br = 0U;
    fr = (len > 0U) ? f_read(&s_fil, buf, (UINT)len, &br) : FR_OK;
    (void)f_close(&s_fil);
    if (bytes_read != NULL) {
        *bytes_read = (uint32_t)br;
    }
    fs_unlock();
    return fr_to_rc(fr);
}

int fs_write(const char *path, const void *buf, uint32_t len, int append) {
    if (!s_info.mounted) {
        return FS_ERR_NOMOUNT;
    }
    if (path == NULL || (buf == NULL && len > 0U)) {
        return FS_ERR_ARG;
    }
    if (fs_lock() != 0) {
        return FS_ERR_IO;
    }
    if (!s_info.mounted) {
        fs_unlock();
        return FS_ERR_NOMOUNT;
    }
    BYTE mode = append ? (FA_OPEN_APPEND | FA_WRITE) : (FA_CREATE_ALWAYS | FA_WRITE);
    FRESULT fr = f_open(&s_fil, path, mode);
    if (fr != FR_OK) {
        fs_unlock();
        return fr_to_rc(fr);
    }
    UINT bw = 0U;
    if (len > 0U) {
        fr = f_write(&s_fil, buf, (UINT)len, &bw);
    }
    FRESULT cr = f_close(&s_fil);
    fs_unlock();
    if (fr != FR_OK) {
        return fr_to_rc(fr);
    }
    if (cr != FR_OK) {
        return fr_to_rc(cr);
    }
    return (bw == (UINT)len) ? FS_OK : FS_ERR_NOSPC;
}

int fs_mkdir(const char *path) {
    if (!s_info.mounted) {
        return FS_ERR_NOMOUNT;
    }
    if (path == NULL || path[0] == '\0') {
        return FS_ERR_ARG;
    }
    if (fs_lock() != 0) {
        return FS_ERR_IO;
    }
    if (!s_info.mounted) {
        fs_unlock();
        return FS_ERR_NOMOUNT;
    }
    int rc = fr_to_rc(f_mkdir(path));
    fs_unlock();
    return rc;
}

int fs_unlink(const char *path) {
    if (!s_info.mounted) {
        return FS_ERR_NOMOUNT;
    }
    if (path == NULL || path[0] == '\0') {
        return FS_ERR_ARG;
    }
    if (fs_lock() != 0) {
        return FS_ERR_IO;
    }
    if (!s_info.mounted) {
        fs_unlock();
        return FS_ERR_NOMOUNT;
    }
    int rc = fr_to_rc(f_unlink(path));
    fs_unlock();
    return rc;
}
