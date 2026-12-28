/*
 * wifi.h - Atheros AR6005G / AR6003 (AR6K) WiFi driver for CatFishOS.
 *
 * Protocol layer (BMI/HTC/WMI/target Host Interest) is adapted directly from
 * upstream ISC-licensed Linux ath6kl (ath6kl_proto.h).  Hardware bus/power
 * binding matches Samsung GT-S5222 CODE:
 *   - AR6005G SPI: /siodev/tyCo/1 = USIF2 (0xE1200000, 26 MHz, 8-bit) [B]
 *   - WLAN_INT:    logical pin 0x0A (table[0x0A] = 0x9009C)            [B]
 *   - FW files:    C:/SYS/generic/WLAN/{athwlan.bin, data.patch.hw3_0.bin,
 *                  Cal_6003_V3.bin} in phone IFS dump                  [B]
 *   - PCL pins for WLAN_PWR_EN / WLAN_RESET_N / BT_WLAN_SW and exact
 *     AR6K SPI slave register framing remain [C] pending live probe.
 */
#ifndef CATFISHOS_WIFI_H
#define CATFISHOS_WIFI_H

#include "ath6kl_proto.h"
#include <stdint.h>

#define WIFI_USIF_BASE         0xE1200000U /* USIF2 (/tyCo/1) */
#define WIFI_USIF_TXD_OFF      0x00040000U
#define WIFI_USIF_RXD_OFF      0x00080000U
#define WIFI_DEFAULT_SPI_HZ    26000000U
#define WIFI_WLAN_INT_LOGICAL  0x0AU

#define WIFI_MAX_BSS           32U
#define WIFI_MAX_RX_FRAME      512U

#define WIFI_SEC_PRIVACY       (1U << 0) /* 802.11 Privacy cap bit (WEP if no WPA/RSN) */
#define WIFI_SEC_WPA           (1U << 1)
#define WIFI_SEC_WPA2          (1U << 2)
#define WIFI_SEC_WPA3          (1U << 3) /* RSN AKM SAE (00-0F-AC:8) */
#define WIFI_SEC_TKIP          (1U << 4)
#define WIFI_SEC_CCMP          (1U << 5)

#define WIFI_OK                0
#define WIFI_ERR_INVAL         (-1)
#define WIFI_ERR_NO_HW         (-2)
#define WIFI_ERR_IO            (-3)
#define WIFI_ERR_TIMEOUT       (-4)
#define WIFI_ERR_STATE         (-5)
#define WIFI_ERR_NOMEM         (-6)
#define WIFI_ERR_PROTO         (-7)

enum wifi_link_state {
    WIFI_STATE_OFF        = 0,
    WIFI_STATE_POWERED    = 1,
    WIFI_STATE_BMI        = 2,
    WIFI_STATE_HTC_READY  = 3,
    WIFI_STATE_WMI_READY  = 4,
    WIFI_STATE_SCANNING   = 5,
    WIFI_STATE_CONNECTING = 6,
    WIFI_STATE_CONNECTED  = 7
};

enum wifi_eapol_state {
    WIFI_EAPOL_NONE    = 0,
    WIFI_EAPOL_WAIT_M1 = 1,
    WIFI_EAPOL_M2_SENT = 2,
    WIFI_EAPOL_DONE    = 3,
    WIFI_EAPOL_ERR     = 4
};

/*
 * Pluggable transport/platform backend (keeps ath6kl BMI/HTC/WMI completely
 * decoupled from board GPIOs/SPI so both hardware and host mock tests run the
 * exact same protocol state machine).
 */
struct wifi_ops {
    void *ctx;
    int  (*power_on)(void *ctx);
    int  (*power_off)(void *ctx);
    int  (*bmi_write)(void *ctx, const uint8_t *buf, uint32_t len);
    int  (*bmi_read)(void *ctx, uint8_t *buf, uint32_t len);
    int  (*mbox_write)(void *ctx, uint8_t mbox, const uint8_t *buf, uint32_t len);
    int  (*mbox_read)(void *ctx, uint8_t mbox, uint8_t *buf, uint32_t cap, uint32_t *out_len);
    int  (*diag_read32)(void *ctx, uint32_t addr, uint32_t *val);
    int  (*diag_write32)(void *ctx, uint32_t addr, uint32_t val);
    void (*msleep)(void *ctx, uint32_t ms);
};

struct wifi_bss {
    uint8_t  valid;
    uint8_t  ssid_len;
    char     ssid[ATH6KL_IEEE80211_MAX_SSID_LEN + 1U];
    uint8_t  bssid[ATH6KL_ETH_ALEN];
    uint16_t freq_mhz;
    int16_t  rssi_dbm;
    uint8_t  frame_type;
    uint8_t  sec_flags;
    uint8_t  grp_cipher;
};

struct wifi_usif_probe {
    uint8_t  probed;
    uint8_t  bus_ok;
    uint32_t clc;
    uint32_t con;
    uint32_t id;
    uint32_t stat;
    uint32_t fifo_ctrl;
    uint32_t bgr_run;
    uint32_t bgr;
};

struct wifi_state {
    uint8_t  inited;
    uint8_t  has_ops;
    uint8_t  link_state;
    uint8_t  bmi_done_sent;
    uint8_t  htc_version;
    uint8_t  wmi_ctrl_eid;
    uint8_t  wmi_data_be_eid;
    uint8_t  wmi_data_bk_eid;
    uint8_t  wmi_data_vi_eid;
    uint8_t  wmi_data_vo_eid;
    uint8_t  phy_cap;
    uint8_t  mac_addr[ATH6KL_ETH_ALEN];
    uint8_t  conn_bssid[ATH6KL_ETH_ALEN];
    char     conn_ssid[ATH6KL_IEEE80211_MAX_SSID_LEN + 1U];
    int16_t  conn_rssi_dbm;
    uint16_t conn_freq_mhz;
    uint16_t htc_credits;
    uint16_t htc_credit_sz;
    uint16_t last_wmi_err_cmd;
    uint8_t  last_wmi_err_code;
    uint8_t  last_disconn_reason;
    uint16_t last_rx_wmi_id;
    uint16_t last_rx_ethertype;
    uint8_t  assoc_ok;
    uint8_t  scanning;
    uint8_t  eapol_state;
    uint8_t  eapol_rx_count;
    uint8_t  eapol_tx_count;
    uint8_t  key_ptk_ok;
    uint8_t  key_gtk_ok;
    uint8_t  power_mode;
    uint32_t target_version;
    uint32_t target_type;
    uint32_t wmi_sw_version;
    uint32_t wmi_abi_version;
    uint32_t regdomain;
    uint32_t bss_count;
    uint32_t rx_events;
    uint32_t tx_cmds;
    uint32_t data_rx_frames;
    uint32_t data_tx_frames;
    struct wifi_usif_probe usif;
};

/* Lifecycle & safe hardware probe */
int wifi_init(const struct wifi_ops *ops);
int wifi_probe_usif(struct wifi_usif_probe *out);
int wifi_power_on(void);
int wifi_power_off(void);

/* Adapted upstream ath6kl BMI API */
int wifi_bmi_get_target_info(struct ath6kl_bmi_target_info *out);
int wifi_bmi_read(uint32_t addr, uint8_t *buf, uint32_t len);
int wifi_bmi_write(uint32_t addr, const uint8_t *buf, uint32_t len);
int wifi_bmi_reg_read(uint32_t addr, uint32_t *val);
int wifi_bmi_reg_write(uint32_t addr, uint32_t val);
int wifi_bmi_lz_stream_start(uint32_t addr);
int wifi_bmi_lz_data(const uint8_t *buf, uint32_t len);
int wifi_bmi_fast_download(uint32_t addr, const uint8_t *buf, uint32_t len);
int wifi_bmi_execute(uint32_t addr, uint32_t *param);
int wifi_bmi_set_app_start(uint32_t addr);
int wifi_bmi_done(void);

/* AR6003/AR6005G Host Interest configuration (matches CODE 0x540600 table) */
int wifi_configure_ar6003(uint32_t board_data_addr, uint32_t board_ext_addr,
                          uint32_t end_ram_reserve_sz, int enable_serial);

/* Adapted upstream ath6kl HTC bring-up & WMI control API */
int wifi_htc_start(void);
int wifi_wait_wmi_ready(uint32_t timeout_ms);
int wifi_poll(uint32_t max_frames);
int wifi_scan(uint8_t scan_type);
int wifi_scan_ssid(uint8_t scan_type, const char *ssid);
int wifi_set_appie(uint8_t mgmt_frm_type, const uint8_t *ie, uint8_t ie_len);
int wifi_add_cipher_key(uint8_t key_idx, uint8_t key_type, uint8_t key_usage,
                        const uint8_t *key, uint8_t key_len,
                        const uint8_t rsc[8], const uint8_t mac[ATH6KL_ETH_ALEN]);
int wifi_send_eth_frame(const uint8_t dst[ATH6KL_ETH_ALEN], uint16_t ethertype,
                        const uint8_t *payload, uint16_t len);
typedef void (*wifi_eth_rx_cb_t)(const uint8_t src[ATH6KL_ETH_ALEN],
                                 const uint8_t dst[ATH6KL_ETH_ALEN],
                                 uint16_t ethertype,
                                 const uint8_t *payload,
                                 uint16_t len,
                                 void *ctx);
void wifi_set_eth_rx_cb(wifi_eth_rx_cb_t cb, void *ctx);
#ifdef CATFISHOS_HOST_TEST
void wifi_wpa_set_snonce_override(const uint8_t *snonce32);
#endif
int wifi_set_passphrase(const char *ssid, const char *passphrase);
int wifi_connect_open(const char *ssid, uint16_t freq_mhz);
int wifi_connect_wpa2_psk(const char *ssid, uint16_t freq_mhz);
int wifi_connect_wpa2_psk_passphrase(const char *ssid, const char *passphrase, uint16_t freq_mhz);
int wifi_set_power_mode(uint8_t power_mode);
int wifi_disconnect(void);
int wifi_wmi_raw_cmd(uint16_t cmd_id, const uint8_t *body, uint16_t body_len);

/* Inspection */
void wifi_get_state(struct wifi_state *out);
uint32_t wifi_get_bss_list(struct wifi_bss *out, uint32_t max_entries);

#endif /* CATFISHOS_WIFI_H */
