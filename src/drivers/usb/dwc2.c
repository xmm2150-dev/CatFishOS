/*
 * dwc2.c - DWC2 USB device for the open_os log transport.
 *
 * Adapted from open_psi/src/usb.c by the same tree: PHY/PMU-AFE power
 * sequence, core reset/config, FIFO setup, EP0 handling and DMA bulk-IN
 * are the agent's cold-init path, trimmed to one vendor interface with a
 * single bulk-IN endpoint (EP1).  No CDC-ACM, no OUT data path.
 * Device identity deliberately reuses 058b:0041 so host-side tooling
 * (pyusb reader in ../host/) finds it the same way it finds the agent.
 */

#include "dwc2.h"
#include "mmio.h"

#define DWC2_GAHBCFG        (DWC2_BASE + 0x008U)
#define DWC2_GUSBCFG        (DWC2_BASE + 0x00CU)
#define DWC2_GRSTCTL        (DWC2_BASE + 0x010U)
#define DWC2_GINTSTS        (DWC2_BASE + 0x014U)
#define DWC2_GINTMSK        (DWC2_BASE + 0x018U)
#define DWC2_GRXFSIZ        (DWC2_BASE + 0x024U)
#define DWC2_GNPTXFSIZ      (DWC2_BASE + 0x028U)
#define DWC2_GSNPSID        (DWC2_BASE + 0x040U)
#define DWC2_DIEPTXF(n)     (DWC2_BASE + 0x104U + ((uint32_t)(n) - 1U) * 4U)

#define DWC2_DCFG           (DWC2_BASE + 0x800U)
#define DWC2_DCTL           (DWC2_BASE + 0x804U)
#define DWC2_DSTS           (DWC2_BASE + 0x808U)
#define DWC2_DAINTMSK       (DWC2_BASE + 0x81CU)

#define DWC2_DIEPCTL(n)     (DWC2_BASE + 0x900U + (uint32_t)(n) * 0x20U)
#define DWC2_DIEPINT(n)     (DWC2_BASE + 0x908U + (uint32_t)(n) * 0x20U)
#define DWC2_DIEPTSIZ(n)    (DWC2_BASE + 0x910U + (uint32_t)(n) * 0x20U)
#define DWC2_DIEPDMA(n)     (DWC2_BASE + 0x914U + (uint32_t)(n) * 0x20U)

#define DWC2_DOEPCTL(n)     (DWC2_BASE + 0xB00U + (uint32_t)(n) * 0x20U)
#define DWC2_DOEPINT(n)     (DWC2_BASE + 0xB08U + (uint32_t)(n) * 0x20U)
#define DWC2_DOEPTSIZ(n)    (DWC2_BASE + 0xB10U + (uint32_t)(n) * 0x20U)
#define DWC2_DOEPDMA(n)     (DWC2_BASE + 0xB14U + (uint32_t)(n) * 0x20U)

#define GAHBCFG_DMAEN       (1U << 5)
#define GRSTCTL_CSFTRST     (1U << 0)
#define GRSTCTL_RXFFLSH     (1U << 4)
#define GRSTCTL_TXFFLSH     (1U << 5)
#define GRSTCTL_AHBIDLE     (1U << 31)
#define GINTSTS_USBRST      (1U << 12)
#define GINTSTS_ENUMDONE    (1U << 13)
#define DCTL_SFTDISCON      (1U << 1)
#define DCFG_DEVADDR_MASK   (0x7FU << 4)
#define DEPCTL_USBAEP       (1U << 15)
#define DEPCTL_STALL        (1U << 21)
#define DEPCTL_TXFNUM_SHIFT 22U
#define DEPCTL_CNAK         (1U << 26)
#define DEPCTL_SNAK         (1U << 27)
#define DEPCTL_SETD0PID     (1U << 28)
#define DEPCTL_EPDIS        (1U << 30)
#define DEPCTL_EPENA        (1U << 31)
#define EP_TYPE_BULK        (2U << 18)
#define DIEPINT_XFERCOMPL   (1U << 0)
#define DEPINT_EPDISBLD     (1U << 1)
#define DOEPINT_XFERCOMPL   (1U << 0)
#define DOEPINT_SETUP       (1U << 3)

#define DWC2_GSNPSID_EXPECTED 0x4F54270AU /* open_psi usb.h: DWC2 v2.70a */
#define LOG_IN_EP           1U
#define EP0_POLL_TIMEOUT    5000000U

static uint8_t ep0_setup_buf[8] __attribute__((aligned(4)));
static uint8_t ep0_data_buf[256] __attribute__((aligned(4)));

static uint32_t g_bulk_mps = 64U;
static uint32_t g_bulk_mps_shift = 6U;
static volatile uint32_t g_configured = 0U;

/* Device descriptor: vendor class, 058b:0041 (same ids as the agent). */
static const uint8_t s_dev_desc[18] = {
    18, 0x01, 0x00, 0x02,       /* bLength, DEVICE, USB 2.00 */
    0xFF, 0x00, 0x00, 64,       /* vendor class, MPS0 64 */
    0x8B, 0x05, 0x41, 0x00,     /* idVendor 0x058B, idProduct 0x0041 */
    0x00, 0x01, 1, 2, 0, 1      /* bcdDevice 1.00, iMfg=1, iProd=2, iSer=0, NumCfg=1 */
};

/* Config: one vendor interface, EP1 IN bulk (the log sink).  Total 25. */
static const uint8_t s_cfg_desc[25] = {
    9, 0x02, 25, 0x00, 1, 1, 0, 0xC0, 50,
    9, 0x04, 0, 0, 1, 0xFF, 0x00, 0x00, 0,
    7, 0x05, 0x81, 0x02, 64, 0, 0
};

static const uint8_t s_str0_desc[4] = { 4, 0x03, 0x09, 0x04 };
static const uint8_t s_str1_desc[18] = {
    18, 0x03, 'o',0,'p',0,'e',0,'n',0,'_',0,'o',0,'s',0
};
static const uint8_t s_str2_desc[26] = {
    26, 0x03, 'X',0,'M',0,'M',0,'2',0,'1',0,'5',0,'0',0,' ',0,'L',0,'O',0,'G',0
};

static void safe_memcpy(void *dst, const void *src, uint32_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if ((((uint32_t)(uintptr_t)dst | (uint32_t)(uintptr_t)src) & 3U) == 0U) {
        uint32_t *d32 = (uint32_t *)dst;
        const uint32_t *s32 = (const uint32_t *)src;
        uint32_t words = n >> 2;
        for (uint32_t i = 0U; i < words; i++) {
            d32[i] = s32[i];
        }
        for (uint32_t i = words << 2; i < n; i++) {
            d[i] = s[i];
        }
    } else {
        for (uint32_t i = 0U; i < n; i++) {
            d[i] = s[i];
        }
    }
}

static void dwc2_flush_rx_fifo(void) {
    wr32(DWC2_GRSTCTL, rd32(DWC2_GRSTCTL) | GRSTCTL_RXFFLSH);
    uint32_t n = 1000000U;
    while ((rd32(DWC2_GRSTCTL) & GRSTCTL_RXFFLSH) != 0U && --n != 0U) {}
}

static void dwc2_flush_tx_fifo(uint32_t fifo_num) {
    uint32_t r = rd32(DWC2_GRSTCTL);
    r = (r & ~(0x1FU << 6)) | ((fifo_num & 0x1FU) << 6) | GRSTCTL_TXFFLSH;
    wr32(DWC2_GRSTCTL, r);
    uint32_t n = 1000000U;
    while ((rd32(DWC2_GRSTCTL) & GRSTCTL_TXFFLSH) != 0U && --n != 0U) {}
}

static void dwc2_configure_fifos(void) {
    uint32_t enumspd = (rd32(DWC2_DSTS) & 7U) >> 1;
    uint32_t rx_sz = (enumspd == 0U) ? 0x125U : 0x45U;
    uint32_t tx_sz = (enumspd == 0U) ? 0x100U : 0x10U;

    wr32(DWC2_GRXFSIZ, rx_sz);
    wr32(DWC2_GNPTXFSIZ, (tx_sz << 16) | rx_sz);

    uint32_t addr = rx_sz + tx_sz;
    for (uint32_t i = 1U; i <= 4U; i++) {
        wr32(DWC2_DIEPTXF(i), (tx_sz << 16) | addr);
        addr += tx_sz;
    }

    dwc2_flush_rx_fifo();
    dwc2_flush_tx_fifo(0x10U);

    g_bulk_mps = (enumspd == 0U) ? 512U : 64U;
    g_bulk_mps_shift = (enumspd == 0U) ? 9U : 6U;
}

static void dwc2_enable_log_ep(void) {
    uint32_t mps = g_bulk_mps & 0x7FFU;
    uint32_t ctl = rd32(DWC2_DIEPCTL(LOG_IN_EP));
    ctl &= ~(0x7FFU | (0xFU << DEPCTL_TXFNUM_SHIFT));
    ctl |= mps | DEPCTL_USBAEP | EP_TYPE_BULK |
           (LOG_IN_EP << DEPCTL_TXFNUM_SHIFT) | DEPCTL_CNAK | DEPCTL_SETD0PID;
    wr32(DWC2_DIEPCTL(LOG_IN_EP), ctl);
}

static void ep0_arm_setup(void) {
    wr32(DWC2_DOEPTSIZ(0U), (1U << 29) | (1U << 19) | 8U);
    wr32(DWC2_DOEPDMA(0U), (uint32_t)(uintptr_t)ep0_setup_buf);
    cp15_drain_write_buffer();
    uint32_t ctl = rd32(DWC2_DOEPCTL(0U)) & ~(DEPCTL_STALL | DEPCTL_SNAK | 0x3U);
    wr32(DWC2_DOEPCTL(0U), ctl | DEPCTL_EPENA | DEPCTL_CNAK);
}

static void ep0_status_out(void) {
    wr32(DWC2_DOEPINT(0U), 0xFFFFFFFFU);
    wr32(DWC2_DOEPTSIZ(0U), (1U << 19) | 0U);
    wr32(DWC2_DOEPDMA(0U), (uint32_t)(uintptr_t)ep0_data_buf);
    cp15_drain_write_buffer();
    uint32_t ctl = rd32(DWC2_DOEPCTL(0U)) & ~(DEPCTL_STALL | DEPCTL_SNAK | 0x3U);
    wr32(DWC2_DOEPCTL(0U), ctl | DEPCTL_EPENA | DEPCTL_CNAK);

    volatile uint32_t t = EP0_POLL_TIMEOUT;
    while (((rd32(DWC2_DOEPINT(0U)) & DOEPINT_XFERCOMPL) == 0U) && --t) {}
    wr32(DWC2_DOEPINT(0U), 0xFFFFFFFFU);
}

static void ep0_send_data(const void *buf, uint32_t len) {
    if (len > 0U && buf != (const void *)ep0_data_buf) {
        safe_memcpy(ep0_data_buf, buf, len);
    }
    uint32_t pktcnt = (len == 0U) ? 1U : ((len + 63U) / 64U);
    wr32(DWC2_DIEPINT(0U), 0xFFFFFFFFU);
    wr32(DWC2_DIEPTSIZ(0U), (pktcnt << 19) | (len & 0x7FFFFU));
    wr32(DWC2_DIEPDMA(0U), (uint32_t)(uintptr_t)ep0_data_buf);
    cp15_drain_write_buffer();
    uint32_t ctl = rd32(DWC2_DIEPCTL(0U)) & ~(DEPCTL_STALL | DEPCTL_SNAK | DEPCTL_EPDIS | 0x3U);
    wr32(DWC2_DIEPCTL(0U), ctl | DEPCTL_EPENA | DEPCTL_CNAK);

    volatile uint32_t t = EP0_POLL_TIMEOUT;
    while (((rd32(DWC2_DIEPINT(0U)) & DIEPINT_XFERCOMPL) == 0U) && --t) {}
    wr32(DWC2_DIEPINT(0U), 0xFFFFFFFFU);
}

static void ep0_handle_setup(void) {
    const volatile uint8_t *s = (const volatile uint8_t *)ep0_setup_buf;
    uint8_t bm_req = s[0];
    uint8_t b_req = s[1];
    uint16_t w_val = (uint16_t)s[2] | ((uint16_t)s[3] << 8);
    uint16_t w_idx = (uint16_t)s[4] | ((uint16_t)s[5] << 8);
    uint16_t w_len = (uint16_t)s[6] | ((uint16_t)s[7] << 8);

    if ((bm_req & 0x60U) == 0U) { /* standard requests only */
        if (b_req == 0x05U) { /* SET_ADDRESS */
            wr32(DWC2_DCFG, (rd32(DWC2_DCFG) & ~DCFG_DEVADDR_MASK) | (((uint32_t)w_val & 0x7FU) << 4));
            ep0_send_data(0, 0U);
        } else if (b_req == 0x09U) { /* SET_CONFIGURATION */
            dwc2_configure_fifos();
            dwc2_enable_log_ep();
            g_configured = (w_val != 0U) ? 1U : 0U;
            ep0_send_data(0, 0U);
        } else if (b_req == 0x06U) { /* GET_DESCRIPTOR */
            uint8_t dtype = (uint8_t)(w_val >> 8);
            uint8_t didx = (uint8_t)(w_val & 0xFFU);
            const uint8_t *ptr = 0;
            uint32_t dlen = 0U;
            if (dtype == 1U) {
                ptr = s_dev_desc; dlen = sizeof(s_dev_desc);
            } else if (dtype == 2U) {
                ptr = s_cfg_desc; dlen = sizeof(s_cfg_desc);
            } else if (dtype == 3U) {
                if (didx == 0U) { ptr = s_str0_desc; dlen = sizeof(s_str0_desc); }
                else if (didx == 1U) { ptr = s_str1_desc; dlen = sizeof(s_str1_desc); }
                else { ptr = s_str2_desc; dlen = sizeof(s_str2_desc); }
            }
            if (ptr != 0) {
                if (dlen > w_len) dlen = w_len;
                ep0_send_data(ptr, dlen);
                ep0_status_out();
            } else {
                wr32(DWC2_DIEPCTL(0U), rd32(DWC2_DIEPCTL(0U)) | DEPCTL_STALL);
            }
        } else if (b_req == 0x00U) { /* GET_STATUS */
            ep0_data_buf[0] = 0U;
            ep0_data_buf[1] = 0U;
            ep0_send_data(ep0_data_buf, (w_len < 2U) ? w_len : 2U);
            ep0_status_out();
        } else if (b_req == 0x01U) { /* CLEAR_FEATURE: no-op (see open_psi) */
            ep0_send_data(0, 0U);
        } else if (b_req == 0x0AU) { /* GET_INTERFACE */
            ep0_data_buf[0] = 0U;
            ep0_send_data(ep0_data_buf, (w_len < 1U) ? w_len : 1U);
            ep0_status_out();
        } else if (b_req == 0x0BU) { /* SET_INTERFACE */
            if (w_val == 0U && w_idx == 0U) {
                ep0_send_data(0, 0U);
            } else {
                wr32(DWC2_DIEPCTL(0U), rd32(DWC2_DIEPCTL(0U)) | DEPCTL_STALL);
            }
        } else {
            wr32(DWC2_DIEPCTL(0U), rd32(DWC2_DIEPCTL(0U)) | DEPCTL_STALL);
        }
    } else {
        /* No class/vendor requests in the log protocol. */
        wr32(DWC2_DIEPCTL(0U), rd32(DWC2_DIEPCTL(0U)) | DEPCTL_STALL);
    }

    ep0_arm_setup();
}

void usb_poll_ep0(void) {
    uint32_t gint = rd32(DWC2_GINTSTS);

    if (gint & GINTSTS_USBRST) {
        wr32(DWC2_GINTSTS, GINTSTS_USBRST);
        wr32(DWC2_DCFG, rd32(DWC2_DCFG) & ~DCFG_DEVADDR_MASK);
        wr32(DWC2_DIEPCTL(0U), rd32(DWC2_DIEPCTL(0U)) & ~(DEPCTL_STALL | 0x3U));
        wr32(DWC2_DOEPCTL(0U), rd32(DWC2_DOEPCTL(0U)) & ~(DEPCTL_STALL | 0x3U));
        g_configured = 0U;
        ep0_arm_setup();
    }
    if (gint & GINTSTS_ENUMDONE) {
        wr32(DWC2_GINTSTS, GINTSTS_ENUMDONE);
        dwc2_configure_fifos();
        ep0_arm_setup();
    }
    uint32_t doep0 = rd32(DWC2_DOEPINT(0U));
    if (doep0 & DOEPINT_SETUP) {
        wr32(DWC2_DOEPINT(0U), 0xFFFFFFFFU);
        ep0_handle_setup();
    } else if (doep0 != 0U) {
        wr32(DWC2_DOEPINT(0U), doep0);
    }
}

/* PMU/AFE USB-PHY power/mux bring-up (open_psi usb_pmu_afe_phy_power):
 * reset 0xE4A00004 (0 -> 0x100), toggle mux bits 18..19 of 0xE4A00220. */
static void usb_pmu_afe_phy_power(void) {
    wr32(PMU_AFE_BASE + 0x04U, 0U);
    for (volatile uint32_t i = 0U; i < 1000U; i++) {}

    wr32(PMU_AFE_BASE + 0x04U, 0x100U);
    for (uint32_t i = 0U; i < 150U && rd32(PMU_AFE_BASE + 0x04U) != 0x100U; i++) {}

    for (uint32_t i = 0U;
         i < 150U && (rd32(PMU_AFE_BASE + 0x220U) & 0x003C0000U) != 0U; i++) {
        wr32(PMU_AFE_BASE + 0x220U, rd32(PMU_AFE_BASE + 0x220U) & ~0x003C0000U);
    }
    for (uint32_t i = 0U;
         i < 150U && (rd32(PMU_AFE_BASE + 0x220U) & 0x003C0000U) != 0x003C0000U; i++) {
        wr32(PMU_AFE_BASE + 0x220U, rd32(PMU_AFE_BASE + 0x220U) | 0x003C0000U);
    }
}

/* Infineon USB PHY / SCU+0x900 init (open_psi usb_phy_init). */
static int usb_phy_init(void) {
    uint32_t v = rd32(SCU_BASE + 0x900U);
    v &= ~3U;
    v |= 0xCU;
    v &= ~0x300U;
    wr32(SCU_BASE + 0x900U, v);

    v &= ~8U;
    wr32(SCU_BASE + 0x900U, v);
    for (volatile uint32_t i = 0U; i < 100000U; i++) {}

    wr32(USB_PHY_BASE + 0x10U, 0x00000625U);
    /* Poll the PHY status bit instead of a single sample: right after
     * the pulse it may not have settled yet (observed: cold init retry
     * loop spinning forever with no connect on some boots). */
    int rc = -1;
    for (uint32_t i = 0U; i < 100000U; i++) {
        if ((rd32(USB_PHY_BASE + 0x144U) & 1U) == 0U) {
            rc = 0;
            break;
        }
    }

    wr32(SCU_BASE + 0x900U, v | 8U);
    return rc;
}

/* Force one endpoint to idle: disable if enabled, clear stall/NAK,
 * clear its interrupt bits (agent dwc2_ep_force_idle pattern). */
static void dwc2_ep_force_idle(uint32_t ctl_reg, uint32_t int_reg) {
    uint32_t ctl = rd32(ctl_reg);
    if ((ctl & DEPCTL_EPENA) != 0U) {
        wr32(ctl_reg, ctl | DEPCTL_EPDIS);
        for (uint32_t i = 0U; i < 10000U; i++) {
            if ((rd32(int_reg) & DEPINT_EPDISBLD) != 0U) break;
        }
    }
    ctl = rd32(ctl_reg);
    ctl &= ~(DEPCTL_EPENA | DEPCTL_EPDIS | DEPCTL_STALL | DEPCTL_SNAK);
    ctl |= DEPCTL_CNAK;
    wr32(ctl_reg, ctl);
    wr32(int_reg, 0xFFFFFFFFU);
}

/* Warm re-arm for the ram-boot context: Boot ROM + agent already powered
 * the PHY and clocked the core, and the agent soft-disconnected the
 * device before jumping to us (RAM_EXEC).  Reuse that live state like
 * open_psi's warm takeover (mask IRQs, force endpoints idle, flush
 * FIFOs, reconfigure, reconnect, arm EP0) - but skip the agent's
 * "ROM session alive" checks (address/disconnect state differ here)
 * and let the host enumerate from scratch after we reconnect.
 * Returns -1 when the core is not present (caller falls back cold). */
static int usb_warm_init(void) {
    if (rd32(DWC2_GSNPSID) != DWC2_GSNPSID_EXPECTED) {
        return -1;
    }

    wr32(DWC2_GINTMSK, 0U);
    wr32(DWC2_DAINTMSK, 0U);
    wr32(DWC2_GAHBCFG, (rd32(DWC2_GAHBCFG) & ~1U) | GAHBCFG_DMAEN);

    dwc2_ep_force_idle(DWC2_DOEPCTL(0U), DWC2_DOEPINT(0U));
    dwc2_ep_force_idle(DWC2_DIEPCTL(0U), DWC2_DIEPINT(0U));
    dwc2_ep_force_idle(DWC2_DIEPCTL(LOG_IN_EP), DWC2_DIEPINT(LOG_IN_EP));

    dwc2_flush_rx_fifo();
    dwc2_flush_tx_fifo(0x10U);

    wr32(DWC2_GINTSTS, 0xFFFFFFFFU);
    for (uint32_t i = 0U; i <= LOG_IN_EP; i++) {
        wr32(DWC2_DIEPINT(i), 0xFFFFFFFFU);
        wr32(DWC2_DOEPINT(i), 0xFFFFFFFFU);
    }

    dwc2_configure_fifos();

    wr32(DWC2_GINTSTS, 0xFFFFFFFFU);
    for (uint32_t i = 0U; i <= LOG_IN_EP; i++) {
        wr32(DWC2_DIEPINT(i), 0xFFFFFFFFU);
        wr32(DWC2_DOEPINT(i), 0xFFFFFFFFU);
    }

    /* Reconnect: the host will bus-reset and enumerate us from scratch. */
    wr32(DWC2_DCTL, rd32(DWC2_DCTL) & ~DCTL_SFTDISCON);

    g_configured = 0U;
    ep0_arm_setup();
    return 0;
}

static int usb_cold_init(void) {
    if (rd32(DWC2_GSNPSID) != DWC2_GSNPSID_EXPECTED) {
        return -1;
    }
    if (usb_phy_init() != 0) {
        return -1;
    }
    usb_pmu_afe_phy_power();

    wr32(DWC2_GUSBCFG, rd32(DWC2_GUSBCFG) | (1U << 6)); /* FS PHY before reset */
    wr32(DWC2_GRSTCTL, rd32(DWC2_GRSTCTL) | GRSTCTL_CSFTRST);
    uint32_t dwait = 10000000U;
    while ((rd32(DWC2_GRSTCTL) & GRSTCTL_CSFTRST) != 0U && --dwait != 0U) {}
    if (dwait == 0U) return -1;
    wr32(DWC2_GRSTCTL, rd32(DWC2_GRSTCTL) | (1U << 1));
    dwait = 10000000U;
    while ((rd32(DWC2_GRSTCTL) & (1U << 1)) != 0U && --dwait != 0U) {}
    if (dwait == 0U) return -1;
    dwait = 10000000U;
    while ((rd32(DWC2_GRSTCTL) & GRSTCTL_AHBIDLE) == 0U && --dwait != 0U) {}
    if (dwait == 0U) return -1;

    wr32(DWC2_GRSTCTL, rd32(DWC2_GRSTCTL) | GRSTCTL_RXFFLSH);
    dwait = 10000000U;
    while ((rd32(DWC2_GRSTCTL) & GRSTCTL_RXFFLSH) != 0U && --dwait != 0U) {}
    if (dwait == 0U) return -1;

    wr32(DWC2_GINTMSK, 0U);
    wr32(DWC2_DAINTMSK, 0U);
    wr32(DWC2_GUSBCFG, rd32(DWC2_GUSBCFG) | (1U << 30)); /* ForceDevMode */
    wr32(DWC2_DCTL, rd32(DWC2_DCTL) | DCTL_SFTDISCON);
    wr32(DWC2_GAHBCFG, (rd32(DWC2_GAHBCFG) & ~0x1FU) | 2U | GAHBCFG_DMAEN);

    uint32_t gcfg = rd32(DWC2_GUSBCFG);
    gcfg &= ~((1U << 17) | (1U << 7) | (1U << 5) | (1U << 4) | (1U << 3) | (0xFU << 10));
    gcfg |= (1U << 6) | 0x2400U | 7U;
    wr32(DWC2_GUSBCFG, gcfg);

    wr32(DWC2_DCFG, (rd32(DWC2_DCFG) & ~3U) | 7U); /* DevSpd=3 (FS) */
    dwc2_configure_fifos();
    wr32(DWC2_GINTSTS, 0xFFFFFFFFU);
    wr32(DWC2_DCTL, rd32(DWC2_DCTL) & ~DCTL_SFTDISCON); /* Connect */

    g_configured = 0U;
    ep0_arm_setup();
    return 0;
}

int usb_log_init(void) {
    /* Ram-boot context: agent left the core clocked/configured and
     * soft-disconnected - warm re-arm is the proven path there (agent
     * uses it for every Boot ROM handover).  Cold PHY pulse sequence
     * remains as fallback for a dead/absent core state. */
    if (usb_warm_init() == 0) {
        return 0;
    }
    return usb_cold_init();
}

int usb_is_configured(void) {
    return (g_configured != 0U) ? 1 : 0;
}

int dwc2_bulk_in_start(const void *buf, uint32_t len) {
    uint32_t mps = g_bulk_mps;
    uint32_t pktcnt = (len == 0U) ? 1U : ((len + mps - 1U) >> g_bulk_mps_shift);

    wr32(DWC2_DIEPINT(LOG_IN_EP), 0xFFFFFFFFU);
    wr32(DWC2_DIEPTSIZ(LOG_IN_EP), (pktcnt << 19) | (len & 0x7FFFFU));
    wr32(DWC2_DIEPDMA(LOG_IN_EP), (uint32_t)(uintptr_t)buf);
    cp15_drain_write_buffer();

    uint32_t ctl = rd32(DWC2_DIEPCTL(LOG_IN_EP));
    ctl &= ~(DEPCTL_STALL | DEPCTL_EPDIS | DEPCTL_SNAK);
    wr32(DWC2_DIEPCTL(LOG_IN_EP), ctl | DEPCTL_EPENA | DEPCTL_CNAK);
    return 0;
}

void dwc2_bulk_in_abort(void) {
    /* Force EP1 idle (agent dwc2_ep_force_idle pattern), then re-enable
     * it with a fresh DATA0 toggle via dwc2_enable_log_ep(). */
    uint32_t ctl = rd32(DWC2_DIEPCTL(LOG_IN_EP));
    if ((ctl & DEPCTL_EPENA) != 0U) {
        wr32(DWC2_DIEPCTL(LOG_IN_EP), ctl | DEPCTL_EPDIS);
        for (uint32_t i = 0U; i < 10000U; i++) {
            if ((rd32(DWC2_DIEPINT(LOG_IN_EP)) & DEPINT_EPDISBLD) != 0U) break;
        }
    }
    ctl = rd32(DWC2_DIEPCTL(LOG_IN_EP));
    ctl &= ~(DEPCTL_EPENA | DEPCTL_EPDIS | DEPCTL_STALL | DEPCTL_SNAK);
    ctl |= DEPCTL_CNAK;
    wr32(DWC2_DIEPCTL(LOG_IN_EP), ctl);
    wr32(DWC2_DIEPINT(LOG_IN_EP), 0xFFFFFFFFU);
    dwc2_enable_log_ep();
}

int dwc2_bulk_in_done(void) {
    /* Check DIEPINT before usb_poll_ep0(), exactly like open_psi streaming:
     * polling EP0 first can disrupt a just-started transfer. */
    if ((rd32(DWC2_DIEPINT(LOG_IN_EP)) & DIEPINT_XFERCOMPL) != 0U) {
        wr32(DWC2_DIEPINT(LOG_IN_EP), 0xFFFFFFFFU);
        return 1;
    }
    usb_poll_ep0();
    return 0;
}
