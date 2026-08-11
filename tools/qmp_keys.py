#!/usr/bin/env python3
"""Type into a running QEMU guest over QMP, for testing the PS/2 driver.

QEMU's send-key injects scancodes through the emulated 8042 exactly as a real
keyboard would, so this exercises the IRQ1 path, the scancode decoder and the
modifier tracking, not just the ring buffer.

usage: qmp_keys.py <qmp-unix-socket> [--ready-file PATH] [--quit]

--ready-file waits until the guest's serial log shows the shell prompt before
typing anything. QEMU accepts QMP connections from the instant it starts, long
before the kernel has installed an IDT or unmasked IRQ1, and keystrokes sent
into that window are simply dropped on the floor.

--quit shuts the guest down cleanly over QMP once typing is done, which is
tidier than hunting the process down with pkill, a pattern broad enough to
match qemu's command line also matches the shell that launched it.
"""
import json
import socket
import sys
import time


def connect(path):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    for _ in range(50):
        try:
            s.connect(path)
            break
        except (FileNotFoundError, ConnectionRefusedError):
            time.sleep(0.1)
    else:
        sys.exit("could not connect to QMP at %s" % path)

    f = s.makefile("rw", newline="\n")
    f.readline()  # greeting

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


def wait_for_prompt(path, needle=b"kernel> ", timeout=20.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            with open(path, "rb") as fh:
                if needle in fh.read():
                    return True
        except FileNotFoundError:
            pass
        time.sleep(0.05)
    return False


def main():
    args = sys.argv[1:]
    if not args:
        sys.exit(__doc__)

    quit_after = "--quit" in args

    ready_file = None
    if "--ready-file" in args:
        i = args.index("--ready-file")
        if i + 1 >= len(args):
            sys.exit(__doc__)
        ready_file = args[i + 1]
        del args[i:i + 2]

    paths = [a for a in args if not a.startswith("--")]
    if len(paths) != 1:
        sys.exit(__doc__)

    if ready_file and not wait_for_prompt(ready_file):
        sys.exit("timed out waiting for the kernel prompt in %s" % ready_file)

    cmd = connect(paths[0])

    def key(*names):
        cmd({"execute": "send-key",
             "arguments": {"keys": [{"type": "qcode", "data": n} for n in names],
                           "hold-time": 30}})
        time.sleep(0.04)

    # "Typed on PS2 ", lowercase, shift-uppercase, a digit, and space.
    key("shift", "t")
    for c in "yped":
        key(c)
    key("spc")
    for c in "on":
        key(c)
    key("spc")
    key("shift", "p")
    key("shift", "s")
    key("2")
    key("spc")

    # Caps lock must latch across interrupts and invert letters *only*:
    # the expected result is "AB1", not "AB!".
    key("caps_lock")
    key("a")
    key("b")
    key("1")
    key("caps_lock")

    if quit_after:
        time.sleep(0.5)     # let the guest finish echoing before it dies
        cmd({"execute": "quit"})


if __name__ == "__main__":
    main()
