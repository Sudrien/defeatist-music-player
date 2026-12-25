#!/usr/bin/env python3
"""main/fmbank.h from DMXOPL's GENMIDI.op2 (10018).

    git clone https://github.com/sneakernets/DMXOPL
    tools/gen_fmbank.py DMXOPL/GENMIDI.op2 > main/fmbank.h

The instruments are copied as they are, 36 bytes each; the names are not.

SPDX-License-Identifier: MIT
"""
import hashlib
import sys

COMMIT = "e83c144a2e6d3c283e20f9d16d011126931892f5"
SHA256 = "92fc03c7734c45b1ece2bfad1f79d1abbd2b27ec6b45fbfb1c5a74f5ce0138c9"

data = open(sys.argv[1], "rb").read()
if data[:8] != b"#OPL_II#" or len(data) != 8 + 175 * (36 + 32):
    sys.exit("not a GENMIDI.op2")
if hashlib.sha256(data).hexdigest() != SHA256:
    sys.exit("not the GENMIDI.op2 of DMXOPL " + COMMIT)

print("""/*
 * fmbank.h -- the instruments fmsynth.c plays: General MIDI's 128, then the
 * drums from note 35 to 81. Made by tools/gen_fmbank.py; do not edit.
 *
 * GENMIDI.op2 of DMXOPL, https://github.com/sneakernets/DMXOPL, at
 * """ + COMMIT + """, without the names:
 *
 * MIT License
 *
 * Copyright (c) 2017
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */
#pragma once

#include <stdint.h>

static const uint8_t k_fmbank[175][36] = {""")
for i in range(175):
    r = data[8 + 36 * i:44 + 36 * i]
    print("    {" + ",".join(str(x) for x in r) + "},")
print("};")
