/*
 * wifi_wpa.h - Freestanding IEEE 802.11i / WPA2-PSK crypto and IE helpers.
 *
 * Strictly self-contained (stdint.h + stddef.h only, no heap, no float,
 * small stack footprint) for bare-metal ARM1176JZF-S (ARMv6KZ) and host
 * ASan/UBSan unit tests.
 */
#ifndef CATFISHOS_WIFI_WPA_H
#define CATFISHOS_WIFI_WPA_H

#include <stddef.h>
#include <stdint.h>

#define WIFI_WPA_SHA1_LEN     20U
#define WIFI_WPA_PMK_LEN      32U
#define WIFI_WPA_PTK_LEN      48U /* KCK(16) || KEK(16) || TK(16) */
#define WIFI_WPA_NONCE_LEN    32U
#define WIFI_WPA_RSN_IE_LEN   22U
#define WIFI_WPA_GTK_MAX_LEN  32U
#define WIFI_WPA_PBKDF2_ITERS 4096U

void wifi_sha1(const uint8_t *data, size_t len, uint8_t out[WIFI_WPA_SHA1_LEN]);

void wifi_hmac_sha1(const uint8_t *key, size_t key_len,
                    const uint8_t *data, size_t data_len,
                    uint8_t out[WIFI_WPA_SHA1_LEN]);

void wifi_pbkdf2_sha1(const uint8_t *pass, size_t pass_len,
                      const uint8_t *salt, size_t salt_len,
                      uint32_t iters, uint8_t *out, size_t out_len);

void wifi_wpa_prf384(const uint8_t pmk[WIFI_WPA_PMK_LEN],
                     const uint8_t aa[6], const uint8_t spa[6],
                     const uint8_t anonce[WIFI_WPA_NONCE_LEN],
                     const uint8_t snonce[WIFI_WPA_NONCE_LEN],
                     uint8_t ptk[WIFI_WPA_PTK_LEN]);

/* RFC 3394 AES-128 Key Unwrap.
 * cipher has (n_blocks + 1) * 8 bytes; plain receives n_blocks * 8 bytes.
 * Returns 0 on valid IV (0xA6A6A6A6A6A6A6A6), -1 on failure. */
int wifi_aes128_unwrap(const uint8_t kek[16], const uint8_t *cipher,
                       size_t n_blocks, uint8_t *plain);

/* Build 22-byte WPA2-PSK CCMP RSN IE for AssocReq (WMI_SET_APPIE_CMDID).
 * grp_cipher: WMI_CRYPT_TKIP (0x04) or WMI_CRYPT_AES (0x08). */
void wifi_wpa_build_rsn_ie(uint8_t grp_cipher, uint8_t out[WIFI_WPA_RSN_IE_LEN]);

/* Parse first GTK KDE (0xDD len 00:0F:AC:01 key_id rsvd gtk...) in decrypted
 * EAPOL-Key data.  Returns 0 on success, -1 if not found or malformed. */
int wifi_wpa_parse_gtk_kde(const uint8_t *key_data, size_t len,
                           uint8_t *out_key_id,
                           uint8_t out_gtk[WIFI_WPA_GTK_MAX_LEN],
                           uint8_t *out_gtk_len);

#endif /* CATFISHOS_WIFI_WPA_H */
