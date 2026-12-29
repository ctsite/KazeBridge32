# SPDX-License-Identifier: GPL-3.0-or-later
TESTS += test_web_stay
test_web_stay_SRCS := test_web_stay.c $(ROOT)/components/kb_web/src/kb_web_stay.c $(ROOT)/components/kb_settings/src/kb_settings_doc.c
test_web_stay_CFLAGS := -I$(ROOT)/components/kb_web/src -I$(ROOT)/components/kb_settings/include

# Sessions, with the real kb_web_auth.c over made-up storage and a clock.
TESTS += test_web_auth
test_web_auth_SRCS := test_web_auth.c $(ROOT)/components/kb_web/src/kb_web_stay.c $(ROOT)/components/kb_settings/src/kb_settings_doc.c
test_web_auth_CFLAGS := -Istub_web -I$(ROOT)/components/kb_web/src -I$(ROOT)/components/kb_settings/include
