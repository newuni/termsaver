# termsaver

Terminal screensaver: endless random patterns with minimal CPU usage.

Pure C11, **zero dependencies** (POSIX + ANSI escapes). No ncurses, no
external libraries. Builds on macOS (clang) and Linux (gcc/clang).

## Install

Prebuilt binaries for `darwin-arm64`, `linux-amd64`, and `linux-arm64` are
available on the [Releases](https://github.com/newuni/termsaver/releases/latest) page.

```sh
# Pick your target: darwin-arm64, linux-amd64, or linux-arm64
TARGET=darwin-arm64

curl -fsSLO "https://github.com/newuni/termsaver/releases/latest/download/termsaver-$TARGET.tar.gz"
tar -xzf "termsaver-$TARGET.tar.gz"
mkdir -p "$HOME/.local/bin"
mv termsaver "$HOME/.local/bin/"
```

Optional checksum verification:

```sh
curl -fsSLO "https://github.com/newuni/termsaver/releases/latest/download/SHA256SUMS.txt"
grep "termsaver-$TARGET.tar.gz" SHA256SUMS.txt | shasum -a 256 -c -  # Linux: sha256sum -c -
```

Make sure `$HOME/.local/bin` is in your `PATH`.

## Build and run

```sh
git clone https://github.com/newuni/termsaver.git
cd termsaver
make
make test
./termsaver            # random mode
./termsaver -m pipes   # choose a mode
```

Press **`n`** to cycle to the next mode. Any other key or `Ctrl-C` exits
the program.

Install to PATH (optional):

```sh
make install PREFIX="$HOME/.local"
```

Make sure `$HOME/.local/bin` is in your `PATH`. To uninstall:

```sh
make uninstall PREFIX="$HOME/.local"
```

### macOS as a real "screensaver" (optional)

`termsaver` runs inside your terminal emulator; it is not a system `.saver`.
To launch it automatically when locking the screen, you can use
[Sleepwatcher](https://www.bernhard-baehr.de/) or a Shortcuts automation
that opens your terminal with `termsaver` in fullscreen.

## Modes

| Mode        | What it draws                                              |
|-------------|------------------------------------------------------------|
| `pipes`     | Glowing tubes that grow, cross over each other, and drain  |
| `matrix`    | Hexadecimal rain in two depths with fading trails          |
| `maze`      | A maze carved live, flooded with color, and then solved    |
| `life`      | Toroidal Game of Life with age, trails, and reseeding      |
| `starfield` | A trip past galaxies and nebulae, with jumps to warp speed |
| `fire`      | Doom fire with a thermal palette, wind, and embers         |
| `fireworks` | Rockets that burst into fading sparks with gravity         |
| `rain`      | Rain with depth layers and ripples on impact               |
| `boids`     | A flock steering by separation, alignment, and cohesion    |
| `torus`     | A rotating, shaded 3D torus                                |
| `ant`       | Langton's ants weaving colored trails                      |
| `slime`     | Slime mold weaving a living network of veins               |
| `fireflies` | Fireflies that slowly fall into sync, until startled       |
| `jellyfish` | Drifting jellyfish with a pulsing bell and loose tentacles |
| `random`    | Picks a random mode on startup (default)                   |
| `cycle`     | Rotates through all modes every 90 s                       |

## Options

```
-m, --mode   pipes | matrix | maze | life | starfield | fire |
             fireworks | rain | boids | torus | ant |
             slime | fireflies | jellyfish | random | cycle
-f, --fps    maximum frames per second, 1..60 (default: 12)
    --mono   grayscale instead of color
-h, --help   help
```

## Why it's so lightweight

- **CPU budget**: the program measures its own CPU time per frame and
  stretches the pause between frames to stay below **0.5% of one core**, in
  every mode and at any terminal size. On very large terminals the heaviest
  modes (`life`, `starfield`, `fire`, `torus`, `slime`) slow down instead of
  using more CPU.
- **Diff-based renderer**: double-buffered `(value, color)` cells; each
  frame writes only the cells that look different, and moves the cursor only
  when it is not already in place. On stable scenes, output bandwidth
  approaches zero.
- **Low, configurable FPS**: 12 fps at most by default; the process sleeps
  for the rest of each frame and wakes up at once when a key is pressed.
- **No dynamic allocation in the loop**: all state lives in static
  arrays; no per-frame `malloc` and no fragmentation.
- **Direct ANSI**: cursor positioning and 256 colors without ncurses —
  fewer copies, fewer calls, and a small standalone binary.

Measure it with:

```sh
make bench                       # CPU of every mode, fails above 0.5%
top -pid $(pgrep termsaver)      # macOS
top -p $(pgrep termsaver)        # Linux
```

## Requirements

- C11 compiler (`clang` on macOS via Xcode CLT, `gcc`/`clang` on Linux).
- UTF-8 terminal with xterm-256 color support (Terminal.app, iTerm2,
  kitty, alacritty, etc.).

## Structure

A single file, `termsaver.c`: buffers + diff renderer + 14 generators
(pipes, matrix, maze, life, starfield, fire, fireworks, rain, boids,
torus, ant, slime, fireflies, jellyfish). No header files, no complex build systems.
