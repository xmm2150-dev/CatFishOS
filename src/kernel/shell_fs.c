/*
 * shell_fs.c - Shell commands for microSD FAT16/32 and exFAT access (CONFIG_SD=1).
 */
#include "shell_priv.h"

#include "fs.h"
#include "mm.h"
#include "sd.h"
#include "time.h"

#include <stddef.h>

#define FS_SHELL_MAX_DIRENTS 32U
#define FS_SHELL_BUF_SIZE    1024U

static struct fs_dirent s_dirents[FS_SHELL_MAX_DIRENTS];
static uint8_t s_fs_buf[FS_SHELL_BUF_SIZE];
static struct blk_dev s_sd_dev;

static int sd_blk_read(uint32_t lba, uint32_t count, void *buf) {
    return sd_read_blocks(lba, count, buf);
}

static int sd_blk_write(uint32_t lba, uint32_t count, const void *buf) {
    return sd_write_blocks(lba, count, buf);
}

static int fs_do_mount(void) {
    struct sd_info si;
    sd_get_info(&si);
    if (!si.initialized) {
        sd_set_pinmux(1);
        int irc = sd_init();
        if (irc != SD_OK) {
            klogf("[FS] sd init failed rc=%d\n", irc);
            return irc;
        }
        (void)sd_set_bus_width(4U);
        (void)sd_set_dma_mode(1);
        (void)sd_set_acmd12_mode(1);
        (void)sd_set_irq_mode(1);
        if (sd_set_high_speed(1) != SD_OK) {
            (void)sd_set_clk_hz(24000000U);
        }
        sd_get_info(&si);
    }
    s_sd_dev.block_count = si.block_count;
    s_sd_dev.read        = sd_blk_read;
    s_sd_dev.write       = sd_blk_write;
    int rc = fs_mount(&s_sd_dev);
    if (rc != FS_OK) {
        klogf("[FS] mount failed rc=%d fr=%d\n", rc, fs_last_err());
        return rc;
    }
    struct fs_info fi;
    fs_get_info(&fi);
    uint32_t ckb = fi.cluster_bytes >> 10;
    klogf("[FS] mounted %s label='%s' part_lba=%u secs=%u clus=%uKiB free=%u/%u\n",
          fs_type_name(fi.type), fi.label, (unsigned)fi.part_lba,
          (unsigned)fi.part_sectors, (unsigned)ckb,
          (unsigned)fi.free_clusters, (unsigned)fi.total_clusters);
    return 0;
}

static void fs_dump_hex(const uint8_t *buf, uint32_t len) {
    static const char lut[] = "0123456789abcdef";
    char line[16U * 3U + 1U];
    for (uint32_t off = 0U; off < len; off += 16U) {
        uint32_t n = len - off;
        if (n > 16U) {
            n = 16U;
        }
        uint32_t pos = 0U;
        for (uint32_t i = 0U; i < n; i++) {
            if (i > 0U) {
                line[pos++] = ' ';
            }
            line[pos++] = lut[(buf[off + i] >> 4) & 0x0FU];
            line[pos++] = lut[buf[off + i] & 0x0FU];
        }
        line[pos] = '\0';
        klogf("  %x: %s\n", (unsigned)off, line);
    }
}

static uint32_t fs_join_args(int start, int argc, char *argv[],
                             char *out, uint32_t out_sz) {
    uint32_t pos = 0U;
    for (int i = start; i < argc; i++) {
        if (i > start && pos + 1U < out_sz) {
            out[pos++] = ' ';
        }
        const char *s = argv[i];
        while (*s != '\0' && pos + 1U < out_sz) {
            out[pos++] = *s++;
        }
    }
    if (pos + 1U < out_sz) {
        out[pos++] = '\n';
    }
    out[pos] = '\0';
    return pos;
}

static int fs_buf_eq(const uint8_t *a, const char *b, uint32_t len) {
    for (uint32_t i = 0U; i < len; i++) {
        if (a[i] != (uint8_t)b[i]) {
            return 0;
        }
    }
    return 1;
}

int shell_cmd_fs(int argc, char *argv[]) {
    if (argc < 2 || str_eq(argv[1], "info")) {
        struct fs_info fi;
        fs_get_info(&fi);
        if (!fi.mounted) {
            klogf("[FS] not mounted (run 'fs mount')\n");
            return 0;
        }
        uint32_t ckb = fi.cluster_bytes >> 10;
        klogf("[FS] %s label='%s' part_lba=%u secs=%u clus=%uKiB free=%u/%u\n",
              fs_type_name(fi.type), fi.label, (unsigned)fi.part_lba,
              (unsigned)fi.part_sectors, (unsigned)ckb,
              (unsigned)fi.free_clusters, (unsigned)fi.total_clusters);
        return 0;
    }
    if (str_eq(argv[1], "mount")) {
        return fs_do_mount();
    }
    if (str_eq(argv[1], "unmount")) {
        fs_unmount();
        klogf("[FS] unmounted\n");
        return 0;
    }
    if (str_eq(argv[1], "ls")) {
        const char *path = (argc >= 3) ? argv[2] : "/";
        uint32_t cnt = 0U;
        int rc = fs_readdir(path, s_dirents, FS_SHELL_MAX_DIRENTS, &cnt);
        if (rc != FS_OK) {
            klogf("[FS] ls '%s' rc=%d fr=%d\n", path, rc, fs_last_err());
            return rc;
        }
        uint32_t shown = (cnt < FS_SHELL_MAX_DIRENTS) ? cnt : FS_SHELL_MAX_DIRENTS;
        for (uint32_t i = 0U; i < shown; i++) {
            klogf("  %c %u %s\n",
                  s_dirents[i].is_dir ? 'd' : '-',
                  (unsigned)s_dirents[i].size,
                  s_dirents[i].name);
        }
        klogf("[FS] %u item(s)\n", (unsigned)cnt);
        return 0;
    }
    if (str_eq(argv[1], "cat")) {
        if (argc < 3) {
            klogf("[FS] usage: fs cat <path> [max_bytes]\n");
            return -1;
        }
        uint32_t max_b = FS_SHELL_BUF_SIZE - 1U;
        if (argc >= 4 && parse_u32_dec(argv[3], &max_b) != 0) {
            return -1;
        }
        if (max_b >= FS_SHELL_BUF_SIZE) {
            max_b = FS_SHELL_BUF_SIZE - 1U;
        }
        uint32_t got = 0U;
        int rc = fs_read(argv[2], 0U, s_fs_buf, max_b, &got);
        if (rc != FS_OK) {
            klogf("[FS] cat '%s' rc=%d\n", argv[2], rc);
            return rc;
        }
        for (uint32_t i = 0U; i < got; i++) {
            uint8_t c = s_fs_buf[i];
            if ((c < 0x20U && c != '\n' && c != '\r' && c != '\t') || c > 0x7EU) {
                s_fs_buf[i] = '.';
            }
        }
        s_fs_buf[got] = '\0';
        klogf("%s\n[FS] (%u B)\n", (const char *)s_fs_buf, (unsigned)got);
        return 0;
    }
    if (str_eq(argv[1], "hexdump")) {
        if (argc < 3) {
            klogf("[FS] usage: fs hexdump <path> [len]\n");
            return -1;
        }
        uint32_t max_b = 128U;
        if (argc >= 4 && parse_u32_dec(argv[3], &max_b) != 0) {
            return -1;
        }
        if (max_b > FS_SHELL_BUF_SIZE) {
            max_b = FS_SHELL_BUF_SIZE;
        }
        uint32_t got = 0U;
        int rc = fs_read(argv[2], 0U, s_fs_buf, max_b, &got);
        if (rc != FS_OK) {
            klogf("[FS] hexdump '%s' rc=%d\n", argv[2], rc);
            return rc;
        }
        fs_dump_hex(s_fs_buf, got);
        klogf("[FS] (%u B)\n", (unsigned)got);
        return 0;
    }
    if (str_eq(argv[1], "write") || str_eq(argv[1], "append")) {
        if (argc < 4) {
            klogf("[FS] usage: fs %s <path> <text...>\n", argv[1]);
            return -1;
        }
        int append = str_eq(argv[1], "append") ? 1 : 0;
        uint32_t n = fs_join_args(3, argc, argv, (char *)s_fs_buf, FS_SHELL_BUF_SIZE);
        int rc = fs_write(argv[2], s_fs_buf, n, append);
        klogf("[FS] %s '%s' %uB rc=%d\n", argv[1], argv[2], (unsigned)n, rc);
        return rc;
    }
    if (str_eq(argv[1], "mkdir")) {
        if (argc < 3) {
            klogf("[FS] usage: fs mkdir <path>\n");
            return -1;
        }
        int rc = fs_mkdir(argv[2]);
        klogf("[FS] mkdir '%s' rc=%d\n", argv[2], rc);
        return rc;
    }
    if (str_eq(argv[1], "rm")) {
        if (argc < 3) {
            klogf("[FS] usage: fs rm <path>\n");
            return -1;
        }
        int rc = fs_unlink(argv[2]);
        klogf("[FS] rm '%s' rc=%d\n", argv[2], rc);
        return rc;
    }
    if (str_eq(argv[1], "selftest")) {
        static const char p1[] = "catfish_test.txt";
        static const char msg1[] = "CatFishOS SD write ";
        static const char msg2[] = "OK!\n";
        static const char both[] = "CatFishOS SD write OK!\n";
        int rc = fs_write(p1, msg1, sizeof(msg1) - 1U, 0);
        if (rc != FS_OK) {
            klogf("[FS] selftest write rc=%d fr=%d\n", rc, fs_last_err());
            return rc;
        }
        rc = fs_write(p1, msg2, sizeof(msg2) - 1U, 1);
        if (rc != FS_OK) {
            klogf("[FS] selftest append rc=%d\n", rc);
            return rc;
        }
        uint32_t got = 0U;
        rc = fs_read(p1, 0U, s_fs_buf, FS_SHELL_BUF_SIZE, &got);
        int ok = (rc == FS_OK && got == sizeof(both) - 1U &&
                  fs_buf_eq(s_fs_buf, both, got));
        int rrc = fs_unlink(p1);
        klogf("[FS] selftest match=%d got=%u rm_rc=%d\n",
              ok, (unsigned)got, rrc);
        return (ok && rrc == FS_OK) ? 0 : -1;
    }
    if (str_eq(argv[1], "bench")) {
        static const char path[] = "catfish_bench.bin";
        uint32_t kib = 256U;
        if (argc >= 3 && (parse_u32_dec(argv[2], &kib) != 0 || kib == 0U)) {
            klogf("[FS] usage: fs bench [kib]\n");
            return -1;
        }
        if (kib > 2048U) {
            kib = 2048U;
        }
        uint32_t bytes = kib * 1024U;
        uint8_t *buf = (uint8_t *)kmalloc_aligned(bytes, 32U);
        if (buf == NULL) {
            klogf("[FS] bench alloc %u KiB failed\n", (unsigned)kib);
            return -1;
        }
        for (uint32_t i = 0U; i < bytes; i++) {
            buf[i] = (uint8_t)((i * 13U + 7U) & 0xFFU);
        }
        uint32_t t0 = uptime_ms();
        int wrc = fs_write(path, buf, bytes, 0);
        uint32_t wdt = uptime_ms() - t0;
        if (wrc != FS_OK) {
            kfree(buf);
            klogf("[FS] bench write rc=%d fr=%d\n", wrc, fs_last_err());
            return wrc;
        }
        buf[0] ^= 0xFFU;
        uint32_t got = 0U;
        t0 = uptime_ms();
        int rrc = fs_read(path, 0U, buf, bytes, &got);
        uint32_t rdt = uptime_ms() - t0;
        int ok = (rrc == FS_OK && got == bytes);
        for (uint32_t i = 0U; ok && i < bytes; i++) {
            if (buf[i] != (uint8_t)((i * 13U + 7U) & 0xFFU)) {
                ok = 0;
            }
        }
        kfree(buf);
        int urc = fs_unlink(path);
        uint32_t wkbps = (wdt > 0U) ? ((kib * 1000U) / wdt) : 0U;
        uint32_t rkbps = (rdt > 0U) ? ((kib * 1000U) / rdt) : 0U;
        klogf("[FS] bench %u KiB: wr=%ums (%u KiB/s) rd=%ums (%u KiB/s) ok=%d rm=%d\n",
              (unsigned)kib, (unsigned)wdt, (unsigned)wkbps,
              (unsigned)rdt, (unsigned)rkbps, ok, urc);
        return (ok && urc == FS_OK) ? 0 : -1;
    }
    klogf("[FS] usage: fs [mount|unmount|info|ls [p]|cat <p> [n]|hexdump <p> [n]|write <p> <t>|append <p> <t>|mkdir <p>|rm <p>|selftest|bench [kib]]\n");
    return -1;
}
