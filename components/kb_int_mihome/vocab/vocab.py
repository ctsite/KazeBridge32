#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Turn the words of Xiaomi's device specifications (vocab.json) into a C table.

A specification names a mode or a speed in words, in English or in the
maker's own language. They are data, so the firmware holds none of them and
a new word is added by editing vocab.json alone. The firmware build and the
host tests both run this script; the C code names only the roles
(XM_W_<SECTION>_<ROLE> in xm_spec.c), so a role it lacks fails the build.

    vocab.py vocab.json --out xm_vocab.h
    vocab.py vocab.json --check
"""

import argparse
import json
import re
import sys

ROLE = re.compile(r"^[a-z][a-z0-9_]*$")
WORDS = {"modes": "MODE", "bath": "BATH", "speeds": "SPEED", "faults": "FAULT"}


class VocabError(Exception):
    pass


def load(path):
    try:
        with open(path, encoding="utf-8") as f:
            data = json.load(f)
    except (OSError, ValueError) as e:
        raise VocabError("%s: %s" % (path, e))
    if not isinstance(data, dict) or set(data) != set(WORDS) | {"ranks"}:
        raise VocabError("%s: the sections are %s" % (path, ", ".join(sorted(set(WORDS) | {"ranks"}))))
    return data


def check_word(at, w, seen):
    if not isinstance(w, str) or not w or w != w.strip().lower():
        raise VocabError("%s: %r is not a trimmed word in lower case" % (at, w))
    if w in seen:
        raise VocabError("%s: %r is listed twice" % (at, w))
    seen.add(w)


def rows(data):
    out = []
    speeds = set()
    for section, tag in WORDS.items():
        seen = speeds if section == "speeds" else set()
        for role, words in data[section].items():
            at = "%s.%s" % (section, role)
            if not ROLE.match(role) or not isinstance(words, list) or not words:
                raise VocabError("%s: a role in lower case with a list of words" % at)
            for w in words:
                check_word(at, w, seen)
                out.append(("XM_W_%s_%s" % (tag, role.upper()), 0, w))
    for w, rank in data["ranks"].items():
        check_word("ranks", w, speeds)
        if not isinstance(rank, int) or not 0 < rank <= 100:
            raise VocabError("ranks.%s: a whole number from 1 to 100" % w)
        out.append(("XM_W_RANK", rank, w))
    return out


def c_string(w):
    return "".join(chr(b) if 32 <= b < 127 and chr(b) not in '"\\' else "\\%03o" % b for b in w.encode("utf-8"))


def header(table):
    lines = ["// Generated from components/kb_int_mihome/vocab/vocab.json. Do not edit.", "",
             "#pragma once", "", "static const xm_word_t XM_VOCAB[] = {"]
    lines += ['    {%s, %d, "%s"},' % (r, n, c_string(w)) for r, n, w in table]
    return "\n".join(lines + ["};", ""])


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("vocab")
    p.add_argument("--out")
    p.add_argument("--check", action="store_true")
    a = p.parse_args()
    try:
        table = rows(load(a.vocab))
    except VocabError as e:
        sys.exit("vocab.py: %s" % e)
    if a.out:
        with open(a.out, "w", encoding="utf-8") as f:
            f.write(header(table))
    elif not a.check:
        p.error("give --out or --check")


if __name__ == "__main__":
    main()
