/*
 * panic.h - fatal kernel panic and assertion macros.
 */
#ifndef CATFISHOS_PANIC_H
#define CATFISHOS_PANIC_H

void __attribute__((noreturn)) panic(const char *fmt, ...);

#define KASSERT(cond) \
    do { \
        if (!(cond)) { \
            panic("KASSERT(%s) at %s:%d\n", #cond, __FILE__, __LINE__); \
        } \
    } while (0)

#endif /* CATFISHOS_PANIC_H */
