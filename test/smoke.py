#!/usr/bin/env python3
"""Smoke test headless: ejecuta cada modo ~2s sobre un pty de 80x24 y
verifica que el proceso sigue vivo, emite salida ANSI y termina limpio."""
import fcntl
import os
import pty
import re
import select
import signal
import struct
import subprocess
import sys
import termios
import time

BIN = sys.argv[1] if len(sys.argv) > 1 else "./termsaver"
DRAWABLE = ["pipes", "matrix", "maze", "life", "starfield", "fire",
            "fireworks", "rain", "boids", "torus", "ant",
            "slime", "fireflies", "jellyfish"]
MODES = DRAWABLE + ["random", "cycle"]
ANSI_RE = re.compile(rb"\x1b\[[0-?]*[ -/]*[@-~]")
fail = 0


def read_ready(fd, data, timeout):
    """Drena una porción del PTY sin bloquear."""
    ready, _, _ = select.select([fd], [], [], timeout)
    if not ready:
        return True
    try:
        chunk = os.read(fd, 65536)
    except OSError:
        return False
    if not chunk:
        return False
    data.extend(chunk)
    return True


for mode in MODES:
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 80, 0, 0))
    p = subprocess.Popen([BIN, "-m", mode, "-f", "15"],
                         stdin=slave, stdout=slave,
                         stderr=subprocess.DEVNULL, close_fds=True)
    os.close(slave)
    data = bytearray()
    deadline = time.monotonic() + 2.0
    while time.monotonic() < deadline and p.poll() is None:
        if not read_ready(master, data, 0.1):
            break

    alive = p.poll() is None
    if alive:
        p.send_signal(signal.SIGTERM)

    # Seguir leyendo mientras termina evita llenar el PTY en modos con mucha
    # salida y comprueba que la restauración final del terminal llega completa.
    deadline = time.monotonic() + 3.0
    while p.poll() is None and time.monotonic() < deadline:
        if not read_ready(master, data, 0.1):
            break

    if p.poll() is None:
        p.kill()
    rc = p.wait()

    while read_ready(master, data, 0):
        pass
    os.close(master)

    esc = data.count(b"\x1b[")
    plain = ANSI_RE.sub(b"", bytes(data))
    visible = sum(ch not in b" \t\r\n" for ch in plain)
    restored = b"\x1b[?1049l" in data
    ok = alive and esc > 100 and visible > 0 and restored and rc == 0
    print(f"{'OK  ' if ok else 'FAIL'} modo={mode:10s} bytes={len(data):6d} "
          f"ESC={esc:5d} visible={visible:5d} restaurado={restored} "
          f"vivo={alive} rc={rc}")
    if not ok:
        fail = 1


# Comprueba el control interactivo: una pulsación por modo los recorre todos
# circularmente sin terminar el proceso; otra tecla sí lo cierra.
master, slave = pty.openpty()
fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 80, 0, 0))
p = subprocess.Popen([BIN, "-m", "pipes", "-f", "30"],
                     stdin=slave, stdout=slave,
                     stderr=subprocess.DEVNULL, close_fds=True)
os.close(slave)
data = bytearray()

deadline = time.monotonic() + 0.3
while time.monotonic() < deadline and p.poll() is None:
    if not read_ready(master, data, 0.05):
        break

initial_clears = data.count(b"\x1b[2J")
alive_after_next = p.poll() is None
for _ in DRAWABLE:
    if p.poll() is not None:
        alive_after_next = False
        break
    os.write(master, b"n")
    deadline = time.monotonic() + 0.2
    while time.monotonic() < deadline and p.poll() is None:
        if not read_ready(master, data, 0.05):
            break
    alive_after_next = alive_after_next and p.poll() is None

mode_changes = data.count(b"\x1b[2J") - initial_clears
if p.poll() is None:
    os.write(master, b"x")

deadline = time.monotonic() + 3.0
while p.poll() is None and time.monotonic() < deadline:
    if not read_ready(master, data, 0.1):
        break
if p.poll() is None:
    p.kill()
rc = p.wait()

while read_ready(master, data, 0):
    pass
os.close(master)

restored = b"\x1b[?1049l" in data
ok = alive_after_next and mode_changes == len(DRAWABLE) and restored and rc == 0
print(f"{'OK  ' if ok else 'FAIL'} control=n-circular cambios={mode_changes} "
      f"vivo={alive_after_next} restaurado={restored} rc={rc}")
if not ok:
    fail = 1

sys.exit(fail)
