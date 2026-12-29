/*
 * arch/cc.h - Compiler and platform definitions for lwIP on CatFishOS.
 */
#ifndef CATFISHOS_LWIP_ARCH_CC_H
#define CATFISHOS_LWIP_ARCH_CC_H

#include <stddef.h>
#include <stdint.h>

#ifndef BYTE_ORDER
#define BYTE_ORDER LITTLE_ENDIAN
#endif

#ifdef CATFISHOS_HOST_TEST
#include <limits.h>
#include <sys/types.h>
#define LWIP_NO_STDDEF_H   0
#define LWIP_NO_STDINT_H   0
#define LWIP_NO_INTTYPES_H 0
#define LWIP_NO_LIMITS_H   0
#define LWIP_NO_UNISTD_H   0
#define LWIP_NO_CTYPE_H    0
#define SZT_F "zu"
#else
#define LWIP_NO_STDDEF_H   0
#define LWIP_NO_STDINT_H   0
#define LWIP_NO_INTTYPES_H 1
#define LWIP_NO_LIMITS_H   1
#define LWIP_NO_UNISTD_H   1
#define LWIP_NO_CTYPE_H    1
#define SZT_F "u"
#endif

#define U16_F "u"
#define S16_F "d"
#define X16_F "x"
#define U32_F "u"
#define S32_F "d"
#define X32_F "x"

#define PACK_STRUCT_FIELD(x) x
#define PACK_STRUCT_STRUCT __attribute__((packed))
#define PACK_STRUCT_BEGIN
#define PACK_STRUCT_END

#define LWIP_PLATFORM_DIAG(x) do { } while (0)
#define LWIP_PLATFORM_ASSERT(x) do { } while (0)

uint32_t catfish_lwip_rand(void);
#define LWIP_RAND() catfish_lwip_rand()

#endif /* CATFISHOS_LWIP_ARCH_CC_H */
