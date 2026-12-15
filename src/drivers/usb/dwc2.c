/*
 * dwc2.c - DWC2 USB device for the CatFishOS log transport.
 *
 * Adapted from open_psi/src/usb.c by the same tree: PHY/PMU-AFE power
 * sequence, core reset/config, FIFO setup, EP0 handling and DMA bulk
 * endpoints are the agent's cold-init path, trimmed to one vendor
 * interface with EP1 bulk-IN (log) and EP2 bulk-OUT (shell input).
 * Device identity deliberately reuses 058b:0041 so host-side tooling
 * (pyusb reader in ../host/) finds it the same way it finds the agent.
 */

#include "dwc2.h"
#include "log.h"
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
#define DWC2_DIEPMSK        (DWC2_BASE + 0x810U)
#define DWC2_DOEPMSK        (DWC2_BASE + 0x814U)
#define DWC2_DAINT          (DWC2_BASE + 0x818U)
#define DWC2_DAINTMSK       (DWC2_BASE + 0x81CU)

#define DWC2_DIEPCTL(n)     (DWC2_BASE + 0x900U + (uint32_t)(n) * 0x20U)
#define DWC2_DIEPINT(n)     (DWC2_BASE + 0x908U + (uint32_t)(n) * 0x20U)
#define DWC2_DIEPTSIZ(n)    (DWC2_BASE + 0x910U + (uint32_t)(n) * 0x20U)
#define DWC2_DIEPDMA(n)     (DWC2_BASE + 0x914U + (uint32_t)(n) * 0x20U)

#define DWC2_DOEPCTL(n)     (DWC2_BASE + 0xB00U + (uint32_t)(n) * 0x20U)
#define DWC2_DOEPINT(n)     (DWC2_BASE + 0xB08U + (uint32_t)(n) * 0x20U)
#define DWC2_DOEPTSIZ(n)    (DWC2_BASE + 0xB10U + (uint32_t)(n) * 0x20U)
#define DWC2_DOEPDMA(n)     (DWC2_BASE + 0xB14U + (uint32_t)(n) * 0x20U)

#define GAHBCFG_GLBLINTR    (1U << 0)
#define GAHBCFG_DMAEN       (1U << 5)
#define GRSTCTL_CSFTRST     (1U << 0)
#define GRSTCTL_RXFFLSH     (1U << 4)
#define GRSTCTL_TXFFLSH     (1U << 5)
#define GRSTCTL_AHBIDLE     (1U << 31)
#define GINTSTS_USBRST      (1U << 12)
#define GINTSTS_ENUMDONE    (1U << 13)
#define GINTSTS_IEPINT      (1U << 18)
#define GINTSTS_OEPINT      (1U << 19)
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
#define SHELL_OUT_EP        2U
#define EP0_MPS             64U
#define EP0_POLL_TIMEOUT    5000000U
#define EP_DISABLE_TIMEOUT  10000U
#define SHELL_RX_RING_BYTES 512U

static uint8_t ep0_setup_buf[32] __attribute__((aligned(32)));
static uint8_t ep0_data_buf[256] __attribute__((aligned(32)));
static uint8_t s_rx_dma_buf[512] __attribute__((aligned(32)));
static uint8_t s_rx_ring[SHELL_RX_RING_BYTES];
static uint32_t s_rx_head;
static uint32_t s_rx_tail;
static uint32_t s_rx_armed_len;
static uint32_t s_rx_dropped;
static uint32_t s_rx_packets;
static int s_rx_armed;
static ipc_port_t s_rx_port = IPC_PORT_NONE;
static ipc_port_t s_evt_port = IPC_PORT_USB;

static uint32_t g_bulk_mps = 64U;
static uint32_t g_bulk_mps_shift = 6U;
static volatile uint32_t g_configured = 0U;
static volatile uint8_t s_irq_enabled = 0U;
static volatile uint32_t s_irq_hits = 0U;

/* EP0 health counters (see dwc2.h); the first timeout is also logged,
 * so a broken control transfer is visible even with DEBUG=0. */
static uint32_t s_ep0_timeouts;
static uint32_t s_ep0_overruns;

static void ep0_timeout(void) {
    if (s_ep0_timeouts++ == 0U) {
        klogf("[USB] EP0 transfer timeout (first)\n");
    }
}

/* Device descriptor: vendor class, 058b:0041 (same ids as the agent). */
static const uint8_t s_dev_desc[18] = {
    18, 0x01, 0x00, 0x02,       /* bLength, DEVICE, USB 2.00 */
    0xFF, 0x00, 0x00, 64,       /* vendor class, MPS0 64 */
    0x8B, 0x05, 0x41, 0x00,     /* idVendor 0x058B, idProduct 0x0041 */
    0x00, 0x01, 1, 2, 0, 1      /* bcdDevice 1.00, iMfg=1, iProd=2, iSer=0, NumCfg=1 */
};

/* Config: one vendor interface, EP1 IN bulk (log) + EP2 OUT bulk (shell). */
static const uint8_t s_cfg_desc[32] = {
    9, 0x02, 32, 0x00, 1, 1, 0, 0xC0, 50,
    9, 0x04, 0, 0, 2, 0xFF, 0x00, 0x00, 0,
    7, 0x05, 0x81, 0x02, 64, 0, 0,
    7, 0x05, 0x02, 0x02, 64, 0, 0
};

static const uint8_t s_str0_desc[4] = { 4, 0x03, 0x09, 0x04 };
/* "CatFishOS" = 9 chars -> bLength 2 + 2*9 = 20 (no trailing NUL in a
 * UTF-16LE string descriptor). */
static const uint8_t s_str1_desc[20] = {
    20, 0x03, 'C',0,'a',0,'t',0,'F',0,'i',0,'s',0,'h',0,'O',0,'S',0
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

static void dwc2_ep_disable(uint32_t ctl_reg, uint32_t int_reg) {
    uint32_t ctl = rd32(ctl_reg);
    if ((ctl & DEPCTL_EPENA) != 0U) {
        wr32(ctl_reg, ctl | DEPCTL_SNAK | DEPCTL_EPDIS);
        for (uint32_t i = 0U; i < EP_DISABLE_TIMEOUT; i++) {
            if ((rd32(int_reg) & DEPINT_EPDISBLD) != 0U) {
                break;
            }
        }
    }
    ctl = rd32(ctl_reg);
    ctl &= ~(DEPCTL_EPENA | DEPCTL_EPDIS | DEPCTL_STALL | DEPCTL_SNAK);
    wr32(ctl_reg, ctl | DEPCTL_CNAK);
    wr32(int_reg, 0xFFFFFFFFU);
}

static void dwc2_enable_log_ep(void) {
    uint32_t mps = g_bulk_mps & 0x7FFU;
    uint32_t ctl = rd32(DWC2_DIEPCTL(LOG_IN_EP));
    ctl &= ~(0x7FFU | (0xFU << DEPCTL_TXFNUM_SHIFT));
    ctl |= mps | DEPCTL_USBAEP | EP_TYPE_BULK |
           (LOG_IN_EP << DEPCTL_TXFNUM_SHIFT) | DEPCTL_CNAK | DEPCTL_SETD0PID;
    wr32(DWC2_DIEPCTL(LOG_IN_EP), ctl);
}

static void dwc2_enable_rx_ep(void) {
    dwc2_ep_disable(DWC2_DOEPCTL(SHELL_OUT_EP), DWC2_DOEPINT(SHELL_OUT_EP));
    uint32_t mps = g_bulk_mps & 0x7FFU;
    uint32_t ctl = rd32(DWC2_DOEPCTL(SHELL_OUT_EP));
    ctl &= ~0x7FFU;
    ctl |= mps | DEPCTL_USBAEP | EP_TYPE_BULK | DEPCTL_CNAK | DEPCTL_SETD0PID;
    wr32(DWC2_DOEPCTL(SHELL_OUT_EP), ctl);
    s_rx_armed = 0;
}

static void dwc2_rx_arm(void) {
    if (g_configured == 0U || s_rx_armed != 0) {
        return;
    }
    if ((rd32(DWC2_DOEPCTL(SHELL_OUT_EP)) & DEPCTL_EPENA) != 0U) {
        dwc2_ep_disable(DWC2_DOEPCTL(SHELL_OUT_EP), DWC2_DOEPINT(SHELL_OUT_EP));
    }
    uint32_t len = g_bulk_mps;
    if (len > sizeof(s_rx_dma_buf)) {
        len = sizeof(s_rx_dma_buf);
    }
    s_rx_armed_len = len;
    dcache_inval_range(s_rx_dma_buf, sizeof(s_rx_dma_buf));
    wr32(DWC2_DOEPINT(SHELL_OUT_EP), 0xFFFFFFFFU);
    wr32(DWC2_DOEPTSIZ(SHELL_OUT_EP), (1U << 19) | (len & 0x7FFFFU));
    wr32(DWC2_DOEPDMA(SHELL_OUT_EP), (uint32_t)(uintptr_t)s_rx_dma_buf);
    cp15_drain_write_buffer();

    uint32_t ctl = rd32(DWC2_DOEPCTL(SHELL_OUT_EP));
    ctl &= ~(DEPCTL_STALL | DEPCTL_EPDIS | DEPCTL_SNAK);
    wr32(DWC2_DOEPCTL(SHELL_OUT_EP), ctl | DEPCTL_EPENA | DEPCTL_CNAK);
    s_rx_armed = 1;
}

static void ep0_arm_setup(void) {
    dcache_inval_range(ep0_setup_buf, sizeof(ep0_setup_buf));
    wr32(DWC2_DOEPTSIZ(0U), (1U << 29) | (1U << 19) | 8U);
    wr32(DWC2_DOEPDMA(0U), (uint32_t)(uintptr_t)ep0_setup_buf);
    cp15_drain_write_buffer();
    uint32_t ctl = rd32(DWC2_DOEPCTL(0U)) & ~(DEPCTL_STALL | DEPCTL_SNAK | 0x3U);
    wr32(DWC2_DOEPCTL(0U), ctl | DEPCTL_EPENA | DEPCTL_CNAK);
}

static void ep0_status_out(void) {
    dcache_inval_range(ep0_data_buf, 64U);
    wr32(DWC2_DOEPINT(0U), 0xFFFFFFFFU);
    wr32(DWC2_DOEPTSIZ(0U), (1U << 19) | 0U);
    wr32(DWC2_DOEPDMA(0U), (uint32_t)(uintptr_t)ep0_data_buf);
    cp15_drain_write_buffer();
    uint32_t ctl = rd32(DWC2_DOEPCTL(0U)) & ~(DEPCTL_STALL | DEPCTL_SNAK | 0x3U);
    wr32(DWC2_DOEPCTL(0U), ctl | DEPCTL_EPENA | DEPCTL_CNAK);

    volatile uint32_t t = EP0_POLL_TIMEOUT;
    while (((rd32(DWC2_DOEPINT(0U)) & DOEPINT_XFERCOMPL) == 0U) && --t) {}
    if (t == 0U) {
        ep0_timeout();
    }
    wr32(DWC2_DOEPINT(0U), 0xFFFFFFFFU);
    dcache_inval_range(ep0_data_buf, 64U);
}

static void ep0_send_data(const void *buf, uint32_t len) {
    /* All callers pass descriptors <= 26 B (or 0/2 B), but the payload is
     * staged in ep0_data_buf: never copy past it.  Clamping cannot cut a
     * real transfer, only a caller bug, which is counted. */
    if (len > sizeof(ep0_data_buf)) {
        len = sizeof(ep0_data_buf);
        s_ep0_overruns++;
    }
    if (len > 0U && buf != (const void *)ep0_data_buf) {
        safe_memcpy(ep0_data_buf, buf, len);
    }
    if (len > 0U) {
        dcache_clean_range(ep0_data_buf, len);
    }
    uint32_t pktcnt = (len == 0U) ? 1U : ((len + EP0_MPS - 1U) / EP0_MPS);
    wr32(DWC2_DIEPINT(0U), 0xFFFFFFFFU);
    wr32(DWC2_DIEPTSIZ(0U), (pktcnt << 19) | (len & 0x7FFFFU));
    wr32(DWC2_DIEPDMA(0U), (uint32_t)(uintptr_t)ep0_data_buf);
    cp15_drain_write_buffer();
    uint32_t ctl = rd32(DWC2_DIEPCTL(0U)) & ~(DEPCTL_STALL | DEPCTL_SNAK | DEPCTL_EPDIS | 0x3U);
    wr32(DWC2_DIEPCTL(0U), ctl | DEPCTL_EPENA | DEPCTL_CNAK);

    volatile uint32_t t = EP0_POLL_TIMEOUT;
    while (((rd32(DWC2_DIEPINT(0U)) & DIEPINT_XFERCOMPL) == 0U) && --t) {}
    if (t == 0U) {
        ep0_timeout();
    }
    wr32(DWC2_DIEPINT(0U), 0xFFFFFFFFU);
}

static void ep0_handle_setup(void) {
    dcache_inval_range(ep0_setup_buf, sizeof(ep0_setup_buf));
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
            if (w_val != 0U) {
                dwc2_enable_rx_ep();
                g_configured = 1U;
                dwc2_rx_arm();
            } else {
                g_configured = 0U;
                s_rx_armed = 0;
            }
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

static void dwc2_program_irq_masks(void) {
    wr32(DWC2_DIEPMSK, DIEPINT_XFERCOMPL);
    wr32(DWC2_DOEPMSK, DOEPINT_XFERCOMPL | DOEPINT_SETUP);
    wr32(DWC2_DAINTMSK,
         (1U << 0) | (1U << LOG_IN_EP) |
         (1U << 16) | (1U << (16U + SHELL_OUT_EP)));
    wr32(DWC2_GINTMSK,
         GINTSTS_USBRST | GINTSTS_ENUMDONE | GINTSTS_IEPINT | GINTSTS_OEPINT);
    mmio_barrier();
}

void usb_poll_ep0(void) {
    uint32_t gint = rd32(DWC2_GINTSTS);

    if (gint & GINTSTS_USBRST) {
        wr32(DWC2_GINTSTS, GINTSTS_USBRST);
        wr32(DWC2_DCFG, rd32(DWC2_DCFG) & ~DCFG_DEVADDR_MASK);
        wr32(DWC2_DIEPCTL(0U), rd32(DWC2_DIEPCTL(0U)) & ~(DEPCTL_STALL | 0x3U));
        wr32(DWC2_DOEPCTL(0U), rd32(DWC2_DOEPCTL(0U)) & ~(DEPCTL_STALL | 0x3U));
        dwc2_ep_disable(DWC2_DIEPCTL(LOG_IN_EP), DWC2_DIEPINT(LOG_IN_EP));
        dwc2_ep_disable(DWC2_DOEPCTL(SHELL_OUT_EP), DWC2_DOEPINT(SHELL_OUT_EP));
        g_configured = 0U;
        s_rx_armed = 0;
        s_rx_head = 0U;
        s_rx_tail = 0U;
        if (s_irq_enabled != 0U) {
            dwc2_program_irq_masks();
        }
        ep0_arm_setup();
    }
    if (gint & GINTSTS_ENUMDONE) {
        wr32(DWC2_GINTSTS, GINTSTS_ENUMDONE);
        dwc2_configure_fifos();
        if (s_irq_enabled != 0U) {
            dwc2_program_irq_masks();
        }
        ep0_arm_setup();
    }
    uint32_t doep0 = rd32(DWC2_DOEPINT(0U));
    if (doep0 & DOEPINT_SETUP) {
        wr32(DWC2_DOEPINT(0U), 0xFFFFFFFFU);
        ep0_handle_setup();
    } else if (doep0 != 0U) {
        wr32(DWC2_DOEPINT(0U), doep0);
    }
    uint32_t diep0 = rd32(DWC2_DIEPINT(0U));
    if (diep0 != 0U) {
        wr32(DWC2_DIEPINT(0U), diep0);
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
    /* Poll the PHY status bit instead of the single sample c4f17a9
     * used: A/B on hardware (same day, interleaved) shows the c4
     * binary connecting reliably while later builds with the
     * instruction-identical cold path fail - the sample moment
     * right after the fixed delay loop is marginal, and code
     * layout/timing flips it.  Polling removes the sample timing
     * sensitivity (this was f40bdf2's hunk, reintroduced alone;
     * warm re-arm stays removed). */
    int rc = -1;
    for (uint32_t i = 0U; i < 1000000U; i++) {
        if ((rd32(USB_PHY_BASE + 0x144U) & 1U) == 0U) {
            rc = 0;
            break;
        }
    }

    wr32(SCU_BASE + 0x900U, v | 8U);
    return rc;
}

int usb_log_init(void) {
    if (rd32(DWC2_GSNPSID) != DWC2_GSNPSID_EXPECTED) {
        return -1;
    }
    /* PHY pulse is best-effort in the ram-boot context: ROM+agent
     * already powered the PHY, and on later builds the +0x144 bit
     * apparently never clears (poll exhausts, cold init exits here
     * and the connect step is never reached - pullup stays off
     * forever).  Do not gate connect on the sample result. */
    (void)usb_phy_init();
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

    wr32(DWC2_DCFG, (rd32(DWC2_DCFG) & ~3U) | 7U); /* DevSpd=3 (FS) + NZStsOUTHShk, as open_psi usb.c */
    dwc2_configure_fifos();
    wr32(DWC2_GINTSTS, 0xFFFFFFFFU);
    wr32(DWC2_DCTL, rd32(DWC2_DCTL) & ~DCTL_SFTDISCON); /* Connect */

    g_configured = 0U;
    ep0_arm_setup();
    return 0;
}

int usb_is_configured(void) {
    return (g_configured != 0U) ? 1 : 0;
}

uint32_t dwc2_ep0_timeouts(void) {
    return s_ep0_timeouts;
}

uint32_t dwc2_ep0_overruns(void) {
    return s_ep0_overruns;
}

int dwc2_bulk_in_start(const void *buf, uint32_t len) {
    uint32_t mps = g_bulk_mps;
    uint32_t pktcnt = (len == 0U) ? 1U : ((len + mps - 1U) >> g_bulk_mps_shift);

    if (len > 0U) {
        dcache_clean_range(buf, len);
    }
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
    /* Force EP1 idle safely (open_psi B1/B10 pattern): SNAK + EPDIS, flush TX
     * FIFO if EPDISBLD does not arrive, then clear flags without touching
     * SETD0PID so host/device DATA0/DATA1 toggle stays synchronized. */
    uint32_t ctl = rd32(DWC2_DIEPCTL(LOG_IN_EP));
    if ((ctl & DEPCTL_EPENA) != 0U) {
        wr32(DWC2_DIEPCTL(LOG_IN_EP), ctl | DEPCTL_SNAK | DEPCTL_EPDIS);
        for (uint32_t i = 0U; i < 10000U; i++) {
            if ((rd32(DWC2_DIEPINT(LOG_IN_EP)) & DEPINT_EPDISBLD) != 0U) {
                break;
            }
        }
        if ((rd32(DWC2_DIEPINT(LOG_IN_EP)) & DEPINT_EPDISBLD) == 0U) {
            dwc2_flush_tx_fifo(LOG_IN_EP);
            for (uint32_t i = 0U; i < 10000U; i++) {
                if ((rd32(DWC2_DIEPINT(LOG_IN_EP)) & DEPINT_EPDISBLD) != 0U) {
                    break;
                }
            }
        }
    }
    ctl = rd32(DWC2_DIEPCTL(LOG_IN_EP));
    ctl &= ~(DEPCTL_EPENA | DEPCTL_EPDIS | DEPCTL_STALL | DEPCTL_SNAK);
    ctl |= DEPCTL_CNAK;
    wr32(DWC2_DIEPCTL(LOG_IN_EP), ctl);
    wr32(DWC2_DIEPINT(LOG_IN_EP), 0xFFFFFFFFU);
}

int dwc2_bulk_in_done(void) {
    /* Check DIEPINT before usb_poll_ep0(), exactly like open_psi streaming:
     * polling EP0 first can disrupt a just-started transfer. */
    if ((rd32(DWC2_DIEPINT(LOG_IN_EP)) & DIEPINT_XFERCOMPL) != 0U) {
        wr32(DWC2_DIEPINT(LOG_IN_EP), 0xFFFFFFFFU);
        return 1;
    }
    if (s_irq_enabled == 0U) {
        usb_poll_ep0();
    }
    return 0;
}

void dwc2_set_rx_port(ipc_port_t dst) {
    s_rx_port = dst;
}

int dwc2_poll_rx(void) {
    if (g_configured == 0U) {
        return 0;
    }
    if (s_rx_armed == 0) {
        dwc2_rx_arm();
        return 0;
    }
    if ((rd32(DWC2_DOEPINT(SHELL_OUT_EP)) & DOEPINT_XFERCOMPL) == 0U) {
        return 0;
    }
    wr32(DWC2_DOEPINT(SHELL_OUT_EP), 0xFFFFFFFFU);
    uint32_t rem = rd32(DWC2_DOEPTSIZ(SHELL_OUT_EP)) & 0x7FFFFU;
    uint32_t got = (rem <= s_rx_armed_len) ? (s_rx_armed_len - rem) : 0U;
    s_rx_armed = 0;
    s_rx_packets++;

    if (got > 0U) {
        dcache_inval_range(s_rx_dma_buf, got);
    }

    uint32_t pushed = 0U;
    for (uint32_t i = 0U; i < got; i++) {
        uint32_t used = s_rx_head - s_rx_tail;
        if (used >= SHELL_RX_RING_BYTES) {
            s_rx_dropped += (got - i);
            break;
        }
        s_rx_ring[s_rx_head & (SHELL_RX_RING_BYTES - 1U)] = s_rx_dma_buf[i];
        s_rx_head++;
        pushed++;
    }

    dwc2_rx_arm();

    if (pushed > 0U && s_rx_port != IPC_PORT_NONE && ipc_is_initialized()) {
        struct ipc_msg ev = {
            .type = IPC_MSG_USB_RX,
            .src  = IPC_PORT_USB,
            .dst  = s_rx_port,
            .arg  = { pushed, s_rx_head - s_rx_tail, s_rx_packets, s_rx_dropped }
        };
        (void)ipc_send(s_rx_port, &ev);
    }
    return (int)pushed;
}

uint32_t dwc2_rx_available(void) {
    return s_rx_head - s_rx_tail;
}

uint32_t dwc2_rx_read(uint8_t *buf, uint32_t max_len) {
    if (buf == 0 || max_len == 0U) {
        return 0U;
    }
    uint32_t n = 0U;
    while (n < max_len && s_rx_tail != s_rx_head) {
        buf[n++] = s_rx_ring[s_rx_tail & (SHELL_RX_RING_BYTES - 1U)];
        s_rx_tail++;
    }
    return n;
}

uint32_t dwc2_rx_dropped(void) {
    return s_rx_dropped;
}

uint32_t dwc2_rx_packets(void) {
    return s_rx_packets;
}

void dwc2_set_event_port(ipc_port_t dst) {
    s_evt_port = dst;
}

void dwc2_irq_enable(int on) {
    if (on != 0) {
        wr32(DWC2_GINTSTS, GINTSTS_USBRST | GINTSTS_ENUMDONE);
        dwc2_program_irq_masks();
        s_irq_enabled = 1U;
        wr32(DWC2_GAHBCFG, rd32(DWC2_GAHBCFG) | GAHBCFG_GLBLINTR);
        mmio_barrier();
    } else {
        s_irq_enabled = 0U;
        wr32(DWC2_GAHBCFG, rd32(DWC2_GAHBCFG) & ~GAHBCFG_GLBLINTR);
        wr32(DWC2_GINTMSK, 0U);
        wr32(DWC2_DAINTMSK, 0U);
        mmio_barrier();
    }
}

void usb_irq_handler(uint32_t src) {
    s_irq_hits++;

    uint32_t gint = rd32(DWC2_GINTSTS) & rd32(DWC2_GINTMSK);
    /* IEPINT/OEPINT are level-triggered until the endpoint interrupt bits are
     * cleared by the service thread: mask GLBLINTR here and re-enable it in
     * dwc2_irq_service_complete() after draining EP0/EP1/EP2. */
    wr32(DWC2_GAHBCFG, rd32(DWC2_GAHBCFG) & ~GAHBCFG_GLBLINTR);
    mmio_barrier();

    if (s_evt_port != IPC_PORT_NONE) {
        struct ipc_msg ev = {
            .type = IPC_MSG_IRQ_EVENT,
            .src = IPC_PORT_NONE,
            .dst = s_evt_port,
            .arg = { src, gint, 0U, 0U }
        };
        (void)ipc_send_from_isr(s_evt_port, &ev);
    }
}

void dwc2_irq_service_complete(void) {
    uint32_t diep0 = rd32(DWC2_DIEPINT(0U));
    if (diep0 != 0U) {
        wr32(DWC2_DIEPINT(0U), diep0);
    }
    uint32_t doep0 = rd32(DWC2_DOEPINT(0U));
    if ((doep0 & ~DOEPINT_SETUP) != 0U) {
        wr32(DWC2_DOEPINT(0U), doep0 & ~DOEPINT_SETUP);
    }
    if (s_irq_enabled != 0U) {
        wr32(DWC2_GAHBCFG, rd32(DWC2_GAHBCFG) | GAHBCFG_GLBLINTR);
        mmio_barrier();
    }
}

int dwc2_irq_is_enabled(void) {
    return (s_irq_enabled != 0U) ? 1 : 0;
}

uint32_t dwc2_irq_count(void) {
    return s_irq_hits;
}
