#!/usr/bin/env python3
"""Turns a file into a C header with an unsigned char array (like xxd -i)."""
import sys

src, dst, name = sys.argv[1], sys.argv[2], sys.argv[3]
data = open(src, "rb").read()

with open(dst, "w") as out:
    out.write("#pragma once\n#include <stddef.h>\n\n")
    out.write(f"static const unsigned char {name}[] = {{\n")
    for i in range(0, len(data), 16):
        out.write("  " + ", ".join(f"0x{b:02x}" for b in data[i:i + 16]) + ",\n")
    out.write("};\n")
    out.write(f"static const size_t {name}_len = {len(data)};\n")
