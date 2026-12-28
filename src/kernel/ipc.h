/*
 * ipc.h - CatFishOS microkernel IPC (typed message ports, RPC, soft timers).
 *
 * Replaces ad-hoc polling loops in drivers and kmain:
 *   - Hardware ISRs stay minimal (ack hw + ipc_send_from_isr()).
 *   - Subsystems communicate via fixed 32-byte messages over ports (1..23).
 *   - Periodic work uses ipc_timer_add() instead of busy-checking time_ticks().
 *   - ipc_run() drains bound ports, invokes the kernel idle hook (USB/fbcon
 *     log), and puts the CPU into WFI whenever all work is idle.
 */
#ifndef CATFISHOS_IPC_H
#define CATFISHOS_IPC_H

#include <stdint.h>

typedef uint16_t ipc_port_t;

#define IPC_PORT_NONE     ((ipc_port_t)0U)
#define IPC_MAX_PORTS     24U
#define IPC_PORT_Q_LEN    16U
#define IPC_MAX_TIMERS    16U
#define IPC_MSG_ARGS      4U

/* Well-known system service ports (pre-allocated by ipc_init()). */
enum ipc_port_id {
    IPC_PORT_KERNEL   = 1,
    IPC_PORT_TIMER    = 2,
    IPC_PORT_USB      = 3,
    IPC_PORT_INPUT    = 4,
    IPC_PORT_SHELL    = 5,
    IPC_PORT_AUDIO    = 6,
    IPC_PORT_DYN_BASE = 8
};

enum ipc_status {
    IPC_OK          = 0,
    IPC_ERR_ARG     = -1,
    IPC_ERR_FULL    = -2,
    IPC_ERR_EMPTY   = -3,
    IPC_ERR_NO_PORT = -4,
    IPC_ERR_TIMEOUT = -5,
    IPC_ERR_BUSY    = -6,
    IPC_ERR_PERM    = -7
};

enum ipc_msg_flags {
    IPC_FLAG_FROM_ISR     = (1U << 0),
    IPC_FLAG_EXPECT_REPLY = (1U << 1),
    IPC_FLAG_REPLY        = (1U << 2)
};

enum ipc_msg_type {
    IPC_MSG_NONE        = 0,
    IPC_MSG_IRQ_EVENT   = 1,  /* arg[0]=icu_src, arg[1]=hw_status */
    IPC_MSG_TIMER_ALARM = 2,  /* arg[0]=timer_id, arg[1]=cookie, arg[2]=ticks */
    IPC_MSG_USB_READY   = 3,  /* USB configured */
    IPC_MSG_KEY_DOWN    = 4,  /* arg[0]=key, arg[1]=1, arg[2]=mask, arg[3]=irq_hits */
    IPC_MSG_KEY_UP      = 5,  /* arg[0]=key, arg[1]=0, arg[2]=mask, arg[3]=irq_hits */
    IPC_MSG_REPLY       = 6,  /* reply payload for IPC_FLAG_EXPECT_REPLY */
    IPC_MSG_USB_RX      = 7,  /* arg[0]=buffered_bytes on USB Bulk-OUT */
    IPC_MSG_TOUCH_DOWN  = 8,  /* arg[0]=x, arg[1]=y, arg[2]=status, arg[3]=irq */
    IPC_MSG_TOUCH_MOVE  = 9,  /* arg[0]=x, arg[1]=y, arg[2]=status, arg[3]=irq */
    IPC_MSG_TOUCH_UP    = 10, /* arg[0]=x, arg[1]=y, arg[2]=status, arg[3]=irq */
    IPC_MSG_TOUCHKEY_DOWN = 11, /* arg[0]=key_id (1=bit0,2=bit1), arg[1]=1, arg[2]=kbuf_le16, arg[3]=irq */
    IPC_MSG_TOUCHKEY_UP   = 12, /* arg[0]=key_id, arg[1]=0, arg[2]=kbuf_le16, arg[3]=irq */
    IPC_MSG_USER_BASE   = 0x100U
};

struct ipc_msg {
    uint32_t   type;
    ipc_port_t src;
    ipc_port_t dst;
    uint32_t   seq;
    uint32_t   flags;
    uint32_t   arg[IPC_MSG_ARGS];
};

_Static_assert(sizeof(struct ipc_msg) == 32U, "struct ipc_msg must be 32 bytes");

struct ipc_stats {
    uint32_t sent;
    uint32_t isr_sent;
    uint32_t dispatched;
    uint32_t dropped;
    uint32_t timers_fired;
    uint32_t wfi_sleeps;
};

typedef void (*ipc_handler_t)(const struct ipc_msg *msg, void *ctx);

/* Kernel idle hook invoked after ipc_pump(): should perform one non-blocking
 * DMA/transport step (e.g. log_flush_poll + usb_poll_ep0) and return non-zero
 * while asynchronous hardware work is still in flight, or 0 when WFI-safe. */
typedef int (*ipc_idle_hook_t)(void *ctx);

/* Initialize IPC ports, soft timers, and stats. Call once before drivers. */
void ipc_init(void);
int ipc_is_initialized(void);

/* Allocate/free a dynamic port (>= IPC_PORT_DYN_BASE). */
int ipc_port_alloc(const char *name, ipc_port_t *out_port);
int ipc_port_free(ipc_port_t port);

/* Bind or unbind an event-driven handler on an active port. */
int ipc_port_bind(ipc_port_t port, ipc_handler_t handler, void *ctx);
int ipc_port_unbind(ipc_port_t port);

/* Post a message to dst (safe from both thread and IRQ contexts). */
int ipc_send(ipc_port_t dst, const struct ipc_msg *msg);
int ipc_send_from_isr(ipc_port_t dst, const struct ipc_msg *msg);

/* Send a reply back to req->src carrying req->seq and IPC_FLAG_REPLY. */
int ipc_reply(const struct ipc_msg *req, const struct ipc_msg *reply);

/* Pull a message from a port (for pull consumers or synchronous callers). */
int ipc_try_recv(ipc_port_t port, struct ipc_msg *out);
int ipc_recv(ipc_port_t port, struct ipc_msg *out, uint32_t timeout_ms);

/* Synchronous request-reply helper (uses temporary reply port if req->src==0). */
int ipc_call(ipc_port_t dst, const struct ipc_msg *req,
             struct ipc_msg *reply_out, uint32_t timeout_ms);

/* Register/cancel a soft timer delivering IPC_MSG_TIMER_ALARM to dst. */
int ipc_timer_add(ipc_port_t dst, uint32_t interval_ms, int periodic,
                  uint32_t cookie, uint32_t *out_id);
int ipc_timer_cancel(uint32_t timer_id);

/* Hook called from CAPCOM 250Hz tick ISR (time.c). */
void ipc_on_tick_from_isr(uint32_t ticks);

/* Idle/drain hook (log + USB EP0) + main event-driven dispatcher loop. */
void ipc_set_idle_hook(ipc_idle_hook_t hook, void *ctx);
uint32_t ipc_pump(void);
void ipc_step_or_wfi(void);
void __attribute__((noreturn)) ipc_run(void);

void ipc_get_stats(struct ipc_stats *out);

int ipc_port_set_req_caps(ipc_port_t port, uint32_t req_caps);
int ipc_port_is_owner(ipc_port_t port, uint32_t tid);
void ipc_ports_cleanup_tid(uint32_t tid);

#endif /* CATFISHOS_IPC_H */
