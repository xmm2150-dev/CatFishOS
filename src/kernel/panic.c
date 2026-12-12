/*
 * panic.c - fatal error logging, USB drain, and CPU halt.
 */

#include "panic.h"
#include "irq.h"
#include "log.h"
#include "mmio.h"

#include <stdarg.h>
#include <stddef.h>

static int ends_with_newline(const char *s) {
    if (s == NULL || s[0] == '\0') {
        return 0;
    }
    const char *p = s;
    while (p[1] != '\0') {
        p++;
    }
    return (*p == '\n');
}

void __attribute__((noreturn)) panic(const char *fmt, ...) {
    irq_disable();
    klogf("[PANIC] ");
    if (fmt != NULL) {
        va_list ap;
        va_start(ap, fmt);
        kvlogf(fmt, ap);
        va_end(ap);
        if (!ends_with_newline(fmt)) {
            klogf("\n");
        }
    } else {
        klogf("(null)\n");
    }
    log_flush_sync(400000U);
    for (;;) {
        cpu_wfi();
    }
}
