# SPDX-License-Identifier: GPL-3.0-or-later
TESTS += test_kinds
test_kinds_SRCS := test_kinds.c
TESTS += test_identity
test_identity_SRCS := test_identity.c $(ROOT)/components/kb_core/src/kb_identity.c
