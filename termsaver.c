/*
 * termsaver.c — screensaver de terminal con figuras aleatorias infinitas.
 *
 * C11 puro, cero dependencias (POSIX + ANSI escapes). Sin ncurses.
 *
 * Diseño orientado a carga mínima de CPU:
 *   - Doble buffer de celdas (valor+color) y renderer por DIFERENCIAS:
 *     solo se escriben en el tty las celdas que cambian entre frames.
 *   - fps bajos y configurables (12 por defecto); el proceso duerme el
 *     resto del frame con nanosleep.
 *   - Todo el estado en arrays estáticos: sin malloc por frame.
 *
 * Controles: n cambia al modo siguiente; cualquier otra tecla sale.
 */

#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define MAXW 512
#define MAXH 256

/* ------------------------------------------------------------------ */
/* RNG: xorshift64* (rápido, sin estado global de libc)                */
/* ------------------------------------------------------------------ */
static uint64_t rng_state = 0x9E3779B97F4A7C15ULL;

static inline uint64_t xr64(void)
{
    uint64_t x = rng_state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    rng_state = x;
    return x * 0x2545F4914F6CDD1DULL;
}
#define RND(n) ((uint32_t)(xr64() % (uint64_t)(n)))
static inline float rndf(void) /* [0,1) */
{
    return (float)(xr64() >> 40) / (float)(1u << 24);
}

/* ------------------------------------------------------------------ */
/* Buffers de pantalla                                                 */
/* ------------------------------------------------------------------ */
static const char ramp_chars[] = " .:-=+*#%@"; /* índice 0 = blank */
#define RAMP_MAX 9
#define PIPE_GLYPH_BASE 16
#define MAZE_GLYPH_BASE 32
#define STAR_GLYPH_BASE 48
#define MATRIX_GLYPH_BASE 64
#define LIFE_GLYPH_BASE 80
#define COLOR_STAR_DIM 6
#define COLOR_STAR_BRIGHT 7
#define COLOR_PIPE_BASE 8
#define COLOR_MATRIX_BASE 14
#define COLOR_LIFE_BASE 18
#define COLOR_FIRE_BASE 64

/* Máscaras de conexión: derecha=1, abajo=2, izquierda=4, arriba=8. */
static const char *const pipe_glyphs[16] = {
    "●", "╺", "╻", "┏", "╸", "━", "┓", "┳",
    "╹", "┗", "┃", "┣", "┛", "┻", "┫", "╋"
};
static const char *const maze_glyphs[16] = {
    "•", "╶", "╷", "┌", "╴", "─", "┐", "┬",
    "╵", "└", "│", "├", "┘", "┴", "┤", "┼"
};
static const char *const star_glyphs[6] = {
    "─", "│", "╲", "╱", "·", "✦"
};
static const char *const matrix_glyphs[16] = {
    "0", "1", "2", "3", "4", "5", "6", "7",
    "8", "9", "A", "B", "C", "D", "E", "F"
};
static const char *const life_glyphs[3] = { "•", "●", "✦" };
static const int pipe_colors[6] = { 196, 46, 226, 33, 201, 51 };
static const int matrix_colors[4] = { 22, 34, 46, 231 };
static const int life_colors[4] = { 24, 33, 51, 231 };

static int W = 80, H = 24;
static int mono = 0; /* 1 = escala de grises */

static uint8_t cur_v[MAXH][MAXW], cur_c[MAXH][MAXW];   /* frame actual  */
static uint8_t prev_v[MAXH][MAXW], prev_c[MAXH][MAXW]; /* frame pintado */

static void clear_current(void)
{
    memset(cur_v, 0, sizeof cur_v);
    memset(cur_c, 0, sizeof cur_c);
}

static const char *cell_glyph(uint8_t v)
{
    if (v >= PIPE_GLYPH_BASE && v < PIPE_GLYPH_BASE + 16)
        return pipe_glyphs[v - PIPE_GLYPH_BASE];
    if (v >= MAZE_GLYPH_BASE && v < MAZE_GLYPH_BASE + 16)
        return maze_glyphs[v - MAZE_GLYPH_BASE];
    if (v >= STAR_GLYPH_BASE && v < STAR_GLYPH_BASE + 6)
        return star_glyphs[v - STAR_GLYPH_BASE];
    if (v >= MATRIX_GLYPH_BASE && v < MATRIX_GLYPH_BASE + 16)
        return matrix_glyphs[v - MATRIX_GLYPH_BASE];
    if (v >= LIFE_GLYPH_BASE && v < LIFE_GLYPH_BASE + 3)
        return life_glyphs[v - LIFE_GLYPH_BASE];
    return "?";
}

static int cell_color(uint8_t v, uint8_t c)
{
    if (v == 0)
        return -1;
    int shade = v > RAMP_MAX ? RAMP_MAX : (int)v;
    if (mono) {
        int g = 233 + shade * 2; /* 235..251 dentro del ramp gris */
        return g > 255 ? 255 : g;
    }
    if (c == COLOR_STAR_DIM)
        return 110; /* azul grisáceo */
    if (c == COLOR_STAR_BRIGHT)
        return 231; /* blanco */
    if (c >= COLOR_PIPE_BASE && c < COLOR_PIPE_BASE + 6)
        return pipe_colors[c - COLOR_PIPE_BASE];
    if (c >= COLOR_MATRIX_BASE && c < COLOR_MATRIX_BASE + 4)
        return matrix_colors[c - COLOR_MATRIX_BASE];
    if (c >= COLOR_LIFE_BASE && c < COLOR_LIFE_BASE + 4)
        return life_colors[c - COLOR_LIFE_BASE];
    if (c >= COLOR_FIRE_BASE && c <= COLOR_FIRE_BASE + 36) {
        int heat_level = c - COLOR_FIRE_BASE;
        if (heat_level <= 3) return 52;
        if (heat_level <= 6) return 88;
        if (heat_level <= 10) return 124;
        if (heat_level <= 14) return 160;
        if (heat_level <= 18) return 196;
        if (heat_level <= 22) return 202;
        if (heat_level <= 26) return 208;
        if (heat_level <= 30) return 214;
        if (heat_level <= 33) return 220;
        if (heat_level <= 35) return 226;
        return 231;
    }
    /* cubo 6x6x6: c elige matiz (0=R,1=G,2=Y,3=B,4=M,5=C), v el nivel */
    int level = 1 + (shade - 1) * 4 / (RAMP_MAX - 1); /* 1..5 */
    return 16 + 36 * (c % 6) + level;
}

/* ------------------------------------------------------------------ */
/* Salida buffered                                                     */
/* ------------------------------------------------------------------ */
static char outbuf[1 << 20];
static size_t outlen;

static void out_raw(const char *s, size_t n)
{
    if (outlen + n >= sizeof outbuf) {
        fwrite(outbuf, 1, outlen, stdout);
        outlen = 0;
    }
    memcpy(outbuf + outlen, s, n);
    outlen += n;
}
static void out_str(const char *s) { out_raw(s, strlen(s)); }
static void out_fmt(const char *fmt, ...)
{
    char tmp[64];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n > 0)
        out_raw(tmp, (size_t)n);
}
static void out_flush(void)
{
    size_t off = 0;
    while (off < outlen) {
        ssize_t n = write(STDOUT_FILENO, outbuf + off, outlen - off);
        if (n > 0) {
            off += (size_t)n;
        } else if (n < 0 && (errno == EINTR)) {
            continue; /* interrumpido por señal: reintentar */
        } else {
            break; /* EAGAIN u otro error: soltar el resto, no bloquear */
        }
    }
    outlen = 0;
}

/* ------------------------------------------------------------------ */
/* Renderer por diferencias                                            */
/* ------------------------------------------------------------------ */
static int last_color = -2;

static void render(void)
{
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            if (x == W - 1 && y == H - 1)
                continue; /* esquina inferior: evita scroll por autowrap */
            uint8_t v = cur_v[y][x], c = cur_c[y][x];
            if (v == prev_v[y][x] && c == prev_c[y][x])
                continue;
            out_fmt("\033[%d;%dH", y + 1, x + 1);
            int col = cell_color(v, c);
            if (col != last_color) {
                if (col < 0)
                    out_str("\033[0m");
                else
                    out_fmt("\033[38;5;%dm", col);
                last_color = col;
            }
            if (v <= RAMP_MAX) {
                char ch = v ? ramp_chars[v] : ' ';
                out_raw(&ch, 1);
            } else {
                const char *glyph = cell_glyph(v);
                out_raw(glyph, strlen(glyph));
            }
        }
    }
    memcpy(prev_v, cur_v, sizeof cur_v);
    memcpy(prev_c, cur_c, sizeof cur_c);
    out_flush();
}

static void force_repaint(void)
{
    memset(prev_v, 0xFF, sizeof prev_v); /* valor imposible => repinta todo */
    memset(prev_c, 0xFF, sizeof prev_c);
    last_color = -2;
    out_str("\033[2J");
}

/* ------------------------------------------------------------------ */
/* Señales / terminal                                                  */
/* ------------------------------------------------------------------ */
static volatile sig_atomic_t stop_flag = 0;
static volatile sig_atomic_t resize_flag = 0;

static void on_stop(int sig)  { (void)sig; stop_flag = 1; }
static void on_winch(int sig) { (void)sig; resize_flag = 1; }
static void on_alrm(int sig)  { (void)sig; /* solo despierta del nanosleep */ }

static struct termios orig_tios;
static int raw_on = 0;

static void term_setup(void)
{
    out_str("\033[?1049h\033[?25l\033[2J"); /* alt screen, cursor off, clear */
    out_flush();
    if (isatty(STDIN_FILENO)) {
        if (tcgetattr(STDIN_FILENO, &orig_tios) == 0) {
            struct termios t = orig_tios;
            t.c_lflag &= (tcflag_t)~(ICANON | ECHO);
            t.c_cc[VMIN] = 0;
            t.c_cc[VTIME] = 0;
            if (tcsetattr(STDIN_FILENO, TCSANOW, &t) == 0)
                raw_on = 1;
        }
    }
}

static void term_restore(void)
{
    if (raw_on)
        tcsetattr(STDIN_FILENO, TCSANOW, &orig_tios);
    out_str("\033[0m\033[?25h\033[?1049l");
    out_flush();
}

static void get_size(void)
{
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col && ws.ws_row) {
        W = ws.ws_col;
        H = ws.ws_row;
    } else {
        const char *c = getenv("COLUMNS"), *l = getenv("LINES");
        W = c ? atoi(c) : 80;
        H = l ? atoi(l) : 24;
        if (W <= 0) W = 80;
        if (H <= 0) H = 24;
    }
    if (W > MAXW) W = MAXW;
    if (H > MAXH) H = MAXH;
    if (W < 8) W = 8;
    if (H < 4) H = 4;
}

/* ------------------------------------------------------------------ */
/* MODO: pipes                                                         */
/* ------------------------------------------------------------------ */
typedef struct { int x, y, dir, col, steps, max_steps; } Pipe;
#define NPIPES 12
static Pipe pipes[NPIPES];
static int npipes;
static int pipe_filled;

static const int DX[4] = { 1, 0, -1, 0 };
static const int DY[4] = { 0, 1, 0, -1 };

static void pipe_cell(int x, int y, int links, int color)
{
    int mask = 0;
    if (cur_v[y][x] >= PIPE_GLYPH_BASE &&
        cur_v[y][x] < PIPE_GLYPH_BASE + 16)
        mask = cur_v[y][x] - PIPE_GLYPH_BASE;
    if (cur_v[y][x] == 0)
        pipe_filled++;
    cur_v[y][x] = (uint8_t)(PIPE_GLYPH_BASE + (mask | links));
    cur_c[y][x] = (uint8_t)color;
}

static void pipe_spawn(Pipe *p)
{
    for (int tries = 0; tries < 12; tries++) {
        p->x = (int)RND(W);
        p->y = (int)RND(H);
        if (cur_v[p->y][p->x] == 0)
            break;
    }
    p->dir = (int)RND(4);
    p->col = COLOR_PIPE_BASE + (int)RND(6);
    p->steps = 0;
    p->max_steps = 40 + (int)RND(W + H + 80);
    pipe_cell(p->x, p->y, 0, p->col);
}

static void pipes_init(void)
{
    clear_current();
    pipe_filled = 0;
    npipes = W * H / 350;
    if (npipes < 5) npipes = 5;
    if (npipes > NPIPES) npipes = NPIPES;
    for (int i = 0; i < npipes; i++)
        pipe_spawn(&pipes[i]);
}

static void pipes_step(void)
{
    for (int i = 0; i < npipes; i++) {
        Pipe *p = &pipes[i];
        int nd = p->dir;
        int turn = (int)RND(100);
        if (turn < 10)
            nd = (p->dir + 1) % 4;
        else if (turn < 20)
            nd = (p->dir + 3) % 4;

        if (++p->steps > p->max_steps) {
            pipe_spawn(p);
            continue;
        }

        int nx = p->x + DX[nd], ny = p->y + DY[nd];
        if (nx < 0 || nx >= W || ny < 0 || ny >= H) {
            int d1 = (p->dir + (RND(2) ? 1 : 3)) % 4;
            int d2 = (p->dir + (d1 == (p->dir + 1) % 4 ? 3 : 1)) % 4;
            nx = p->x + DX[d1];
            ny = p->y + DY[d1];
            if (nx >= 0 && nx < W && ny >= 0 && ny < H) {
                nd = d1;
            } else {
                nx = p->x + DX[d2];
                ny = p->y + DY[d2];
                if (nx >= 0 && nx < W && ny >= 0 && ny < H)
                    nd = d2;
                else {
                    pipe_spawn(p);
                    continue;
                }
            }
        }

        pipe_cell(p->x, p->y, 1 << nd, p->col);
        pipe_cell(nx, ny, 1 << ((nd + 2) % 4), p->col);
        p->x = nx;
        p->y = ny;
        p->dir = nd;
    }

    /* Cuando el lienzo está lleno comienza una composición nueva. */
    if (pipe_filled > W * H * 2 / 3)
        pipes_init();
}

/* ------------------------------------------------------------------ */
/* MODO: matrix                                                        */
/* ------------------------------------------------------------------ */
typedef struct { int head_fp, speed_fp, len, delay; } Drop;
static Drop drops[MAXW];
static uint8_t matrix_symbol[MAXH][MAXW];

static int matrix_row(int fixed)
{
    if (fixed >= 0)
        return fixed / 256;
    return -((-fixed + 255) / 256);
}

static void drop_reset(Drop *d, int initial)
{
    d->len = 7 + (int)RND(19);
    d->speed_fp = 45 + (int)RND(120); /* 0,18..0,64 filas/frame */
    if (initial) {
        d->head_fp = ((int)RND(H * 3) - H * 2) * 256;
        d->delay = (int)RND(12);
    } else {
        d->head_fp = -(d->len + (int)RND(H)) * 256;
        d->delay = (int)RND(H * 3);
    }
}

static void matrix_init(void)
{
    memset(matrix_symbol, 0, sizeof matrix_symbol);
    for (int x = 0; x < W; x++)
        drop_reset(&drops[x], 1);
}

static void matrix_step(void)
{
    for (int x = 0; x < W; x++) {
        Drop *d = &drops[x];
        if (d->delay > 0) {
            d->delay--;
            continue;
        }

        int old_head = matrix_row(d->head_fp);
        d->head_fp += d->speed_fp;
        int head = matrix_row(d->head_fp);
        for (int y = old_head + 1; y <= head; y++) {
            if (y >= 0 && y < H)
                matrix_symbol[y][x] = (uint8_t)(1 + RND(16));
        }

        for (int k = 0; k < d->len; k++) {
            int yy = head - k;
            if (yy < 0 || yy >= H)
                continue;
            if (matrix_symbol[yy][x] == 0 || (k > 0 && RND(1000) < 3))
                matrix_symbol[yy][x] = (uint8_t)(1 + RND(16));

            cur_v[yy][x] = (uint8_t)(MATRIX_GLYPH_BASE +
                                      matrix_symbol[yy][x] - 1);
            if (k == 0)
                cur_c[yy][x] = COLOR_MATRIX_BASE + 3; /* cabeza blanca */
            else if (k <= 2)
                cur_c[yy][x] = COLOR_MATRIX_BASE + 2;
            else if (k * 3 < d->len * 2)
                cur_c[yy][x] = COLOR_MATRIX_BASE + 1;
            else
                cur_c[yy][x] = COLOR_MATRIX_BASE;
        }

        if (head - d->len > H)
            drop_reset(d, 0);
    }
}

/* ------------------------------------------------------------------ */
/* MODO: maze — backtracker aleatorio, dibujado mientras se construye */
/* ------------------------------------------------------------------ */
#define MAZE_COLS_MAX (MAXW / 2)
#define MAZE_ROWS_MAX (MAXH / 2)
#define MAZE_CELLS_MAX (MAZE_COLS_MAX * MAZE_ROWS_MAX)

static uint8_t maze_seen[MAZE_ROWS_MAX][MAZE_COLS_MAX];
static uint16_t maze_stack_x[MAZE_CELLS_MAX];
static uint16_t maze_stack_y[MAZE_CELLS_MAX];
static int maze_cols, maze_rows, maze_top, maze_hue, maze_carved;
static int maze_done;
static struct timespec maze_done_at;

static void maze_cell(int x, int y, int links, int color)
{
    int mask = 0;
    if (cur_v[y][x] >= MAZE_GLYPH_BASE &&
        cur_v[y][x] < MAZE_GLYPH_BASE + 16)
        mask = cur_v[y][x] - MAZE_GLYPH_BASE;
    cur_v[y][x] = (uint8_t)(MAZE_GLYPH_BASE + (mask | links));
    cur_c[y][x] = (uint8_t)color;
}

static void maze_init(void)
{
    clear_current();
    memset(maze_seen, 0, sizeof maze_seen);
    maze_cols = (W - 1) / 2;
    maze_rows = (H - 1) / 2;
    int sx = (int)RND(maze_cols);
    int sy = (int)RND(maze_rows);
    maze_seen[sy][sx] = 1;
    maze_stack_x[0] = (uint16_t)sx;
    maze_stack_y[0] = (uint16_t)sy;
    maze_top = 0;
    maze_hue = (int)RND(6);
    maze_carved = 0;
    maze_done = 0;
    maze_cell(1 + sx * 2, 1 + sy * 2, 0, maze_hue);
}

static void maze_step(void)
{
    if (maze_top < 0) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (!maze_done) {
            maze_done = 1;
            maze_done_at = now;
        } else if (now.tv_sec - maze_done_at.tv_sec >= 3) {
            maze_init();
        }
        return;
    }

    int work = W * H / 240;
    if (work < 4) work = 4;
    if (work > 96) work = 96;

    for (int step = 0; step < work && maze_top >= 0; step++) {
        int cx = maze_stack_x[maze_top];
        int cy = maze_stack_y[maze_top];
        int choices[4];
        int nchoices = 0;

        for (int d = 0; d < 4; d++) {
            int nx = cx + DX[d], ny = cy + DY[d];
            if (nx >= 0 && nx < maze_cols && ny >= 0 && ny < maze_rows &&
                !maze_seen[ny][nx])
                choices[nchoices++] = d;
        }

        if (nchoices == 0) {
            maze_top--;
            continue;
        }

        int d = choices[RND(nchoices)];
        int nx = cx + DX[d], ny = cy + DY[d];
        int opposite = (d + 2) % 4;
        int x1 = 1 + cx * 2, y1 = 1 + cy * 2;
        int x2 = 1 + nx * 2, y2 = 1 + ny * 2;
        int span = maze_cols * maze_rows / 6;
        if (span < 1) span = 1;
        int color = (maze_hue + maze_carved / span) % 6;

        maze_cell(x1, y1, 1 << d, color);
        maze_cell((x1 + x2) / 2, (y1 + y2) / 2,
                  (1 << d) | (1 << opposite), color);
        maze_cell(x2, y2, 1 << opposite, color);

        maze_seen[ny][nx] = 1;
        maze_stack_x[++maze_top] = (uint16_t)nx;
        maze_stack_y[maze_top] = (uint16_t)ny;
        maze_carved++;
    }
}

/* ------------------------------------------------------------------ */
/* MODO: life (Game of Life toroidal)                                  */
/* ------------------------------------------------------------------ */
static uint8_t life_a[MAXH][MAXW], life_b[MAXH][MAXW];
static uint8_t life_age_a[MAXH][MAXW], life_age_b[MAXH][MAXW];
static uint8_t life_glow[MAXH][MAXW];
static unsigned long life_gen;
static int life_quiet, life_cooldown;

static void life_add_glider(int ox, int oy, int rotation)
{
    static const int points[5][2] = {
        { 1, 0 }, { 2, 1 }, { 0, 2 }, { 1, 2 }, { 2, 2 }
    };
    for (int i = 0; i < 5; i++) {
        int dx = points[i][0], dy = points[i][1];
        for (int r = 0; r < rotation; r++) {
            int tmp = dx;
            dx = -dy;
            dy = tmp;
        }
        int x = (ox + dx + W) % W;
        int y = (oy + dy + H) % H;
        life_a[y][x] = 1;
    }
}

static void life_seed(void)
{
    memset(life_a, 0, sizeof life_a);
    memset(life_age_a, 0, sizeof life_age_a);
    memset(life_glow, 0, sizeof life_glow);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            life_a[y][x] = (RND(100) < 12) ? 1 : 0;

    int gliders = W * H / 700;
    if (gliders < 3) gliders = 3;
    if (gliders > 12) gliders = 12;
    for (int i = 0; i < gliders; i++)
        life_add_glider((int)RND(W), (int)RND(H), (int)RND(4));
}

static void life_perturb(void)
{
    int gliders = 3 + W * H / 1200;
    if (gliders > 10) gliders = 10;
    for (int i = 0; i < gliders; i++)
        life_add_glider((int)RND(W), (int)RND(H), (int)RND(4));

    /* Pequeñas sopas locales reactivan zonas vacías sin borrar las colonias
     * que aún siguen evolucionando. */
    int bursts = 2 + W * H / 1400;
    if (bursts > 8) bursts = 8;
    for (int i = 0; i < bursts; i++) {
        int cx = (int)RND(W), cy = (int)RND(H);
        for (int dy = -3; dy <= 3; dy++) {
            for (int dx = -5; dx <= 5; dx++) {
                if (RND(100) < 28) {
                    int x = (cx + dx + W) % W;
                    int y = (cy + dy + H) % H;
                    life_a[y][x] = 1;
                }
            }
        }
    }
}

static void life_init(void)
{
    life_gen = 0;
    life_quiet = 0;
    life_cooldown = 0;
    life_seed();
}

static void life_step(void)
{
    unsigned long pop = 0;
    int changed = 0;
    for (int y = 0; y < H; y++) {
        int ym = (y - 1 + H) % H, yp = (y + 1) % H;
        for (int x = 0; x < W; x++) {
            int xm = (x - 1 + W) % W, xp = (x + 1) % W;
            int n = life_a[ym][xm] + life_a[ym][x] + life_a[ym][xp]
                  + life_a[y][xm]                 + life_a[y][xp]
                  + life_a[yp][xm] + life_a[yp][x] + life_a[yp][xp];
            int alive = life_a[y][x];
            int nb = (n == 3 || (alive && n == 2)) ? 1 : 0;
            life_b[y][x] = (uint8_t)nb;
            changed += nb != alive;

            if (nb) {
                pop++;
                int age = alive ? life_age_a[y][x] + 1 : 1;
                if (age > 255) age = 255;
                life_age_b[y][x] = (uint8_t)age;
                life_glow[y][x] = 0;
                if (!alive) {
                    cur_v[y][x] = LIFE_GLYPH_BASE + 2;
                    cur_c[y][x] = COLOR_LIFE_BASE + 3;
                } else if (age < 5) {
                    cur_v[y][x] = LIFE_GLYPH_BASE + 1;
                    cur_c[y][x] = COLOR_LIFE_BASE + 2;
                } else {
                    cur_v[y][x] = LIFE_GLYPH_BASE;
                    cur_c[y][x] = (uint8_t)(COLOR_LIFE_BASE +
                                             (age > 24 ? 0 : 1));
                }
            } else {
                life_age_b[y][x] = 0;
                if (alive)
                    life_glow[y][x] = 6;
                else if (life_glow[y][x] > 0)
                    life_glow[y][x]--;
                if (life_glow[y][x] > 0) {
                    cur_v[y][x] = (uint8_t)(1 + life_glow[y][x] / 2);
                    cur_c[y][x] = COLOR_LIFE_BASE;
                }
            }
        }
    }
    memcpy(life_a, life_b, sizeof life_a);
    memcpy(life_age_a, life_age_b, sizeof life_age_a);
    life_gen++;
    if (life_cooldown > 0)
        life_cooldown--;

    int quiet_threshold = W * H / 500;
    if (quiet_threshold < 2) quiet_threshold = 2;
    if (changed <= quiet_threshold)
        life_quiet++;
    else
        life_quiet = 0;

    int population_target = W * H / 24;
    int population_critical = W * H / 80;
    if (population_target < 2) population_target = 2;
    if (population_critical < 1) population_critical = 1;
    if (pop < (unsigned long)population_critical ||
        (life_cooldown == 0 &&
         (pop < (unsigned long)population_target || life_quiet > 24))) {
        life_perturb();
        life_quiet = 0;
        life_cooldown = 36;
    }
    if (life_gen % 900 == 0)
        life_init();
}

/* ------------------------------------------------------------------ */
/* MODO: starfield                                                     */
/* ------------------------------------------------------------------ */
typedef struct { float x, y, z, speed; } Star;
#define NSTARS 320
static Star stars[NSTARS];

static void star_spawn(Star *s, int initial)
{
    do {
        s->x = rndf() * 2.0f - 1.0f;
        s->y = rndf() * 2.0f - 1.0f;
    } while (s->x * s->x + s->y * s->y < 0.01f);
    s->z = initial ? 0.12f + rndf() * 0.88f : 1.0f;
    s->speed = 0.008f + rndf() * 0.012f;
}

static int star_project(const Star *s, float z, int *x, int *y)
{
    *x = (int)(s->x / z * (float)W * 0.34f + (float)W * 0.5f);
    *y = (int)(s->y / z * (float)H * 0.42f + (float)H * 0.5f);
    return *x >= 0 && *x < W && *y >= 0 && *y < H;
}

static void star_plot(int x, int y, int glyph, int color)
{
    if (glyph >= cur_v[y][x]) {
        cur_v[y][x] = (uint8_t)glyph;
        cur_c[y][x] = (uint8_t)color;
    }
}

static void starfield_init(void)
{
    for (int i = 0; i < NSTARS; i++)
        star_spawn(&stars[i], 1);
}

static void starfield_step(void)
{
    for (int i = 0; i < NSTARS; i++) {
        Star *s = &stars[i];
        s->z -= s->speed;
        if (s->z <= 0.04f) {
            star_spawn(s, 0);
            continue;
        }

        int hx, hy;
        if (!star_project(s, s->z, &hx, &hy)) {
            star_spawn(s, 0);
            continue;
        }

        float tail_z = s->z + s->speed * 4.0f;
        if (tail_z > 1.2f) tail_z = 1.2f;
        int tx, ty;
        if (!star_project(s, tail_z, &tx, &ty)) {
            tx = hx;
            ty = hy;
        }

        int dx = hx - tx, dy = hy - ty;
        int steps = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
        int start = steps > 7 ? steps - 7 : 0;
        if (steps <= 1 || s->z > 0.62f) {
            int head = s->z < 0.45f ? STAR_GLYPH_BASE + 5 : STAR_GLYPH_BASE + 4;
            int head_color = s->z < 0.28f ? COLOR_STAR_BRIGHT : COLOR_STAR_DIM;
            star_plot(hx, hy, head, head_color);
            continue;
        }

        int adx = abs(dx), ady = abs(dy);
        int trail;
        if (adx >= ady * 2)
            trail = STAR_GLYPH_BASE;
        else if (ady >= adx * 2)
            trail = STAR_GLYPH_BASE + 1;
        else if ((dx >= 0) == (dy >= 0))
            trail = STAR_GLYPH_BASE + 2;
        else
            trail = STAR_GLYPH_BASE + 3;
        int trail_color = s->z < 0.18f ? COLOR_STAR_BRIGHT : COLOR_STAR_DIM;
        for (int j = start; j < steps; j++) {
            int x = tx + dx * j / steps;
            int y = ty + dy * j / steps;
            star_plot(x, y, trail, trail_color);
        }
        int head = s->z < 0.45f ? STAR_GLYPH_BASE + 5 : STAR_GLYPH_BASE + 4;
        int head_color = s->z < 0.28f ? COLOR_STAR_BRIGHT : COLOR_STAR_DIM;
        star_plot(hx, hy, head, head_color);
    }
}

/* ------------------------------------------------------------------ */
/* MODO: fire                                                          */
/* ------------------------------------------------------------------ */
static uint8_t heat_a[MAXH][MAXW], heat_b[MAXH][MAXW]; /* 0..36 */
static unsigned long fire_frame;
static int fire_wind;

static void fire_init(void)
{
    memset(heat_a, 0, sizeof heat_a);
    memset(heat_b, 0, sizeof heat_b);
    fire_frame = 0;
    fire_wind = 0;
}

static void fire_step(void)
{
    memset(heat_b, 0, sizeof heat_b);
    fire_frame++;
    if (fire_frame % 40 == 1)
        fire_wind = (int)RND(3) - 1;

    /* Línea de combustible: casi continua, pero con huecos que hacen latir
     * la base y evitan una franja blanca uniforme. */
    for (int x = 0; x < W; x++) {
        int fuel = RND(100) < 74 ? 28 + (int)RND(9)
                                 : (int)RND(14);
        heat_b[H - 1][x] = (uint8_t)fuel;
    }

    /* Propagación Doom: cada celda toma una muestra turbulenta de la fila
     * inferior, deriva con el viento y pierde energía al ascender. */
    int y0 = H / 6;
    for (int y = y0; y < H - 1; y++) {
        for (int x = 0; x < W; x++) {
            int src = (x - fire_wind + (int)RND(5) - 2 + W) % W;
            int value = (int)heat_a[y + 1][src] - (int)RND(4);
            if (RND(100) < 5)
                value -= (int)RND(6);
            heat_b[y][x] = value > 0 ? (uint8_t)value : 0;
        }
    }

    /* Brasas ocasionales: nacen por encima de la llama y se propagan hacia
     * arriba en los fotogramas siguientes. */
    int spark_span = H - y0 - 2;
    int sparks = W / 40;
    if (sparks < 1) sparks = 1;
    if (spark_span > 0) {
        for (int i = 0; i < sparks; i++) {
            if (RND(100) < 24) {
                int x = (int)RND(W);
                int y = y0 + (int)RND(spark_span);
                heat_b[y][x] = (uint8_t)(14 + RND(15));
            }
        }
    }

    memcpy(heat_a, heat_b, sizeof heat_a);
    for (int y = y0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            int h = heat_a[y][x];
            if (h <= 0)
                continue;
            int v = 1 + h * (RAMP_MAX - 1) / 36;
            if (v > RAMP_MAX) v = RAMP_MAX;
            cur_v[y][x] = (uint8_t)v;
            cur_c[y][x] = (uint8_t)(COLOR_FIRE_BASE + h);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Orquestación de modos                                               */
/* ------------------------------------------------------------------ */
enum { M_PIPES, M_MATRIX, M_MAZE, M_LIFE, M_STARFIELD, M_FIRE,
       M_RANDOM, M_CYCLE, M_INVALID };

static const char *mode_names[] = {
    "pipes", "matrix", "maze", "life", "starfield", "fire",
    "random", "cycle"
};

static int mode = M_RANDOM;

static void mode_init(int m)
{
    switch (m) {
    case M_PIPES:     pipes_init();     break;
    case M_MATRIX:    matrix_init();    break;
    case M_MAZE:      maze_init();      break;
    case M_LIFE:      life_init();      break;
    case M_STARFIELD: starfield_init(); break;
    case M_FIRE:      fire_init();      break;
    default: break;
    }
}

static void mode_step(int m)
{
    switch (m) {
    case M_PIPES:     pipes_step();     break;
    case M_MATRIX:    matrix_step();    break;
    case M_MAZE:      maze_step();      break;
    case M_LIFE:      life_step();      break;
    case M_STARFIELD: starfield_step(); break;
    case M_FIRE:      fire_step();      break;
    default: break;
    }
}

/* ------------------------------------------------------------------ */
static void usage(const char *argv0)
{
    printf("termsaver — screensaver de terminal (figuras aleatorias infinitas)\n"
           "\n"
           "Uso: %s [-m MODO] [-f FPS] [--mono] [-h]\n"
           "\n"
           "  -m, --mode   pipes | matrix | maze | life | starfield | fire |\n"
           "               random | cycle   (por defecto: random; cycle rota cada 90s)\n"
           "  -f, --fps    frames por segundo, 1..60 (por defecto: 12)\n"
           "      --mono   escala de grises en lugar de color\n"
           "  -h, --help   esta ayuda\n"
           "\n"
           "Controles: n = siguiente modo; cualquier otra tecla = salir.\n"
           "También puedes salir con Ctrl-C.\n",
           argv0);
}

int main(int argc, char **argv)
{
    int fps = 12;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            usage(argv[0]);
            return 0;
        } else if (!strcmp(a, "--mono")) {
            mono = 1;
        } else if ((!strcmp(a, "-m") || !strcmp(a, "--mode")) && i + 1 < argc) {
            const char *v = argv[++i];
            mode = M_INVALID;
            for (int m = 0; m < M_INVALID; m++)
                if (!strcmp(v, mode_names[m]))
                    mode = m;
            if (mode == M_INVALID) {
                fprintf(stderr, "modo desconocido: %s\n", v);
                usage(argv[0]);
                return 2;
            }
        } else if ((!strcmp(a, "-f") || !strcmp(a, "--fps")) && i + 1 < argc) {
            fps = atoi(argv[++i]);
            if (fps < 1) fps = 1;
            if (fps > 60) fps = 60;
        } else {
            fprintf(stderr, "argumento no reconocido: %s\n", a);
            usage(argv[0]);
            return 2;
        }
    }

    rng_state ^= (uint64_t)time(NULL) ^ ((uint64_t)getpid() << 32);

    get_size();
    if (mode == M_RANDOM)
        mode = (int)RND(6);

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_stop;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sa.sa_handler = on_winch;
    sigaction(SIGWINCH, &sa, NULL);
    sa.sa_handler = on_alrm;
    sigaction(SIGALRM, &sa, NULL);

    term_setup();
    force_repaint();

    int cycling = (mode == M_CYCLE);
    int active = cycling ? (int)RND(6) : mode;
    mode_init(active);
    struct timespec t_mode;
    clock_gettime(CLOCK_MONOTONIC, &t_mode);

    const long frame_ns = 1000000000L / fps;

    /* alarm de un solo disparo: si stdin no es un tty (pipes/redirect),
     * las señales de terminación se atienden como muy tarde en 1 s. */
    alarm(1);

    while (!stop_flag) {
        struct timespec t0;
        clock_gettime(CLOCK_MONOTONIC, &t0);

        if (resize_flag) {
            resize_flag = 0;
            get_size();
            force_repaint();
            mode_init(active);
        }

        if (cycling) {
            struct timespec now;
            clock_gettime(CLOCK_MONOTONIC, &now);
            if (now.tv_sec - t_mode.tv_sec >= 90) {
                t_mode = now;
                active = (active + 1) % 6;
                force_repaint();
                mode_init(active);
            }
        }

        /* pipes y maze construyen sobre un lienzo persistente; el resto
         * genera un frame completo desde cero. */
        if (active != M_PIPES && active != M_MAZE)
            clear_current();
        mode_step(active);
        render();

        /* n avanza circularmente; cualquier otra tecla sale */
        if (raw_on) {
            char ch;
            int mode_changed = 0;
            while (read(STDIN_FILENO, &ch, 1) > 0) {
                if (ch == 'n') {
                    active = (active + 1) % 6;
                    mode_changed = 1;
                } else {
                    stop_flag = 1;
                }
            }
            if (mode_changed && !stop_flag) {
                force_repaint();
                mode_init(active);
                if (cycling)
                    clock_gettime(CLOCK_MONOTONIC, &t_mode);
            }
        }

        if (stop_flag)
            break;

        /* Duerme el resto del frame; se despierta antes ante SIGWINCH
         * (resize) o cualquier otra señal. */
        struct timespec t1;
        clock_gettime(CLOCK_MONOTONIC, &t1);
        long elapsed = (t1.tv_sec - t0.tv_sec) * 1000000000L + (t1.tv_nsec - t0.tv_nsec);
        long remain = frame_ns - elapsed;
        if (remain > 0) {
            struct timespec ts = { remain / 1000000000L, remain % 1000000000L };
            nanosleep(&ts, NULL);
        }
    }

    term_restore();
    return 0;
}
