# SPDX-License-Identifier: GPL-3.0-or-later
# The envelope runs on ESP-IDF's own mbedtls, built here for the host.
MELEC_SRC := $(ROOT)/components/kb_int_melec/src
MBEDTLS_DIR := $(IDF_PATH)/components/mbedtls/mbedtls
TESTS += test_melec
test_melec_SRCS := test_melec.c $(MELEC_SRC)/melec_proto.c $(MELEC_SRC)/melec_crypt.c \
                   $(addprefix $(MBEDTLS_DIR)/library/,aes.c aesce.c aesni.c platform_util.c base64.c)
test_melec_CFLAGS := -I$(MELEC_SRC) -I$(MBEDTLS_DIR)/include
