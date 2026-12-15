#!/usr/bin/env python3
"""Sampling profiler for the 3DS build running in Azahar.

Talks the GDB remote protocol to Azahar's stub (tools/azahar/run.sh --gdb
PORT): continues the emulation, then every INTERVAL seconds interrupts it,
reads the PC of the stopped thread and continues. Afterwards the PCs are
mapped to functions with the .elf's symbol table (arm-none-eabi-nm from the
devkitARM Docker image, or a host nm that reads ARM ELF).

Azahar charges one tick per ARM instruction, so the histogram is an
instruction-count profile of the emulated console (all threads, all cores
that the stub happens to stop on; the thread id is recorded per sample).

    tools/azahar/sample.py PORT ELF [--wait SEC] [--samples N] [--interval SEC]
"""
import argparse
import bisect
import collections
import socket
import subprocess
import sys
import time


class Rsp:
    def __init__(self, port, timeout=30.0):
        deadline = time.time() + timeout
        while True:
            try:
                self.s = socket.create_connection(("127.0.0.1", port), timeout=5)
                break
            except OSError:
                if time.time() > deadline:
                    raise
                time.sleep(0.5)
        self.s.settimeout(20)
        self.buf = b""

    def _recv_packet(self):
        while True:
            while b"$" not in self.buf:
                self.buf += self.s.recv(4096)
            start = self.buf.index(b"$")
            while b"#" not in self.buf[start:] or len(self.buf) < self.buf.index(b"#", start) + 3:
                self.buf += self.s.recv(4096)
            end = self.buf.index(b"#", start)
            data = self.buf[start + 1:end]
            self.buf = self.buf[end + 3:]
            self.s.sendall(b"+")
            return data.decode(errors="replace")

    def send(self, data, want_reply=True):
        cs = sum(data.encode()) & 0xFF
        self.s.sendall(b"$" + data.encode() + b"#" + b"%02x" % cs)
        # Swallow the ack.
        while not self.buf:
            self.buf += self.s.recv(4096)
        if self.buf[:1] == b"+":
            self.buf = self.buf[1:]
        return self._recv_packet() if want_reply else None

    def interrupt(self):
        self.s.sendall(b"\x03")
        return self._recv_packet()


def load_symbols(elf):
    cmds = [
        ["nm", "-n", "-C", elf],
        ["docker", "run", "--rm", "-v", f"{elf}:/a.elf:ro", "devkitpro/devkitarm:latest",
         "bash", "-c", "$DEVKITARM/bin/arm-none-eabi-nm -n -C /a.elf"],
    ]
    for cmd in cmds:
        try:
            out = subprocess.run(cmd, capture_output=True, text=True, check=True).stdout
        except (OSError, subprocess.CalledProcessError):
            continue
        syms = []
        for line in out.splitlines():
            parts = line.split(None, 2)
            if len(parts) == 3 and parts[1] in "tTwW" and not parts[2].startswith("$"):
                syms.append((int(parts[0], 16), parts[2]))
        if syms:
            return syms
    sys.exit("cannot read symbols from " + elf)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("port", type=int)
    ap.add_argument("elf")
    ap.add_argument("--wait", type=float, default=0.0, help="seconds to run before sampling")
    ap.add_argument("--samples", type=int, default=400)
    ap.add_argument("--interval", type=float, default=0.05)
    ap.add_argument("--top", type=int, default=40)
    ap.add_argument("--pcs", help="also write every sampled PC (hex) to this file")
    a = ap.parse_args()

    syms = load_symbols(a.elf)
    addrs = [s[0] for s in syms]
    r = Rsp(a.port, timeout=60)
    r.send("?")
    r.send("c", want_reply=False)
    time.sleep(a.wait)
    pcs = []
    hits = collections.Counter()
    per_thread = collections.defaultdict(collections.Counter)
    for _ in range(a.samples):
        time.sleep(a.interval)
        stop = r.interrupt()
        thread = ""
        for field in stop[3:].split(";"):
            if field.startswith("thread:"):
                thread = field[7:]
        pc_hex = r.send("pf")
        try:
            pc = int.from_bytes(bytes.fromhex(pc_hex[:8]), "little")
        except ValueError:
            pc = 0
        pcs.append(pc)
        i = bisect.bisect_right(addrs, pc) - 1
        name = syms[i][1] if i >= 0 and pc < 0x10000000 else f"<{pc:08x}>"
        hits[name] += 1
        per_thread[thread][name] += 1
        r.send("c", want_reply=False)
    if a.pcs:
        with open(a.pcs, "w") as f:
            f.write("".join(f"{pc:08x}\n" for pc in pcs))
    total = sum(hits.values())
    print(f"{total} samples")
    for name, n in hits.most_common(a.top):
        print(f"{100.0 * n / total:6.1f}%  {n:5d}  {name}")
    for t, c in per_thread.items():
        print(f"-- thread {t or '?'}: {sum(c.values())} samples; top: " +
              ", ".join(f"{k} {v}" for k, v in c.most_common(6)))


if __name__ == "__main__":
    main()
