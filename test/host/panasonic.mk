# SPDX-License-Identifier: GPL-3.0-or-later
PANASONIC_SRC := $(ROOT)/components/kb_int_panasonic/src
PANASONIC_VOCAB := $(ROOT)/components/kb_int_panasonic/vocab
PANASONIC_GEN := $(BUILD)/panasonic
TESTS += test_panasonic
test_panasonic_SRCS := test_panasonic.c $(PANASONIC_SRC)/pn_jscan.c $(PANASONIC_SRC)/pn_profile.c \
                       $(PANASONIC_SRC)/pn_kind.c $(PANASONIC_SRC)/pn_taiseia.c $(PANASONIC_SRC)/pn_lan_parse.c \
                       $(PANASONIC_SRC)/pn_cloud_parse.c \
                       $(PANASONIC_GEN)/pn_vocab.h $(PANASONIC_GEN)/pn_vocab_extra.h
test_panasonic_CFLAGS := -I$(PANASONIC_SRC) -I$(PANASONIC_GEN)

PANASONIC_PARSE := $(filter %.c,$(filter-out test_panasonic.c,$(test_panasonic_SRCS)))

# A unit and its module's address, with the real driver and pn_lan.c over
# made-up modules, and the account's session, with the real pn_cloud.c over a
# made-up cloud.
TESTS += test_panasonic_unit test_panasonic_cloud
test_panasonic_unit_SRCS := test_panasonic_unit.c panasonic_modules.c $(PANASONIC_SRC)/kb_int_panasonic.c \
                            $(PANASONIC_PARSE) $(PANASONIC_GEN)/pn_vocab.h
test_panasonic_unit_CFLAGS := -Wno-unused-but-set-variable -Istub_panasonic -I$(ROOT)/components/kb_int_panasonic/include $(test_panasonic_CFLAGS)
test_panasonic_cloud_SRCS := test_panasonic_cloud.c $(PANASONIC_PARSE) $(PANASONIC_GEN)/pn_vocab.h
test_panasonic_cloud_CFLAGS := -Istub_panasonic $(test_panasonic_CFLAGS)

# The vocabulary as the firmware builds it, and the same with words added
# for a wording it lacks, to show that words are added by data alone.
$(PANASONIC_GEN)/pn_vocab.h: $(PANASONIC_VOCAB)/vocab.json $(PANASONIC_VOCAB)/vocab.py
	python3 -B $(PANASONIC_VOCAB)/vocab.py $< --out $@
$(PANASONIC_GEN)/pn_vocab_extra.h: $(PANASONIC_VOCAB)/vocab.json $(PANASONIC_VOCAB)/vocab.py
	python3 -B $(PANASONIC_VOCAB)/vocab.py $< --symbol PN_VOCAB_EXTRA \
	    --add fan_speed=qzvent --add auto=qzauto --speed qzslow=10 --speed qzfast=90 --out $@
