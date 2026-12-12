/*
 * dwc2.h - DWC2 USB device (log transport) for CatFishOS.
 *
 * Minimal vendor-class device: EP0 control + one bulk-IN endpoint (EP1)
 * used as the kernel log sink.  Cold PHY/core init adapted from
 * open_psi/src/usb.c (same author tree); descriptors are ours.
 */
#ifndef CATFISHOS_DWC2_H
#define CATFISHOS_DWC2_H

#include <stdint.h>

/* Cold-init PHY + DWC2 core, connect to the bus.  Non-blocking: returns
 * 0 once EP0 is armed; enumeration completes whenever the host shows up
 * (poll usb_poll_ep0() from the main loop).  -1 on core/PHY timeout. */
int usb_log_init(void);

/* EP0 state machine step: call from the main loop (also called by the
 * bulk-IN completion check, mirroring the open_psi polling pattern). */
void usb_poll_ep0(void);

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

#endif /* CATFISHOS_DWC2_H */
