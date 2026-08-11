#!/usr/bin/env python3
"""Embed a flat binary in a C header as a byte array.

usage: bin2c.py <input.bin> <output.h> <symbol>
"""
import os
import sys

if len(sys.argv) != 4:
    sys.exit(__doc__)

src, dst, sym = sys.argv[1], sys.argv[2], sys.argv[3]
data = open(src, "rb").read()
guard = os.path.basename(dst).upper().replace(".", "_").replace("-", "_")

with open(dst, "w") as f:
    f.write("/* Generated from %s, do not edit. */\n" % os.path.basename(src))
    f.write("#ifndef %s\n#define %s\n\n#include <stdint.h>\n\n" % (guard, guard))
    f.write("static const uint8_t %s[] = {\n" % sym)
    for i in range(0, len(data), 12):
        f.write("    " + ", ".join("0x%02x" % b for b in data[i:i + 12]) + ",\n")
    f.write("};\n\n#endif\n")

print("  %s -> %s (%d bytes)" % (src, dst, len(data)))
