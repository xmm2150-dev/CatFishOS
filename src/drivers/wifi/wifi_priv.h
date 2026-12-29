/*
 * wifi_priv.h - Internal declarations shared across wifi.c, wifi_bmi.c, wifi_eapol.c.
 */
#ifndef CATFISHOS_WIFI_PRIV_H
#define CATFISHOS_WIFI_PRIV_H

#include "wifi.h"
#include "wifi_wpa.h"

#include "mmio.h"
#include <stddef.h>

#define WIFI_USIF_OFF_CLC        0x000U
#define WIFI_USIF_OFF_CON        0x004U
#define WIFI_USIF_OFF_ID         0x008U
#define WIFI_USIF_OFF_STAT       0x044U
#define WIFI_USIF_OFF_FIFO_CTRL  0x110U
#define WIFI_USIF_OFF_BGR_RUN    0x130U
#define WIFI_USIF_OFF_BGR        0x140U

#define WIFI_MAX_MBOX_IO         2048U
#define WIFI_MAX_CTRL_POLL       150U
#define WIFI_MAX_IE_SSID_SCAN    512U
#define WIFI_MAX_EAPOL_FRAME     512U

#define EAPOL_KEY_HDR_LEN        99U
#define EAPOL_KEY_TYPE_PAIRWISE  0x0008U
#define EAPOL_KEY_INSTALL        0x0040U
#define EAPOL_KEY_ACK            0x0080U
#define EAPOL_KEY_MIC            0x0100U
#define EAPOL_KEY_SECURE         0x0200U
#define EAPOL_KEY_ENCRYPTED_DATA 0x1000U

struct wifi_wpa_ctx {
    uint8_t  active;
    uint8_t  ptk_valid;
    uint8_t  ptk_installed;
    uint8_t  grp_cipher;
    uint8_t  replay_init;
    uint8_t  last_replay[8];
    uint8_t  last_gtk_id;
    uint8_t  last_gtk_len;
    uint8_t  last_gtk[WIFI_WPA_GTK_MAX_LEN];
    uint8_t  pmk[WIFI_WPA_PMK_LEN];
    uint8_t  anonce[WIFI_WPA_NONCE_LEN];
    uint8_t  snonce[WIFI_WPA_NONCE_LEN];
    uint8_t  ptk[WIFI_WPA_PTK_LEN];
    uint8_t  rsn_ie[WIFI_WPA_RSN_IE_LEN];
};

extern struct wifi_ops     wifi_priv_ops;
extern struct wifi_state   wifi_priv_st;
extern struct wifi_bss     wifi_priv_bss[WIFI_MAX_BSS];
extern struct wifi_wpa_ctx wifi_priv_wpa;
extern wifi_eth_rx_cb_t    wifi_priv_eth_rx_cb;
extern void               *wifi_priv_eth_rx_ctx;

extern uint8_t  wifi_priv_tx_buf[WIFI_MAX_MBOX_IO];
extern uint8_t  wifi_priv_rx_buf[WIFI_MAX_MBOX_IO];
extern uint8_t  wifi_priv_eapol_buf[WIFI_MAX_EAPOL_FRAME];
extern uint8_t  wifi_priv_eapol_unwrapped[256];
#ifdef CATFISHOS_HOST_TEST
extern uint8_t  wifi_priv_snonce_override[WIFI_WPA_NONCE_LEN];
extern uint8_t  wifi_priv_snonce_override_set;
#endif
extern uint8_t  wifi_priv_pstream_be_created;
extern uint32_t wifi_priv_snonce_ctr;

void wifi_priv_zero(void *dst, size_t n);
void wifi_priv_copy(void *dst, const void *src, size_t n);
int wifi_priv_mem_eq(const void *a, const void *b, size_t n);
size_t wifi_priv_strnlen(const char *s, size_t max_len);
uint16_t wifi_priv_get_le16(const uint8_t *p);
void wifi_priv_put_le16(uint8_t *p, uint16_t v);
uint32_t wifi_priv_get_le32(const uint8_t *p);
void wifi_priv_put_le32(uint8_t *p, uint32_t v);
uint16_t wifi_priv_get_be16(const uint8_t *p);
void wifi_priv_put_be16(uint8_t *p, uint16_t v);
int wifi_priv_parse_hex_psk(const char *s, size_t len, uint8_t out[WIFI_WPA_PMK_LEN]);

uint8_t wifi_priv_htc_tx_flags(void);
void wifi_priv_htc_consume_credits(uint32_t total_len);
int wifi_priv_wmi_send(uint16_t cmd_id, const uint8_t *body, uint16_t body_len);
int wifi_priv_wmi_create_pstream_be(void);
int wifi_priv_wmi_sync_be(void);
void wifi_priv_handle_eapol_rx(const uint8_t src_mac[ATH6KL_ETH_ALEN],
                               const uint8_t *frame, uint32_t frame_len);

#endif
