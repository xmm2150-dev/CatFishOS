/*
 * cred.h - Thread identity (uid/gid) and least-privilege capability bits.
 */
#ifndef CATFISHOS_CRED_H
#define CATFISHOS_CRED_H

#include <stddef.h>
#include <stdint.h>

#define CRED_UID_ROOT 0U
#define CRED_GID_ROOT 0U

#define CAP_IPC_BIND_SYS (1U << 0) /* bind system IPC ports (< IPC_PORT_DYNAMIC_MIN) */
#define CAP_IPC_KERNEL   (1U << 1) /* send to kernel/USB/shell system IPC ports */
#define CAP_IPC_INPUT    (1U << 2) /* send to input IPC port */
#define CAP_LOG_WRITE    (1U << 3) /* emit console/USB log text via SYS_LOG_WRITE */
#define CAP_DEVICE_LCD   (1U << 4) /* display service privileges */
#define CAP_SYS_ADMIN    (1U << 5) /* administrative control */
#define CAP_ALL          0x3FU

struct cred {
    uint32_t uid;
    uint32_t gid;
    uint32_t caps;
};

static inline int cred_has(const struct cred *c, uint32_t cap) {
    if (cap == 0U) {
        return 1;
    }
    if (c == NULL) {
        return 0;
    }
    return ((c->caps & cap) == cap) ? 1 : 0;
}

#endif /* CATFISHOS_CRED_H */
