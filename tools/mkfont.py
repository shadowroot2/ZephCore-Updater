#!/usr/bin/env python3
"""Собрать main/font10x20.h из 10x20.bdf (ucs-fonts Маркуса Куна, общественное достояние).

https://www.cl.cam.ac.uk/~mgk25/download/ucs-fonts.tar.gz
python3 tools/mkfont.py 10x20.bdf > main/font10x20.h
"""
import sys

want = {*range(0x20, 0x7F), *range(0x410, 0x450), 0x401, 0x451,
        *map(ord, "«»·°№–—…•↑↓")}
glyphs, code, rows = {}, None, None
for line in open(sys.argv[1], encoding="latin-1"):
    w = line.split()
    if not w:
        continue
    if w[0] == "ENCODING":
        code = int(w[1])
    elif w[0] == "BBX" and code in want:
        assert w[1:] == ["10", "20", "0", "-4"], (code, w)
    elif w[0] == "BITMAP":
        rows = []
    elif w[0] == "ENDCHAR":
        if code in want:
            assert len(rows) == 20, code
            glyphs[code] = rows
        rows = None
    elif rows is not None:
        rows.append(int(w[0], 16))
missing = want - glyphs.keys()
assert not missing, [hex(c) for c in missing]

print("#pragma once")
print("/* Сделано tools/mkfont.py из 10x20.bdf (ucs-fonts Маркуса Куна, общественное достояние). */")
print("#include <stdint.h>\n")
print("#define FONT_W 10\n#define FONT_H 20")
print(f"#define FONT_N {len(glyphs)}\n")
print("static const uint16_t FONT_CODE[FONT_N] = {")
codes = sorted(glyphs)
for i in range(0, len(codes), 12):
    print("\t" + " ".join(f"0x{c:04X}," for c in codes[i:i + 12]))
print("};\n\nstatic const uint16_t FONT_BITS[FONT_N][FONT_H] = {")
for c in codes:
    print("\t{ " + ", ".join(f"0x{r:04X}" for r in glyphs[c]) + " },")
print("};")
