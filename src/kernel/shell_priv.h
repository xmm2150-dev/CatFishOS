/*
 * shell_priv.h - Shared internal helpers and command prototypes for shell_*.c.
 */
#ifndef CATFISHOS_SHELL_PRIV_H
#define CATFISHOS_SHELL_PRIV_H

#include "shell.h"
#include "log.h"

#include <stddef.h>
#include <stdint.h>

#define SHELL_LINE_MAX      128U
#define SHELL_MAX_TOKENS    20U
#define SHELL_RD_MAX        32U
#define SHELL_DSP_BASE      0xE3300000U
#define SHELL_PMU_SYNC_BASE 0xE03000E0U

static inline int str_eq(const char *a, const char *b) {
    while (*a != '\0' && *b != '\0') {
        if (*a != *b) {
            return 0;
        }
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0') ? 1 : 0;
}

static inline const char *skip_ws(const char *p) {
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    return p;
}

static inline void fmt_hex8(char out[3], uint8_t v) {
    static const char hex[] = "0123456789abcdef";
    out[0] = hex[(v >> 4) & 0xFU];
    out[1] = hex[v & 0xFU];
    out[2] = '\0';
}

static inline void fmt_hex16(char out[5], uint16_t v) {
    static const char hex[] = "0123456789abcdef";
    for (int i = 3; i >= 0; i--) {
        out[i] = hex[v & 0xFU];
        v >>= 4;
    }
    out[4] = '\0';
}

static inline void fmt_hex32(char out[9], uint32_t v) {
    static const char hex[] = "0123456789abcdef";
    for (int i = 7; i >= 0; i--) {
        out[i] = hex[v & 0xFU];
        v >>= 4;
    }
    out[8] = '\0';
}

static inline int parse_u32_hex(const char *s, uint32_t *out) {
    if (s == NULL || *s == '\0') {
        return -1;
    }
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
        if (*s == '\0') {
            return -1;
        }
    }
    uint32_t val = 0U;
    uint32_t digits = 0U;
    for (; *s != '\0'; s++) {
        uint32_t d;
        char c = *s;
        if (c >= '0' && c <= '9') {
            d = (uint32_t)(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            d = (uint32_t)(c - 'a') + 10U;
        } else if (c >= 'A' && c <= 'F') {
            d = (uint32_t)(c - 'A') + 10U;
        } else {
            return -1;
        }
        if (digits >= 8U) {
            return -1;
        }
        val = (val << 4) | d;
        digits++;
    }
    *out = val;
    return 0;
}

static inline int parse_u32_dec(const char *s, uint32_t *out) {
    if (s == NULL || *s == '\0') {
        return -1;
    }
    uint32_t val = 0U;
    for (; *s != '\0'; s++) {
        if (*s < '0' || *s > '9') {
            return -1;
        }
        uint32_t d = (uint32_t)(*s - '0');
        if (val > (0xFFFFFFFFU - d) / 10U) {
            return -1;
        }
        val = val * 10U + d;
    }
    *out = val;
    return 0;
}

#if CATFISHOS_CONFIG_AUDIO
int shell_cmd_audio(int argc, char *argv[]);
#endif
#if CATFISHOS_CONFIG_FMR
int shell_cmd_fmr(int argc, char *argv[]);
#endif
#if CATFISHOS_CONFIG_WIFI
int shell_cmd_wifi(int argc, char *argv[]);
#endif
#if CATFISHOS_CONFIG_BT
int  shell_cmd_bt(int argc, char *argv[]);
int  shell_bt_diag_cmd(int argc, char *argv[]);
struct bt_state;
struct bt_scan_dev;
void shell_bt_log_hex(const char *tag, const uint8_t *buf, uint32_t len);
void shell_bt_log_unexp(const struct bt_state *st);
void shell_bt_log_scan_devs(const struct bt_scan_dev *devs, uint32_t cnt);
#endif
#if CATFISHOS_CONFIG_SD
int shell_cmd_sd(int argc, char *argv[]);
int shell_cmd_fs(int argc, char *argv[]);
#endif
#if CATFISHOS_CONFIG_GSM_RX
int shell_cmd_gsm(int argc, char *argv[]);
#endif

#endif /* CATFISHOS_SHELL_PRIV_H */
