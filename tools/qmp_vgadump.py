#!/usr/bin/env python3
"""Read the guest's VGA text buffer over QMP and print it as text.

Lets the test suite assert on what is actually on screen, which is the only
output a machine with no serial port produces. Works by dumping physical
memory at 0xB8000, where each cell is one character byte plus one attribute
byte, so the text is every other byte.

usage: qmp_vgadump.py <qmp-socket> [--delay S] [--keys N] [--out FILE] [--quit]
"""
import json
import os
import socket
import sys
import time

VGA_BASE = 0xB8000
VGA_COLS = 80
VGA_ROWS = 25
VGA_BYTES = VGA_COLS * VGA_ROWS * 2


def connect(path):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    for _ in range(200):
        try:
            s.connect(path)
            break
        except (FileNotFoundError, ConnectionRefusedError):
            time.sleep(0.05)
    else:
        sys.exit("could not connect to QMP at %s" % path)

    f = s.makefile("rw", newline="\n")
    f.readline()

    def cmd(obj):
        f.write(json.dumps(obj) + "\n")
        f.flush()
        while True:
            line = f.readline()
            if not line:
                return {"error": "connection closed"}
            r = json.loads(line)
            if "return" in r or "error" in r:
                return r

    cmd({"execute": "qmp_capabilities"})
    return cmd


def arg(name, default=None):
    if name in sys.argv:
        return sys.argv[sys.argv.index(name) + 1]
    return default


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)

    sock = sys.argv[1]
    cmd = connect(sock)

    time.sleep(float(arg("--delay", "3")))

    for _ in range(int(arg("--keys", "0"))):
        cmd({"execute": "send-key",
             "arguments": {"keys": [{"type": "qcode", "data": "spc"}],
                           "hold-time": 40}})
        time.sleep(0.6)

    raw = os.path.abspath(arg("--raw", "/tmp/vgadump.bin"))
    if os.path.exists(raw):
        os.remove(raw)

    r = cmd({"execute": "pmemsave",
             "arguments": {"val": VGA_BASE, "size": VGA_BYTES, "filename": raw}})
    if "error" in r:
        sys.exit("pmemsave failed: %s" % r)

    data = open(raw, "rb").read()
    lines = []
    for row in range(VGA_ROWS):
        off = row * VGA_COLS * 2
        chars = data[off:off + VGA_COLS * 2:2]
        lines.append("".join(chr(c) if 32 <= c < 127 else " " for c in chars).rstrip())

    text = "\n".join(lines) + "\n"

    out = arg("--out")
    if out:
        open(out, "w").write(text)
    else:
        sys.stdout.write(text)

    if "--quit" in sys.argv:
        cmd({"execute": "quit"})


if __name__ == "__main__":
    main()
