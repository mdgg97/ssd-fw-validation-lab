/*
 * unit.h - Minimal dependency-free unit test framework.
 */
#ifndef UNIT_H
#define UNIT_H

#include <stdio.h>

extern int unit_failures;
extern const char *unit_current;

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__,      \
                    #cond);                                                \
            unit_failures++;                                               \
            return;                                                        \
        }                                                                  \
    } while (0)

#define CHECK_EQ(a, b)                                                     \
    do {                                                                   \
        long long _a = (long long)(a), _b = (long long)(b);                \
        if (_a != _b) {                                                    \
            fprintf(stderr, "  FAIL %s:%d: %s == %s (%lld != %lld)\n",     \
                    __FILE__, __LINE__, #a, #b, _a, _b);                   \
            unit_failures++;                                               \
            return;                                                        \
        }                                                                  \
    } while (0)

typedef void (*unit_fn)(void);
typedef struct {
    const char *name;
    unit_fn fn;
} unit_case_t;

#endif
