/*
 * fs.h - Freestanding filesystem API (FAT16/FAT32 and exFAT read/write).
 *
 * Mounts over any 512-byte block device (e.g. SDMMC1 microSD). All paths use
 * '/' separators relative to the volume root (leading '/' optional).
 * Uses integer-only arithmetic (no float, no 64-bit division).
 */
#ifndef CATFISHOS_FS_H
#define CATFISHOS_FS_H

#include <stdint.h>

#define FS_SECTOR_SIZE   512U
#define FS_NAME_MAX      64U
#define FS_LABEL_MAX     16U

/* Return codes */
#define FS_OK             0
#define FS_ERR_ARG       -1
#define FS_ERR_IO        -2
#define FS_ERR_NOMOUNT   -3
#define FS_ERR_UNSUP     -4
#define FS_ERR_NOENT     -5
#define FS_ERR_EXIST     -6
#define FS_ERR_NOTDIR    -7
#define FS_ERR_ISDIR     -8
#define FS_ERR_NOSPC     -9
#define FS_ERR_CORRUPT  -10
#define FS_ERR_NAMETOOLONG -11
#define FS_ERR_NOTEMPTY -12

enum fs_type {
    FS_TYPE_NONE  = 0,
    FS_TYPE_FAT16 = 1,
    FS_TYPE_FAT32 = 2,
    FS_TYPE_EXFAT = 3
};

struct blk_dev {
    uint32_t block_count;
    int (*read)(uint32_t lba, uint32_t count, void *buf);
    int (*write)(uint32_t lba, uint32_t count, const void *buf);
};

struct fs_info {
    uint8_t  mounted;
    uint8_t  type;
    uint32_t part_lba;
    uint32_t part_sectors;
    uint32_t cluster_bytes;
    uint32_t total_clusters;
    uint32_t free_clusters;
    char     label[FS_LABEL_MAX];
};

struct fs_dirent {
    char     name[FS_NAME_MAX];
    uint32_t size;
    uint8_t  is_dir;
    uint8_t  attr;
};

/* Mount partition from dev (auto-parses MBR or superfloppy VBR). */
int  fs_mount(const struct blk_dev *dev);
void fs_unmount(void);
int  fs_is_mounted(void);
void fs_get_info(struct fs_info *out);
const char *fs_type_name(uint8_t type);
int  fs_last_err(void);

/* Directory listing and metadata lookup.
 * On return, *count_out holds the number of entries written to out[]
 * (<= max_entries) when out != NULL, or the total directory count when out == NULL. */
int fs_readdir(const char *path, struct fs_dirent *out,
               uint32_t max_entries, uint32_t *count_out);
int fs_stat(const char *path, struct fs_dirent *out);

/* File read/write (append=0 creates/overwrites; append=1 creates/appends). */
int fs_read(const char *path, uint32_t offset, void *buf,
            uint32_t len, uint32_t *bytes_read);
int fs_write(const char *path, const void *buf, uint32_t len, int append);

/* Directory creation and file/empty-directory removal. */
int fs_mkdir(const char *path);
int fs_unlink(const char *path);

#endif /* CATFISHOS_FS_H */
