/*
 * bt_priv.h - Internal declarations shared across bt.c, bt_bcsp.c, bt_bccmd.c.
 */
#ifndef CATFISHOS_BT_PRIV_H
#define CATFISHOS_BT_PRIV_H

#include "bt.h"

#include "bt_pskeys.h"
#include "board_power.h"
#include "delay.h"
#include "i2c.h"
#include "mmio.h"
#include "usif_hw.h"

#include <stddef.h>
#include <stdint.h>

#define BT_SPIN_LIMIT 200000U

#define HCI_EVT_INQUIRY_COMPLETE      0x01U
#define HCI_EVT_INQUIRY_RESULT        0x02U
#define HCI_EVT_REMOTE_NAME_COMPLETE  0x07U
#define HCI_EVT_CMD_COMPLETE          0x0EU
#define HCI_EVT_CMD_STATUS            0x0FU
#define HCI_EVT_INQUIRY_RESULT_RSSI   0x22U
#define HCI_EVT_EXT_INQUIRY_RESULT    0x2FU

#define HCI_OP_INQUIRY                0x0401U
#define HCI_OP_INQUIRY_CANCEL         0x0402U
#define HCI_OP_REMOTE_NAME_REQ        0x0419U
#define HCI_OP_SET_EVENT_MASK         0x0C01U
#define HCI_OP_RESET                  0x0C03U
#define HCI_OP_WRITE_LOCAL_NAME       0x0C13U
#define HCI_OP_WRITE_SCAN_ENABLE      0x0C1AU
#define HCI_OP_WRITE_CLASS_OF_DEV     0x0C24U
#define HCI_OP_WRITE_INQUIRY_MODE     0x0C45U
#define HCI_OP_READ_LOCAL_VERSION     0x1001U
#define HCI_OP_READ_BD_ADDR           0x1009U

extern struct bt_state bt_priv_st;
extern uint8_t bt_priv_tx_frame[560];
extern uint8_t bt_priv_rx_slip[560];
extern uint8_t bt_priv_dec_raw[4 + 256 + 2];
extern struct bt_bcsp_pkt bt_priv_rx_pkt;
extern uint8_t bt_priv_hci_cmd_buf[255];
extern uint8_t bt_priv_bccmd_buf[200];
extern uint8_t bt_priv_ps_pl[6 + 80 * 2];
extern uint16_t bt_priv_ps_rb[64];
extern uint8_t bt_priv_hq_pkt[164];
extern uint8_t bt_priv_hq_resp[164];
extern uint16_t bt_priv_hq_pkt_len;
extern uint16_t bt_priv_hq_pkt_full_len;
extern struct bt_scan_dev bt_priv_scan_devs[BT_SCAN_MAX_DEVS];
extern uint32_t bt_priv_scan_count;
extern uint16_t bt_priv_bccmd_seq;
extern int bt_priv_slip_in_frame;
extern uint32_t bt_priv_slip_len;

extern const uint8_t bt_priv_bcsp_sync[4];
extern const uint8_t bt_priv_bcsp_sync_resp[4];
extern const uint8_t bt_priv_bcsp_conf[4];
extern const uint8_t bt_priv_bcsp_conf_resp[4];
extern const uint8_t bt_priv_h4_hci_reset[4];

int bt_priv_mem_eq_n(const uint8_t *a, const uint8_t *b, uint32_t n);
int bt_priv_mem_eq4(const uint8_t *a, const uint8_t *b);
void bt_priv_mem_zero(void *dst, uint32_t n);
void bt_priv_mem_copy(uint8_t *dst, const uint8_t *src, uint32_t n);
uint32_t bt_priv_str_len_max(const char *s, uint32_t max_len);
void bt_priv_copy_clean_name(char *dst, uint32_t cap, const uint8_t *src, uint32_t len);
int bt_priv_usif3_rx_getc(uint8_t *out);

int bt_priv_bcsp_send_pkt(uint8_t seq, uint8_t ack, uint8_t rel, uint8_t ch,
                          const uint8_t *payload, uint16_t plen);
int bt_priv_bcsp_recv_pkt(struct bt_bcsp_pkt *out, uint32_t timeout_ms,
                          uint8_t *raw_cap, uint32_t raw_cap_sz, uint32_t *raw_len_out);
int bt_priv_bcsp_handle_rel_ack(const struct bt_bcsp_pkt *pkt);
void bt_priv_bcsp_handle_le(const struct bt_bcsp_pkt *pkt);
void bt_priv_record_unexp_pkt(const struct bt_bcsp_pkt *pkt);
void bt_priv_save_prof_rx(uint32_t prof_idx);

#endif
