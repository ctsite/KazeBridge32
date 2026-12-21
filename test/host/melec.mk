# SPDX-License-Identifier: GPL-3.0-or-later
# The envelope's AES is ESP-IDF's own (TF-PSA-Crypto's), built here for the host.
MELEC_SRC := $(ROOT)/components/kb_int_melec/src
TESTS += test_melec
test_melec_SRCS := test_melec.c $(MELEC_SRC)/melec_proto.c $(MELEC_SRC)/melec_crypt.c $(CRYPTO_AES_SRCS)
test_melec_CFLAGS := -I$(MELEC_SRC) $(CRYPTO_AES_CFLAGS)
TESTS += test_melec_home
test_melec_home_SRCS := test_melec_home.c $(MELEC_SRC)/melec_home_proto.c
test_melec_home_CFLAGS := -I$(MELEC_SRC)
