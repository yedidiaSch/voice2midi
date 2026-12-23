#!/usr/bin/env python3
"""Run a command under Landlock: reads and writes only where allowed, no TCP.

  python3 -I sandbox.py --rw DIR --ro DIR -- cmd args...

Agents write C++ and Python that we then build and run. Landlock needs no root,
and it fails closed: if it cannot be applied, the command is not started.
"""
import ctypes
import os
import platform
import struct
import sys

EXECUTE, READ_FILE, READ_DIR = 1 << 0, 1 << 2, 1 << 3
FILE_RIGHTS = EXECUTE | 1 << 1 | READ_FILE | 1 << 14          # + write, truncate
SYSTEM_RO = ["/usr", "/bin", "/lib", "/lib64", "/etc", "/proc", "/sys"]


def die(msg):
    print(f"sandbox: {msg}", file=sys.stderr)
    sys.exit(97)


def restrict(ro, rw):
    if platform.machine() not in ("x86_64", "aarch64"):
        die("unsupported architecture")
    libc = ctypes.CDLL(None, use_errno=True)
    call = libc.syscall
    abi = call(444, None, 0, 1)
    if abi < 4:  # 4 = TCP rules
        die(f"Landlock ABI {abi} is too old (need 4)")
    all_fs = (1 << (16 if abi >= 5 else 15)) - 1
    attr = struct.pack("=QQ", all_fs, 0b11)  # handle every fs right + TCP bind/connect
    fd = call(444, attr, len(attr), 0)
    if fd < 0:
        die("landlock_create_ruleset failed")
    read = EXECUTE | READ_FILE | READ_DIR
    for paths, rights in ((ro, read), (rw, all_fs)):
        for p in paths:
            if not os.path.exists(p):
                continue
            pfd = os.open(p, os.O_PATH | os.O_CLOEXEC)
            r = rights if os.path.isdir(p) else rights & FILE_RIGHTS
            if call(445, fd, 1, struct.pack("=Qi", r, pfd), 0) != 0:
                die(f"cannot add rule for {p}")
            os.close(pfd)
    if libc.prctl(38, 1, 0, 0, 0) != 0 or call(446, fd, 0) != 0:
        die("cannot enforce Landlock")
    os.close(fd)


def main():
    ro, rw, a = list(SYSTEM_RO), ["/dev"], sys.argv[1:]
    while a and a[0] != "--":
        {"--ro": ro, "--rw": rw}[a[0]].append(a[1])
        a = a[2:]
    cmd = a[1:]
    if not cmd:
        die("no command")
    restrict(ro, rw)
    try:
        os.execvp(cmd[0], cmd)
    except OSError as e:
        die(f"{cmd[0]}: {e}")


if __name__ == "__main__":
    main()
