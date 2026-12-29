/*
 * dwc2.h - DWC2 USB device (log + shell transport) for CatFishOS.
 *
 * Minimal vendor-class device: EP0 control, EP1 bulk-IN (kernel log sink),
 * and EP2 bulk-OUT (interactive shell command stream).  Cold PHY/core init
 * adapted from open_psi/src/usb.c (same author tree); descriptors are ours.
 */
#ifndef CATFISHOS_DWC2_H
#define CATFISHOS_DWC2_H

#include "ipc.h"

#include <stdint.h>

/* Cold-init PHY + DWC2 core, connect to the bus.  Non-blocking: returns
 * 0 once EP0 is armed; enumeration completes whenever the host shows up
 * (poll usb_poll_ep0() from the main loop).  -1 on core/PHY timeout. */
int usb_log_init(void);

/* EP0 state machine step: call from the main loop (also called by the
 * bulk-IN completion check, mirroring the open_psi polling pattern). */
void usb_poll_ep0(void);

/* Optional monotonic millisecond source (uptime_ms) for EP0 poll deadlines. */
typedef uint32_t (*dwc2_uptime_fn_t)(void);
void dwc2_set_uptime_hook(dwc2_uptime_fn_t fn);

/* 1 once the host issued SET_CONFIGURATION with our config value. */
int usb_is_configured(void);

/* EP0 diagnostics: control transfers that never completed before the
 * poll timeout, and GET_DESCRIPTOR/… payloads longer than the 256-byte
 * control staging buffer (clamped).  Both are 0 in normal operation and
 * are surfaced in the DEBUG heartbeat (main.c). */
uint32_t dwc2_ep0_timeouts(void);
uint32_t dwc2_ep0_overruns(void);

/* Start one bulk-IN DMA transfer on EP1.  buf must remain valid and
 * untouched until dwc2_bulk_in_done() reports completion. */
int dwc2_bulk_in_start(const void *buf, uint32_t len);

/* 1 = transfer complete (EP interrupt cleared), 0 = still pending. */
int dwc2_bulk_in_done(void);

/* Force the log EP back to idle (disable, clear, re-enable with DATA0).
 * Recovery path when a transfer wedges and never completes; the caller
 * owns dropping the chunk that was in flight. */
void dwc2_bulk_in_abort(void);

/* Bulk-OUT (EP2) command stream: register destination IPC port for
 * IPC_MSG_USB_RX notifications (default IPC_PORT_NONE). */
void dwc2_set_rx_port(ipc_port_t dst);

/* Non-blocking RX step: polls EP2 OUT completion, copies received bytes
 * into the internal RX ring, re-arms EP2, and notifies the registered RX
 * port when bytes are buffered.  Returns bytes pushed in this step. */
int dwc2_poll_rx(void);

/* Pop up to max_len buffered RX bytes from EP2 into buf. */
uint32_t dwc2_rx_read(uint8_t *buf, uint32_t max_len);
uint32_t dwc2_rx_available(void);
uint32_t dwc2_rx_dropped(void);
uint32_t dwc2_rx_packets(void);

/* Event-driven DWC2 IRQ support (ICU_SRC_USB = 9):
 *   - dwc2_set_event_port(): target IPC port receiving IPC_MSG_IRQ_EVENT.
 *   - dwc2_irq_enable(): program GINTMSK/DAINTMSK/DIEPMSK/DOEPMSK + GLBLINTR.
 *   - usb_irq_handler(): thin ISR (masks GLBLINTR, notifies event port).
 *   - dwc2_irq_service_complete(): clears residual EP0 flags and unmasks GLBLINTR. */
void dwc2_set_event_port(ipc_port_t dst);
void dwc2_irq_enable(int on);
void usb_irq_handler(uint32_t src);
void dwc2_irq_service_complete(void);
int dwc2_irq_recover_if_needed(void);
int dwc2_irq_is_enabled(void);
uint32_t dwc2_irq_count(void);
uint32_t dwc2_irq_storms(void);
/* Incremented whenever EP1 IN is reset/reconfigured (USBRST, disconnect,
 * SET_CONFIGURATION, CLEAR_FEATURE ENDPOINT_HALT) so log.c drops stale busy state. */
uint32_t dwc2_tx_reset_gen(void);

#endif /* CATFISHOS_DWC2_H */
