/*
 * test_bt.c - Host ASan/UBSan unit tests for CSR8810 BCSP/USIF3 driver.
 */
#include "bt.h"
#include "i2c.h"
#include "mmio.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint32_t g_regs[0x200];
static uint32_t g_scu_804;
static uint32_t g_scu_10b4;
static uint32_t g_scu_10bc;
static uint32_t g_pcl49;
static uint32_t g_pcl50;
static uint32_t g_pcl68;
static uint32_t g_pcl70;
static uint32_t g_pcl72;
static uint32_t g_mock_hq_replies;
static uint32_t g_rst_low_seen;
static uint32_t g_rst_high_seen;
static uint32_t g_tx_count;
static uint8_t  g_tx_buf[4096];
static uint32_t g_tx_frame_pos;
static uint8_t  g_tx_frame_buf[512];
static int      g_tx_in_frame;
static uint32_t g_rx_pos;
static uint32_t g_rx_len;
static uint8_t  g_rx_buf[4096];
static uint8_t  g_pmu_gpo;
static uint32_t g_mock_mode; /* 0 = probe, 1 = bt_up + scan */
static uint32_t g_mock_sync_stage;
static uint8_t  g_mock_peer_seq;
static uint8_t  g_mock_peer_ack;
static uint32_t g_mock_ps_count;
static uint32_t g_mock_ps_01f6_seen;
static uint32_t g_mock_warm_reset_seen;
static uint16_t g_mock_ps_01fe;
static uint16_t g_mock_ps_21f5[64];
static uint16_t g_mock_ps_21f5_len;
static uint32_t g_mock_interleave_hq_mode; /* 1=HQ+resp, 2=HQ only */
static uint32_t g_mock_pcl70_toggle;
static uint32_t g_mock_pcl70_seq;
static uint16_t g_mock_radiotest_id;
static uint16_t g_mock_radiotest_p1;
/* Realistic USIF3 hardware FIFO model:
 * - 8-stage TX FIFO: asserts overflow if driver ignores TXFFS level.
 * - FIFO_CFG RXFA=0 (0x88) packs up to 4 bytes LE per RXD word read;
 *   RXFA=2 (0x2288) pops 1 byte per RXD read. */
#define MOCK_USIF_TX_FIFO_DEPTH 8U
static uint32_t g_tx_fifo_level;
static uint32_t g_tx_fifo_peak;
static uint32_t g_tx_overflows;
static uint32_t g_tx_total_pushed;
static uint32_t g_rx_word_reads;
static uint32_t g_rx_byte_reads;

static void mock_rx_push(const uint8_t *data, uint32_t len) {
    if (g_rx_pos == g_rx_len) {
        g_rx_pos = 0U;
        g_rx_len = 0U;
    }
    assert(g_rx_len + len <= sizeof(g_rx_buf));
    memcpy(g_rx_buf + g_rx_len, data, len);
    g_rx_len += len;
}

static void mock_send_bccmd_resp(uint16_t seq, uint16_t varid, uint16_t stat, uint16_t word5) {
    uint8_t pdu[18];
    memset(pdu, 0, sizeof(pdu));
    pdu[0]  = 0x01U; /* GETRESP */
    pdu[1]  = 0x00U;
    pdu[2]  = 0x09U; /* 9 words = 18 bytes */
    pdu[3]  = 0x00U;
    pdu[4]  = (uint8_t)(seq & 0xFFU);
    pdu[5]  = (uint8_t)((seq >> 8) & 0xFFU);
    pdu[6]  = (uint8_t)(varid & 0xFFU);
    pdu[7]  = (uint8_t)((varid >> 8) & 0xFFU);
    pdu[8]  = (uint8_t)(stat & 0xFFU);
    pdu[9]  = (uint8_t)((stat >> 8) & 0xFFU);
    pdu[10] = (uint8_t)(word5 & 0xFFU);
    pdu[11] = (uint8_t)((word5 >> 8) & 0xFFU);

    uint8_t f[64];
    uint32_t n = bt_bcsp_encode_frame(g_mock_peer_seq, g_mock_peer_ack, 1U,
                                      BT_BCSP_CH_BCCMD, pdu, (uint16_t)sizeof(pdu), f, sizeof(f));
    assert(n > 0U);
    g_mock_peer_seq = (uint8_t)((g_mock_peer_seq + 1U) & 7U);
    mock_rx_push(f, n);
}

static void mock_send_hci_evt(const uint8_t *evt, uint16_t elen) {
    uint8_t f[128];
    uint32_t n = bt_bcsp_encode_frame(g_mock_peer_seq, g_mock_peer_ack, 1U,
                                      BT_BCSP_CH_HCI_EVT, evt, elen, f, sizeof(f));
    assert(n > 0U);
    g_mock_peer_seq = (uint8_t)((g_mock_peer_seq + 1U) & 7U);
    mock_rx_push(f, n);
}

static void mock_handle_tx_frame(const uint8_t *slip, uint32_t slen) {
    struct bt_bcsp_pkt pkt;
    if (bt_bcsp_decode_frame(slip, slen, &pkt) != BT_OK) {
        return;
    }

    if (pkt.ch == BT_BCSP_CH_LE && pkt.len >= 4U) {
        static const uint8_t sync_req[4]  = { 0xDAU, 0xDCU, 0xEDU, 0xEDU };
        static const uint8_t conf_req[4]  = { 0xADU, 0xEFU, 0xACU, 0xEDU };
        if (memcmp(pkt.data, sync_req, 4U) == 0 && g_mock_sync_stage == 0U) {
            /* Reply with unsolicited peer SYNC + SYNC_RESP to exercise draining */
            uint8_t f[32];
            uint32_t n = bt_bcsp_encode_frame(0U, 0U, 0U, BT_BCSP_CH_LE, sync_req, 4U, f, sizeof(f));
            mock_rx_push(f, n);
            const uint8_t sync_resp[4] = { 0xACU, 0xAFU, 0xEFU, 0xEEU };
            n = bt_bcsp_encode_frame(0U, 0U, 0U, BT_BCSP_CH_LE, sync_resp, 4U, f, sizeof(f));
            mock_rx_push(f, n);
            g_mock_sync_stage = 1U;
        } else if (memcmp(pkt.data, conf_req, 4U) == 0 && g_mock_sync_stage == 1U) {
            /* Reply with 5-byte peer CONF (with config byte) + 5-byte CONF_RESP */
            const uint8_t peer_conf[5] = { 0xADU, 0xEFU, 0xACU, 0xEDU, 0x14U };
            uint8_t f[32];
            uint32_t n = bt_bcsp_encode_frame(0U, 0U, 0U, BT_BCSP_CH_LE, peer_conf, 5U, f, sizeof(f));
            mock_rx_push(f, n);
            const uint8_t conf_resp[5] = { 0xDEU, 0xADU, 0xD0U, 0xD0U, 0x14U };
            n = bt_bcsp_encode_frame(0U, 0U, 0U, BT_BCSP_CH_LE, conf_resp, 5U, f, sizeof(f));
            mock_rx_push(f, n);
            g_mock_sync_stage = 2U;
        }
        return;
    }

    if (pkt.ch == BT_BCSP_CH_BCCMD && pkt.len >= 18U) {
        g_mock_peer_ack = (uint8_t)((pkt.seq + 1U) & 7U);
        uint16_t type  = (uint16_t)(pkt.data[0] | ((uint16_t)pkt.data[1] << 8));
        uint16_t rseq  = (uint16_t)(pkt.data[4] | ((uint16_t)pkt.data[5] << 8));
        uint16_t varid = (uint16_t)(pkt.data[6] | ((uint16_t)pkt.data[7] << 8));

        if (type == BT_BCCMD_GETREQ && varid == BT_BCCMD_VAR_BUILDID) {
            if (g_mock_interleave_hq_mode == 3U) {
                /* Drop retransmit so the timeout-with-HQ-reply test actually times out. */
                return;
            }
            if (g_mock_interleave_hq_mode != 0U) {
                uint8_t hq_tx[32];
                memset(hq_tx, 0, sizeof(hq_tx));
                hq_tx[0] = 0x02U;
                hq_tx[2] = 0x10U;
                hq_tx[10] = 0x4DU;
                uint8_t hf[80];
                uint32_t hn = bt_bcsp_encode_frame(g_mock_peer_seq, pkt.seq, 1U,
                                                   BT_BCSP_CH_HQ, hq_tx, (uint16_t)sizeof(hq_tx),
                                                   hf, sizeof(hf));
                assert(hn > 0U);
                g_mock_peer_seq = (uint8_t)((g_mock_peer_seq + 1U) & 7U);
                mock_rx_push(hf, hn);
                if (g_mock_interleave_hq_mode == 1U) {
                    mock_send_bccmd_resp(rseq, varid, 0U, 6817U);
                    g_mock_interleave_hq_mode = 0U;
                } else {
                    g_mock_interleave_hq_mode = 3U;
                }
            } else {
                mock_send_bccmd_resp(rseq, varid, 0U, 6817U);
            }
        } else if (type == BT_BCCMD_GETREQ && varid == BT_BCCMD_VAR_INTERFACE_VER) {
            mock_send_bccmd_resp(rseq, varid, 0U, 0x0002U);
        } else if (type == BT_BCCMD_GETREQ && varid == BT_BCCMD_VAR_RAND) {
            static uint16_t s_mock_rnd = 0x1234U;
            mock_send_bccmd_resp(rseq, varid, 0U, s_mock_rnd++);
        } else if (type == BT_BCCMD_GETREQ && varid == BT_BCCMD_VAR_ANA_FTRIM) {
            mock_send_bccmd_resp(rseq, varid, 0U, 0x001DU);
        } else if (type == BT_BCCMD_GETREQ && varid == BT_BCCMD_VAR_BUILDID_LOADER) {
            mock_send_bccmd_resp(rseq, varid, 0U, 6817U);
        } else if (type == BT_BCCMD_GETREQ && varid == BT_BCCMD_VAR_PIO) {
            mock_send_bccmd_resp(rseq, varid, 0U, 0x0205U);
        } else if (type == BT_BCCMD_GETREQ && varid == BT_BCCMD_VAR_PIO_DIR) {
            mock_send_bccmd_resp(rseq, varid, 0U, 0x0001U);
        } else if (type == BT_BCCMD_GETREQ && varid == BT_BCCMD_VAR_CLOCK) {
            static uint32_t s_mock_clk = 0x00010000U;
            s_mock_clk += 320U;
            uint8_t pdu[18];
            memset(pdu, 0, sizeof(pdu));
            pdu[0]  = 0x01U; /* GETRESP */
            pdu[2]  = 0x09U; /* 9 words = 18 bytes */
            pdu[4]  = (uint8_t)(rseq & 0xFFU);
            pdu[5]  = (uint8_t)((rseq >> 8) & 0xFFU);
            pdu[6]  = (uint8_t)(varid & 0xFFU);
            pdu[7]  = (uint8_t)((varid >> 8) & 0xFFU);
            uint16_t hi = (uint16_t)((s_mock_clk >> 16) & 0xFFFFU);
            uint16_t lo = (uint16_t)(s_mock_clk & 0xFFFFU);
            pdu[10] = (uint8_t)(hi & 0xFFU);
            pdu[11] = (uint8_t)((hi >> 8) & 0xFFU);
            pdu[12] = (uint8_t)(lo & 0xFFU);
            pdu[13] = (uint8_t)((lo >> 8) & 0xFFU);
            uint8_t f[64];
            uint32_t n = bt_bcsp_encode_frame(g_mock_peer_seq, g_mock_peer_ack, 1U,
                                              BT_BCSP_CH_BCCMD, pdu, (uint16_t)sizeof(pdu), f, sizeof(f));
            assert(n > 0U);
            g_mock_peer_seq = (uint8_t)((g_mock_peer_seq + 1U) & 7U);
            mock_rx_push(f, n);
        } else if (type == BT_BCCMD_GETREQ && varid == BT_BCCMD_VAR_PS_NEXT) {
            uint16_t prev = (uint16_t)(pkt.data[10] | ((uint16_t)pkt.data[11] << 8));
            uint16_t next = (prev == 0U) ? 0x0001U : ((prev == 0x0001U) ? 0x01FEU : 0U);
            uint8_t pdu[18];
            memset(pdu, 0, sizeof(pdu));
            pdu[0]  = 0x01U; /* GETRESP */
            pdu[2]  = 0x09U; /* 9 words = 18 bytes */
            pdu[4]  = (uint8_t)(rseq & 0xFFU);
            pdu[5]  = (uint8_t)((rseq >> 8) & 0xFFU);
            pdu[6]  = (uint8_t)(varid & 0xFFU);
            pdu[7]  = (uint8_t)((varid >> 8) & 0xFFU);
            pdu[10] = pkt.data[10];
            pdu[11] = pkt.data[11];
            pdu[12] = pkt.data[12];
            pdu[13] = pkt.data[13];
            pdu[14] = (uint8_t)(next & 0xFFU);
            pdu[15] = (uint8_t)((next >> 8) & 0xFFU);
            uint8_t f[64];
            uint32_t n = bt_bcsp_encode_frame(g_mock_peer_seq, g_mock_peer_ack, 1U,
                                              BT_BCSP_CH_BCCMD, pdu, (uint16_t)sizeof(pdu), f, sizeof(f));
            assert(n > 0U);
            g_mock_peer_seq = (uint8_t)((g_mock_peer_seq + 1U) & 7U);
            mock_rx_push(f, n);
        } else if (type == BT_BCCMD_GETREQ && varid == BT_BCCMD_VAR_PS) {
            uint16_t pskey = (uint16_t)(pkt.data[10] | ((uint16_t)pkt.data[11] << 8));
            uint16_t max_w = (uint16_t)(pkt.data[12] | ((uint16_t)pkt.data[13] << 8));
            /* Verify Bug 3 fix: full GETREQ payload buffer allocated for response words. */
            assert(pkt.len >= (uint16_t)(16U + max_w * 2U));
            uint8_t pdu[160];
            uint16_t pdu_len = 20U;
            memset(pdu, 0, sizeof(pdu));
            pdu[0]  = 0x01U; /* GETRESP */
            pdu[4]  = (uint8_t)(rseq & 0xFFU);
            pdu[5]  = (uint8_t)((rseq >> 8) & 0xFFU);
            pdu[6]  = (uint8_t)(varid & 0xFFU);
            pdu[7]  = (uint8_t)((varid >> 8) & 0xFFU);
            pdu[10] = (uint8_t)(pskey & 0xFFU);
            pdu[11] = (uint8_t)((pskey >> 8) & 0xFFU);
            if (pskey == 0x01EAU) {
                pdu[12] = 2U;
                pdu[16] = 0x01U; pdu[17] = 0x00U;
                pdu[18] = 0x00U; pdu[19] = 0xC2U;
            } else if (pskey == 0x01BFU) {
                pdu[12] = 1U;
                pdu[16] = 0x06U; pdu[17] = 0x08U;
            } else if (pskey == 0x01FEU) {
                pdu[12] = 1U;
                pdu[16] = (uint8_t)(g_mock_ps_01fe & 0xFFU);
                pdu[17] = (uint8_t)((g_mock_ps_01fe >> 8) & 0xFFU);
            } else if (pskey == 0x21F5U && g_mock_ps_21f5_len > 0U) {
                uint16_t nw = (g_mock_ps_21f5_len < max_w) ? g_mock_ps_21f5_len : max_w;
                pdu[12] = (uint8_t)(nw & 0xFFU);
                pdu[13] = (uint8_t)((nw >> 8) & 0xFFU);
                for (uint16_t wi = 0U; wi < nw; wi++) {
                    pdu[16U + wi * 2U] = (uint8_t)(g_mock_ps_21f5[wi] & 0xFFU);
                    pdu[17U + wi * 2U] = (uint8_t)((g_mock_ps_21f5[wi] >> 8) & 0xFFU);
                }
                pdu_len = (uint16_t)(16U + nw * 2U);
                if (pdu_len < 18U) {
                    pdu_len = 18U;
                }
            }
            uint16_t total_w = (uint16_t)(pdu_len / 2U);
            pdu[2]  = (uint8_t)(total_w & 0xFFU);
            pdu[3]  = (uint8_t)((total_w >> 8) & 0xFFU);
            uint8_t f[360];
            uint32_t n = bt_bcsp_encode_frame(g_mock_peer_seq, g_mock_peer_ack, 1U,
                                              BT_BCSP_CH_BCCMD, pdu, pdu_len, f, sizeof(f));
            assert(n > 0U);
            g_mock_peer_seq = (uint8_t)((g_mock_peer_seq + 1U) & 7U);
            mock_rx_push(f, n);
        } else if (type == BT_BCCMD_SETREQ && varid == BT_BCCMD_VAR_PS) {
            uint16_t pskey = (uint16_t)(pkt.data[10] | ((uint16_t)pkt.data[11] << 8));
            uint16_t nwords = (uint16_t)(pkt.data[12] | ((uint16_t)pkt.data[13] << 8));
            uint16_t store = (uint16_t)(pkt.data[14] | ((uint16_t)pkt.data[15] << 8));
            assert(store == BT_PSSTORE_RAM);
            if (pskey == 0x01FEU) {
                assert(nwords == 1U);
                uint16_t w0 = (uint16_t)(pkt.data[16] | ((uint16_t)pkt.data[17] << 8));
                assert(w0 == 0x6590U);
                g_mock_ps_01fe = w0;
            } else if (pskey == 0x01F6U) {
                g_mock_ps_01f6_seen++;
            } else if (pskey == 0x21F5U) {
                assert(nwords <= 64U);
                g_mock_ps_21f5_len = nwords;
                for (uint16_t wi = 0U; wi < nwords; wi++) {
                    g_mock_ps_21f5[wi] = (uint16_t)(pkt.data[16U + wi * 2U] |
                                                    ((uint16_t)pkt.data[17U + wi * 2U] << 8));
                }
            }
            g_mock_ps_count++;
            mock_send_bccmd_resp(rseq, varid, 0U, 0U);
        } else if (type == BT_BCCMD_GETREQ && varid == BT_BCCMD_VAR_NO_VAR) {
            mock_send_bccmd_resp(rseq, varid, 0U, 0U);
        } else if (type == BT_BCCMD_SETREQ && varid == BT_BCCMD_VAR_RADIOTEST) {
            assert(pkt.len == 18U);
            g_mock_radiotest_id = (uint16_t)(pkt.data[10] | ((uint16_t)pkt.data[11] << 8));
            g_mock_radiotest_p1 = (uint16_t)(pkt.data[12] | ((uint16_t)pkt.data[13] << 8));
            mock_send_bccmd_resp(rseq, varid, 0U, 0U);
        } else if (type == BT_BCCMD_SETREQ && varid == BT_BCCMD_VAR_WARM_RESET) {
            uint8_t af[16];
            uint32_t an = bt_bcsp_encode_frame(0U, g_mock_peer_ack, 0U, BT_BCSP_CH_ACK, NULL, 0U, af, sizeof(af));
            assert(an > 0U);
            mock_rx_push(af, an);
            g_mock_warm_reset_seen++;
            g_mock_sync_stage = 0U;
            g_mock_peer_seq = 0U;
            g_mock_peer_ack = 0U;
        } else if (type == BT_BCCMD_GETREQ) {
            mock_send_bccmd_resp(rseq, varid, 1U, 0U); /* NO_SUCH_VARID */
        }
        return;
    }

    if (pkt.ch == BT_BCSP_CH_HQ && pkt.len >= 18U) {
        uint16_t type = (uint16_t)(pkt.data[0] | ((uint16_t)pkt.data[1] << 8));
        uint16_t stat = (uint16_t)(pkt.data[8] | ((uint16_t)pkt.data[9] << 8));
        if (type == BT_BCCMD_GETRESP && stat == 0U) {
            g_mock_hq_replies++;
        }
        return;
    }

    if (pkt.ch == BT_BCSP_CH_HCI_CMD && pkt.len >= 3U) {
        g_mock_peer_ack = (uint8_t)((pkt.seq + 1U) & 7U);
        uint16_t op = (uint16_t)(pkt.data[0] | ((uint16_t)pkt.data[1] << 8));

        if (op == 0x0C03U) { /* HCI_Reset */
            const uint8_t evt[6] = { 0x0EU, 0x04U, 0x01U, 0x03U, 0x0CU, 0x00U };
            mock_send_hci_evt(evt, sizeof(evt));
        } else if (op == 0x1001U) { /* Read_Local_Version_Information */
            const uint8_t evt[14] = {
                0x0EU, 0x0CU, 0x01U, 0x01U, 0x10U, 0x00U,
                0x05U, 0x34U, 0x12U, 0x05U, 0x0AU, 0x00U, 0x56U, 0x78U
            };
            mock_send_hci_evt(evt, sizeof(evt));
        } else if (op == 0x1009U) { /* Read_BD_ADDR */
            const uint8_t evt[12] = {
                0x0EU, 0x0AU, 0x01U, 0x09U, 0x10U, 0x00U,
                0x66U, 0x55U, 0x44U, 0x33U, 0x22U, 0x11U
            };
            mock_send_hci_evt(evt, sizeof(evt));
        } else if (op == 0x0C01U || op == 0x0C13U || op == 0x0C1AU || op == 0x0C24U || op == 0x0C45U) {
            const uint8_t evt[6] = {
                0x0EU, 0x04U, 0x01U,
                (uint8_t)(op & 0xFFU), (uint8_t)((op >> 8) & 0xFFU), 0x00U
            };
            mock_send_hci_evt(evt, sizeof(evt));
        } else if (op == 0x0402U) { /* HCI_Inquiry_Cancel */
            const uint8_t evt[6] = { 0x0EU, 0x04U, 0x01U, 0x02U, 0x04U, 0x00U };
            mock_send_hci_evt(evt, sizeof(evt));
        } else if (op == 0x0401U) { /* HCI_Inquiry */
            /* Status OK */
            const uint8_t st[6] = { 0x0FU, 0x04U, 0x00U, 0x01U, 0x01U, 0x04U };
            mock_send_hci_evt(st, sizeof(st));

            /* Inquiry Result with RSSI (0x22) for 2 devices in columnar (SoA) layout */
            const uint8_t rssi_evt[31] = {
                0x22U, 29U, 0x02U,
                /* BD_ADDR[2] */
                0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU,
                0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U,
                /* Page_Scan_Repetition_Mode[2] */
                0x01U, 0x02U,
                /* Reserved[2] */
                0x00U, 0x00U,
                /* Class_of_Device[2] */
                0x0CU, 0x02U, 0x5AU,
                0x04U, 0x04U, 0x24U,
                /* Clock_Offset[2] */
                0x21U, 0x43U,
                0x56U, 0x78U,
                /* RSSI[2] */
                (uint8_t)(-55), (uint8_t)(-67)
            };
            mock_send_hci_evt(rssi_evt, sizeof(rssi_evt));

            /* Extended Inquiry Result (0x2F) with Complete Local Name "Pixel" */
            uint8_t eir_evt[26];
            memset(eir_evt, 0, sizeof(eir_evt));
            eir_evt[0] = 0x2FU;
            eir_evt[1] = 24U;
            eir_evt[2] = 0x01U;
            eir_evt[3] = 0x01U; eir_evt[4] = 0x02U; eir_evt[5] = 0x03U;
            eir_evt[6] = 0x04U; eir_evt[7] = 0x05U; eir_evt[8] = 0x06U;
            eir_evt[9] = 0x01U;
            eir_evt[11] = 0x04U; eir_evt[12] = 0x04U; eir_evt[13] = 0x24U;
            eir_evt[16] = (uint8_t)(-48);
            eir_evt[17] = 6U;    /* len = type + 5 chars */
            eir_evt[18] = 0x09U; /* Complete Local Name */
            memcpy(eir_evt + 19U, "Pixel", 5U);
            mock_send_hci_evt(eir_evt, sizeof(eir_evt));

            /* Inquiry Complete (0x01) */
            const uint8_t done[3] = { 0x01U, 0x01U, 0x00U };
            mock_send_hci_evt(done, sizeof(done));
        } else if (op == 0x0419U) { /* Remote_Name_Request */
            const uint8_t st[6] = { 0x0FU, 0x04U, 0x00U, 0x01U, 0x19U, 0x04U };
            mock_send_hci_evt(st, sizeof(st));

            uint8_t rn[16];
            memset(rn, 0, sizeof(rn));
            rn[0] = 0x07U;
            rn[1] = 14U;
            rn[2] = 0x00U;
            memcpy(rn + 3U, pkt.data + 3U, 6U);
            memcpy(rn + 9U, "Headset", 7U);
            mock_send_hci_evt(rn, sizeof(rn));
        }
    }
}

uint32_t host_mmio_rd32(uint32_t addr) {
    if (addr == USIF3_BASE + USIF3_OFF_RXD) {
        uint32_t fcfg = g_regs[USIF3_OFF_FIFO_CFG >> 2];
        uint32_t rxfa = fcfg & 0x07U; /* bits[2:0]: 0=4B word, 2=1B (TXFA/RXFA) */
        /* Real USIF3 layout uses 0x0088 (RXFA=0,TXFA=0) vs 0x2288 (bits[14:12]=2,bits[10:8]=2). */
        uint32_t is_1b = (((fcfg >> 8) & 0x07U) == 2U) || (rxfa == 2U);
        uint32_t avail = (g_rx_len > g_rx_pos) ? (g_rx_len - g_rx_pos) : 0U;
        if (avail == 0U) {
            return 0U;
        }
        if (is_1b) {
            g_rx_byte_reads++;
            return (uint32_t)g_rx_buf[g_rx_pos++];
        }
        /* Word-packed FIFO (FIFO_CFG=0x88): one read pops up to 4 bytes LE. */
        uint32_t pop = (avail > 4U) ? 4U : avail;
        uint32_t w = 0U;
        for (uint32_t i = 0U; i < pop; i++) {
            w |= ((uint32_t)g_rx_buf[g_rx_pos++] << (i * 8U));
        }
        g_rx_word_reads++;
        return w;
    }
    if (addr == USIF3_BASE + USIF3_OFF_FIFO_STAT) {
        uint32_t avail = (g_rx_len > g_rx_pos) ? (g_rx_len - g_rx_pos) : 0U;
        if (avail > 0xFFU) {
            avail = 0xFFU;
        }
        uint32_t txffs = g_tx_fifo_level;
        /* Drain one stage per status poll to model shifter progress. */
        if (g_tx_fifo_level > 0U) {
            g_tx_fifo_level--;
        }
        return (txffs << 16) | avail;
    }
    if (addr >= USIF3_BASE && addr < USIF3_BASE + 0x200U) {
        uint32_t off = addr - USIF3_BASE;
        if (off == USIF3_OFF_SWCID) {
            return 0x000001C0U;
        }
        if (off == USIF3_OFF_CLC_STAT) {
            uint32_t clc = g_regs[USIF3_OFF_CLC >> 2];
            uint32_t st = 0U;
            if (clc == USIF3_CLC_MOD_EN || clc == USIF3_CLC_CONFIG || clc == USIF3_CLC_RUN) {
                st |= USIF3_CLC_STAT_MODEN;
            }
            if (clc == USIF3_CLC_RUN) {
                st |= USIF3_CLC_STAT_RUN;
            }
            return st;
        }
        return g_regs[off >> 2];
    }
    if (addr == BT_SCU_PWR_REG) {
        return g_scu_804;
    }
    if (addr == BT_SCU_CLKOUT_REG) {
        return g_scu_10b4;
    }
    if (addr == BT_SCU_USIF3_CLK_REG) {
        return g_scu_10bc;
    }
    if (addr == BT_PCL_USIF3_49) {
        return g_pcl49;
    }
    if (addr == BT_PCL_USIF3_50) {
        return g_pcl50;
    }
    if (addr == BT_PCL_BT_RST) {
        return g_pcl68;
    }
    if (addr == BT_PCL_BT_CLK) {
        if (g_mock_pcl70_toggle != 0U) {
            uint32_t bit = (g_mock_pcl70_seq++ & 1U) << 9;
            return (g_pcl70 & ~(1U << 9)) | bit;
        }
        return g_pcl70;
    }
    if (addr == BT_PCL_FSYS_EN) {
        return g_pcl72;
    }
    if (addr == 0xE4900800U) {
        return 0x08012C86U;
    }
    if (addr == 0xE49010A0U) {
        return 0x00071313U;
    }
    if (addr == 0xE49020A8U) {
        return 0x00000008U;
    }
    if (addr == 0xE4A00220U) {
        return 0x003C0600U;
    }
    if (addr == 0xE480012CU) {
        return 0x0000C311U;
    }
    return 0U;
}

void host_mmio_wr32(uint32_t addr, uint32_t val) {
    if (addr == USIF3_BASE + USIF3_OFF_TXD) {
        g_tx_total_pushed++;
        g_tx_fifo_level++;
        if (g_tx_fifo_level > g_tx_fifo_peak) {
            g_tx_fifo_peak = g_tx_fifo_level;
        }
        if (g_tx_fifo_level > MOCK_USIF_TX_FIFO_DEPTH) {
            g_tx_overflows++;
        }
        uint8_t b = (uint8_t)(val & 0xFFU);
        if (g_tx_count < sizeof(g_tx_buf)) {
            g_tx_buf[g_tx_count] = b;
        }
        g_tx_count++;

        if (b == BT_SLIP_END) {
            if (g_tx_in_frame && g_tx_frame_pos >= 4U) {
                mock_handle_tx_frame(g_tx_frame_buf, g_tx_frame_pos);
                g_tx_frame_pos = 0U;
                g_tx_in_frame = 0;
            } else {
                g_tx_in_frame = 1;
                g_tx_frame_pos = 0U;
            }
        } else if (g_tx_in_frame && g_tx_frame_pos < sizeof(g_tx_frame_buf)) {
            g_tx_frame_buf[g_tx_frame_pos++] = b;
        }
        return;
    }
    if (addr >= USIF3_BASE && addr < USIF3_BASE + 0x200U) {
        g_regs[(addr - USIF3_BASE) >> 2] = val;
        return;
    }
    if (addr == BT_SCU_PWR_REG) {
        g_scu_804 = val;
        return;
    }
    if (addr == BT_SCU_CLKOUT_REG) {
        g_scu_10b4 = val;
        return;
    }
    if (addr == BT_SCU_USIF3_CLK_REG) {
        g_scu_10bc = val;
        return;
    }
    if (addr == BT_PCL_USIF3_49) {
        g_pcl49 = val;
        return;
    }
    if (addr == BT_PCL_USIF3_50) {
        g_pcl50 = val;
        return;
    }
    if (addr == BT_PCL_BT_RST) {
        g_pcl68 = val;
        if (val == BT_PCL_RST_LOW) {
            g_rst_low_seen++;
        } else if (val == BT_PCL_RST_HIGH) {
            g_rst_high_seen++;
        }
        return;
    }
    if (addr == BT_PCL_BT_CLK) {
        g_pcl70 = val;
        return;
    }
    if (addr == BT_PCL_FSYS_EN) {
        g_pcl72 = val;
        return;
    }
}

void platform_udelay(uint32_t us) { (void)us; }
void platform_mdelay(uint32_t ms) { (void)ms; }

int i2c_write_read(enum i2c_bus bus, uint8_t addr7,
                   const uint8_t *tx, uint32_t tx_len,
                   uint8_t *rx, uint32_t rx_len) {
    if (bus == I2C_BUS_PMU && addr7 == BT_PMU_I2C_ADDR && tx_len == 1U && rx_len == 1U) {
        if (tx[0] == BT_PMU_REG_GPO) {
            rx[0] = g_pmu_gpo;
            return I2C_OK;
        }
        if (tx[0] < 32U) {
            rx[0] = (uint8_t)(0xA0U + tx[0]);
            return I2C_OK;
        }
    }
    return I2C_ERR_NACK;
}

int i2c_write(enum i2c_bus bus, uint8_t addr7, const uint8_t *buf, uint32_t len) {
    if (bus == I2C_BUS_PMU && addr7 == BT_PMU_I2C_ADDR && len == 2U && buf[0] == BT_PMU_REG_GPO) {
        g_pmu_gpo = buf[1];
        return I2C_OK;
    }
    return I2C_ERR_NACK;
}

static void reset_mock(void) {
    memset(g_regs, 0, sizeof(g_regs));
    g_scu_804 = 0x00000400U;
    g_scu_10b4 = 0U;
    g_scu_10bc = 0x020B000AU; /* live reset default (52 MHz) */
    g_pcl49 = BT_PCL_GPIO_DEFAULT;
    g_pcl50 = BT_PCL_GPIO_DEFAULT;
    g_pcl68 = BT_PCL_GPIO_DEFAULT;
    g_pcl70 = BT_PCL_GPIO_DEFAULT;
    g_pcl72 = 0U;
    g_mock_hq_replies = 0U;
    g_rst_low_seen = 0U;
    g_rst_high_seen = 0U;
    g_pmu_gpo = 0U;
    g_tx_count = 0U;
    g_tx_frame_pos = 0U;
    g_tx_in_frame = 0;
    g_rx_pos = 0U;
    g_rx_len = 0U;
    g_mock_sync_stage = 0U;
    g_mock_peer_seq = 0U;
    g_mock_peer_ack = 0U;
    g_mock_ps_count = 0U;
    g_mock_ps_01f6_seen = 0U;
    g_mock_warm_reset_seen = 0U;
    g_mock_ps_01fe = 0U;
    g_mock_ps_21f5_len = 0U;
    memset(g_mock_ps_21f5, 0, sizeof(g_mock_ps_21f5));
    g_mock_interleave_hq_mode = 0U;
    g_mock_pcl70_toggle = 0U;
    g_mock_pcl70_seq = 0U;
    g_mock_radiotest_id = 0xFFFFU;
    g_mock_radiotest_p1 = 0xFFFFU;
    g_tx_fifo_level = 0U;
    g_tx_fifo_peak = 0U;
    g_tx_overflows = 0U;
    g_tx_total_pushed = 0U;
    g_rx_word_reads = 0U;
    g_rx_byte_reads = 0U;
}

static void test_bcsp_slip_roundtrip(void) {
    /* Golden wire vector captured live from CSR8810A04 on GT-S5222 (2026-12-25) */
    static const uint8_t sync_pl[4] = { 0xDAU, 0xDCU, 0xEDU, 0xEDU };
    static const uint8_t live_sync[12] = {
        0xC0U, 0x40U, 0x41U, 0x00U, 0x7EU, 0xDAU, 0xDCU, 0xEDU, 0xEDU, 0xA9U, 0x7AU, 0xC0U
    };
    uint8_t sframe[32];
    uint32_t slen = bt_bcsp_encode_frame(0U, 0U, 0U, BT_BCSP_CH_LE, sync_pl, 4U, sframe, sizeof(sframe));
    assert(slen == sizeof(live_sync));
    assert(memcmp(sframe, live_sync, sizeof(live_sync)) == 0);

    struct bt_bcsp_pkt spkt;
    assert(bt_bcsp_decode_frame(live_sync + 1U, sizeof(live_sync) - 2U, &spkt) == BT_OK);
    assert(spkt.crc == 1U && spkt.ch == BT_BCSP_CH_LE && spkt.len == 4U);
    assert(memcmp(spkt.data, sync_pl, 4U) == 0);

    /* Corrupt CRC-16 byte must fail with BT_ERR_PROTO */
    uint8_t bad_crc[12];
    memcpy(bad_crc, live_sync, sizeof(live_sync));
    bad_crc[9] ^= 0x01U;
    assert(bt_bcsp_decode_frame(bad_crc + 1U, sizeof(bad_crc) - 2U, &spkt) == BT_ERR_PROTO);

    const uint8_t pl[5] = { 0xC0U, 0xDBU, 0x01U, 0xC0U, 0x55U };
    uint8_t frame[64];
    uint32_t flen = bt_bcsp_encode_frame(3U, 5U, 1U, BT_BCSP_CH_HCI_CMD, pl, 5U, frame, sizeof(frame));
    assert(flen > 10U);
    assert(frame[0] == BT_SLIP_END && frame[flen - 1U] == BT_SLIP_END);

    struct bt_bcsp_pkt pkt;
    int rc = bt_bcsp_decode_frame(frame + 1U, flen - 2U, &pkt);
    assert(rc == BT_OK);
    assert(pkt.seq == 3U && pkt.ack == 5U && pkt.crc == 1U && pkt.rel == 1U && pkt.ch == BT_BCSP_CH_HCI_CMD);
    assert(pkt.len == 5U && memcmp(pkt.data, pl, 5U) == 0);

    /* Pure ACK frames omit CRC */
    uint8_t aframe[16];
    uint32_t alen = bt_bcsp_encode_frame(0U, 4U, 0U, BT_BCSP_CH_ACK, NULL, 0U, aframe, sizeof(aframe));
    assert(alen == 6U);
    assert(bt_bcsp_decode_frame(aframe + 1U, alen - 2U, &pkt) == BT_OK);
    assert(pkt.crc == 0U && pkt.ch == BT_BCSP_CH_ACK && pkt.ack == 4U && pkt.len == 0U);

    /* Corrupt header checksum byte must fail */
    frame[4] ^= 0xFFU;
    assert(bt_bcsp_decode_frame(frame + 1U, flen - 2U, &pkt) == BT_ERR_PROTO);
}

static void test_probe_and_stock_uart(void) {
    reset_mock();
    g_regs[USIF3_OFF_BRG_CFG >> 2] = 0x700U; /* real silicon reset state */
    g_mock_mode = 0U;

    /* Guard against non-PCL addresses */
    assert(bt_pcl_pulse(0xE0400000U, 0U, 1U) == BT_ERR_INVAL);
    assert(bt_pcl_pulse(0xE4800021U, 0U, 1U) == BT_ERR_INVAL);

    struct bt_probe_result res;
    int rc = bt_probe(&res, BT_PRTC_8E1);
    assert(rc == BT_OK);
    assert(res.powered == 1U && g_pmu_gpo == 0x11U);
    assert(res.uart_ok == 1U);
    assert(res.baud_profile == BT_BAUD_PROF_CODE_26M);
    assert(res.bcsp_sync_ok == 1U);

    /* Verify clocks & BT_RST pulse (sub_5E73DC) */
    assert((g_scu_10b4 & (BT_SCU_CLKOUT0_32K_EN | BT_SCU_FSYS1_EN)) ==
           (BT_SCU_CLKOUT0_32K_EN | BT_SCU_FSYS1_EN));
    assert((g_scu_10bc & BT_SCU_USIF3_CLK_MASK) == BT_SCU_USIF3_CLK_26M);
    assert(g_pcl70 == BT_PCL_CLK_EN);
    assert(g_rst_low_seen == 1U && g_rst_high_seen == 1U && g_pcl68 == BT_PCL_RST_HIGH);
    assert(g_pcl49 == BT_PCL49_M0_TX && g_pcl50 == BT_PCL50_M0_CTS);

    /* Verify stock CODE 115200 8E1 registers (0x634735B8) + BRG_CFG|=1 + 1B FIFO align */
    assert(g_regs[USIF3_OFF_CLC >> 2] == USIF3_CLC_RUN);
    assert(g_regs[USIF3_OFF_CLC_CNT >> 2] == 1U);
    assert(g_regs[USIF3_OFF_BRG_CFG >> 2] == 0x701U);
    assert(g_regs[USIF3_OFF_BGR >> 2] == BT_UART_CODE_BGR_115200);
    assert((g_regs[USIF3_OFF_FDIV_CFG >> 2] & 0x1FFFU) == BT_UART_CODE_FDIV_115200);
    assert(g_regs[USIF3_OFF_TMO_CFG >> 2] == BT_UART_CODE_TMO_115200);
    assert(g_regs[USIF3_OFF_MSS_CTRL >> 2] == 0U);
    assert(g_regs[USIF3_OFF_PRTC_CFG >> 2] == 0x00000108U);
    assert(g_regs[USIF3_OFF_FIFO_CFG >> 2] == USIF3_FIFO_CFG_UART_1B);

    uint8_t evt[32];
    uint32_t elen = 0U;
    rc = bt_bcsp_hci_cmd(0x0C03U, NULL, 0U, evt, sizeof(evt), &elen, 500U);
    assert(rc == BT_OK && elen == 6U && evt[0] == 0x0EU && evt[5] == 0x00U);
}

static void test_bt_up_vis_scan_off(void) {
    reset_mock();
    g_mock_mode = 1U;

    struct bt_state st0;
    bt_get_state(&st0);
    assert(bt_up() == BT_OK);
    struct bt_state st;
    bt_get_state(&st);
    assert(st.ready == 1U && st.discoverable == 1U && st.bcsp_synced == 1U && st.bcsp_bad_hdr == st0.bcsp_bad_hdr);
    assert(g_scu_804 == BT_SCU_PWR_ON);
    assert(st.bccmd_build_id == 6817U && st.bccmd_ps_ok == 28U && st.bccmd_ps_fail == 0U);
    assert(st.warm_reset_done == 1U && st.wrst_acked == 1U && g_mock_warm_reset_seen == 1U && g_mock_ps_count == 28U);
    assert(g_mock_ps_01f6_seen == 0U);
    assert(st.baud_profile == BT_BAUD_PROF_CODE_26M);
    assert(st.ps_01ea_def[0] == 0x0001U && st.ps_01ea_def[1] == 0xC200U && st.ps_01bf_def == 0x0806U);
    assert(st.ver_valid == 1U && st.hci_ver == 5U && st.hci_rev == 0x1234U && st.mfg_id == 0x000AU);
    assert(st.bd_addr_valid == 1U && st.bd_addr[5] == 0x11U && st.bd_addr[0] == 0x66U);

    assert(bt_set_discoverable(1) == BT_OK);
    bt_get_state(&st);
    assert(st.discoverable == 1U);

    struct bt_scan_dev devs[BT_SCAN_MAX_DEVS];
    uint32_t count = 0U;
    assert(bt_scan(2U, devs, BT_SCAN_MAX_DEVS, &count) == BT_OK);
    assert(count == 3U);
    assert(devs[0].has_rssi == 1U && devs[0].rssi == -55);
    assert(devs[0].page_scan_rep == 0x01U && devs[0].clock_offset == 0x4321U);
    assert(strcmp(devs[0].name, "Headset") == 0);
    assert(devs[1].has_rssi == 1U && devs[1].rssi == -67);
    assert(devs[1].page_scan_rep == 0x02U && devs[1].clock_offset == 0x7856U);
    assert(devs[1].bd_addr[0] == 0x11U && devs[1].bd_addr[5] == 0x66U);
    assert(devs[1].cod[0] == 0x04U && devs[1].cod[2] == 0x24U);
    assert(strcmp(devs[1].name, "Headset") == 0);
    assert(devs[2].has_rssi == 1U && devs[2].rssi == -48);
    assert(strcmp(devs[2].name, "Pixel") == 0);

    assert(bt_off() == BT_OK);
    bt_get_state(&st);
    assert(st.ready == 0U && st.powered == 0U && st.bcsp_synced == 0U && st.discoverable == 0U);
    assert(g_pcl68 == BT_PCL_RST_LOW);
    /* Shared MAX8985 GPO2 and SCU+0x804 rail must stay untouched on bt_off() */
    assert(g_pmu_gpo == 0x11U);
    assert(g_scu_804 == BT_SCU_PWR_ON);
    /* Hardware 8-stage TX FIFO must never overflow during 33-PSKey bootstrap (<=144B frames). */
    assert(g_tx_overflows == 0U);
    assert(g_tx_fifo_peak <= 4U);
    assert(g_tx_total_pushed > 500U);
    assert(g_rx_byte_reads > 0U && g_rx_word_reads == 0U);
}

static void test_fifo_word_unpack_and_tx_limit(void) {
    /* Verify usif3_hw_getc() recovers all bytes when FIFO_CFG=0x88 packs 4B LE per read. */
    reset_mock();
    g_regs[USIF3_OFF_FIFO_CFG >> 2] = 0x00000088U;
    static const uint8_t pat[10] = { 0xC0U, 0x40U, 0x41U, 0x00U, 0x7EU, 0xDAU, 0xDCU, 0xEDU, 0xEDU, 0xC0U };
    mock_rx_push(pat, sizeof(pat));

    uint8_t got[16];
    uint32_t n = bt_uart_read(got, sizeof(got), 10U);
    assert(n == sizeof(pat));
    assert(memcmp(got, pat, sizeof(pat)) == 0);
    assert(g_rx_word_reads == 3U && g_rx_byte_reads == 0U);

    /* Large burst (160B) must respect TXFFS < 4 and never overflow the 8-stage FIFO. */
    g_regs[USIF3_OFF_FIFO_CFG >> 2] = USIF3_FIFO_CFG_UART_1B;
    uint8_t big[160];
    for (uint32_t i = 0U; i < sizeof(big); i++) {
        big[i] = (uint8_t)(i & 0x7FU); /* avoid SLIP_END */
    }
    assert(bt_uart_write(big, sizeof(big)) == BT_OK);
    assert(g_tx_overflows == 0U);
    assert(g_tx_fifo_peak <= 4U);
    assert(g_tx_total_pushed == sizeof(big));
}

static void test_uart_write_drains_rx(void) {
    reset_mock();
    g_regs[USIF3_OFF_FIFO_CFG >> 2] = USIF3_FIFO_CFG_UART_1B;
    const uint8_t rx_in[6] = { 0xC0U, 0x40U, 0x41U, 0x00U, 0x7EU, 0xC0U };
    mock_rx_push(rx_in, sizeof(rx_in));

    const uint8_t tx_out[16] = {
        0xC0U, 0x40U, 0x41U, 0x00U, 0x7EU, 0xADU, 0xEFU, 0xACU,
        0xEDU, 0xA1U, 0xA6U, 0xC0U, 0x01U, 0x02U, 0x03U, 0x04U
    };
    assert(bt_uart_write(tx_out, sizeof(tx_out)) == BT_OK);
    assert(g_tx_overflows == 0U);
    assert(g_tx_fifo_peak <= 4U);

    /* Incoming bytes must survive in SW RX ring while TX runs. */
    uint8_t got[16];
    uint32_t n = bt_uart_read(got, sizeof(got), 10U);
    assert(n == sizeof(rx_in));
    assert(memcmp(got, rx_in, sizeof(rx_in)) == 0);
}

static void test_bootstrap_modes(void) {
    assert(bt_csr8810_bootstrap_mode(99U) == BT_ERR_INVAL);

    static const struct { uint32_t mode; uint32_t exp_ps; uint8_t exp_prof; int has_21f5; uint32_t exp_01f6; } cases[] = {
        { BT_BOOT_MODE_STOCK_NO_21F5,      31U, BT_BAUD_PROF_ROM_DIV4,   0, 1U },
        { BT_BOOT_MODE_STOCK_ALL32,        32U, BT_BAUD_PROF_ROM_DIV4,   1, 1U },
        { BT_BOOT_MODE_STOCK_ALL33_1843K,  33U, BT_BAUD_PROF_CODE_1843K, 1, 1U },
        { BT_BOOT_MODE_STOCK_NO21F5_1843K, 32U, BT_BAUD_PROF_CODE_1843K, 0, 1U },
        { BT_BOOT_MODE_NOSLEEP_NO_21F5,    29U, BT_BAUD_PROF_ROM_DIV4,   0, 1U },
        { BT_BOOT_MODE_NOSLEEP_ALL32,      30U, BT_BAUD_PROF_ROM_DIV4,   1, 1U },
        { BT_BOOT_MODE_MIN_21F5,            8U, BT_BAUD_PROF_ROM_DIV4,   1, 1U },
        { BT_BOOT_MODE_FTRIM_DEF_21F5,      5U, BT_BAUD_PROF_ROM_DIV4,   1, 0U },
        { BT_BOOT_MODE_MIN_NOPATCH,         4U, BT_BAUD_PROF_ROM_DIV4,   0, 0U },
        { BT_BOOT_MODE_NOSLEEP_KEEP_FTRIM, 28U, BT_BAUD_PROF_ROM_DIV4,   0, 0U },
        { BT_BOOT_MODE_STOCK_KEEP_FTRIM,   30U, BT_BAUD_PROF_ROM_DIV4,   0, 0U },
    };
    struct bt_state st;
    for (uint32_t i = 0U; i < (uint32_t)(sizeof(cases) / sizeof(cases[0])); i++) {
        reset_mock();
        g_mock_mode = 1U;
        assert(bt_hw_power_on() == BT_OK);
        assert(g_scu_804 == BT_SCU_PWR_ON);
        assert(g_pcl72 == BT_PCL_FSYS_EN_VAL);
        bt_usif3_set_pinmux(1, BT_PCL49_M0_TX, BT_PCL50_M0_CTS);
        assert(bt_usif3_uart_init(BT_UART_BGR_115200, BT_UART_ROM_FDIV_115200_26M, BT_PRTC_8E1) == BT_OK);
        assert(bt_bcsp_sync(12U) == BT_OK);
        assert(bt_csr8810_bootstrap_mode(cases[i].mode) == BT_OK);
        bt_get_state(&st);
        assert(st.bccmd_ps_ok == cases[i].exp_ps && g_mock_ps_count == cases[i].exp_ps);
        assert(g_mock_ps_01f6_seen == cases[i].exp_01f6);
        assert(st.ps_01fe_rb == 0x6590U);
        if (cases[i].has_21f5) {
            assert(st.ps_21f5_rb_rc == BT_OK && st.ps_21f5_rb_n == 58U && st.ps_21f5_rb_mis == 0U);
        } else {
            assert(st.ps_21f5_rb_n == 0U && st.ps_21f5_rb_mis == 0U);
        }
        assert(g_mock_warm_reset_seen == 1U && st.wrst_acked == 1U);
        assert(st.baud_profile == cases[i].exp_prof);
        assert(g_tx_overflows == 0U && g_tx_fifo_peak <= 4U);
    }

    /* Verify tx_seq is restored when an HCI command times out without peer ACK. */
    reset_mock();
    g_mock_mode = 1U;
    assert(bt_hw_power_on() == BT_OK);
    bt_usif3_set_pinmux(1, BT_PCL49_M0_TX, BT_PCL50_M0_CTS);
    assert(bt_usif3_uart_init(BT_UART_BGR_115200, BT_UART_ROM_FDIV_115200_26M, BT_PRTC_8E1) == BT_OK);
    assert(bt_bcsp_sync(12U) == BT_OK);
    uint16_t bid = 0U;
    assert(bt_bccmd_get_u16(BT_BCCMD_VAR_BUILDID, &bid) == BT_OK && bid == 6817U);

    /* Verify bt_sample_clk32k_pin() detects bit 9 toggles. */
    uint32_t c_or = 0U, c_and = 0U;
    g_mock_pcl70_toggle = 1U;
    assert(bt_sample_clk32k_pin(8U, &c_or, &c_and) == 7U);
    assert(((c_or ^ c_and) & (1U << 9)) != 0U);
    g_mock_pcl70_toggle = 0U;
    assert(bt_sample_clk32k_pin(4U, &c_or, &c_and) == 0U);

    /* Verify bt_bccmd_get_raw() on known and unknown varids. */
    uint16_t raw_stat = 0xFFFFU, raw_w[4] = { 0U, 0U, 0U, 0U }, raw_n = 0U;
    assert(bt_bccmd_get_raw(BT_BCCMD_VAR_INTERFACE_VER, &raw_stat, raw_w, 4U, &raw_n) == BT_OK);
    assert(raw_stat == 0U && raw_n >= 1U && raw_w[0] == 0x0002U);
    assert(bt_bccmd_get_raw(BT_BCCMD_VAR_ANA_FTRIM, &raw_stat, raw_w, 4U, &raw_n) == BT_OK);
    assert(raw_stat == 0U && raw_w[0] == 0x001DU);
    assert(bt_bccmd_get_raw(BT_BCCMD_VAR_BUILDID_LOADER, &raw_stat, raw_w, 4U, &raw_n) == BT_OK);
    assert(raw_stat == 0U && raw_w[0] == 6817U);
    assert(bt_bccmd_get_raw(BT_BCCMD_VAR_RAND, &raw_stat, raw_w, 4U, &raw_n) == BT_OK);
    assert(raw_stat == 0U && raw_w[0] == 0x1234U);
    assert(bt_bccmd_get_raw(BT_BCCMD_VAR_PIO, &raw_stat, raw_w, 4U, &raw_n) == BT_OK);
    assert(raw_stat == 0U && raw_w[0] == 0x0205U);
    assert(bt_bccmd_get_raw(BT_BCCMD_VAR_PIO_DIR, &raw_stat, raw_w, 4U, &raw_n) == BT_OK);
    assert(raw_stat == 0U && raw_w[0] == 0x0001U);
    assert(bt_bccmd_get_raw(0x2000U, &raw_stat, raw_w, 4U, &raw_n) == BT_ERR_PROTO);
    assert(raw_stat == 1U && raw_n == 0U);

    uint32_t clk0 = 0U, clk1 = 0U;
    assert(bt_bccmd_get_u32(BT_BCCMD_VAR_CLOCK, &clk0) == BT_OK);
    assert(bt_bccmd_get_u32(BT_BCCMD_VAR_CLOCK, &clk1) == BT_OK);
    assert((clk1 - clk0) == 320U);

    uint16_t next_k = 0U;
    assert(bt_bccmd_ps_next(0x0000U, 0x0000U, &next_k) == BT_OK && next_k == 0x0001U);
    assert(bt_bccmd_ps_next(0x0001U, 0x0000U, &next_k) == BT_OK && next_k == 0x01FEU);
    assert(bt_bccmd_ps_next(0x01FEU, 0x0000U, &next_k) == BT_OK && next_k == 0x0000U);

    struct bt_soc_regs sr;
    bt_dump_soc_regs(&sr);
    assert(sr.scu_800[0] == 0U && sr.scu_800[1] == BT_SCU_PWR_ON && sr.scu_800[2] == 0U);
    assert(sr.scu_10a0[0] == 0x00071313U && sr.scu_20a8[0] == 0x00000008U);
    assert(sr.scu_20a8[2] == 0U && sr.scu_20a8[3] == 0U);
    assert(sr.pmu_afe[0] == 0x003C0600U && sr.pcl[0] == 0x0000C311U);
    assert(sr.pcl[5] == BT_PCL_FSYS_EN_VAL);

    uint8_t pmu_buf[16];
    assert(bt_pmu_read_regs(0U, pmu_buf, sizeof(pmu_buf)) == BT_OK);
    assert(pmu_buf[0] == 0xA0U && pmu_buf[BT_PMU_REG_GPO] == g_pmu_gpo && pmu_buf[15] == 0xAFU);

    bt_get_state(&st);
    uint8_t seq0 = st.tx_seq;
    uint8_t evt[16];
    uint32_t elen = 0U;
    assert(bt_bcsp_hci_cmd(0x0C99U, NULL, 0U, evt, sizeof(evt), &elen, 100U) == BT_ERR_TIMEOUT);
    bt_get_state(&st);
    assert(st.tx_seq == seq0);

    /* Verify HQ capture (ch=3) and GETRESP reply to a mocked HQ SETREQ. */
    uint8_t hq_tx[32];
    memset(hq_tx, 0, sizeof(hq_tx));
    hq_tx[0] = 0x02U; /* BT_BCCMD_SETREQ */
    hq_tx[2] = 0x10U;
    hq_tx[4] = 0x20U;
    hq_tx[5] = 0xA7U;
    hq_tx[7] = 0x10U;
    hq_tx[10] = 0x4DU;
    hq_tx[15] = 0x2DU;
    hq_tx[16] = 0x01U;
    uint8_t hq_frame[80];
    uint32_t hq_flen = bt_bcsp_encode_frame(g_mock_peer_seq, g_mock_peer_ack, 1U,
                                            BT_BCSP_CH_HQ, hq_tx, (uint16_t)sizeof(hq_tx),
                                            hq_frame, sizeof(hq_frame));
    assert(hq_flen > 0U);
    g_mock_peer_seq = (uint8_t)((g_mock_peer_seq + 1U) & 7U);
    mock_rx_push(hq_frame, hq_flen);

    assert(bt_bcsp_hci_cmd(0x0C99U, NULL, 0U, evt, sizeof(evt), &elen, 100U) == BT_ERR_TIMEOUT);
    assert(g_mock_hq_replies == 1U);

    uint8_t hq_got[64];
    uint16_t hq_full = 0U;
    uint32_t hq_n = bt_get_hq_pkt(hq_got, sizeof(hq_got), &hq_full);
    assert(hq_full == 32U && hq_n == 32U && memcmp(hq_got, hq_tx, 32U) == 0);

    /* Verify bt_drain_unsolicited() captures and replies to queued HQ SETREQ. */
    uint8_t hq_d[32];
    memset(hq_d, 0, sizeof(hq_d));
    hq_d[0] = 0x02U;
    hq_d[2] = 0x10U;
    hq_d[10] = 0x4DU;
    uint8_t hq_df[80];
    uint32_t hq_dflen = bt_bcsp_encode_frame(g_mock_peer_seq, g_mock_peer_ack, 1U,
                                             BT_BCSP_CH_HQ, hq_d, (uint16_t)sizeof(hq_d),
                                             hq_df, sizeof(hq_df));
    assert(hq_dflen > 0U);
    g_mock_peer_seq = (uint8_t)((g_mock_peer_seq + 1U) & 7U);
    mock_rx_push(hq_df, hq_dflen);
    bt_drain_unsolicited(40U);
    assert(g_mock_hq_replies == 2U);

    /* Regression: interleaved HQ SETREQ during BCCMD must not corrupt tx_seq. */
    bt_get_state(&st);
    uint8_t s_before = st.tx_seq;
    uint32_t hq_before = g_mock_hq_replies;
    g_mock_interleave_hq_mode = 1U;
    assert(bt_bccmd_get_u16(BT_BCCMD_VAR_BUILDID, &bid) == BT_OK && bid == 6817U);
    assert(g_mock_hq_replies == hq_before + 1U);
    bt_get_state(&st);
    assert(st.tx_seq == (uint8_t)((s_before + 2U) & 7U));

    /* Timeout with interleaved HQ SETREQ must not roll tx_seq back past HQ reply. */
    s_before = st.tx_seq;
    hq_before = g_mock_hq_replies;
    g_mock_interleave_hq_mode = 2U;
    assert(bt_bccmd_get_u16(BT_BCCMD_VAR_BUILDID, &bid) == BT_ERR_TIMEOUT);
    g_mock_interleave_hq_mode = 0U;
    assert(g_mock_hq_replies == hq_before + 1U);
    bt_get_state(&st);
    assert(st.tx_seq == (uint8_t)((s_before + 2U) & 7U));
    assert(bt_bccmd_get_u16(BT_BCCMD_VAR_BUILDID, &bid) == BT_OK && bid == 6817U);

    /* Verify bt_bccmd_radiotest() (0x5004) packs LE words cleanly. */
    uint16_t rt_stat = 0xFFFFU;
    assert(bt_bccmd_radiotest(2U, 2441U, 0U, 0U, &rt_stat) == BT_OK && rt_stat == 0U);
    assert(g_mock_radiotest_id == 2U && g_mock_radiotest_p1 == 2441U);

    /* Verify bt_patch_probe(0..7) and invalid range. */
    assert(bt_patch_probe(8U) == BT_ERR_INVAL);
    for (uint32_t c = 0U; c < 8U; c++) {
        reset_mock();
        g_mock_mode = 1U;
        assert(bt_hw_power_on() == BT_OK);
        bt_usif3_set_pinmux(1, BT_PCL49_M0_TX, BT_PCL50_M0_CTS);
        assert(bt_usif3_uart_init(BT_UART_BGR_115200, BT_UART_ROM_FDIV_115200_26M, BT_PRTC_8E1) == BT_OK);
        assert(bt_bcsp_sync(12U) == BT_OK);
        assert(bt_patch_probe(c) == BT_OK);
        assert(g_mock_warm_reset_seen == 1U);
    }

    /* Verify bt_hci_inquiry_cancel() (0x0402). */
    uint8_t cst = 0xFFU;
    assert(bt_hci_inquiry_cancel(&cst) == BT_OK && cst == 0x00U);

    /* Regression: shared-0xC0 back-to-back SLIP frames (<ACK>0xC0<EVT>0xC0). */
    reset_mock();
    g_mock_mode = 1U;
    assert(bt_hw_power_on() == BT_OK);
    bt_usif3_set_pinmux(1, BT_PCL49_M0_TX, BT_PCL50_M0_CTS);
    assert(bt_usif3_uart_init(BT_UART_BGR_115200, BT_UART_ROM_FDIV_115200_26M, BT_PRTC_8E1) == BT_OK);
    assert(bt_bcsp_sync(12U) == BT_OK);
    uint8_t hci_ack[16], hci_evt_f[64];
    bt_get_state(&st);
    uint8_t next_ack = (uint8_t)((st.tx_seq + 1U) & 7U);
    uint32_t n_ha = bt_bcsp_encode_frame(0U, next_ack, 0U, BT_BCSP_CH_ACK, NULL, 0U, hci_ack, sizeof(hci_ack));
    const uint8_t cc_evt[6] = { 0x0EU, 0x04U, 0x01U, 0x02U, 0x04U, 0x00U };
    uint32_t n_he = bt_bcsp_encode_frame(g_mock_peer_seq, next_ack, 1U, BT_BCSP_CH_HCI_EVT,
                                         cc_evt, (uint16_t)sizeof(cc_evt), hci_evt_f, sizeof(hci_evt_f));
    assert(n_ha >= 2U && n_he >= 2U && hci_ack[n_ha - 1U] == BT_SLIP_END && hci_evt_f[0] == BT_SLIP_END);
    /* Push ACK with its trailing 0xC0, then EVT skipping its leading 0xC0 (single shared 0xC0!). */
    mock_rx_push(hci_ack, n_ha);
    mock_rx_push(hci_evt_f + 1U, n_he - 1U);
    /* Drain via bt_drain_unsolicited / verify both frames decoded with zero bad headers. */
    uint32_t brx0 = st.bcsp_rx_pkts, bad0 = st.bcsp_bad_hdr;
    bt_drain_unsolicited(40U);
    bt_get_state(&st);
    assert(st.bcsp_rx_pkts == brx0 + 2U && st.bcsp_bad_hdr == bad0);
}

int main(void) {
    test_bcsp_slip_roundtrip();
    test_fifo_word_unpack_and_tx_limit();
    test_uart_write_drains_rx();
    test_probe_and_stock_uart();
    test_bt_up_vis_scan_off();
    test_bootstrap_modes();
    printf("[PASS] test_bt\n");
    return 0;
}
