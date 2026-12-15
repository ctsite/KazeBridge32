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

# The vocabulary as the firmware builds it, and the same with words added
# for a wording it lacks, to show that words are added by data alone.
$(PANASONIC_GEN)/pn_vocab.h: $(PANASONIC_VOCAB)/vocab.json $(PANASONIC_VOCAB)/vocab.py
	python3 -B $(PANASONIC_VOCAB)/vocab.py $< --out $@
$(PANASONIC_GEN)/pn_vocab_extra.h: $(PANASONIC_VOCAB)/vocab.json $(PANASONIC_VOCAB)/vocab.py
	python3 -B $(PANASONIC_VOCAB)/vocab.py $< --symbol PN_VOCAB_EXTRA \
	    --add fan_speed=qzvent --add auto=qzauto --speed qzslow=10 --speed qzfast=90 --out $@
