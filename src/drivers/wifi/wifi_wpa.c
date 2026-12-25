/*
 * wifi_wpa.c - Freestanding SHA-1, HMAC-SHA1, PBKDF2-SHA1, IEEE 802.11i
 * PRF-384, RFC 3394 AES-128 Key Unwrap, RSN IE builder, and GTK KDE parser.
 */
#include "wifi_wpa.h"

#include "ath6kl_proto.h"

/* ---------- Small freestanding byte helpers ---------- */

static void wpa_zero(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0U; i < n; i++) {
        p[i] = 0U;
    }
}

static void wpa_copy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0U; i < n; i++) {
        d[i] = s[i];
    }
}

static int wpa_mem_cmp(const uint8_t *a, const uint8_t *b, size_t n) {
    for (size_t i = 0U; i < n; i++) {
        if (a[i] != b[i]) {
            return (a[i] < b[i]) ? -1 : 1;
        }
    }
    return 0;
}

static uint32_t get_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) |
           (uint32_t)p[3];
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFFU);
    p[1] = (uint8_t)((v >> 16) & 0xFFU);
    p[2] = (uint8_t)((v >> 8) & 0xFFU);
    p[3] = (uint8_t)(v & 0xFFU);
}

static uint32_t rotl32(uint32_t x, uint32_t n) {
    return (x << n) | (x >> (32U - n));
}

/* ---------- FIPS 180-4 SHA-1 ---------- */

struct sha1_ctx {
    uint32_t h[5];
    uint32_t len_lo;
    uint32_t len_hi;
    uint8_t  buf[64];
    uint32_t buf_len;
};

static void sha1_init(struct sha1_ctx *ctx) {
    ctx->h[0] = 0x67452301U;
    ctx->h[1] = 0xEFCDAB89U;
    ctx->h[2] = 0x98BADCFEU;
    ctx->h[3] = 0x10325476U;
    ctx->h[4] = 0xC3D2E1F0U;
    ctx->len_lo = 0U;
    ctx->len_hi = 0U;
    ctx->buf_len = 0U;
}

static void sha1_compress(uint32_t h[5], const uint8_t block[64]) {
    uint32_t w[16];
    for (uint32_t i = 0U; i < 16U; i++) {
        w[i] = get_be32(block + (i * 4U));
    }

    uint32_t a = h[0];
    uint32_t b = h[1];
    uint32_t c = h[2];
    uint32_t d = h[3];
    uint32_t e = h[4];

    for (uint32_t i = 0U; i < 80U; i++) {
        uint32_t s = i & 15U;
        if (i >= 16U) {
            w[s] = rotl32(w[(s + 13U) & 15U] ^ w[(s + 8U) & 15U] ^
                          w[(s + 2U) & 15U] ^ w[s], 1U);
        }
        uint32_t f, k;
        if (i < 20U) {
            f = (b & c) | ((~b) & d);
            k = 0x5A827999U;
        } else if (i < 40U) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1U;
        } else if (i < 60U) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDCU;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6U;
        }
        uint32_t temp = rotl32(a, 5U) + f + e + k + w[s];
        e = d;
        d = c;
        c = rotl32(b, 30U);
        b = a;
        a = temp;
    }

    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
}

static void sha1_update(struct sha1_ctx *ctx, const uint8_t *data, size_t len) {
    uint32_t bits_lo = (uint32_t)(len << 3);
    uint32_t new_lo = ctx->len_lo + bits_lo;
    if (new_lo < ctx->len_lo) {
        ctx->len_hi++;
    }
    ctx->len_lo = new_lo;
    ctx->len_hi += (uint32_t)(len >> 29);

    while (len > 0U) {
        size_t space = 64U - ctx->buf_len;
        size_t take = (len < space) ? len : space;
        wpa_copy(ctx->buf + ctx->buf_len, data, take);
        ctx->buf_len += (uint32_t)take;
        data += take;
        len -= take;
        if (ctx->buf_len == 64U) {
            sha1_compress(ctx->h, ctx->buf);
            ctx->buf_len = 0U;
        }
    }
}

static void sha1_final(struct sha1_ctx *ctx, uint8_t out[WIFI_WPA_SHA1_LEN]) {
    uint32_t lo = ctx->len_lo;
    uint32_t hi = ctx->len_hi;

    ctx->buf[ctx->buf_len++] = 0x80U;
    if (ctx->buf_len > 56U) {
        while (ctx->buf_len < 64U) {
            ctx->buf[ctx->buf_len++] = 0U;
        }
        sha1_compress(ctx->h, ctx->buf);
        ctx->buf_len = 0U;
    }
    while (ctx->buf_len < 56U) {
        ctx->buf[ctx->buf_len++] = 0U;
    }
    put_be32(ctx->buf + 56U, hi);
    put_be32(ctx->buf + 60U, lo);
    sha1_compress(ctx->h, ctx->buf);

    for (uint32_t i = 0U; i < 5U; i++) {
        put_be32(out + (i * 4U), ctx->h[i]);
    }
}

void wifi_sha1(const uint8_t *data, size_t len, uint8_t out[WIFI_WPA_SHA1_LEN]) {
    struct sha1_ctx ctx;
    sha1_init(&ctx);
    if (data != NULL && len > 0U) {
        sha1_update(&ctx, data, len);
    }
    sha1_final(&ctx, out);
}

/* ---------- RFC 2104 HMAC-SHA1 ---------- */

static void hmac_sha1_prepare(const uint8_t *key, size_t key_len,
                              struct sha1_ctx *ipad_ctx,
                              struct sha1_ctx *opad_ctx) {
    uint8_t kblock[64];
    wpa_zero(kblock, sizeof(kblock));
    if (key != NULL && key_len > 0U) {
        if (key_len > 64U) {
            wifi_sha1(key, key_len, kblock);
        } else {
            wpa_copy(kblock, key, key_len);
        }
    }

    uint8_t pad[64];
    for (uint32_t i = 0U; i < 64U; i++) {
        pad[i] = (uint8_t)(kblock[i] ^ 0x36U);
    }
    sha1_init(ipad_ctx);
    sha1_update(ipad_ctx, pad, 64U);

    for (uint32_t i = 0U; i < 64U; i++) {
        pad[i] = (uint8_t)(kblock[i] ^ 0x5CU);
    }
    sha1_init(opad_ctx);
    sha1_update(opad_ctx, pad, 64U);
}

void wifi_hmac_sha1(const uint8_t *key, size_t key_len,
                    const uint8_t *data, size_t data_len,
                    uint8_t out[WIFI_WPA_SHA1_LEN]) {
    struct sha1_ctx ictx, octx;
    hmac_sha1_prepare(key, key_len, &ictx, &octx);
    if (data != NULL && data_len > 0U) {
        sha1_update(&ictx, data, data_len);
    }
    uint8_t inner[WIFI_WPA_SHA1_LEN];
    sha1_final(&ictx, inner);

    sha1_update(&octx, inner, sizeof(inner));
    sha1_final(&octx, out);
}

/* ---------- RFC 2898 PBKDF2-HMAC-SHA1 ---------- */

void wifi_pbkdf2_sha1(const uint8_t *pass, size_t pass_len,
                      const uint8_t *salt, size_t salt_len,
                      uint32_t iters, uint8_t *out, size_t out_len) {
    if (out == NULL || out_len == 0U || iters == 0U) {
        return;
    }

    struct sha1_ctx base_ictx, base_octx;
    hmac_sha1_prepare(pass, pass_len, &base_ictx, &base_octx);

    uint32_t block_idx = 1U;
    size_t out_off = 0U;
    while (out_off < out_len) {
        uint8_t idx_be[4];
        put_be32(idx_be, block_idx);

        struct sha1_ctx ictx = base_ictx;
        if (salt != NULL && salt_len > 0U) {
            sha1_update(&ictx, salt, salt_len);
        }
        sha1_update(&ictx, idx_be, 4U);
        uint8_t u[WIFI_WPA_SHA1_LEN];
        sha1_final(&ictx, u);

        struct sha1_ctx octx = base_octx;
        sha1_update(&octx, u, sizeof(u));
        sha1_final(&octx, u);

        uint8_t t[WIFI_WPA_SHA1_LEN];
        wpa_copy(t, u, sizeof(t));

        for (uint32_t j = 1U; j < iters; j++) {
            ictx = base_ictx;
            sha1_update(&ictx, u, sizeof(u));
            sha1_final(&ictx, u);

            octx = base_octx;
            sha1_update(&octx, u, sizeof(u));
            sha1_final(&octx, u);

            for (uint32_t k = 0U; k < WIFI_WPA_SHA1_LEN; k++) {
                t[k] ^= u[k];
            }
        }

        size_t rem = out_len - out_off;
        size_t take = (rem < WIFI_WPA_SHA1_LEN) ? rem : WIFI_WPA_SHA1_LEN;
        wpa_copy(out + out_off, t, take);
        out_off += take;
        block_idx++;
    }
}

/* ---------- IEEE 802.11i PRF-384 ---------- */

void wifi_wpa_prf384(const uint8_t pmk[WIFI_WPA_PMK_LEN],
                     const uint8_t aa[6], const uint8_t spa[6],
                     const uint8_t anonce[WIFI_WPA_NONCE_LEN],
                     const uint8_t snonce[WIFI_WPA_NONCE_LEN],
                     uint8_t ptk[WIFI_WPA_PTK_LEN]) {
    static const uint8_t label[23] = "Pairwise key expansion";
    uint8_t msg[23U + 12U + 64U + 1U];
    size_t off = 0U;

    wpa_copy(msg + off, label, sizeof(label));
    off += sizeof(label);

    if (wpa_mem_cmp(aa, spa, 6U) < 0) {
        wpa_copy(msg + off, aa, 6U);
        wpa_copy(msg + off + 6U, spa, 6U);
    } else {
        wpa_copy(msg + off, spa, 6U);
        wpa_copy(msg + off + 6U, aa, 6U);
    }
    off += 12U;

    if (wpa_mem_cmp(anonce, snonce, WIFI_WPA_NONCE_LEN) < 0) {
        wpa_copy(msg + off, anonce, WIFI_WPA_NONCE_LEN);
        wpa_copy(msg + off + WIFI_WPA_NONCE_LEN, snonce, WIFI_WPA_NONCE_LEN);
    } else {
        wpa_copy(msg + off, snonce, WIFI_WPA_NONCE_LEN);
        wpa_copy(msg + off + WIFI_WPA_NONCE_LEN, anonce, WIFI_WPA_NONCE_LEN);
    }
    off += 2U * WIFI_WPA_NONCE_LEN;

    uint8_t digest[WIFI_WPA_SHA1_LEN];
    size_t out_off = 0U;
    for (uint8_t i = 0U; out_off < WIFI_WPA_PTK_LEN; i++) {
        msg[off] = i;
        wifi_hmac_sha1(pmk, WIFI_WPA_PMK_LEN, msg, off + 1U, digest);
        size_t rem = WIFI_WPA_PTK_LEN - out_off;
        size_t take = (rem < WIFI_WPA_SHA1_LEN) ? rem : WIFI_WPA_SHA1_LEN;
        wpa_copy(ptk + out_off, digest, take);
        out_off += take;
    }
}

/* ---------- Compact FIPS 197 AES-128 Decrypt + RFC 3394 Key Unwrap ---------- */

static const uint8_t s_aes_sbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

static const uint8_t s_aes_inv_sbox[256] = {
    0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
    0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
    0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
    0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
    0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
    0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
    0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
    0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
    0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
    0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
    0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
    0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
    0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
    0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
    0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
    0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d
};

static const uint8_t s_aes_rcon[10] = {
    0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x1b,0x36
};

static uint8_t gf_mul(uint8_t a, uint8_t b) {
    uint8_t p = 0U;
    for (uint32_t i = 0U; i < 8U; i++) {
        if ((b & 1U) != 0U) {
            p ^= a;
        }
        uint8_t hi = (uint8_t)(a & 0x80U);
        a = (uint8_t)(a << 1);
        if (hi != 0U) {
            a ^= 0x1BU;
        }
        b = (uint8_t)(b >> 1);
    }
    return p;
}

static void aes128_expand_key(const uint8_t key[16], uint8_t rk[176]) {
    wpa_copy(rk, key, 16U);
    for (uint32_t i = 16U; i < 176U; i += 4U) {
        uint8_t t0 = rk[i - 4U];
        uint8_t t1 = rk[i - 3U];
        uint8_t t2 = rk[i - 2U];
        uint8_t t3 = rk[i - 1U];
        if ((i & 15U) == 0U) {
            uint8_t tmp = s_aes_sbox[t1] ^ s_aes_rcon[(i >> 4) - 1U];
            t1 = s_aes_sbox[t2];
            t2 = s_aes_sbox[t3];
            t3 = s_aes_sbox[t0];
            t0 = tmp;
        }
        rk[i + 0U] = rk[i - 16U] ^ t0;
        rk[i + 1U] = rk[i - 15U] ^ t1;
        rk[i + 2U] = rk[i - 14U] ^ t2;
        rk[i + 3U] = rk[i - 13U] ^ t3;
    }
}

static void aes128_add_rk(uint8_t s[16], const uint8_t *rk) {
    for (uint32_t i = 0U; i < 16U; i++) {
        s[i] ^= rk[i];
    }
}

static void aes128_decrypt_block(const uint8_t rk[176], uint8_t s[16]) {
    aes128_add_rk(s, rk + 160U);

    for (int round = 9; round >= 0; round--) {
        /* InvShiftRows */
        uint8_t t = s[13]; s[13] = s[9];  s[9]  = s[5];  s[5]  = s[1];  s[1]  = t;
        t = s[2];  s[2]  = s[10]; s[10] = t;
        t = s[6];  s[6]  = s[14]; s[14] = t;
        t = s[3];  s[3]  = s[7];  s[7]  = s[11]; s[11] = s[15]; s[15] = t;

        /* InvSubBytes */
        for (uint32_t i = 0U; i < 16U; i++) {
            s[i] = s_aes_inv_sbox[s[i]];
        }

        aes128_add_rk(s, rk + (size_t)round * 16U);

        if (round > 0) {
            /* InvMixColumns */
            for (uint32_t c = 0U; c < 16U; c += 4U) {
                uint8_t a0 = s[c + 0U];
                uint8_t a1 = s[c + 1U];
                uint8_t a2 = s[c + 2U];
                uint8_t a3 = s[c + 3U];
                s[c + 0U] = (uint8_t)(gf_mul(a0, 0x0EU) ^ gf_mul(a1, 0x0BU) ^
                                      gf_mul(a2, 0x0DU) ^ gf_mul(a3, 0x09U));
                s[c + 1U] = (uint8_t)(gf_mul(a0, 0x09U) ^ gf_mul(a1, 0x0EU) ^
                                      gf_mul(a2, 0x0BU) ^ gf_mul(a3, 0x0DU));
                s[c + 2U] = (uint8_t)(gf_mul(a0, 0x0DU) ^ gf_mul(a1, 0x09U) ^
                                      gf_mul(a2, 0x0EU) ^ gf_mul(a3, 0x0BU));
                s[c + 3U] = (uint8_t)(gf_mul(a0, 0x0BU) ^ gf_mul(a1, 0x0DU) ^
                                      gf_mul(a2, 0x09U) ^ gf_mul(a3, 0x0EU));
            }
        }
    }
}

int wifi_aes128_unwrap(const uint8_t kek[16], const uint8_t *cipher,
                       size_t n_blocks, uint8_t *plain) {
    if (kek == NULL || cipher == NULL || plain == NULL || n_blocks == 0U || n_blocks > 32U) {
        return -1;
    }

    uint8_t rk[176];
    aes128_expand_key(kek, rk);

    uint8_t a[8];
    wpa_copy(a, cipher, 8U);
    wpa_copy(plain, cipher + 8U, n_blocks * 8U);

    for (int j = 5; j >= 0; j--) {
        for (size_t i = n_blocks; i >= 1U; i--) {
            uint32_t t = (uint32_t)((size_t)j * n_blocks + i);
            uint8_t b[16];
            wpa_copy(b, a, 8U);
            b[7] ^= (uint8_t)(t & 0xFFU);
            b[6] ^= (uint8_t)((t >> 8) & 0xFFU);
            b[5] ^= (uint8_t)((t >> 16) & 0xFFU);
            b[4] ^= (uint8_t)((t >> 24) & 0xFFU);
            wpa_copy(b + 8U, plain + (i - 1U) * 8U, 8U);

            aes128_decrypt_block(rk, b);
            wpa_copy(a, b, 8U);
            wpa_copy(plain + (i - 1U) * 8U, b + 8U, 8U);
        }
    }

    uint8_t diff = 0U;
    for (uint32_t k = 0U; k < 8U; k++) {
        diff |= (uint8_t)(a[k] ^ 0xA6U);
    }
    return (diff == 0U) ? 0 : -1;
}

/* ---------- RSN IE & GTK KDE helpers ---------- */

void wifi_wpa_build_rsn_ie(uint8_t grp_cipher, uint8_t out[WIFI_WPA_RSN_IE_LEN]) {
    uint8_t grp_suite = (grp_cipher == WMI_CRYPT_TKIP) ? 2U : 4U;
    /* Element ID 48 (RSN), len 20, version 1 */
    out[0] = 0x30U; out[1] = 0x14U;
    out[2] = 0x01U; out[3] = 0x00U;
    /* Group cipher suite: 00:0F:AC:<02 TKIP | 04 CCMP> */
    out[4] = 0x00U; out[5] = 0x0FU; out[6] = 0xACU; out[7] = grp_suite;
    /* Pairwise cipher suite count = 1, CCMP (00:0F:AC:04) */
    out[8] = 0x01U; out[9] = 0x00U;
    out[10] = 0x00U; out[11] = 0x0FU; out[12] = 0xACU; out[13] = 0x04U;
    /* AKM suite count = 1, PSK (00:0F:AC:02) */
    out[14] = 0x01U; out[15] = 0x00U;
    out[16] = 0x00U; out[17] = 0x0FU; out[18] = 0xACU; out[19] = 0x02U;
    /* RSN capabilities: 0x0000 (standard WPA2-PSK) */
    out[20] = 0x00U; out[21] = 0x00U;
}

int wifi_wpa_parse_gtk_kde(const uint8_t *key_data, size_t len,
                           uint8_t *out_key_id,
                           uint8_t out_gtk[WIFI_WPA_GTK_MAX_LEN],
                           uint8_t *out_gtk_len) {
    if (key_data == NULL || out_key_id == NULL || out_gtk == NULL || out_gtk_len == NULL) {
        return -1;
    }
    size_t off = 0U;
    while (off + 2U <= len) {
        uint8_t tag = key_data[off];
        uint8_t elen = key_data[off + 1U];
        off += 2U;
        if (tag == 0xDDU && elen == 0U) {
            break; /* Padding per IEEE 802.11i */
        }
        if (off + elen > len) {
            break;
        }
        if (tag == 0xDDU && elen >= 6U &&
            key_data[off] == 0x00U && key_data[off + 1U] == 0x0FU &&
            key_data[off + 2U] == 0xACU && key_data[off + 3U] == 0x01U) {
            uint8_t glen = (uint8_t)(elen - 6U);
            if (glen == 0U || glen > WIFI_WPA_GTK_MAX_LEN) {
                return -1;
            }
            *out_key_id = (uint8_t)(key_data[off + 4U] & 0x03U);
            wpa_copy(out_gtk, key_data + off + 6U, glen);
            *out_gtk_len = glen;
            return 0;
        }
        off += elen;
    }
    return -1;
}
