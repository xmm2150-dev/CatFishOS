/*
 * shell.h - interactive USB debug shell running over IPC (IPC_PORT_SHELL).
 *
 * Consumes bytes from DWC2 EP2 Bulk-OUT via dwc2_rx_read() on IPC_MSG_USB_RX
 * notifications, parses line commands, and writes responses through klogf()
 * (USB EP1 Bulk-IN + fbcon).
 */
#ifndef CATFISHOS_SHELL_H
#define CATFISHOS_SHELL_H

#include <stddef.h>

/* Bind IPC_PORT_SHELL, enable USB Bulk-OUT RX notifications, and drain any
 * bytes buffered prior to init. */
void shell_init(void);

/* Feed raw RX bytes into the shell line assembler and execute completed lines. */
void shell_feed_bytes(const char *data, size_t len);

/* Execute one NUL-terminated command line.  Returns 0 on success/empty line,
 * -1 on syntax or argument validation failure. */
int shell_exec_line(const char *line);

#endif /* CATFISHOS_SHELL_H */
