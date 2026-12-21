// SPDX-License-Identifier: GPL-3.0-or-later
//
// The /smart envelope: <?xml …?><ESV>base64(IV ‖ AES-128-CBC(plaintext))</ESV>,
// ISO/IEC 7816-4 padding. mbedtls only, no ESP-IDF headers, so the host
// tests run the same code.

#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MELEC_KEY_LEN 16

// The key every interface seen so far uses: "unregistered" and four NULs.
extern const uint8_t MELEC_DEFAULT_KEY[MELEC_KEY_LEN];

// The request body for a plaintext, with the caller's random IV. malloc'd;
// NULL when out of memory.
char *melec_wrap(const char *plain, const uint8_t key[MELEC_KEY_LEN], const uint8_t iv[16]);

// The plaintext of a reply body, NUL-terminated and malloc'd; NULL when the
// body holds no envelope or doesn't decrypt to text.
char *melec_unwrap(const char *body, const uint8_t key[MELEC_KEY_LEN]);

#ifdef __cplusplus
}
#endif
