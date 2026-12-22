#!/usr/bin/env python3
"""Mide la CPU (usuario + sistema) y la salida de cada modo sobre un pty.

Uso: bench.py [BINARIO] [ANCHOxALTO] [SEGUNDOS] [LÍMITE_%]
Los modos corren a la vez; sale con 1 si alguno supera el límite."""
import fcntl
import os
import pty
import select
import signal
import struct
import sys
import termios
import time

BIN = sys.argv[1] if len(sys.argv) > 1 else "./termsaver"
COLS, ROWS = map(int, (sys.argv[2] if len(sys.argv) > 2 else "200x60").split("x"))
SECONDS = float(sys.argv[3]) if len(sys.argv) > 3 else 15.0
LIMIT = float(sys.argv[4]) if len(sys.argv) > 4 else 0.5
MODES = ["pipes", "matrix", "maze", "life", "starfield", "fire",
         "fireworks", "rain", "boids", "torus", "ant",
         "slime", "fireflies", "jellyfish"]

runs = {}
for mode in MODES:
    pid, fd = pty.fork()
    if pid == 0:
        # Espera a que el padre fije el tamaño antes de arrancar.
        time.sleep(0.3)
        os.execv(BIN, [BIN, "-m", mode])
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", ROWS, COLS, 0, 0))
    runs[fd] = [mode, pid, 0]

deadline = time.monotonic() + 0.3 + SECONDS
stopping = False
while runs:
    if not stopping and time.monotonic() >= deadline:
        stopping = True
        results = []
        for mode, pid, _ in runs.values():
            os.kill(pid, signal.SIGTERM)
    ready, _, _ = select.select(list(runs), [], [], 0.05)
    for fd in ready:
        try:
            chunk = os.read(fd, 1 << 16)
        except OSError:
            chunk = b""
        if chunk:
            runs[fd][2] += len(chunk)
            continue
        mode, pid, size = runs.pop(fd)
        os.close(fd)
        _, _, usage = os.wait4(pid, 0)
        if not stopping:
            sys.exit(f"{mode} terminó antes de tiempo")
        results.append((mode, usage.ru_utime, usage.ru_stime, size))

fail = 0
for mode, user, system, size in sorted(results, key=lambda r: MODES.index(r[0])):
    cpu = (user + system) / SECONDS * 100
    ok = cpu < LIMIT
    fail |= not ok
    print(f"{'OK  ' if ok else 'FAIL'} modo={mode:10s} cpu={cpu:5.2f}% "
          f"(usuario {user / SECONDS * 100:.2f} sistema {system / SECONDS * 100:.2f}) "
          f"{size / SECONDS / 1024:7.1f} KB/s")
sys.exit(fail)
