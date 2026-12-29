/*
 * test_fs.c - Host ASan/UBSan test for CatFishOS fs.c over upstream FatFs R0.16.
 *
 * Tests both FAT32 and exFAT (via f_mkfs in host-only build): mount, info,
 * mkdir, long UTF-8 filenames, multi-cluster write/append/read, stat, readdir,
 * unlink, and error handling.
 */
#include "fs.h"
#include "ff.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void fatfs_set_blkdev(const struct blk_dev *dev);

/* 36 MiB RAM disk (73728 * 512 B) fits FAT16, FAT32, and exFAT cleanly. */
#define RAMDISK_SECTORS 73728U
#define RAMDISK_BYTES   (RAMDISK_SECTORS * FS_SECTOR_SIZE)

static uint8_t *s_disk;

static int ram_read(uint32_t lba, uint32_t count, void *buf) {
    if (lba + count > RAMDISK_SECTORS || lba + count < lba) {
        return -1;
    }
    memcpy(buf, s_disk + (size_t)lba * FS_SECTOR_SIZE, (size_t)count * FS_SECTOR_SIZE);
    return 0;
}

static int ram_write(uint32_t lba, uint32_t count, const void *buf) {
    if (lba + count > RAMDISK_SECTORS || lba + count < lba) {
        return -1;
    }
    memcpy(s_disk + (size_t)lba * FS_SECTOR_SIZE, buf, (size_t)count * FS_SECTOR_SIZE);
    return 0;
}

static const struct blk_dev s_dev = {
    .block_count = RAMDISK_SECTORS,
    .read        = ram_read,
    .write       = ram_write
};

static int mount_from_stack(void) {
    struct blk_dev local = {
        .block_count = RAMDISK_SECTORS,
        .read        = ram_read,
        .write       = ram_write
    };
    return fs_mount(&local);
}

static void clobber_stack(void) {
    volatile uint8_t junk[256];
    for (size_t i = 0U; i < sizeof(junk); i++) {
        junk[i] = 0xAAU;
    }
    (void)junk[0];
}

static void test_volume(BYTE fmt, DWORD au_size, uint8_t expected_type, const char *name) {
    memset(s_disk, 0, RAMDISK_BYTES);
    fatfs_set_blkdev(&s_dev);

    MKFS_PARM opt = {
        .fmt     = fmt,
        .n_fat   = 1,
        .align   = 0,
        .n_root  = 0,
        .au_size = au_size
    };
    static uint8_t work[4096];
    FRESULT fr = f_mkfs("", &opt, work, sizeof(work));
    if (fr != FR_OK) {
        fprintf(stderr, "f_mkfs(%s) failed: fr=%d\n", name, (int)fr);
    }
    assert(fr == FR_OK);

    assert(mount_from_stack() == FS_OK);
    clobber_stack();
    assert(fs_is_mounted() == 1);

    struct fs_info info;
    fs_get_info(&info);
    assert(info.mounted == 1U);
    assert(info.type == expected_type);
    assert(info.cluster_bytes == au_size);
    assert(info.total_clusters > 0U);
    assert(info.free_clusters > 0U);

    /* Create directory and write/append/read a long-named file. */
    assert(fs_mkdir("/CatFishLogs") == FS_OK);
    static const char path[] = "/CatFishLogs/boot_diagnostic_log.txt";
    static const char p1[] = "Hello from CatFishOS ";
    static const char p2[] = "on FatFs R0.16!\n";
    static const char expected[] = "Hello from CatFishOS on FatFs R0.16!\n";

    assert(fs_write(path, p1, (uint32_t)(sizeof(p1) - 1U), 0) == FS_OK);
    assert(fs_write(path, p2, (uint32_t)(sizeof(p2) - 1U), 1) == FS_OK);

    struct fs_dirent st;
    assert(fs_stat(path, &st) == FS_OK);
    assert(st.is_dir == 0U);
    assert(st.size == sizeof(expected) - 1U);
    assert(strcmp(st.name, "boot_diagnostic_log.txt") == 0);

    uint8_t rbuf[128];
    uint32_t br = 0U;
    assert(fs_read(path, 0U, rbuf, sizeof(rbuf), &br) == FS_OK);
    assert(br == sizeof(expected) - 1U);
    assert(memcmp(rbuf, expected, br) == 0);

    /* Offset read check. */
    assert(fs_read(path, 11U, rbuf, 9U, &br) == FS_OK);
    assert(br == 9U);
    assert(memcmp(rbuf, "CatFishOS", 9U) == 0);

    /* Multi-cluster write + overwrite + readback (12 KiB = 3 clusters). */
    static uint8_t big_wr[12288];
    static uint8_t big_rd[12288];
    for (uint32_t i = 0U; i < sizeof(big_wr); i++) {
        big_wr[i] = (uint8_t)((i * 37U + 11U) & 0xFFU);
    }
    assert(fs_write("/big_pattern.bin", big_wr, sizeof(big_wr), 0) == FS_OK);
    assert(fs_read("/big_pattern.bin", 0U, big_rd, sizeof(big_rd), &br) == FS_OK);
    assert(br == sizeof(big_wr));
    assert(memcmp(big_wr, big_rd, sizeof(big_wr)) == 0);

    /* Overwrite to smaller size. */
    assert(fs_write("/big_pattern.bin", "tiny", 4U, 0) == FS_OK);
    assert(fs_stat("/big_pattern.bin", &st) == FS_OK);
    assert(st.size == 4U);

    /* Readdir check on /CatFishLogs. */
    struct fs_dirent des[8];
    uint32_t cnt = 0U;
    assert(fs_readdir("/CatFishLogs", des, 8U, &cnt) == FS_OK);
    assert(cnt == 1U);
    assert(strcmp(des[0].name, "boot_diagnostic_log.txt") == 0);

    /* Unlink file and empty dir; non-empty dir returns error. */
    assert(fs_unlink("/CatFishLogs") != FS_OK);
    assert(fs_unlink(path) == FS_OK);
    assert(fs_stat(path, &st) == FS_ERR_NOENT);
    assert(fs_unlink("/CatFishLogs") == FS_OK);
    assert(fs_unlink("/big_pattern.bin") == FS_OK);

    fs_unmount();
    assert(fs_is_mounted() == 0);
    assert(fs_stat("/", &st) == FS_ERR_NOMOUNT);
    printf("  [ok] %s\n", name);
}

static void test_exfat_corrupt_label(void) {
    memset(s_disk, 0, RAMDISK_BYTES);
    fatfs_set_blkdev(&s_dev);

    MKFS_PARM opt = {
        .fmt     = FM_EXFAT,
        .n_fat   = 1,
        .align   = 0,
        .n_root  = 0,
        .au_size = 4096U
    };
    static uint8_t work[4096];
    assert(f_mkfs("", &opt, work, sizeof(work)) == FR_OK);
    static FATFS tmp_fs;
    memset(&tmp_fs, 0, sizeof(tmp_fs));
    assert(f_mount(&tmp_fs, "", 1) == FR_OK);
    assert(f_setlabel("CATFISH") == FR_OK);
    (void)f_unmount("");

    /* Corrupt XDIR_NumLabel (byte 1 of entry type 0x83) past 11 chars. */
    int patched = 0;
    for (uint32_t sec = 0U; sec < RAMDISK_SECTORS; sec++) {
        uint8_t *p = s_disk + (size_t)sec * FS_SECTOR_SIZE;
        for (uint32_t off = 0U; off < FS_SECTOR_SIZE; off += 32U) {
            if (p[off] == 0x83U && p[off + 1U] == 7U &&
                p[off + 2U] == 'C' && p[off + 3U] == 0U &&
                p[off + 4U] == 'A' && p[off + 5U] == 0U) {
                p[off + 1U] = 200U;
                patched = 1;
                break;
            }
        }
        if (patched) {
            break;
        }
    }
    assert(patched == 1);

    assert(mount_from_stack() == FS_OK);
    assert(fs_is_mounted() == 1);
    struct fs_info info;
    fs_get_info(&info);
    assert(info.type == FS_TYPE_EXFAT);
    fs_unmount();
    printf("  [ok] exFAT corrupt XDIR_NumLabel clamped\n");
}

int main(void) {
    s_disk = (uint8_t *)malloc(RAMDISK_BYTES);
    assert(s_disk != NULL);
    test_volume(FM_FAT,   4096U, FS_TYPE_FAT16, "FAT16/LFN");
    test_volume(FM_FAT32,  512U, FS_TYPE_FAT32, "FAT32/LFN");
    test_volume(FM_EXFAT, 4096U, FS_TYPE_EXFAT, "exFAT/LFN");
    test_exfat_corrupt_label();
    free(s_disk);
    printf("[PASS] test_fs (FatFs R0.16 FAT16 + FAT32 + exFAT LFN, multi-cluster R/W)\n");
    return 0;
}
