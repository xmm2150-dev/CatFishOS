/*
 * ath6kl_proto.h - Freestanding AR6003/AR6005G (AR6K) BMI/HIF/HTC/WMI protocol.
 *
 * Adapted directly from upstream Linux drivers/net/wireless/ath/ath6kl/
 * ({bmi,hif,htc,target,wmi}.h), preserving original ISC license terms:
 *
 * Copyright (c) 2004-2011 Atheros Communications Inc.
 * Copyright (c) 2011-2012 Qualcomm Atheros, Inc.
 *
 * Permission to use, copy, modify, and/or distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */
#ifndef CATFISHOS_ATH6KL_PROTO_H
#define CATFISHOS_ATH6KL_PROTO_H

#include <stdint.h>

#ifndef ATH6KL_PACKED
#define ATH6KL_PACKED __attribute__((packed))
#endif

/* =========================================================================
 * BMI (Bootloader Messaging Interface) — from ath6kl/bmi.h
 * ========================================================================= */

#define BMI_NO_COMMAND                 0U
#define BMI_DONE                       1U
#define BMI_READ_MEMORY                2U
#define BMI_WRITE_MEMORY               3U
#define BMI_EXECUTE                    4U
#define BMI_SET_APP_START              5U
#define BMI_READ_SOC_REGISTER          6U
#define BMI_WRITE_SOC_REGISTER         7U
#define BMI_GET_TARGET_ID              8U
#define BMI_GET_TARGET_INFO            8U
#define BMI_ROMPATCH_INSTALL           9U
#define BMI_ROMPATCH_UNINSTALL         10U
#define BMI_ROMPATCH_ACTIVATE          11U
#define BMI_ROMPATCH_DEACTIVATE        12U
#define BMI_LZ_STREAM_START            13U
#define BMI_LZ_DATA                    14U

#define BMI_COMMUNICATION_TIMEOUT_MS   1000U
#define BMI_DATASZ_MAX                 256U

#define TARGET_VERSION_SENTINAL        0xFFFFFFFFU
#define TARGET_TYPE_AR6003             3U
#define TARGET_TYPE_AR6004             5U

struct ath6kl_bmi_target_info {
    uint32_t byte_count;
    uint32_t version;
    uint32_t type;
} ATH6KL_PACKED;

_Static_assert(sizeof(struct ath6kl_bmi_target_info) == 12U,
               "ath6kl_bmi_target_info must be 12 bytes");

/* =========================================================================
 * Target / Host Interest — from ath6kl/target.h
 * ========================================================================= */

#define AR6003_BOARD_DATA_SZ           1024U
#define AR6003_BOARD_EXT_DATA_SZ       768U
#define AR6003_BOARD_EXT_DATA_SZ_V2    1024U

#define ATH6KL_AR6003_HI_START_ADDR    0x00540600U
#define ATH6KL_AR6004_HI_START_ADDR    0x00400800U

/* Offsets within struct host_interest (verified against CODE 0x540614/18) */
#define HI_OFF_APP_HOST_INTEREST       0x00U
#define HI_OFF_OPTION_FLAG             0x10U
#define HI_OFF_SERIAL_ENABLE           0x14U
#define HI_OFF_BOARD_DATA              0x54U
#define HI_OFF_BOARD_DATA_INITIALIZED  0x58U
#define HI_OFF_END_RAM_RESERVE_SZ      0x68U  /* CODE c428dc: 0x00540668 */
#define HI_OFF_MBOX_IO_BLOCK_SZ        0x6CU  /* CODE sub_4127C020: 0x0054066C */
#define HI_OFF_MBOX_ISR_YIELD_LIMIT    0x74U  /* CODE sub_4127C020: 0x00540674 */
#define HI_OFF_REFCLK_HZ               0x78U  /* CODE c42c98: 0x00540678 (OSC100 = 26 MHz) */
#define HI_OFF_BOARD_EXT_DATA          0xACU
#define HI_OFF_BOARD_EXT_DATA_CONFIG   0xB0U
#define HI_OFF_OPTION_FLAG2            0xCCU

#define RESET_CONTROL_ADDRESS          0x00004000U
#define RESET_CONTROL_COLD_RST         0x00000100U
#define RESET_CONTROL_MBOX_RST         0x00000004U

#define HOST_INT_STATUS_ADDRESS        0x00000400U
#define HOST_INT_STATUS_ERROR          0x80U
#define HOST_INT_STATUS_CPU            0x40U
#define HOST_INT_STATUS_COUNTER        0x10U

#define CPU_INT_STATUS_ADDRESS         0x00000401U
#define ERROR_INT_STATUS_ADDRESS       0x00000402U
#define COUNTER_INT_STATUS_ADDRESS     0x00000403U

#define INT_STATUS_ENABLE_ADDRESS      0x00000418U
#define INT_STATUS_ENABLE_ERROR        0x80U
#define INT_STATUS_ENABLE_CPU          0x40U
#define INT_STATUS_ENABLE_INT          0x20U
#define INT_STATUS_ENABLE_COUNTER      0x10U
#define INT_STATUS_ENABLE_MBOX_DATA    0x0FU

#define COUNT_ADDRESS                  0x00000420U
#define COUNT_BMI_CREDIT_ADDR          0x00000430U /* COUNT_ADDRESS + 4*4 (non-destructive) */
#define COUNT_DEC_ADDRESS              0x00000440U
#define COUNT_DEC_BMI_CREDIT_ADDR      0x00000450U /* COUNT_DEC_ADDRESS + 4*4 (read-to-dec) */
#define WINDOW_DATA_ADDRESS            0x00000474U
#define WINDOW_WRITE_ADDR_ADDRESS      0x00000478U
#define WINDOW_READ_ADDR_ADDRESS       0x0000047CU

#define LOCAL_SCRATCH_ADDRESS          0x000000C0U
#define ATH6KL_OPTION_SLEEP_DISABLE    0x08U

/* =========================================================================
 * HIF (Host Interconnect Framework) — from ath6kl/hif.h
 * ========================================================================= */

#define HIF_MBOX_BLOCK_SIZE            128U
#define HIF_SPI_MBOX_BLOCK_SIZE        4U     /* CODE HIFConfigureDevice 0x6328C1C8 */
#define HIF_MBOX0_BLOCK_SIZE           1U
#define HIF_MBOX_BASE_ADDR             0x0800U
#define HIF_MBOX_WIDTH                 0x0800U
#define HIF_MBOX0_EXT_BASE_ADDR        0x4000U
#define HIF_MBOX0_EXT_WIDTH            (12U * 1024U)
#define HIF_MBOX_START_ADDR(mbox)      (HIF_MBOX_BASE_ADDR + ((mbox) * HIF_MBOX_WIDTH))
#define HIF_MBOX_END_ADDR(mbox)        (HIF_MBOX_START_ADDR(mbox) + HIF_MBOX_WIDTH - 1U)

/* =========================================================================
 * HTC (Host Target Communications) — from ath6kl/htc.h
 * ========================================================================= */

#define HTC_HDR_LENGTH                 6U
#define HTC_MAX_PAYLOAD_LENGTH         (4096U - HTC_HDR_LENGTH)
#define HTC_MAX_CTRL_MSG_LEN           256U

#define HTC_FLG_RX_UNUSED              (1U << 0)
#define HTC_FLG_RX_TRAILER             (1U << 1)
#define HTC_FLG_RX_BNDL_CNT            0xF0U
#define HTC_FLG_RX_BNDL_CNT_S          4U

#define HTC_FLAGS_NEED_CREDIT_UPDATE   (1U << 0)
#define HTC_FLAGS_SEND_BUNDLE          (1U << 1)

#define HTC_MSG_READY_ID               1U
#define HTC_MSG_CONN_SVC_ID            2U
#define HTC_MSG_CONN_SVC_RESP_ID       3U
#define HTC_MSG_SETUP_COMPLETE_ID      4U
#define HTC_MSG_SETUP_COMPLETE_EX_ID   5U

#define HTC_VERSION_2P0                0x00U
#define HTC_VERSION_2P1                0x01U

#define HTC_SERVICE_SUCCESS            0U
#define HTC_SERVICE_NOT_FOUND          1U
#define HTC_SERVICE_FAILED             2U
#define HTC_SERVICE_NO_RESOURCES       3U
#define HTC_SERVICE_NO_MORE_EP         4U

#define HTC_RECORD_NULL                0U
#define HTC_RECORD_CREDITS             1U
#define HTC_RECORD_LOOKAHEAD           2U
#define HTC_RECORD_LOOKAHEAD_BUNDLE    3U

#define HTC_SETUP_COMP_FLG_RX_BNDL_EN  (1U << 0)
#define HTC_SETUP_COMP_FLG_DIS_TX_CRED (1U << 1)

#define HTC_RSVD_SERVICE_GROUP         0U
#define HTC_WMI_SERVICE_GROUP          1U
#define MAKE_HTC_SERVICE_ID(grp, idx)  ((uint16_t)(((uint16_t)(grp) << 8) | (uint16_t)(idx)))

#define HTC_CTRL_RSVD_SVC              MAKE_HTC_SERVICE_ID(HTC_RSVD_SERVICE_GROUP, 1U)
#define WMI_CONTROL_SVC                MAKE_HTC_SERVICE_ID(HTC_WMI_SERVICE_GROUP, 0U)
#define WMI_DATA_BE_SVC                MAKE_HTC_SERVICE_ID(HTC_WMI_SERVICE_GROUP, 1U)
#define WMI_DATA_BK_SVC                MAKE_HTC_SERVICE_ID(HTC_WMI_SERVICE_GROUP, 2U)
#define WMI_DATA_VI_SVC                MAKE_HTC_SERVICE_ID(HTC_WMI_SERVICE_GROUP, 3U)
#define WMI_DATA_VO_SVC                MAKE_HTC_SERVICE_ID(HTC_WMI_SERVICE_GROUP, 4U)

#define HTC_ENDPOINT_0                 0U
#define HTC_ENDPOINT_MAX               9U

struct htc_frame_hdr {
    uint8_t  eid;
    uint8_t  flags;
    uint16_t payld_len; /* little-endian */
    uint8_t  ctrl[2];
} ATH6KL_PACKED;

struct htc_ready_msg {
    uint16_t msg_id;
    uint16_t cred_cnt;
    uint16_t cred_sz;
    uint8_t  max_ep;
    uint8_t  pad;
} ATH6KL_PACKED;

struct htc_ready_ext_msg {
    struct htc_ready_msg ver2_0_info;
    uint8_t htc_ver;
    uint8_t msg_per_htc_bndl;
} ATH6KL_PACKED;

struct htc_conn_service_msg {
    uint16_t msg_id;
    uint16_t svc_id;
    uint16_t conn_flags;
    uint8_t  svc_meta_len;
    uint8_t  pad;
} ATH6KL_PACKED;

struct htc_conn_service_resp {
    uint16_t msg_id;
    uint16_t svc_id;
    uint8_t  status;
    uint8_t  eid;
    uint16_t max_msg_sz;
    uint8_t  svc_meta_len;
    uint8_t  pad;
} ATH6KL_PACKED;

struct htc_setup_comp_msg {
    uint16_t msg_id;
} ATH6KL_PACKED;

struct htc_setup_comp_ext_msg {
    uint16_t msg_id;
    uint32_t flags;
    uint8_t  msg_per_rxbndl;
    uint8_t  rsvd[3];
} ATH6KL_PACKED;

struct htc_record_hdr {
    uint8_t rec_id;
    uint8_t len;
} ATH6KL_PACKED;

struct htc_credit_report {
    uint8_t eid;
    uint8_t credits;
} ATH6KL_PACKED;

_Static_assert(sizeof(struct htc_frame_hdr) == 6U, "htc_frame_hdr must be 6 bytes");
_Static_assert(sizeof(struct htc_ready_msg) == 8U, "htc_ready_msg must be 8 bytes");
_Static_assert(sizeof(struct htc_ready_ext_msg) == 10U, "htc_ready_ext_msg must be 10 bytes");
_Static_assert(sizeof(struct htc_conn_service_msg) == 8U, "htc_conn_service_msg must be 8 bytes");
_Static_assert(sizeof(struct htc_conn_service_resp) == 10U, "htc_conn_service_resp must be 10 bytes");
_Static_assert(sizeof(struct htc_setup_comp_ext_msg) == 10U, "htc_setup_comp_ext_msg must be 10 bytes");

/* =========================================================================
 * WMI (Wireless Module Interface) — from ath6kl/wmi.h
 * ========================================================================= */

#define ATH6KL_IEEE80211_MAX_SSID_LEN  32U
#define ATH6KL_MAX_PASSPHRASE_LEN      64U
#define ATH6KL_ETH_ALEN                6U

#define WMI_CMD_HDR_IF_ID_MASK         0x0FU

struct wmi_cmd_hdr {
    uint16_t cmd_id;
    uint16_t info1;
    uint16_t reserved;
} ATH6KL_PACKED;

enum wmi_cmd_id {
    WMI_CONNECT_CMDID           = 0x0001U,
    WMI_RECONNECT_CMDID         = 0x0002U,
    WMI_DISCONNECT_CMDID        = 0x0003U,
    WMI_SYNCHRONIZE_CMDID       = 0x0004U,
    WMI_CREATE_PSTREAM_CMDID    = 0x0005U,
    WMI_START_SCAN_CMDID        = 0x0007U,
    WMI_SET_SCAN_PARAMS_CMDID   = 0x0008U,
    WMI_SET_BSS_FILTER_CMDID    = 0x0009U,
    WMI_SET_PROBED_SSID_CMDID   = 0x000AU,
    WMI_SET_POWER_MODE_CMDID    = 0x0012U,
    WMI_ADD_CIPHER_KEY_CMDID    = 0x0016U,
    WMI_SET_APPIE_CMDID         = 0x003FU,
    WMI_SET_PASSPHRASE_CMDID    = 0x0048U
};

enum wmi_power_mode {
    WMI_POWER_MODE_REC_POWER    = 0x01U,
    WMI_POWER_MODE_MAX_PERF     = 0x02U
};

struct wmi_power_mode_cmd {
    uint8_t power_mode;
} ATH6KL_PACKED;

enum wmi_event_id {
    WMI_READY_EVENTID           = 0x1001U,
    WMI_CONNECT_EVENTID         = 0x1002U,
    WMI_DISCONNECT_EVENTID      = 0x1003U,
    WMI_BSSINFO_EVENTID         = 0x1004U,
    WMI_CMDERROR_EVENTID        = 0x1005U,
    WMI_REGDOMAIN_EVENTID       = 0x1006U,
    WMI_SCAN_COMPLETE_EVENTID   = 0x100AU,
    WMI_ADDBA_REQ_EVENTID       = 0x1021U
};

enum wmi_network_type {
    WMI_INFRA_NETWORK           = 0x01U,
    WMI_ADHOC_NETWORK           = 0x02U,
    WMI_AP_NETWORK              = 0x10U
};

enum wmi_dot11_auth_mode {
    WMI_OPEN_AUTH               = 0x01U,
    WMI_SHARED_AUTH             = 0x02U
};

enum wmi_auth_mode {
    WMI_NONE_AUTH               = 0x01U,
    WMI_WPA_AUTH                = 0x02U,
    WMI_WPA2_AUTH               = 0x04U,
    WMI_WPA_PSK_AUTH            = 0x08U,
    WMI_WPA2_PSK_AUTH           = 0x10U
};

#define ATH6KL_CIPHER_WEP              0U
#define ATH6KL_CIPHER_TKIP             1U
#define ATH6KL_CIPHER_AES_OCB          2U
#define ATH6KL_CIPHER_AES_CCM          3U
#define ATH6KL_CIPHER_NONE             7U

/* AR6003 WMI_CONNECT_CMDID crypto bitmasks (verified vs stock CODE sub_40254170) */
#define WMI_CRYPT_NONE                 0x01U
#define WMI_CRYPT_WEP                  0x02U
#define WMI_CRYPT_TKIP                 0x04U
#define WMI_CRYPT_AES                  0x08U

#define WMI_SCAN_CTRL_CONNECT          0x01U
#define WMI_SCAN_CTRL_CONNECTED        0x02U
#define WMI_SCAN_CTRL_ACTIVE           0x04U
#define WMI_SCAN_CTRL_ROAM             0x08U
#define WMI_SCAN_CTRL_REPORT_BSSINFO   0x10U
#define WMI_SCAN_CTRL_ENABLE_AUTO      0x20U
#define WMI_SCAN_CTRL_DEFAULT          0x3FU /* matches CODE sub_40255E30 (63) */

#define WMI_PROBED_SSID_DISABLE        0x00U
#define WMI_PROBED_SSID_SPECIFIC       0x01U
#define WMI_PROBED_SSID_ANY            0x02U

enum wmi_bss_filter {
    WMI_NONE_BSS_FILTER         = 0x00U,
    WMI_ALL_BSS_FILTER          = 0x01U,
    WMI_PROFILE_FILTER          = 0x02U,
    WMI_CURRENT_BSS_FILTER      = 0x04U
};

enum wmi_scan_type {
    WMI_LONG_SCAN               = 0x00U,
    WMI_SHORT_SCAN              = 0x01U
};

#define WMI_CONNECT_ASSOC_POLICY_USER         0x0001U
#define WMI_CONNECT_IGNORE_WPAx_GROUP_CIPHER  0x0004U
#define WMI_CONNECT_DO_WPA_OFFLOAD            0x0040U

#define WMI_FRAME_ASSOC_REQ                   2U

#define WMI_KEY_USAGE_PAIRWISE                0x00U
#define WMI_KEY_USAGE_GROUP                   0x01U

#define WMI_KEY_OP_INIT_TSC                   0x01U
#define WMI_KEY_OP_INIT_RSC                   0x02U
#define WMI_KEY_OP_INIT_VAL                   0x03U

#define WMI_ETH_P_EAPOL                       0x888EU

#define WMI_DATA_HDR_MSG_TYPE_DATA            0x00U
#define WMI_DATA_HDR_MSG_TYPE_SYNC            0x02U
#define WMI_IMPLICIT_PSTREAM                  0xFFU
#define WMM_AC_BE                             0U

struct wmi_data_hdr {
    int8_t   rssi;
    uint8_t  info;
    uint16_t info2;
    uint16_t info3;
} ATH6KL_PACKED;

struct wmi_data_sync_cmd {
    uint8_t data_sync_map;
} ATH6KL_PACKED;

struct wmi_create_pstream_cmd {
    uint32_t rsvd0[2];
    uint32_t min_service_int;
    uint8_t  rsvd1[28];
    uint32_t min_data_rate;
    uint8_t  rsvd2[12];
    uint8_t  traffic_class;
    uint8_t  traffic_dir;
    uint8_t  traffic_type;
    uint8_t  voice_ps_cap;
    uint8_t  ts_access_policy;
    uint8_t  tsid;
    uint8_t  user_priority;
    uint8_t  nominal_msdu;
} ATH6KL_PACKED;

struct wmi_add_cipher_key_cmd {
    uint8_t key_index;
    uint8_t key_type;
    uint8_t key_usage;
    uint8_t key_len;
    uint8_t key_rsc[8];
    uint8_t key[32];
    uint8_t key_op_ctrl;
    uint8_t key_mac_addr[ATH6KL_ETH_ALEN];
} ATH6KL_PACKED;

struct wmi_set_appie_hdr {
    uint8_t mgmt_frm_type;
    uint8_t ie_len;
} ATH6KL_PACKED;

struct wmi_connect_cmd {
    uint8_t  nw_type;
    uint8_t  dot11_auth_mode;
    uint8_t  auth_mode;
    uint8_t  prwise_crypto_type;
    uint8_t  prwise_crypto_len;
    uint8_t  grp_crypto_type;
    uint8_t  grp_crypto_len;
    uint8_t  ssid_len;
    uint8_t  ssid[ATH6KL_IEEE80211_MAX_SSID_LEN];
    uint16_t ch;
    uint8_t  bssid[ATH6KL_ETH_ALEN];
    uint32_t ctrl_flags;
} ATH6KL_PACKED;

struct wmi_scan_params_cmd {
    uint16_t fg_start_period;
    uint16_t fg_end_period;
    uint16_t bg_period;
    uint16_t minact_chdwell_time;
    uint16_t maxact_chdwell_time;
    uint8_t  short_scan_ratio;
    uint8_t  scan_ctrl_flags;
    uint16_t pas_chdwell_time;
    uint16_t max_dfsch_act_time;
    uint32_t maxact_scan_per_ssid;
} ATH6KL_PACKED;

struct wmi_probed_ssid_cmd {
    uint8_t entry_index;
    uint8_t flag;
    uint8_t ssid_len;
    uint8_t ssid[ATH6KL_IEEE80211_MAX_SSID_LEN];
} ATH6KL_PACKED;

struct wmi_start_scan_cmd {
    uint32_t force_fg_scan;
    uint32_t is_legacy;
    uint32_t home_dwell_time;
    uint32_t force_scan_intvl;
    uint8_t  scan_type;
    uint8_t  num_ch;
    uint16_t ch_list[1];
} ATH6KL_PACKED;

struct wmi_bss_filter_cmd {
    uint8_t  bss_filter;
    uint8_t  reserved1;
    uint16_t reserved2;
    uint32_t ie_mask;
} ATH6KL_PACKED;

struct wmi_ready_event_2 {
    uint32_t sw_version;
    uint32_t abi_version;
    uint8_t  mac_addr[ATH6KL_ETH_ALEN];
    uint8_t  phy_cap;
} ATH6KL_PACKED;

struct wmi_connect_event_sta {
    uint16_t ch;
    uint8_t  bssid[ATH6KL_ETH_ALEN];
    uint16_t listen_intvl;
    uint16_t beacon_intvl;
    uint32_t nw_type;
} ATH6KL_PACKED;

struct wmi_disconnect_event_hdr {
    uint16_t proto_reason_status;
    uint8_t  bssid[ATH6KL_ETH_ALEN];
    uint8_t  disconn_reason;
    uint8_t  assoc_resp_len;
} ATH6KL_PACKED;

struct wmi_bss_info_hdr2 {
    uint16_t ch;
    uint8_t  frame_type;
    uint8_t  snr; /* RSSI in dBm = (int)snr - 95 */
    uint8_t  bssid[ATH6KL_ETH_ALEN];
    uint16_t ie_mask;
} ATH6KL_PACKED;

struct wmi_cmd_error_event {
    uint16_t cmd_id;
    uint8_t  err_code;
} ATH6KL_PACKED;

struct wmi_set_passphrase_cmd {
    uint8_t ssid[ATH6KL_IEEE80211_MAX_SSID_LEN];
    uint8_t passphrase[ATH6KL_MAX_PASSPHRASE_LEN];
    uint8_t ssid_len;
    uint8_t passphrase_len;
} ATH6KL_PACKED;

_Static_assert(sizeof(struct wmi_cmd_hdr) == 6U, "wmi_cmd_hdr must be 6 bytes");
_Static_assert(sizeof(struct wmi_data_hdr) == 6U, "wmi_data_hdr must be 6 bytes");
_Static_assert(sizeof(struct wmi_data_sync_cmd) == 1U, "wmi_data_sync_cmd must be 1 byte");
_Static_assert(sizeof(struct wmi_create_pstream_cmd) == 64U, "wmi_create_pstream_cmd must be 64 bytes");
_Static_assert(sizeof(struct wmi_add_cipher_key_cmd) == 51U, "wmi_add_cipher_key_cmd must be 51 bytes");
_Static_assert(sizeof(struct wmi_set_appie_hdr) == 2U, "wmi_set_appie_hdr must be 2 bytes");
_Static_assert(sizeof(struct wmi_connect_cmd) == 52U, "wmi_connect_cmd must be 52 bytes");
_Static_assert(sizeof(struct wmi_scan_params_cmd) == 20U, "wmi_scan_params_cmd must be 20 bytes");
_Static_assert(sizeof(struct wmi_probed_ssid_cmd) == 35U, "wmi_probed_ssid_cmd must be 35 bytes");
_Static_assert(sizeof(struct wmi_start_scan_cmd) == 20U, "wmi_start_scan_cmd must be 20 bytes");
_Static_assert(sizeof(struct wmi_ready_event_2) == 15U, "wmi_ready_event_2 must be 15 bytes");
_Static_assert(sizeof(struct wmi_bss_info_hdr2) == 12U, "wmi_bss_info_hdr2 must be 12 bytes");
_Static_assert(sizeof(struct wmi_set_passphrase_cmd) == 98U, "wmi_set_passphrase_cmd must be 98 bytes");

#endif /* CATFISHOS_ATH6KL_PROTO_H */
