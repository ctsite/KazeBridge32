# SPDX-License-Identifier: GPL-3.0-or-later
TESTS += test_crypto
test_crypto_SRCS := test_crypto.c $(CRYPTO_AES_SRCS)
test_crypto_CFLAGS := $(CRYPTO_AES_CFLAGS)
