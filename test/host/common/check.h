// SPDX-License-Identifier: GPL-3.0-or-later
//
// A minimal test harness for the host tests. Tests run from test/, so
// fixtures are opened as "fixtures/...".

#pragma once

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

extern int check_failures;
extern int check_count;

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        check_count++;                                                                   \
        if (!(cond)) {                                                                   \
            check_failures++;                                                            \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond);     \
        }                                                                                \
    } while (0)

#define CHECK_STR(a, b)                                                                  \
    do {                                                                                 \
        check_count++;                                                                   \
        const char *_a = (a), *_b = (b);                                                 \
        if (!_a || !_b || strcmp(_a, _b) != 0) {                                         \
            check_failures++;                                                            \
            fprintf(stderr, "%s:%d: \"%s\" != \"%s\"\n", __FILE__, __LINE__,             \
                    _a ? _a : "(null)", _b ? _b : "(null)");                             \
        }                                                                                \
    } while (0)

#define CHECK_INT(a, b)                                                                  \
    do {                                                                                 \
        check_count++;                                                                   \
        long long _a = (long long)(a), _b = (long long)(b);                              \
        if (_a != _b) {                                                                  \
            check_failures++;                                                            \
            fprintf(stderr, "%s:%d: %s = %lld, expected %lld\n", __FILE__, __LINE__, #a,  \
                    _a, _b);                                                             \
        }                                                                                \
    } while (0)

#define CHECK_FLOAT(a, b)                                                                \
    do {                                                                                 \
        check_count++;                                                                   \
        double _a = (double)(a), _b = (double)(b);                                       \
        if (!((isnan(_a) && isnan(_b)) || fabs(_a - _b) < 1e-4)) {                       \
            check_failures++;                                                            \
            fprintf(stderr, "%s:%d: %s = %g, expected %g\n", __FILE__, __LINE__, #a, _a,  \
                    _b);                                                                 \
        }                                                                                \
    } while (0)

// Read a whole file into a malloc'd, NUL-terminated buffer, or NULL.
char *check_read_file(const char *path, size_t *len);

// Print the summary and return the process exit code.
int check_done(void);
