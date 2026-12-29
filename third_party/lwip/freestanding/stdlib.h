/*
 * Minimal freestanding <stdlib.h> shim for compiling unmodified lwIP sources.
 */
#ifndef CATFISHOS_LWIP_FREESTANDING_STDLIB_H
#define CATFISHOS_LWIP_FREESTANDING_STDLIB_H

#include <stddef.h>

int atoi(const char *s);

#endif
