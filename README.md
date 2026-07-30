# termsaver

Screensaver de terminal: figuras aleatorias infinitas con carga de CPU mínima.

C11 puro, **cero dependencias** (POSIX + ANSI escapes). Sin ncurses, sin
librerías externas. Compila en macOS (clang) y Linux (gcc/clang).

## Construir y ejecutar

```sh
git clone https://github.com/newuni/termsaver.git
cd termsaver
make
make test
./termsaver            # modo aleatorio
./termsaver -m pipes   # elegir modo
```

Pulsa **`n`** para pasar circularmente al siguiente modo. Cualquier otra tecla
o `Ctrl-C` cierra el programa.

Instalar en el PATH (opcional):

```sh
make install PREFIX="$HOME/.local"
```

Asegúrate de que `$HOME/.local/bin` esté incluido en `PATH`. Para eliminarlo:

```sh
make uninstall PREFIX="$HOME/.local"
```

### macOS como "screensaver" real (opcional)

`termsaver` vive dentro del emulador de terminal, no es un `.saver` del
sistema. Para que arranque automáticamente al bloquear la pantalla puedes
usar [Sleepwatcher](https://www.bernhard-baehr.de/) o una automatización
de Shortcuts que lance tu terminal con `termsaver` en pantalla completa.

## Modos

| Modo        | Qué dibuja                                              |
|-------------|----------------------------------------------------------|
| `pipes`     | Tuberías persistentes con curvas, cruces y color          |
| `matrix`    | Lluvia hexadecimal con velocidad y luminancia variables   |
| `maze`      | Un laberinto perfecto que se construye en pantalla        |
| `life`      | Game of Life toroidal con edad, estelas y reactivación    |
| `starfield` | Warp de estrellas con perspectiva y estelas radiales      |
| `fire`      | Fuego Doom con paleta térmica, viento y brasas            |
| `random`    | Elige un modo al azar al arrancar (por defecto)          |
| `cycle`     | Rota entre todos los modos cada 90 s                     |

## Opciones

```
-m, --mode   pipes | matrix | maze | life | starfield | fire | random | cycle
-f, --fps    frames por segundo, 1..60 (por defecto: 12)
    --mono   escala de grises en lugar de color
-h, --help   ayuda
```

## Por qué consume tan poco

- **Renderer por diferencias**: doble buffer de celdas `(valor, color)`;
  en cada frame solo se escriben en el tty las celdas que han cambiado.
  En escenas estables el ancho de banda de salida tiende a cero.
- **FPS bajos y configurables**: 12 fps por defecto; el proceso duerme el
  resto del frame con `nanosleep`. En modo quieto usa ~0 % de CPU.
- **Sin asignación dinámica en el bucle**: todo el estado son arrays
  estáticos; no hay `malloc` por frame ni fragmentación.
- **ANSI directo**: posicionamiento de cursor y colores de 256 sin
  ncurses — menos copias, menos llamadas y un binario autónomo pequeño.

Mídelo con:

```sh
top -pid $(pgrep termsaver)      # macOS
top -p $(pgrep termsaver)        # Linux
```

## Requisitos

- Compilador C11 (`clang` en macOS vía Xcode CLT, `gcc`/`clang` en Linux).
- Terminal UTF-8 con soporte de colores xterm-256 (Terminal.app, iTerm2,
  kitty, alacritty, etc.).

## Estructura

Un único fichero, `termsaver.c`: buffers + renderer diff + 6 generadores
(pipes, matrix, maze, life, starfield, fire). Sin ficheros de cabecera,
sin build systems complicados.
