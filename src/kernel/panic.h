/*
 * panic.h - fatal kernel panic and assertion macros.
 */
#ifndef OPEN_OS_PANIC_H
#define OPEN_OS_PANIC_H

void __attribute__((noreturn)) panic(const char *fmt, ...);

#define KASSERT(cond) \
    do { \
        if (!(cond)) { \
            panic("KASSERT(%s) at %s:%d\n", #cond, __FILE__, __LINE__); \
        } \
    } while (0)

#endif /* OPEN_OS_PANIC_H */
