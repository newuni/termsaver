/*
 * termsaver.c — screensaver de terminal con figuras aleatorias infinitas.
 *
 * C11 puro, cero dependencias (POSIX + ANSI escapes). Sin ncurses.
 *
 * Diseño orientado a carga mínima de CPU:
 *   - Doble buffer de celdas (valor+color) y renderer por DIFERENCIAS:
 *     solo se escriben en el tty las celdas que cambian entre frames.
 *   - fps bajos y configurables (12 por defecto); el proceso duerme el
 *     resto del frame.
 *   - Un regulador mide la CPU de cada frame y alarga la pausa si hace
 *     falta, para no pasar nunca de CPU_BUDGET.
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
#include <sys/select.h>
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
#define STAR_GLYPH_BASE 48
#define MATRIX_GLYPH_BASE 64
#define LIFE_GLYPH_BASE 80
#define FIREWORKS_GLYPH_BASE 96
#define RAIN_GLYPH_BASE 112
#define BOIDS_GLYPH_BASE 128
#define TORUS_GLYPH_BASE 144
#define ANT_GLYPH_BASE 160
#define SLIME_GLYPH_BASE 176
#define FIREFLY_GLYPH_BASE 192
#define JELLY_GLYPH_BASE 208
#define TUBE_GLYPH_BASE SLIME_GLYPH_BASE /* misma textura: ".:coO8@" */
#define COLOR_LIFE_BASE 0
#define COLOR_FIRE_BASE 4
/* A partir de aquí el índice de color apunta directamente a ext_palette. */
#define COLOR_EXT_BASE 41
#define COLOR_SPARK_BASE COLOR_EXT_BASE           /* 6 familias x 4 tonos */
#define COLOR_ROCKET_BASE (COLOR_SPARK_BASE + 24) /* cabeza + 2 de estela */
#define COLOR_RAIN_BASE (COLOR_ROCKET_BASE + 3)   /* 4 de gota + 4 de onda */
#define COLOR_BOIDS_BASE (COLOR_RAIN_BASE + 8)    /* 3 cabezas + 3 estelas */
#define COLOR_TORUS_BASE (COLOR_BOIDS_BASE + 6)   /* rampa de 12 */
#define COLOR_ANT_BASE (COLOR_TORUS_BASE + 12)    /* 4 rastros + 4 cabezas */
#define COLOR_SLIME_BASE (COLOR_ANT_BASE + 8)     /* rampa de 7 */
#define COLOR_FIREFLY_BASE (COLOR_SLIME_BASE + 7) /* de destello a apagada */
#define COLOR_GRASS_BASE (COLOR_FIREFLY_BASE + 6) /* 4 según la luz */
#define COLOR_JELLY_BASE (COLOR_GRASS_BASE + 4)   /* 5 familias x 3 tonos */
#define COLOR_PLANKTON_BASE (COLOR_JELLY_BASE + 15)
#define PIPE_FAMILIES 5
#define PIPE_TONES 6
#define COLOR_PIPE_BASE (COLOR_PLANKTON_BASE + 2)
#define COLOR_PIPE_LIGHT (COLOR_PIPE_BASE + PIPE_FAMILIES * PIPE_TONES)
#define COLOR_PIPE_BACK (COLOR_PIPE_LIGHT + 1) /* 2 tonos */
#define MATRIX_TONES 8
#define COLOR_MATRIX_BASE (COLOR_PIPE_BACK + 2)
#define MAZE_TONES 16 /* rueda de color; cada laberinto usa un arco */
#define MAZE_SPAN 6
#define MAZE_WAKES 4
#define COLOR_MAZE_BASE (COLOR_MATRIX_BASE + MATRIX_TONES)
#define COLOR_MAZE_WAKE (COLOR_MAZE_BASE + MAZE_TONES) /* de luz a reposo */
#define COLOR_MAZE_REST (COLOR_MAZE_WAKE + MAZE_WAKES)
#define COLOR_MAZE_DARK (COLOR_MAZE_REST + 1)
#define STAR_DUST 6
#define STAR_TONES 6
#define COLOR_STAR_BASE (COLOR_MAZE_DARK + 1) /* 4 tintes x 6 tonos */
#define COLOR_EXT_END (COLOR_STAR_BASE + 4 * STAR_TONES)

/* Borde de los tubos: arriba, abajo y a los lados. */
static const char *const pipe_glyphs[3] = { ".", "'", ":" };
/* Polvo según densidad (0..5), estela (6..9) y estrella por cercanía. */
static const char *const star_glyphs[14] = {
    ".", ":", "+", "o", "O", "@", "-", "|", "\\", "/", "*", "*", "+", "."
};
static const char *const matrix_glyphs[16] = {
    "0", "1", "2", "3", "4", "5", "6", "7",
    "8", "9", "A", "B", "C", "D", "E", "F"
};
static const char *const life_glyphs[3] = { "•", "●", "✦" };
/* Chispas por edad (0..3), cabeza del cohete (4..6) y estela (7..8). */
static const char *const fireworks_glyphs[9] = {
    "*", "+", "·", ".", "|", "/", "\\", ":", "."
};
static const char *const rain_glyphs[8] = {
    ".", "┆", "│", "·", "o", "(", ")", "~"
};
static const char *const boids_glyphs[9] = {
    "▸", "◂", "▾", "▴", "↗", "↘", "↙", "↖", "·"
};
static const char *const torus_glyphs[12] = {
    ".", ",", "-", "~", ":", ";", "=", "!", "*", "#", "$", "@"
};
static const char *const ant_glyphs[5] = { "▪", "▲", "▶", "▼", "◀" };
static const char *const slime_glyphs[7] = { ".", ":", "c", "o", "O", "8", "@" };
/* Destello y rescoldo (0..3); puntas (4..6) y tallo (7) de la hierba. */
static const char *const firefly_glyphs[8] = {
    "✦", "*", "+", "·", "/", "\\", "|", "|"
};
static const char *const jelly_glyphs[9] = {
    "|", "(", ")", "/", "\\", "-", "v", "w", "·"
};
static const int life_colors[4] = { 24, 33, 51, 231 };
/* { color xterm-256, gris de --mono } */
static const uint8_t ext_palette[COLOR_EXT_END - COLOR_EXT_BASE][2] = {
    /* chispas: rojo, oro, verde, cian, azul, magenta */
    {231, 255}, {203, 249}, {196, 242}, { 88, 236},
    {231, 255}, {227, 249}, {214, 242}, {130, 236},
    {231, 255}, {120, 249}, { 46, 242}, { 22, 236},
    {231, 255}, {123, 249}, { 51, 242}, { 24, 236},
    {231, 255}, {111, 249}, { 33, 242}, { 18, 236},
    {231, 255}, {213, 249}, {201, 242}, { 90, 236},
    /* cohete: cabeza, estela cercana, estela lejana */
    {231, 255}, {220, 246}, {242, 239},
    /* lluvia: lejana, media, cercana, estela; ondas de edad 0..3 */
    { 24, 238}, { 38, 244}, {159, 253}, {117, 248},
    {159, 252}, {117, 247}, { 74, 242}, { 24, 237},
    /* boids: cabezas y estelas por grupo */
    { 81, 253}, {114, 253}, {215, 253}, { 24, 240}, { 29, 240}, {130, 240},
    /* toroide: de sombra a luz */
    { 17, 236}, { 18, 238}, { 19, 240}, { 25, 242}, { 31, 244}, { 37, 246},
    { 44, 248}, { 51, 250}, { 87, 252}, {123, 253}, {159, 254}, {231, 255},
    /* hormigas: rastros y cabezas */
    { 39, 242}, { 42, 245}, {214, 248}, {205, 251},
    {123, 255}, {120, 255}, {228, 255}, {219, 255},
    /* moho: de rastro tenue a vena */
    { 22, 235}, { 28, 238}, { 64, 241}, {106, 244}, {148, 248}, {190, 252},
    {228, 255},
    /* luciérnagas: destello, brillo, rescoldo, halo, casi apagada, apagada */
    {230, 255}, {227, 252}, {184, 247}, {100, 242}, { 58, 238}, {237, 235},
    /* hierba: a oscuras e iluminada */
    { 22, 234}, { 28, 237}, { 64, 240}, {106, 244},
    /* medusas: brillo, cuerpo y fondo en rosa, cian, violeta, ámbar, verde */
    {225, 255}, {212, 249}, { 96, 241}, {195, 255}, { 80, 249}, { 30, 241},
    {189, 255}, {141, 249}, { 61, 241}, {230, 255}, {215, 249}, {130, 241},
    {194, 255}, { 79, 249}, { 29, 241},
    /* plancton */
    { 24, 236}, { 60, 239},
    /* tubos: atardecer, océano, brasa, hielo, rosa */
    { 55, 240}, { 91, 242}, {127, 244}, {162, 246}, {203, 249}, {215, 252},
    { 24, 240}, { 31, 242}, { 37, 244}, { 43, 246}, { 79, 249}, {122, 252},
    { 88, 240}, {124, 242}, {166, 244}, {208, 246}, {214, 249}, {222, 252},
    { 61, 240}, { 98, 242}, {105, 244}, {111, 246}, {117, 249}, {159, 252},
    { 89, 240}, {125, 242}, {168, 244}, {205, 246}, {212, 249}, {219, 252},
    /* luz de los tubos y tubos de fondo */
    {231, 255}, {236, 235}, {239, 237},
    /* matrix: de la cabeza al final de la estela */
    {231, 255}, {157, 252}, {120, 249}, { 83, 246}, { 40, 243}, { 34, 240},
    { 28, 238}, { 22, 236},
    /* laberinto: rueda de color */
    { 99, 241}, {135, 242}, {171, 243}, {206, 244}, {204, 245}, {209, 246},
    {215, 247}, {221, 248}, {186, 249}, {150, 248}, {114, 247}, { 79, 246},
    { 44, 245}, { 39, 243}, { 69, 242}, { 63, 241},
    /* laberinto: estela, reposo y apagado */
    {231, 255}, {189, 252}, {146, 248}, {103, 243}, { 60, 239}, {237, 235},
    /* estrellas y polvo: azul, blanco, ámbar, violeta */
    {195, 255}, {117, 252}, { 74, 248}, { 31, 244}, { 24, 240}, { 17, 236},
    {231, 255}, {253, 253}, {249, 249}, {245, 245}, {241, 241}, {237, 237},
    {230, 255}, {222, 252}, {215, 248}, {173, 244}, { 94, 240}, { 52, 236},
    {225, 255}, {219, 252}, {176, 248}, {133, 244}, { 90, 240}, { 53, 236}
};

static int W = 80, H = 24;
static int mono = 0; /* 1 = escala de grises */

static uint8_t cur_v[MAXH][MAXW], cur_c[MAXH][MAXW];   /* frame actual  */
static uint8_t prev_v[MAXH][MAXW], prev_c[MAXH][MAXW]; /* frame pintado */

static void clear_current(void)
{
    for (int y = 0; y < H; y++) {
        memset(cur_v[y], 0, (size_t)W);
        memset(cur_c[y], 0, (size_t)W);
    }
}

static const char *cell_glyph(uint8_t v)
{
    if (v >= PIPE_GLYPH_BASE && v < PIPE_GLYPH_BASE + 3)
        return pipe_glyphs[v - PIPE_GLYPH_BASE];
    if (v >= STAR_GLYPH_BASE && v < STAR_GLYPH_BASE + 14)
        return star_glyphs[v - STAR_GLYPH_BASE];
    if (v >= MATRIX_GLYPH_BASE && v < MATRIX_GLYPH_BASE + 16)
        return matrix_glyphs[v - MATRIX_GLYPH_BASE];
    if (v >= LIFE_GLYPH_BASE && v < LIFE_GLYPH_BASE + 3)
        return life_glyphs[v - LIFE_GLYPH_BASE];
    if (v >= FIREWORKS_GLYPH_BASE && v < FIREWORKS_GLYPH_BASE + 9)
        return fireworks_glyphs[v - FIREWORKS_GLYPH_BASE];
    if (v >= RAIN_GLYPH_BASE && v < RAIN_GLYPH_BASE + 8)
        return rain_glyphs[v - RAIN_GLYPH_BASE];
    if (v >= BOIDS_GLYPH_BASE && v < BOIDS_GLYPH_BASE + 9)
        return boids_glyphs[v - BOIDS_GLYPH_BASE];
    if (v >= TORUS_GLYPH_BASE && v < TORUS_GLYPH_BASE + 12)
        return torus_glyphs[v - TORUS_GLYPH_BASE];
    if (v >= ANT_GLYPH_BASE && v < ANT_GLYPH_BASE + 5)
        return ant_glyphs[v - ANT_GLYPH_BASE];
    if (v >= SLIME_GLYPH_BASE && v < SLIME_GLYPH_BASE + 7)
        return slime_glyphs[v - SLIME_GLYPH_BASE];
    if (v >= FIREFLY_GLYPH_BASE && v < FIREFLY_GLYPH_BASE + 8)
        return firefly_glyphs[v - FIREFLY_GLYPH_BASE];
    if (v >= JELLY_GLYPH_BASE && v < JELLY_GLYPH_BASE + 9)
        return jelly_glyphs[v - JELLY_GLYPH_BASE];
    return "?";
}

static int cell_color(uint8_t v, uint8_t c)
{
    if (v == 0)
        return -1;
    if (c >= COLOR_EXT_BASE && c < COLOR_EXT_END)
        return ext_palette[c - COLOR_EXT_BASE][mono ? 1 : 0];
    int shade = v > RAMP_MAX ? RAMP_MAX : (int)v;
    if (mono) {
        int g = 233 + shade * 2; /* 235..251 dentro del ramp gris */
        return g > 255 ? 255 : g;
    }
    if (c < COLOR_LIFE_BASE + 4)
        return life_colors[c - COLOR_LIFE_BASE];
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

/* ------------------------------------------------------------------ */
/* Salida buffered                                                     */
/* ------------------------------------------------------------------ */
static char outbuf[1 << 20];
static size_t outlen;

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

static void out_raw(const char *s, size_t n)
{
    if (outlen + n > sizeof outbuf)
        out_flush();
    memcpy(outbuf + outlen, s, n);
    outlen += n;
}
static void out_str(const char *s) { out_raw(s, strlen(s)); }

/* Secuencia CSI con uno o dos parámetros, sin pasar por printf: el render
 * emite miles por frame. b < 0 omite el segundo. */
static void out_csi(const char *prefix, int a, int b, char final)
{
    char tmp[32];
    size_t n = sizeof tmp;
    tmp[--n] = final;
    for (int i = 0; i < 2; i++) {
        int v = i ? a : b;
        if (v < 0)
            continue;
        do {
            tmp[--n] = (char)('0' + v % 10);
            v /= 10;
        } while (v);
        if (!i)
            tmp[--n] = ';';
    }
    out_raw(prefix, strlen(prefix));
    out_raw(tmp + n, sizeof tmp - n);
}

/* ------------------------------------------------------------------ */
/* Renderer por diferencias                                            */
/* ------------------------------------------------------------------ */
static int last_color = -2;
static struct { char s[4]; uint8_t len; } glyph_tab[256];

static void glyph_init(void)
{
    for (int v = 0; v < 256; v++) {
        char ramp[2] = { v <= RAMP_MAX ? ramp_chars[v] : ' ', 0 };
        const char *g = v <= RAMP_MAX ? ramp : cell_glyph((uint8_t)v);
        size_t n = strlen(g);
        memcpy(glyph_tab[v].s, g, n);
        glyph_tab[v].len = (uint8_t)n;
    }
}

/* Vuelca a outbuf las celdas cuyo aspecto cambia. El cursor solo se recoloca
 * cuando no está ya en su sitio; tras un glifo no ASCII siempre, porque hay
 * terminales que lo pintan con doble ancho. */
static void render_diff(void)
{
    for (int y = 0; y < H; y++) {
        const uint8_t *v = cur_v[y], *c = cur_c[y];
        uint8_t *pv = prev_v[y], *pc = prev_c[y];
        if (!memcmp(v, pv, (size_t)W) && !memcmp(c, pc, (size_t)W))
            continue;

        /* esquina inferior: se omite para evitar scroll por autowrap */
        int end = y == H - 1 ? W - 1 : W;
        int pen = -1; /* columna del cursor; -1 = otra fila, -2 = dudosa */
        for (int x = 0; x < end; x++) {
            if (v[x] == pv[x] && c[x] == pc[x])
                continue;
            int col = cell_color(v[x], c[x]);
            if (v[x] == pv[x] && col == cell_color(pv[x], pc[x]))
                continue; /* otro índice, mismo aspecto */

            if (pen == -1)
                out_csi("\033[", y + 1, x + 1, 'H');
            else if (pen != x)
                out_csi("\033[", x + 1, -1, 'G');
            /* Un blanco se ve igual con cualquier color de texto. */
            if (v[x] && col != last_color) {
                out_csi("\033[38;5;", col, -1, 'm');
                last_color = col;
            }
            out_raw(glyph_tab[v[x]].s, glyph_tab[v[x]].len);
            pen = glyph_tab[v[x]].len == 1 ? x + 1 : -2;
        }
        memcpy(pv, v, (size_t)W);
        memcpy(pc, c, (size_t)W);
    }
}

static void render(void)
{
    render_diff();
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
static void on_alrm(int sig)  { (void)sig; /* solo despierta de wait_ns */ }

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
/* Trigonometría y raíz sin -lm; utilidades de dibujo                  */
/* ------------------------------------------------------------------ */
static float sin_lut[256]; /* vuelta completa = 256 unidades */

static void trig_init(void)
{
    for (int i = 0; i <= 64; i++) {
        float x = (float)i * (3.14159265f / 128.0f), x2 = x * x;
        float s = x * (1.0f - x2 / 6.0f * (1.0f - x2 / 20.0f *
                  (1.0f - x2 / 42.0f * (1.0f - x2 / 72.0f))));
        sin_lut[i] = s;
        sin_lut[128 - i] = s;
        sin_lut[128 + i] = -s;
        sin_lut[(256 - i) & 255] = -s;
    }
}

static inline float lut_sin(int a) { return sin_lut[a & 255]; }
static inline float lut_cos(int a) { return sin_lut[(a + 64) & 255]; }

/* Interpolado, para ángulos que no caen en una entrada de la tabla. */
static float lerp_sin(float a)
{
    int i = (int)a;
    float f = a - (float)i;
    return lut_sin(i) * (1.0f - f) + lut_sin(i + 1) * f;
}

/* Semilla por exponente + 2 pasos de Newton: precisa en todo el rango,
 * también cerca de cero, donde partir de x/2 no converge a tiempo. */
static float fast_sqrt(float x)
{
    if (x <= 0.0f)
        return 0.0f;
    uint32_t bits;
    memcpy(&bits, &x, sizeof bits);
    bits = 0x1FBD1DF5u + (bits >> 1);
    float r;
    memcpy(&r, &bits, sizeof r);
    r = 0.5f * (r + x / r);
    return 0.5f * (r + x / r);
}

static float rnd_range(float lo, float hi) { return lo + rndf() * (hi - lo); }

static int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

/* Escribe una celda si cae dentro de la pantalla. */
static void plot(int x, int y, int glyph, int color)
{
    if (x < 0 || x >= W || y < 0 || y >= H)
        return;
    cur_v[y][x] = (uint8_t)glyph;
    cur_c[y][x] = (uint8_t)color;
}

/* ------------------------------------------------------------------ */
/* MODO: pipes — tubos que crecen, se cruzan por debajo y se vacían    */
/* ------------------------------------------------------------------ */
#define NPIPES 40
#define PIPE_LEN 192
typedef struct {
    int16_t x[PIPE_LEN], y[PIPE_LEN]; /* anillo: el tramo i está en i % LEN */
    uint8_t under[PIPE_LEN];          /* 1 = pasa por debajo de otro tubo */
    int head, tail, goal, run, dir, family, back, draining;
} Pipe;
static Pipe pipes[NPIPES];
/* Un tramo mide 2 columnas x 1 fila, así que es cuadrado. Los tubos solo giran
 * en los tramos pares: entre dos paralelos siempre queda un hueco. */
static uint8_t pipe_grid[2][MAXH][MAXW / 2]; /* por capa: 1 + eje; 0 = libre */
static int npipes, pipe_clock;

static const int DX[4] = { 1, 0, -1, 0 };
static const int DY[4] = { 0, 1, 0, -1 };

static int pipe_free(const Pipe *p, int x, int y)
{
    return x >= 0 && x * 2 + 1 < W && y >= 0 && y < H &&
           !pipe_grid[p->back][y][x];
}

static void pipe_pop(Pipe *p)
{
    int i = p->tail++ % PIPE_LEN;
    if (!p->under[i])
        pipe_grid[p->back][p->y[i]][p->x[i]] = 0;
}

static void pipe_push(Pipe *p, int under)
{
    int last = (p->head - 1) % PIPE_LEN;
    int x = p->x[last] + DX[p->dir], y = p->y[last] + DY[p->dir];
    if (p->head - p->tail == PIPE_LEN)
        pipe_pop(p);
    int i = p->head++ % PIPE_LEN;
    p->x[i] = (int16_t)x;
    p->y[i] = (int16_t)y;
    p->under[i] = (uint8_t)under;
    if (!under)
        pipe_grid[p->back][y][x] = (uint8_t)(1 + p->dir % 2);
}

static void pipe_spawn(Pipe *p)
{
    p->head = p->tail = 0;
    for (int tries = 0; tries < 20; tries++) {
        int x = (int)RND(W / 4) * 2, y = (int)RND((H + 1) / 2) * 2;
        if (!pipe_free(p, x, y))
            continue;
        p->dir = (int)RND(4);
        p->family = (int)RND(PIPE_FAMILIES);
        p->goal = 60 + (int)RND(260);
        p->run = p->draining = 0;
        p->x[0] = (int16_t)x;
        p->y[0] = (int16_t)y;
        p->under[0] = 0;
        p->head = 1;
        pipe_grid[p->back][y][x] = 3; /* extremo: no se puede cruzar */
        return;
    }
}

/* Avanza hasta el siguiente cruce de la rejilla; si lo ocupa un tubo recto
 * perpendicular, pasa por debajo. */
static void pipe_grow(Pipe *p)
{
    int i = (p->head - 1) % PIPE_LEN, x = p->x[i], y = p->y[i];
    int side = RND(2) ? 1 : 3;
    int dirs[3] = { p->dir, (p->dir + side) % 4, (p->dir + side + 2) % 4 };
    if (p->run >= 2 && RND(100) < 16) {
        dirs[0] = dirs[1];
        dirs[1] = p->dir;
    }
    for (int k = 0; k < 3; k++) {
        int d = dirs[k], nx = x + DX[d] * 2, ny = y + DY[d] * 2;
        int hop = 0;
        if (!pipe_free(p, nx, ny)) {
            hop = 1;
            if (!pipe_free(p, nx + DX[d] * 2, ny + DY[d] * 2) ||
                pipe_grid[p->back][ny][nx] != 2 - d % 2)
                continue;
        }
        if (d != p->dir)
            pipe_grid[p->back][y][x] = 3; /* codo */
        p->run = d == p->dir ? p->run + 1 : 0;
        p->dir = d;
        for (int n = 0; n < 3 * hop; n++)
            pipe_push(p, 1);
        for (int n = hop; n < 2; n++)
            pipe_push(p, 0);
        return;
    }
    p->draining = 1;
}

static void pipe_tile(int x, int y, int glyph, int color)
{
    plot(x * 2, y, glyph, color);
    plot(x * 2 + 1, y, glyph, color);
}

enum { PIPE_PASS_UNDER, PIPE_PASS_EDGE, PIPE_PASS_BODY, PIPE_PASSES };

static void pipe_draw(const Pipe *p, int pass)
{
    int family = COLOR_PIPE_BASE + p->family * PIPE_TONES;
    for (int i = p->tail; i < p->head; i++) {
        int k = i % PIPE_LEN, x = p->x[k], y = p->y[k];
        if (p->under[k] != (pass == PIPE_PASS_UNDER))
            continue;
        if (p->back) {
            pipe_tile(x, y, TUBE_GLYPH_BASE + (i - p->tail < 6 ? 0 : 1),
                      COLOR_PIPE_BACK + (i / 6 & 1));
            continue;
        }
        if (pass == PIPE_PASS_EDGE) {
            /* Borde tenue: da volumen y separa los tubos que se cruzan. */
            pipe_tile(x, y - 1, PIPE_GLYPH_BASE, family);
            pipe_tile(x, y + 1, PIPE_GLYPH_BASE + 1, family);
            plot(x * 2 - 1, y, PIPE_GLYPH_BASE + 2, family);
            plot(x * 2 + 2, y, PIPE_GLYPH_BASE + 2, family);
            continue;
        }
        /* Degradado de ida y vuelta a lo largo del tubo. */
        int tone = i / 3 % (2 * PIPE_TONES - 2);
        if (tone >= PIPE_TONES)
            tone = 2 * PIPE_TONES - 2 - tone;
        int glyph = TUBE_GLYPH_BASE + 2 + tone * 3 / (PIPE_TONES - 1);
        int color = family + tone;
        /* Burbujas que recorren el tubo hacia la boca. */
        int bubble = (i - pipe_clock) % 56;
        if (bubble < 0)
            bubble += 56;
        if (bubble < 3 || (i == p->head - 1 && !p->draining)) {
            glyph = TUBE_GLYPH_BASE + 6;
            color = COLOR_PIPE_LIGHT;
        }
        pipe_tile(x, y, glyph, color);
    }
}

static void pipes_init(void)
{
    memset(pipe_grid, 0, sizeof pipe_grid);
    pipe_clock = 0;
    npipes = clampi(W * H / 420, 4, NPIPES);
    for (int i = 0; i < npipes; i++) {
        pipes[i].back = i % 3 == 2;
        pipe_spawn(&pipes[i]);
    }
}

static void pipes_step(void)
{
    pipe_clock++;
    for (int i = 0; i < npipes; i++) {
        Pipe *p = &pipes[i];
        if (p->head >= p->goal)
            p->draining = 1;
        if (!p->draining && p->head > p->tail) {
            if ((pipe_clock + i) % 2)
                pipe_grow(p);
        } else {
            for (int n = 0; n < 2 && p->tail < p->head; n++)
                pipe_pop(p);
            if (p->tail == p->head)
                pipe_spawn(p);
        }
    }
    for (int back = 1; back >= 0; back--)
        for (int pass = 0; pass < PIPE_PASSES; pass++)
            for (int i = 0; i < npipes; i++)
                if (pipes[i].back == back)
                    pipe_draw(&pipes[i], pass);
}

/* ------------------------------------------------------------------ */
/* MODO: maze — se excava, se inunda de color y aparece la salida      */
/* ------------------------------------------------------------------ */
#define MAZE_COLS_MAX (MAXW / 4)
#define MAZE_CELLS_MAX (MAZE_COLS_MAX * MAXH / 2)
enum { MAZE_CARVE, MAZE_FLOOD, MAZE_DIM, MAZE_HOLD, MAZE_ERASE };

static uint8_t maze_links[MAZE_CELLS_MAX]; /* celda = fila * COLS_MAX + col */
static uint8_t maze_on_route[MAZE_CELLS_MAX];
static uint16_t maze_dist[MAZE_CELLS_MAX];
static uint16_t maze_stack[MAZE_CELLS_MAX];
static uint16_t maze_order[MAZE_CELLS_MAX]; /* por excavación o distancia */
static uint16_t maze_route[MAZE_CELLS_MAX];
static int maze_cols, maze_rows, maze_top, maze_count, maze_len;
static int maze_phase, maze_front, maze_pos, maze_tone, maze_left;

static int maze_neighbor(int c, int d)
{
    int x = c % MAZE_COLS_MAX + DX[d], y = c / MAZE_COLS_MAX + DY[d];
    if (x < 0 || x >= maze_cols || y < 0 || y >= maze_rows)
        return -1;
    return y * MAZE_COLS_MAX + x;
}

/* Cada celda pinta su sala de 2x1 y sus pasillos a la derecha y abajo. */
static void maze_paint(int c, int glyph, int color)
{
    int x = maze_left + c % MAZE_COLS_MAX * 4, y = c / MAZE_COLS_MAX * 2;
    int right = maze_links[c] & 1 ? 4 : 2;
    for (int i = 0; i < right; i++)
        plot(x + i, y, glyph, color);
    for (int i = 0; i < 2 && (maze_links[c] & 2); i++)
        plot(x + i, y + 1, glyph, color);
}

/* Color y cuerpo según la distancia: tres degradados de punta a punta. */
static void maze_paint_ramp(int c)
{
    int k = maze_dist[c] * 6 * MAZE_SPAN /
            (maze_dist[maze_order[maze_count - 1]] + 1) % (2 * MAZE_SPAN);
    if (k > MAZE_SPAN)
        k = 2 * MAZE_SPAN - k;
    maze_paint(c, TUBE_GLYPH_BASE + 2 + k * 3 / MAZE_SPAN,
               COLOR_MAZE_BASE + (maze_tone + k) % MAZE_TONES);
}

static void maze_paint_wake(int c, int age)
{
    maze_paint(c, TUBE_GLYPH_BASE + 6 - age, COLOR_MAZE_WAKE + age);
}

static void maze_init(void)
{
    clear_current();
    memset(maze_links, 0, sizeof maze_links);
    memset(maze_on_route, 0, sizeof maze_on_route);
    maze_cols = W / 4;
    maze_rows = (H + 1) / 2;
    maze_left = (W - maze_cols * 4 + 2) / 2;
    int c = (int)RND(maze_rows) * MAZE_COLS_MAX + (int)RND(maze_cols);
    maze_stack[0] = maze_order[0] = (uint16_t)c;
    maze_top = 0;
    maze_count = 1;
    maze_phase = MAZE_CARVE;
    maze_front = maze_pos = 0;
    maze_tone = (int)RND(MAZE_TONES);
}

/* Vuelta atrás aleatoria: excava `work` celdas y deja una estela. */
static void maze_carve(int work)
{
    while (work > 0 && maze_top >= 0) {
        int c = maze_stack[maze_top], choices[4], n = 0;
        for (int d = 0; d < 4; d++) {
            int next = maze_neighbor(c, d);
            if (next >= 0 && !maze_links[next])
                choices[n++] = d;
        }
        if (n == 0) {
            maze_top--;
            continue;
        }
        int d = choices[RND(n)], next = maze_neighbor(c, d);
        maze_links[c] |= (uint8_t)(1 << d);
        maze_links[next] |= (uint8_t)(1 << (d + 2) % 4);
        maze_stack[++maze_top] = (uint16_t)next;
        maze_order[maze_count++] = (uint16_t)next;
        maze_paint(c, TUBE_GLYPH_BASE + 1, COLOR_MAZE_REST);
        work--;
    }
}

/* Distancias desde la primera celda; la última del orden es la más lejana. */
static void maze_measure(void)
{
    int n = 1;
    memset(maze_dist, 0xFF, sizeof maze_dist);
    maze_dist[maze_order[0]] = 0;
    for (int i = 0; i < n; i++) {
        int c = maze_order[i];
        for (int d = 0; d < 4; d++) {
            if (!(maze_links[c] >> d & 1))
                continue;
            int next = maze_neighbor(c, d);
            if (maze_dist[next] != 0xFFFF)
                continue;
            maze_dist[next] = (uint16_t)(maze_dist[c] + 1);
            maze_order[n++] = (uint16_t)next;
        }
    }
    int c = maze_order[n - 1];
    maze_len = 0;
    while (1) {
        maze_route[maze_len++] = (uint16_t)c;
        maze_on_route[c] = 1;
        if (maze_dist[c] == 0)
            break;
        for (int d = 0; d < 4; d++) {
            int next = maze_neighbor(c, d);
            if ((maze_links[c] >> d & 1) && maze_dist[next] < maze_dist[c]) {
                c = next;
                break;
            }
        }
    }
}

static void maze_step(void)
{
    int cells = maze_cols * maze_rows;
    switch (maze_phase) {
    case MAZE_CARVE: {
        int work = cells / 110 + 1, wake = work * 9;
        maze_carve(work);
        int done = maze_top < 0;
        for (int i = maze_count - wake - work; i < maze_count; i++) {
            int age = maze_count - 1 - i;
            if (i < 0)
                continue;
            if (done || age >= wake)
                maze_paint(maze_order[i], TUBE_GLYPH_BASE + 1, COLOR_MAZE_REST);
            else
                maze_paint_wake(maze_order[i], age * MAZE_WAKES / wake);
        }
        if (done) {
            maze_measure();
            maze_phase = MAZE_FLOOD;
        }
        break;
    }
    case MAZE_FLOOD: {
        int last = maze_dist[maze_order[maze_count - 1]];
        int speed = last / 130 + 1;
        maze_front += speed;
        for (int i = maze_pos; i < maze_count; i++) {
            int c = maze_order[i], behind = maze_front - maze_dist[c];
            if (behind < 0)
                break;
            if (behind >= speed * 3) {
                maze_paint_ramp(c);
                maze_pos = i + 1;
            } else {
                maze_paint_wake(c, behind / speed);
            }
        }
        if (maze_pos >= maze_count) {
            maze_phase = MAZE_DIM;
            maze_pos = 0;
        }
        break;
    }
    case MAZE_DIM:
        for (int n = cells / 40 + 1; n > 0 && maze_pos < maze_count; n--) {
            int c = maze_order[maze_pos++];
            if (!maze_on_route[c])
                maze_paint(c, TUBE_GLYPH_BASE, COLOR_MAZE_DARK);
        }
        if (maze_pos >= maze_count) {
            maze_phase = MAZE_HOLD;
            maze_pos = 0;
        }
        break;
    case MAZE_HOLD: {
        /* Una luz recorre la salida dos veces. */
        int speed = maze_len / 30 + 1;
        maze_pos += speed;
        for (int i = maze_pos - speed * 4; i < maze_pos; i++) {
            if (i < 0)
                continue;
            int c = maze_route[maze_len - 1 - i % maze_len];
            if (i < maze_pos - speed * 3)
                maze_paint_ramp(c);
            else
                maze_paint_wake(c, (maze_pos - 1 - i) / speed);
        }
        if (maze_pos >= maze_len * 2) {
            maze_phase = MAZE_ERASE;
            maze_pos = 0;
        }
        break;
    }
    case MAZE_ERASE:
        for (int n = cells / 30 + 1; n > 0 && maze_pos < maze_count; n--)
            maze_paint(maze_order[maze_pos++], 0, 0);
        if (maze_pos >= maze_count)
            maze_init();
        break;
    }
}

/* ------------------------------------------------------------------ */
/* MODO: matrix                                                        */
/* ------------------------------------------------------------------ */
typedef struct { int head_fp, speed_fp, len, delay, far; } Drop;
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
    /* Dos de cada tres caen al fondo: más tenues, lentas y cortas. */
    d->far = RND(3) != 0;
    d->len = d->far ? 5 + (int)RND(10) : 12 + (int)RND(16);
    d->speed_fp = d->far ? 35 + (int)RND(50) : 90 + (int)RND(110);
    if (initial) {
        d->head_fp = ((int)RND(H * 2) - H) * 256;
        d->delay = (int)RND(12);
    } else {
        d->head_fp = -(d->len + (int)RND(H)) * 256;
        d->delay = (int)RND(H * 2);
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
            if (matrix_symbol[yy][x] == 0 || (k > 0 && RND(1000) < 6))
                matrix_symbol[yy][x] = (uint8_t)(1 + RND(16));

            /* Cabeza blanca y estela que se apaga poco a poco. */
            int tone = k == 0 ? 0 : 1 + k * (MATRIX_TONES - 1) / d->len;
            if (d->far)
                tone = MATRIX_TONES - 3 + k * 3 / d->len;
            plot(x, yy, MATRIX_GLYPH_BASE + matrix_symbol[yy][x] - 1,
                 COLOR_MATRIX_BASE + tone);
        }

        if (head - d->len > H)
            drop_reset(d, 0);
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
            int xm = x ? x - 1 : W - 1, xp = x + 1 < W ? x + 1 : 0;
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
    for (int y = 0; y < H; y++) {
        memcpy(life_a[y], life_b[y], (size_t)W);
        memcpy(life_age_a[y], life_age_b[y], (size_t)W);
    }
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
/* MODO: starfield — viaje entre estrellas, nebulosas y galaxias       */
/* ------------------------------------------------------------------ */
typedef struct { float x, y, z; uint8_t tint; } Star;
#define NSTARS 600
#define NCLOUDS 6
#define CLOUD_DUST 320
typedef struct {
    float x, y, z, size;
    float spin, turn; /* giro actual y por frame, en 256 avos de vuelta */
    float dx[CLOUD_DUST], dy[CLOUD_DUST];
    uint8_t tint, galaxy;
} Cloud;
static Star stars[NSTARS];
static Cloud clouds[NCLOUDS];
static int star_count, star_clock;
static float star_roll, star_cx, star_cy, star_speed;

/* Reparte puntos en el plano visible a distancia 1; y va de -1 a 1. */
static void star_place(float *x, float *y, float inner)
{
    float wide = (float)W / (float)(H * 2);
    do {
        *x = rnd_range(-1.3f, 1.3f) * wide;
        *y = rnd_range(-1.3f, 1.3f);
    } while (*x * *x + *y * *y < inner * inner);
}

static void star_spawn(Star *s, int initial)
{
    star_place(&s->x, &s->y, 0.06f);
    s->z = initial ? rnd_range(0.1f, 1.0f) : rnd_range(0.85f, 1.0f);
    /* El color depende de la región: el cielo no es uniforme. */
    float hue = lut_sin((int)(s->x * 70.0f) + 512) +
                lut_cos((int)(s->y * 90.0f) + 512) + rnd_range(-0.7f, 0.7f);
    s->tint = (uint8_t)(hue < -0.5f ? 0 : hue < 0.5f ? 1 : hue < 1.2f ? 2 : 3);
}

static void cloud_spawn(Cloud *c, int initial)
{
    star_place(&c->x, &c->y, 0.25f);
    c->z = initial ? rnd_range(0.3f, 1.6f) : rnd_range(1.4f, 1.8f);
    c->tint = (uint8_t)RND(4);
    c->galaxy = RND(5) < 3;
    c->spin = rnd_range(0.0f, 256.0f);
    c->turn = rnd_range(0.4f, 1.0f);
    float tilt = rnd_range(0.35f, 0.9f), size = rnd_range(0.45f, 0.75f);
    c->size = size;
    for (int i = 0; i < CLOUD_DUST; i++) {
        float r = rndf();
        if (c->galaxy) {
            /* Dos brazos en espiral, más densos hacia el núcleo. */
            float a = r * 190.0f + (i & 1 ? 128.0f : 0.0f) +
                      rnd_range(-14.0f, 14.0f) + 32.0f;
            r = r * r * 0.9f + 0.1f * r;
            c->dx[i] = lerp_sin(a + 64.0f) * r * size;
            c->dy[i] = lerp_sin(a) * r * size;
        } else {
            /* Nube alargada: suma de sorteos, más densa en el centro. */
            c->dx[i] = (rndf() + rndf() + rndf() - 1.5f) * size * 1.1f;
            c->dy[i] = (rndf() + rndf() + rndf() - 1.5f) * size * tilt;
        }
    }
    if (!c->galaxy)
        c->turn *= 0.1f;
}

static int star_project(float x, float y, float z, float roll, int *sx, int *sy)
{
    float s = lerp_sin(roll), c = lerp_sin(roll + 64.0f);
    float scale = (float)H * 0.5f / z;
    *sx = (int)(star_cx + (x * c - y * s) * scale * 2.0f + 1000.0f) - 1000;
    *sy = (int)(star_cy + (x * s + y * c) * scale + 1000.0f) - 1000;
    return *sx >= 0 && *sx < W && *sy >= 0 && *sy < H;
}

static void cloud_draw(const Cloud *c)
{
    float s = lerp_sin(c->spin), k = lerp_sin(c->spin + 64.0f);
    float flat = c->galaxy ? 0.5f : 1.0f;
    int far = c->z > 1.1f ? 2 : c->z > 0.6f ? 1 : 0;
    /* De lejos basta una parte del polvo; si no, se apelmaza. */
    float radius = c->size * (float)H * 0.5f / c->z;
    int dust = clampi((int)(radius * radius * 1.6f), 10, CLOUD_DUST);
    if (c->z < 0.36f) /* se disipa al atravesarla */
        dust = (int)((float)dust * (c->z - 0.12f) / 0.24f);
    for (int i = 0; i < dust; i++) {
        float dx = c->dx[i] * k - c->dy[i] * s;
        float dy = (c->dx[i] * s + c->dy[i] * k) * flat;
        int x, y;
        if (!star_project(c->x + dx, c->y + dy, c->z, star_roll, &x, &y))
            continue;
        /* Donde se acumula polvo, el glifo gana cuerpo y brillo. */
        int level = cur_v[y][x] >= STAR_GLYPH_BASE &&
                    cur_v[y][x] < STAR_GLYPH_BASE + STAR_DUST
                    ? cur_v[y][x] - STAR_GLYPH_BASE + 1 : 0;
        level = clampi(level, 0, STAR_DUST - 1);
        int tone = clampi(4 - level + (level ? far - 1 : 0), 0, STAR_TONES - 1);
        plot(x, y, STAR_GLYPH_BASE + level,
             COLOR_STAR_BASE + c->tint * STAR_TONES + tone);
    }
}

static void star_draw(const Star *s, float stretch, float roll_step)
{
    int hx, hy, tx, ty;
    if (!star_project(s->x, s->y, s->z, star_roll, &hx, &hy))
        return;
    int color = COLOR_STAR_BASE + s->tint * STAR_TONES;
    float tail_z = s->z + star_speed * stretch;
    star_project(s->x, s->y, tail_z, star_roll - roll_step * stretch, &tx, &ty);
    int dx = hx - tx, dy = hy - ty, adx = abs(dx), ady = abs(dy);
    int steps = adx > ady ? adx : ady;
    int near = s->z < 0.25f ? 0 : s->z < 0.45f ? 1 : s->z < 0.7f ? 2 : 3;
    if (steps > 1) {
        int trail = adx >= ady * 4 ? 0 : ady >= adx * 2 ? 1
                    : (dx >= 0) == (dy >= 0) ? 2 : 3;
        for (int j = 0; j < steps; j++) {
            int tone = near / 2 + 1 + (steps - 1 - j) * 3 / steps;
            plot(tx + dx * j / steps, ty + dy * j / steps,
                 STAR_GLYPH_BASE + STAR_DUST + trail,
                 color + clampi(tone, 0, STAR_TONES - 1));
        }
    }
    /* Las cercanas titilan. */
    int twinkle = near < 2 && (star_clock + (int)(s->x * 97.0f)) % 23 == 0;
    plot(hx, hy, STAR_GLYPH_BASE + STAR_DUST + 4 + near,
         color + clampi(near + twinkle * 2, 0, STAR_TONES - 1));
}

static void starfield_init(void)
{
    star_count = clampi(W * H / 32, 30, NSTARS);
    star_clock = (int)RND(256);
    star_roll = 0.0f;
    for (int i = 0; i < star_count; i++)
        star_spawn(&stars[i], 1);
    for (int i = 0; i < NCLOUDS; i++)
        cloud_spawn(&clouds[i], 1);
}

static void starfield_step(void)
{
    /* Crucero tranquilo con un salto cada 25 s: acelera, corre y frena. */
    int t = ++star_clock % 300;
    float warp = t < 200 ? 0.0f : t < 240 ? (float)(t - 200) / 40.0f
                 : t < 280 ? 1.0f : (float)(300 - t) / 20.0f;
    star_speed = 0.0045f + warp * warp * 0.030f;
    float roll_step = lerp_sin((float)(star_clock % 1024) * 0.25f) * 0.25f;
    star_roll += roll_step;
    star_roll += star_roll < 0.0f ? 256.0f : star_roll >= 256.0f ? -256.0f : 0.0f;
    star_cx = (float)W * (0.5f + 0.10f * lerp_sin((float)(star_clock % 1280) * 0.2f));
    star_cy = (float)H * (0.5f + 0.12f * lerp_sin((float)(star_clock % 1024) * 0.25f));

    for (int i = 0; i < NCLOUDS; i++) {
        Cloud *c = &clouds[i];
        c->z -= star_speed;
        c->spin += c->turn;
        if (c->spin >= 256.0f)
            c->spin -= 256.0f;
        if (c->z < 0.12f)
            cloud_spawn(c, 0);
        cloud_draw(c);
    }
    for (int i = 0; i < star_count; i++) {
        Star *s = &stars[i];
        int x, y;
        s->z -= star_speed;
        if (s->z < 0.05f ||
            !star_project(s->x, s->y, s->z + star_speed * 3.0f, star_roll, &x, &y))
            star_spawn(s, 0);
        star_draw(s, 3.0f + warp * 5.0f, roll_step);
    }
}

/* ------------------------------------------------------------------ */
/* MODO: fire                                                          */
/* ------------------------------------------------------------------ */
static uint8_t heat[MAXH][MAXW]; /* 0..36 */
static unsigned long fire_frame;
static int fire_wind;

static void fire_init(void)
{
    memset(heat, 0, sizeof heat);
    fire_frame = 0;
    fire_wind = 0;
}

static void fire_step(void)
{
    fire_frame++;
    if (fire_frame % 40 == 1)
        fire_wind = (int)RND(3) - 1;

    /* Propagación Doom: cada celda toma una muestra turbulenta de la fila
     * inferior, deriva con el viento y pierde energía al ascender. De arriba
     * abajo, la fila inferior aún guarda el frame anterior: basta un buffer.
     * Un solo número aleatorio por celda da todos los sorteos. */
    int y0 = H / 6;
    for (int y = y0; y < H - 1; y++) {
        for (int x = 0; x < W; x++) {
            uint64_t r = xr64() >> 8;
            int src = x - fire_wind + (int)((r & 0xFFF) * 5 >> 12) - 2;
            if (src < 0) src += W;
            else if (src >= W) src -= W;
            int value = (int)heat[y + 1][src] - (int)(r >> 12 & 3);
            if ((r >> 14 & 0x3FF) < 51) /* 5 % */
                value -= (int)((r >> 24 & 0xFFF) * 6 >> 12);
            heat[y][x] = value > 0 ? (uint8_t)value : 0;
        }
    }

    /* Línea de combustible: casi continua, pero con huecos que hacen latir
     * la base y evitan una franja blanca uniforme. */
    for (int x = 0; x < W; x++) {
        int fuel = RND(100) < 74 ? 28 + (int)RND(9)
                                 : (int)RND(14);
        heat[H - 1][x] = (uint8_t)fuel;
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
                heat[y][x] = (uint8_t)(14 + RND(15));
            }
        }
    }

    for (int y = y0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            int h = heat[y][x];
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
/* MODO: fireworks                                                     */
/* ------------------------------------------------------------------ */
typedef struct { float x, y, vx, vy, target_y; uint8_t family, active; } Rocket;
typedef struct {
    float x, y, vx, vy;
    uint8_t life, max_life, family, active;
} Spark;
#define NROCKETS 6
#define NSPARKS 240
static Rocket rockets[NROCKETS];
static Spark sparks[NSPARKS];
static int rocket_cooldown;

static void rocket_launch(void)
{
    for (int i = 0; i < NROCKETS; i++) {
        Rocket *r = &rockets[i];
        if (r->active)
            continue;
        r->x = rnd_range(0.15f, 0.85f) * (float)W;
        r->y = (float)(H - 1);
        r->vx = rnd_range(-0.25f, 0.25f);
        r->vy = rnd_range(-1.40f, -0.90f);
        r->target_y = rnd_range(0.18f, 0.48f) * (float)H;
        r->family = (uint8_t)RND(6);
        r->active = 1;
        return;
    }
}

static void rocket_explode(const Rocket *r)
{
    int n = 36 + (int)RND(13), made = 0;
    for (int i = 0; i < NSPARKS && made < n; i++) {
        Spark *s = &sparks[i];
        if (s->active)
            continue;
        int angle = made * 256 / n + (int)RND(5) - 2;
        float speed = rnd_range(0.35f, 1.35f);
        s->x = r->x;
        s->y = r->y;
        s->vx = lut_cos(angle) * speed * 2.0f; /* celdas ~2:1 */
        s->vy = lut_sin(angle) * speed;
        s->max_life = (uint8_t)(14 + RND(13));
        s->life = s->max_life;
        s->family = r->family;
        s->active = 1;
        made++;
    }
}

static void fireworks_init(void)
{
    clear_current();
    memset(rockets, 0, sizeof rockets);
    memset(sparks, 0, sizeof sparks);
    rocket_launch();
    if (W >= 60)
        rocket_launch();
    rocket_cooldown = 5;
}

static void fireworks_step(void)
{
    if (--rocket_cooldown <= 0) {
        rocket_launch();
        rocket_cooldown = 4 + (int)RND(10);
    }

    for (int i = 0; i < NROCKETS; i++) {
        Rocket *r = &rockets[i];
        if (!r->active)
            continue;
        r->x += r->vx;
        r->y += r->vy;
        if (r->y <= r->target_y || r->y <= 1.0f) {
            r->active = 0;
            rocket_explode(r);
            continue;
        }
        int x = (int)r->x, y = (int)r->y;
        int head = r->vx > 0.12f ? 5 : r->vx < -0.12f ? 6 : 4;
        plot(x, y + 2, FIREWORKS_GLYPH_BASE + 8, COLOR_ROCKET_BASE + 2);
        plot(x, y + 1, FIREWORKS_GLYPH_BASE + 7, COLOR_ROCKET_BASE + 1);
        plot(x, y, FIREWORKS_GLYPH_BASE + head, COLOR_ROCKET_BASE);
    }

    for (int i = 0; i < NSPARKS; i++) {
        Spark *s = &sparks[i];
        if (!s->active)
            continue;
        s->x += s->vx;
        s->y += s->vy;
        s->vx *= 0.94f;
        s->vy = s->vy * 0.94f + 0.06f;
        /* Por encima del borde superior la gravedad puede devolverla. */
        if (--s->life == 0 || s->x < 0.0f || s->x >= (float)W ||
            s->y >= (float)H) {
            s->active = 0;
            continue;
        }
        if (s->y < 0.0f)
            continue;
        int stage = 3 - s->life * 4 / (s->max_life + 1);
        plot((int)s->x, (int)s->y, FIREWORKS_GLYPH_BASE + stage,
             COLOR_SPARK_BASE + s->family * 4 + stage);
    }
}

/* ------------------------------------------------------------------ */
/* MODO: rain                                                          */
/* ------------------------------------------------------------------ */
typedef struct { float y, vy; int16_t x, splat_y; uint8_t depth; } RainDrop;
typedef struct { int16_t x, y; uint8_t age, active; } Ripple;
#define NRAINDROPS 128
#define NRIPPLES 32
#define RIPPLE_AGES 4
static RainDrop raindrops[NRAINDROPS];
static Ripple ripples[NRIPPLES];
static int raindrop_count;

static void raindrop_spawn(RainDrop *d)
{
    static const float speed[3][2] = {
        { 0.45f, 0.65f }, { 0.85f, 1.15f }, { 1.40f, 1.90f }
    };
    int p = (int)RND(100), top = H * 72 / 100;
    d->depth = p < 40 ? 0 : p < 75 ? 1 : 2;
    d->vy = rnd_range(speed[d->depth][0], speed[d->depth][1]);
    d->x = (int16_t)RND(W);
    d->splat_y = (int16_t)(top + (int)RND(H - top));
    d->y = -(float)RND(6);
}

static void rain_init(void)
{
    clear_current();
    memset(ripples, 0, sizeof ripples);
    raindrop_count = clampi(W * 3 / 4, 20, NRAINDROPS);
    for (int i = 0; i < raindrop_count; i++) {
        raindrop_spawn(&raindrops[i]);
        raindrops[i].y = rndf() * (float)raindrops[i].splat_y;
    }
}

static void ripple_spawn(int x, int y)
{
    for (int i = 0; i < NRIPPLES; i++) {
        if (!ripples[i].active) {
            ripples[i] = (Ripple){ (int16_t)x, (int16_t)y, 0, 1 };
            return;
        }
    }
}

static void rain_step(void)
{
    for (int i = 0; i < NRIPPLES; i++) {
        Ripple *r = &ripples[i];
        if (!r->active)
            continue;
        int color = COLOR_RAIN_BASE + 4 + r->age;
        switch (r->age) {
        case 0: plot(r->x, r->y, RAIN_GLYPH_BASE + 3, color); break;
        case 1: plot(r->x, r->y, RAIN_GLYPH_BASE + 4, color); break;
        case 2:
            plot(r->x - 1, r->y, RAIN_GLYPH_BASE + 5, color);
            plot(r->x + 1, r->y, RAIN_GLYPH_BASE + 6, color);
            break;
        default:
            plot(r->x - 2, r->y, RAIN_GLYPH_BASE + 7, color);
            plot(r->x + 2, r->y, RAIN_GLYPH_BASE + 7, color);
            break;
        }
        if (++r->age >= RIPPLE_AGES)
            r->active = 0;
    }

    for (int i = 0; i < raindrop_count; i++) {
        RainDrop *d = &raindrops[i];
        d->y += d->vy;
        if (d->y >= (float)d->splat_y) {
            ripple_spawn(d->x, d->splat_y);
            raindrop_spawn(d);
        }
    }

    /* De lejos a cerca: las gotas próximas tapan a las del fondo. */
    for (int depth = 0; depth < 3; depth++) {
        for (int i = 0; i < raindrop_count; i++) {
            const RainDrop *d = &raindrops[i];
            if (d->depth != depth || d->y < 0.0f)
                continue;
            if (depth == 2)
                plot(d->x, (int)d->y - 1, RAIN_GLYPH_BASE + 1,
                     COLOR_RAIN_BASE + 3);
            plot(d->x, (int)d->y, RAIN_GLYPH_BASE + depth,
                 COLOR_RAIN_BASE + depth);
        }
    }
}

/* ------------------------------------------------------------------ */
/* MODO: boids — bandada de Reynolds                                   */
/* ------------------------------------------------------------------ */
/* Velocidades y distancias usan una métrica isótropa (1 fila = 2
 * columnas); solo al integrar y pintar se vuelve a celdas. */
typedef struct { float x, y, vx, vy; int16_t px, py; uint8_t group; } Boid;
#define NBOIDS 64
#define BOID_MIN_SPEED 0.55f
#define BOID_MAX_SPEED 1.35f
static Boid boids[NBOIDS];
static int boid_count;

static void boids_init(void)
{
    clear_current();
    boid_count = clampi(W * H / 70, 16, NBOIDS);
    int centers = 2 + (int)RND(2);
    float cx[3], cy[3];
    for (int i = 0; i < centers; i++) {
        cx[i] = rnd_range(0.2f, 0.8f) * (float)W;
        cy[i] = rnd_range(0.2f, 0.8f) * (float)H;
    }
    for (int i = 0; i < boid_count; i++) {
        Boid *b = &boids[i];
        int angle = (int)RND(256);
        b->x = clampf(cx[i % centers] + rnd_range(-8.0f, 8.0f),
                      0.0f, (float)(W - 1));
        b->y = clampf(cy[i % centers] + rnd_range(-4.0f, 4.0f),
                      0.0f, (float)(H - 1));
        b->vx = lut_cos(angle) * 0.9f;
        b->vy = lut_sin(angle) * 0.9f;
        b->px = (int16_t)b->x;
        b->py = (int16_t)b->y;
        b->group = (uint8_t)(i % 3);
    }
}

static int boid_heading(const Boid *b)
{
    float ax = b->vx < 0.0f ? -b->vx : b->vx;
    float ay = b->vy < 0.0f ? -b->vy : b->vy;
    if (ax > 2.0f * ay) return b->vx >= 0.0f ? 0 : 1;
    if (ay > 2.0f * ax) return b->vy >= 0.0f ? 2 : 3;
    if (b->vx >= 0.0f)  return b->vy < 0.0f ? 4 : 5;
    return b->vy >= 0.0f ? 6 : 7;
}

/* Empuje hacia dentro, creciente al acercarse al borde: la bandada gira
 * antes de tocarlo en vez de deslizarse por él. */
static float boid_edge_push(float pos, float last, float margin)
{
    if (margin > last * 0.25f)
        margin = last * 0.25f;
    if (pos < margin)
        return 0.35f * (margin - pos) / margin;
    if (pos > last - margin)
        return -0.35f * (pos - last + margin) / margin;
    return 0.0f;
}

static void boids_step(void)
{
    static float ax[NBOIDS], ay[NBOIDS];

    for (int i = 0; i < boid_count; i++) {
        const Boid *b = &boids[i];
        float sep_x = 0.0f, sep_y = 0.0f;
        float sum_x = 0.0f, sum_y = 0.0f, sum_vx = 0.0f, sum_vy = 0.0f;
        int neighbors = 0;
        for (int j = 0; j < boid_count; j++) {
            if (j == i)
                continue;
            float dx = boids[j].x - b->x;
            float dy = (boids[j].y - b->y) * 2.0f;
            float d2 = dx * dx + dy * dy;
            if (d2 >= 121.0f)
                continue;
            neighbors++;
            sum_x += dx;
            sum_y += dy;
            sum_vx += boids[j].vx;
            sum_vy += boids[j].vy;
            if (d2 < 10.24f) {
                float inv = 1.0f / (d2 + 0.1f);
                sep_x -= dx * inv;
                sep_y -= dy * inv;
            }
        }

        ax[i] = sep_x * 0.18f + rnd_range(-0.02f, 0.02f);
        ay[i] = sep_y * 0.18f + rnd_range(-0.02f, 0.02f);
        if (neighbors) {
            float inv = 1.0f / (float)neighbors;
            ax[i] += (sum_vx * inv - b->vx) * 0.07f + sum_x * inv * 0.015f;
            ay[i] += (sum_vy * inv - b->vy) * 0.07f + sum_y * inv * 0.015f;
        }
        ax[i] += boid_edge_push(b->x, (float)(W - 1), 10.0f);
        ay[i] += boid_edge_push(b->y, (float)(H - 1), 5.0f);
    }

    for (int i = 0; i < boid_count; i++) {
        Boid *b = &boids[i];
        b->px = (int16_t)b->x;
        b->py = (int16_t)b->y;
        b->vx += ax[i];
        b->vy += ay[i];
        float speed = fast_sqrt(b->vx * b->vx + b->vy * b->vy);
        if (speed < 0.001f) {
            b->vx = BOID_MIN_SPEED;
            b->vy = 0.0f;
        } else if (speed < BOID_MIN_SPEED || speed > BOID_MAX_SPEED) {
            float k = (speed < BOID_MIN_SPEED ? BOID_MIN_SPEED
                                              : BOID_MAX_SPEED) / speed;
            b->vx *= k;
            b->vy *= k;
        }
        b->x = clampf(b->x + b->vx, 0.0f, (float)(W - 1));
        b->y = clampf(b->y + b->vy * 0.5f, 0.0f, (float)(H - 1));
    }

    for (int i = 0; i < boid_count; i++) {
        const Boid *b = &boids[i];
        if (b->px != (int)b->x || b->py != (int)b->y)
            plot(b->px, b->py, BOIDS_GLYPH_BASE + 8,
                 COLOR_BOIDS_BASE + 3 + b->group);
    }
    for (int i = 0; i < boid_count; i++) {
        const Boid *b = &boids[i];
        plot((int)b->x, (int)b->y, BOIDS_GLYPH_BASE + boid_heading(b),
             COLOR_BOIDS_BASE + b->group);
    }
}

/* ------------------------------------------------------------------ */
/* MODO: torus — toroide 3D en malla, con z-buffer y luz direccional   */
/* ------------------------------------------------------------------ */
/* Rasterizar triángulos cuesta según las celdas cubiertas y no deja
 * huecos; una nube de puntos necesita muchos más cálculos para lo mismo. */
#define TORUS_R1 1.0f /* radio del tubo */
#define TORUS_R2 2.0f /* radio del anillo */
#define TORUS_K2 5.0f /* distancia a la cámara */
#define TORUS_NTHETA 24
#define TORUS_NPHI 48
typedef struct { float x, y, ooz, light; } TorusVertex;
static float torus_zbuf[MAXH][MAXW];
static float torus_a, torus_b, torus_k1; /* k1: escala vertical */

static void torus_init(void)
{
    clear_current();
    torus_a = (float)RND(256);
    torus_b = (float)RND(256);

    /* La perspectiva proyecta el radio exterior hasta 0,75*k1, así que 0,36
     * deja el toroide dentro de la pantalla en cualquier orientación. */
    float scale = (float)H < (float)W * 0.5f ? (float)H : (float)W * 0.5f;
    torus_k1 = 0.36f * scale * TORUS_K2 / (TORUS_R1 + TORUS_R2);
}

static int ceil_int(float v)
{
    int i = (int)v;
    return (float)i < v ? i + 1 : i;
}

static void torus_triangle(const TorusVertex *a, const TorusVertex *b,
                           const TorusVertex *c)
{
    float abx = b->x - a->x, aby = b->y - a->y;
    float acx = c->x - a->x, acy = c->y - a->y;
    float area = abx * acy - aby * acx;
    if (area <= 1e-6f)
        return; /* de espaldas a la cámara, o degenerado */

    /* Gradientes de profundidad y luz, lineales en pantalla. */
    float inv = 1.0f / area;
    float abz = b->ooz - a->ooz, acz = c->ooz - a->ooz;
    float abl = b->light - a->light, acl = c->light - a->light;
    float zx = (abz * acy - acz * aby) * inv, zy = (acz * abx - abz * acx) * inv;
    float lx = (abl * acy - acl * aby) * inv, ly = (acl * abx - abl * acx) * inv;

    const TorusVertex *v[3] = { a, b, c };
    float top = a->y, bottom = a->y;
    for (int i = 1; i < 3; i++) {
        if (v[i]->y < top) top = v[i]->y;
        if (v[i]->y > bottom) bottom = v[i]->y;
    }
    int y0 = clampi(ceil_int(top), 0, H), y1 = clampi(ceil_int(bottom), 0, H);
    for (int y = y0; y < y1; y++) {
        /* Tramo horizontal: cruce de la fila con las aristas. */
        float left = (float)W, right = -1.0f, fy = (float)y;
        for (int i = 0; i < 3; i++) {
            const TorusVertex *p = v[i], *q = v[(i + 1) % 3];
            if ((p->y <= fy) == (q->y <= fy))
                continue;
            float x = p->x + (fy - p->y) * (q->x - p->x) / (q->y - p->y);
            if (x < left) left = x;
            if (x > right) right = x;
        }
        int x0 = clampi(ceil_int(left), 0, W), x1 = clampi(ceil_int(right), 0, W);
        float z = a->ooz + ((float)x0 - a->x) * zx + (fy - a->y) * zy;
        float l = a->light + ((float)x0 - a->x) * lx + (fy - a->y) * ly;
        for (int x = x0; x < x1; x++, z += zx, l += lx) {
            if (z <= torus_zbuf[y][x])
                continue;
            torus_zbuf[y][x] = z;
            int level = l > 0.0f ? clampi((int)(l * 8.0f), 1, 11) : 0;
            cur_v[y][x] = (uint8_t)(TORUS_GLYPH_BASE + level);
            cur_c[y][x] = (uint8_t)(COLOR_TORUS_BASE + level);
        }
    }
}

static void torus_step(void)
{
    static TorusVertex mesh[TORUS_NTHETA][TORUS_NPHI];
    float sin_phi[TORUS_NPHI], cos_phi[TORUS_NPHI];

    for (int y = 0; y < H; y++)
        memset(torus_zbuf[y], 0, (size_t)W * sizeof torus_zbuf[y][0]);

    float sa = lut_sin((int)torus_a), ca = lut_cos((int)torus_a);
    float sb = lut_sin((int)torus_b), cb = lut_cos((int)torus_b);

    for (int p = 0; p < TORUS_NPHI; p++) {
        float phi = (float)p * 256.0f / TORUS_NPHI;
        sin_phi[p] = lerp_sin(phi);
        cos_phi[p] = lerp_sin(phi + 64.0f);
    }
    for (int t = 0; t < TORUS_NTHETA; t++) {
        float theta = (float)t * 256.0f / TORUS_NTHETA;
        float st = lerp_sin(theta), ct = lerp_sin(theta + 64.0f);
        float ring = TORUS_R2 + TORUS_R1 * ct, tube = TORUS_R1 * st;
        for (int p = 0; p < TORUS_NPHI; p++) {
            float sp = sin_phi[p], cp = cos_phi[p];
            float x = ring * (cb * cp + sa * sb * sp) - tube * ca * sb;
            float y = ring * (sb * cp - sa * cb * sp) + tube * ca * cb;
            float z = ca * ring * sp + tube * sa;
            float ooz = 1.0f / (TORUS_K2 + z);
            mesh[t][p] = (TorusVertex){
                (float)W * 0.5f + 2.0f * torus_k1 * ooz * x,
                (float)H * 0.5f - torus_k1 * ooz * y,
                ooz,
                /* normal · (0, 1, -1): luz desde arriba y desde la cámara */
                cp * ct * sb - ca * ct * sp - sa * st +
                    cb * (ca * st - ct * sa * sp)
            };
        }
    }

    for (int t = 0; t < TORUS_NTHETA; t++) {
        const TorusVertex *r0 = mesh[t], *r1 = mesh[(t + 1) % TORUS_NTHETA];
        for (int p = 0; p < TORUS_NPHI; p++) {
            int q = (p + 1) % TORUS_NPHI;
            torus_triangle(&r0[p], &r1[p], &r1[q]);
            torus_triangle(&r0[p], &r1[q], &r0[q]);
        }
    }

    torus_a += 2.6f;
    torus_b += 1.3f;
    if (torus_a >= 256.0f) torus_a -= 256.0f;
    if (torus_b >= 256.0f) torus_b -= 256.0f;
}

/* ------------------------------------------------------------------ */
/* MODO: ant — hormigas de Langton sobre rejilla toroidal              */
/* ------------------------------------------------------------------ */
typedef struct { int x, y, dir; } Ant; /* dir: 0=N, 1=E, 2=S, 3=O */
#define NANTS 4
#define ANT_STEPS_MAX 24000
static Ant ants[NANTS];
static uint8_t ant_grid[MAXH][MAXW]; /* 0 = vacía, 1..4 = hormiga + 1 */
static int ant_count, ant_steps_per_frame;
static uint32_t ant_total_steps;

static void ant_init(void)
{
    clear_current();
    memset(ant_grid, 0, sizeof ant_grid);
    ant_total_steps = 0;
    ant_count = W * H < 1200 ? 2 : NANTS;
    ant_steps_per_frame = clampi(W * H / 250, 8, 24);
    for (int i = 0; i < ant_count; i++) {
        /* 0 y 1 en diagonal, para que con dos hormigas queden separadas. */
        int right = i == 1 || i == 2, low = i == 1 || i == 3;
        ants[i].x = clampi(W * (1 + right) / 3 + (int)RND(5) - 2, 0, W - 1);
        ants[i].y = clampi(H * (1 + low) / 3 + (int)RND(5) - 2, 0, H - 1);
        ants[i].dir = i;
    }
}

static void ant_paint_cell(int x, int y)
{
    int owner = ant_grid[y][x];
    if (owner)
        plot(x, y, ANT_GLYPH_BASE, COLOR_ANT_BASE + owner - 1);
    else
        plot(x, y, 0, 0);
}

static void ant_step(void)
{
    if (ant_total_steps >= ANT_STEPS_MAX) {
        ant_init();
        return;
    }

    /* Quita las cabezas del frame anterior. */
    for (int i = 0; i < ant_count; i++)
        ant_paint_cell(ants[i].x, ants[i].y);

    for (int step = 0; step < ant_steps_per_frame; step++) {
        for (int i = 0; i < ant_count; i++) {
            Ant *a = &ants[i];
            uint8_t *cell = &ant_grid[a->y][a->x];
            a->dir = (a->dir + (*cell ? 3 : 1)) & 3;
            *cell = *cell ? 0 : (uint8_t)(i + 1);
            ant_paint_cell(a->x, a->y);
            /* DX/DY empiezan en el este; dir empieza en el norte. */
            a->x = (a->x + DX[(a->dir + 3) & 3] + W) % W;
            a->y = (a->y + DY[(a->dir + 3) & 3] + H) % H;
        }
    }
    ant_total_steps += (uint32_t)ant_steps_per_frame;

    for (int i = 0; i < ant_count; i++)
        plot(ants[i].x, ants[i].y, ANT_GLYPH_BASE + 1 + ants[i].dir,
             COLOR_ANT_BASE + 4 + i);
}

/* ------------------------------------------------------------------ */
/* MODO: slime — moho Physarum que teje redes                          */
/* ------------------------------------------------------------------ */
/* Cada célula huele el rastro en tres puntos por delante, gira hacia el
 * más intenso, avanza y deja más rastro; este se difumina y evapora. */
typedef struct { float x, y; uint8_t heading; } SlimeCell;
#define SLIME_MAX 8000
#define SLIME_FOOD_MAX 12
#define SLIME_LEVELS 7
#define SLIME_SATURATION 4.0f
#define SLIME_CROWDED 4.5f
static SlimeCell slime[SLIME_MAX];
/* Rejilla con un marco de ceros para difuminar sin comprobar bordes. */
static float slime_grid[2][MAXH + 2][MAXW + 2];
static float (*slime_trail)[MAXW + 2], (*slime_next)[MAXW + 2];
static uint8_t slime_level[MAXH][MAXW];
static int slime_food[SLIME_FOOD_MAX][2];
static int slime_count, slime_food_count;
static unsigned long slime_frame;

static void slime_place_food(int i)
{
    slime_food[i][0] = (int)RND(W);
    slime_food[i][1] = (int)RND(H);
}

static void slime_init(void)
{
    clear_current();
    memset(slime_grid, 0, sizeof slime_grid);
    memset(slime_level, 0, sizeof slime_level);
    slime_trail = slime_grid[0];
    slime_next = slime_grid[1];
    slime_frame = 0;
    slime_count = clampi(W * H / 9, 40, SLIME_MAX);
    slime_food_count = clampi(3 + W * H / 1500, 3, SLIME_FOOD_MAX);
    for (int i = 0; i < slime_food_count; i++)
        slime_place_food(i);

    /* Brota de un disco central, cada célula mirando hacia fuera. */
    float radius = 0.35f * ((float)H < (float)W * 0.5f ? (float)H
                                                       : (float)W * 0.5f);
    for (int i = 0; i < slime_count; i++) {
        SlimeCell *s = &slime[i];
        float r = radius * fast_sqrt(rndf());
        s->heading = (uint8_t)RND(256);
        s->x = (float)W * 0.5f + lut_cos(s->heading) * r * 2.0f;
        s->y = (float)H * 0.5f + lut_sin(s->heading) * r;
    }
}

static float wrapf(float v, float size)
{
    if (v < 0.0f)
        v += size;
    /* La suma puede redondear justo a size. */
    return v >= size ? v - size : v;
}

static float slime_smell(const SlimeCell *s, int angle)
{
    float x = s->x + lut_cos(angle) * 7.0f;
    float y = s->y + lut_sin(angle) * 3.5f;
    if (x < 0.0f || x >= (float)W || y < 0.0f || y >= (float)H)
        return -1.0f;
    /* El olfato se satura: si no, una sola vena acabaría con todas. */
    float smell = slime_trail[(int)y + 1][(int)x + 1];
    return smell < SLIME_SATURATION ? smell : SLIME_SATURATION;
}

static void slime_step(void)
{
    static const float thresholds[SLIME_LEVELS] = {
        0.9f, 1.7f, 2.9f, 4.6f, 7.0f, 10.5f, 16.0f
    };

    /* La comida cambia de sitio y obliga a la red a reorganizarse. */
    if (++slime_frame % 120 == 0)
        slime_place_food((int)RND(slime_food_count));
    for (int i = 0; i < slime_food_count; i++)
        slime_trail[slime_food[i][1] + 1][slime_food[i][0] + 1] += 12.0f;

    for (int i = 0; i < slime_count; i++) {
        SlimeCell *s = &slime[i];
        /* Mueren, sobre todo donde hay demasiadas, y brotan en otro sitio.
         * Así la red se renueva en vez de acabar en cuatro líneas rectas. */
        float here = slime_trail[(int)s->y + 1][(int)s->x + 1];
        if (RND(here > SLIME_CROWDED ? 25 : 250) == 0) {
            s->x = rndf() * (float)W;
            s->y = rndf() * (float)H;
        }
        float ahead = slime_smell(s, s->heading);
        float left = slime_smell(s, s->heading - 24);
        float right = slime_smell(s, s->heading + 24);
        int turn = 16 + (int)RND(12);
        if (ahead < left && ahead < right)
            s->heading = (uint8_t)(s->heading + (RND(2) ? turn : -turn));
        else if (left > ahead)
            s->heading = (uint8_t)(s->heading - turn);
        else if (right > ahead)
            s->heading = (uint8_t)(s->heading + turn);
        float x = s->x + lut_cos(s->heading) * 1.1f;
        float y = s->y + lut_sin(s->heading) * 0.55f;
        if (x < 0.0f || x >= (float)W || y < 0.0f || y >= (float)H) {
            s->heading = (uint8_t)RND(256);
            continue;
        }
        s->x = x;
        s->y = y;
        slime_trail[(int)s->y + 1][(int)s->x + 1] += 1.0f;
    }

    for (int y = 1; y <= H; y++) {
        const float *up = slime_trail[y - 1], *mid = slime_trail[y];
        const float *down = slime_trail[y + 1];
        float *out = slime_next[y];
        /* Más difusión en horizontal: una celda es el doble de alta. */
        for (int x = 1; x <= W; x++)
            out[x] = 0.89f * (0.64f * mid[x] + 0.12f * (mid[x - 1] + mid[x + 1]) +
                              0.06f * (up[x] + down[x]));
    }
    float (*swap)[MAXW + 2] = slime_trail;
    slime_trail = slime_next;
    slime_next = swap;

    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            /* Con histéresis: sin ella, las celdas en el límite entre dos
             * niveles parpadearían en cada frame. */
            float t = slime_trail[y + 1][x + 1];
            int level = slime_level[y][x];
            while (level < SLIME_LEVELS && t >= thresholds[level])
                level++;
            while (level > 0 && t < thresholds[level - 1] * 0.75f)
                level--;
            slime_level[y][x] = (uint8_t)level;
            if (level) {
                cur_v[y][x] = (uint8_t)(SLIME_GLYPH_BASE + level - 1);
                cur_c[y][x] = (uint8_t)(COLOR_SLIME_BASE + level - 1);
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* MODO: fireflies — luciérnagas que acaban latiendo a la vez          */
/* ------------------------------------------------------------------ */
/* Osciladores acoplados por pulsos: ver un destello cercano adelanta el
 * propio. El orden surge solo; al alcanzarlo, un susto lo deshace. */
typedef struct { float x, y, phase, rate; uint8_t heading, age; } Firefly;
#define NFIREFLIES 240
#define FIREFLY_PULL 0.35f  /* más = se sincronizan antes */
#define FIREFLY_DARK 9      /* frames que tarda en apagarse */
#define GRASS_MAX 5
static Firefly fireflies[NFIREFLIES];
static uint8_t grass_height[MAXW], grass_blade[MAXW], grass_light[MAXW];
static int firefly_count, firefly_calm, firefly_scare;
static float firefly_reach; /* columnas a las que se ve un destello */
static float firefly_push;  /* adelanto por destello visto */

static void fireflies_scatter(void)
{
    for (int i = 0; i < firefly_count; i++) {
        fireflies[i].phase = rndf();
        fireflies[i].heading = (uint8_t)RND(256);
    }
    firefly_calm = 0;
}

static void fireflies_init(void)
{
    clear_current();
    firefly_count = clampi(W * H / 45, 16, NFIREFLIES);
    firefly_scare = 0;
    /* El empujón se reparte entre las vecinas que caben en el alcance, para
     * que tarden parecido en sincronizarse en cualquier tamaño. */
    firefly_reach = 18.0f + (float)W * 0.12f;
    float seen = (float)firefly_count * 3.14f * firefly_reach * firefly_reach /
                 ((float)W * (float)H * 2.0f);
    firefly_push = 1.0f + FIREFLY_PULL / clampf(seen, 4.0f, (float)NFIREFLIES);
    for (int i = 0; i < firefly_count; i++) {
        Firefly *f = &fireflies[i];
        f->x = rndf() * (float)W;
        f->y = rndf() * (float)H;
        f->rate = rnd_range(0.038f, 0.040f); /* un destello cada ~26 frames */
        f->age = FIREFLY_DARK;
    }
    fireflies_scatter();

    int tallest = clampi(H / 7, 1, GRASS_MAX);
    int clump = 1 + (int)RND(tallest);
    for (int x = 0; x < W; x++) {
        if (RND(3) == 0)
            clump = clampi(clump + (int)RND(3) - 1, 1, tallest);
        grass_height[x] = (uint8_t)RND(clump + 1);
        grass_blade[x] = (uint8_t)RND(3);
    }
    memset(grass_light, 0, sizeof grass_light);
}

/* Orden de Kuramoto al cuadrado: 0 = cada una a lo suyo, 1 = al unísono. */
static float fireflies_order(void)
{
    float sx = 0.0f, sy = 0.0f, n = (float)firefly_count;
    for (int i = 0; i < firefly_count; i++) {
        int a = (int)(fireflies[i].phase * 256.0f);
        sx += lut_cos(a);
        sy += lut_sin(a);
    }
    return (sx * sx + sy * sy) / (n * n);
}

static void fireflies_step(void)
{
    static uint8_t flashed[NFIREFLIES];

    for (int i = 0; i < firefly_count; i++) {
        Firefly *f = &fireflies[i];
        f->phase += f->rate;
        flashed[i] = f->phase >= 1.0f;
        if (flashed[i]) {
            f->phase -= 1.0f;
            f->age = 0;
        } else if (f->age < FIREFLY_DARK) {
            f->age++;
        }

        float speed = firefly_scare ? 0.9f : 0.12f;
        f->heading = (uint8_t)(f->heading + (int)RND(17) - 8);
        f->x = wrapf(f->x + lut_cos(f->heading) * speed, (float)W);
        f->y = wrapf(f->y + lut_sin(f->heading) * speed * 0.5f, (float)H);
    }
    if (firefly_scare)
        firefly_scare--;

    for (int i = 0; i < firefly_count; i++) {
        if (!flashed[i])
            continue;
        for (int j = 0; j < firefly_count; j++) {
            Firefly *g = &fireflies[j];
            float dx = g->x - fireflies[i].x;
            float dy = (g->y - fireflies[i].y) * 2.0f;
            if (flashed[j] ||
                dx * dx + dy * dy > firefly_reach * firefly_reach)
                continue;
            /* Justo tras destellar son ciegas; luego, cuanto más cerca del
             * siguiente destello, mayor es el empujón. */
            if (g->phase > 0.25f)
                g->phase = clampf(g->phase * firefly_push, 0.0f, 0.999f);
        }
    }

    if (fireflies_order() > 0.85f && ++firefly_calm > 180) {
        fireflies_scatter();
        firefly_scare = 14;
    }

    for (int x = 0; x < W; x++)
        if (grass_light[x])
            grass_light[x]--;
    for (int i = 0; i < firefly_count; i++) {
        const Firefly *f = &fireflies[i];
        if (f->age > 1 || f->y < (float)H * 0.6f)
            continue;
        for (int x = (int)f->x - 5; x <= (int)f->x + 5; x++)
            if (x >= 0 && x < W)
                grass_light[x] = 5;
    }
    for (int x = 0; x < W; x++) {
        int shade = (grass_light[x] + 1) / 2; /* 0..3 */
        for (int k = 0; k < grass_height[x]; k++) {
            int tip = k == grass_height[x] - 1;
            plot(x, H - 1 - k, FIREFLY_GLYPH_BASE + (tip ? 4 + grass_blade[x] : 7),
                 COLOR_GRASS_BASE + shade);
        }
    }

    /* Halo primero, cuerpos después. */
    for (int i = 0; i < firefly_count; i++) {
        const Firefly *f = &fireflies[i];
        if (f->age > 2)
            continue;
        int x = (int)f->x, y = (int)f->y;
        plot(x - 1, y, FIREFLY_GLYPH_BASE + 3, COLOR_FIREFLY_BASE + 3);
        plot(x + 1, y, FIREFLY_GLYPH_BASE + 3, COLOR_FIREFLY_BASE + 3);
        if (f->age < 2) {
            plot(x, y - 1, FIREFLY_GLYPH_BASE + 3, COLOR_FIREFLY_BASE + 3);
            plot(x, y + 1, FIREFLY_GLYPH_BASE + 3, COLOR_FIREFLY_BASE + 3);
        }
    }
    for (int i = 0; i < firefly_count; i++) {
        static const uint8_t glyph[FIREFLY_DARK + 1] = { 0, 0, 1, 1, 2, 2, 3, 3, 3, 3 };
        static const uint8_t tone[FIREFLY_DARK + 1] = { 0, 0, 1, 1, 2, 2, 3, 3, 4, 5 };
        const Firefly *f = &fireflies[i];
        plot((int)f->x, (int)f->y, FIREFLY_GLYPH_BASE + glyph[f->age],
             COLOR_FIREFLY_BASE + tone[f->age]);
    }
}

/* ------------------------------------------------------------------ */
/* MODO: jellyfish — medusas a la deriva                               */
/* ------------------------------------------------------------------ */
typedef struct { float x, y, px, py; } JellyNode;
#define NJELLIES 8
#define JELLY_ARMS 6
#define JELLY_NODES 12
#define NPLANKTON 90
typedef struct {
    float x, y, vx, vy; /* centro del borde de la campana */
    float size;         /* semiancho en reposo, en columnas */
    float phase, rate;  /* 0..1: contracción y después reposo */
    uint8_t family, arms, nodes;
    JellyNode arm[JELLY_ARMS][JELLY_NODES];
} Jelly;
typedef struct { float x, y, vy; uint8_t tone; } Plankton;
static Jelly jellies[NJELLIES];
static Plankton plankton[NPLANKTON];
static int jelly_count, plankton_count;
static float jelly_current; /* fase de la corriente, en unidades de LUT */

/* 0 = campana abierta, 1 = contraída: cierra deprisa y abre despacio. */
static float jelly_squeeze(const Jelly *j)
{
    float p = j->phase;
    return p < 0.25f ? lerp_sin(p * 256.0f)
                     : 0.5f + 0.5f * lerp_sin(64.0f + (p - 0.25f) * 170.6f);
}

static void jelly_shape(const Jelly *j, float *rx, float *ry)
{
    float squeeze = jelly_squeeze(j);
    *rx = j->size * (1.0f - 0.28f * squeeze);
    *ry = j->size * (0.50f + 0.14f * squeeze);
}

static float jelly_arm_x(const Jelly *j, int arm, float rx)
{
    float t = j->arms > 1 ? (float)arm / (float)(j->arms - 1) : 0.5f;
    return j->x + (t * 2.0f - 1.0f) * rx * 0.72f;
}

static void jelly_spawn(Jelly *j, int initial)
{
    float largest = clampf((float)(H < W / 2 ? H : W / 2) * 0.34f, 3.0f, 13.0f);
    j->size = largest * rnd_range(0.45f, 1.0f);
    j->family = (uint8_t)RND(5);
    j->arms = (uint8_t)clampi((int)(j->size * 0.6f) + 1, 3, JELLY_ARMS);
    j->nodes = (uint8_t)clampi((int)(j->size * 1.1f), 3, JELLY_NODES);
    j->phase = rndf();
    j->rate = rnd_range(0.022f, 0.030f) * clampf(8.0f / j->size, 0.8f, 1.4f);
    /* De varios sitios al azar, el más alejado de las demás. */
    float best = -1.0f;
    for (int tries = 0; tries < 5; tries++) {
        float x = rnd_range(0.10f, 0.90f) * (float)W, gap = (float)W;
        for (int i = 0; i < jelly_count; i++) {
            float d = jellies[i].x > x ? jellies[i].x - x : x - jellies[i].x;
            if (&jellies[i] != j && d < gap)
                gap = d;
        }
        if (gap > best) {
            best = gap;
            j->x = x;
        }
    }
    j->y = initial ? rndf() * (float)H : (float)H + j->size * 0.7f + 1.0f;
    j->vx = rnd_range(-0.05f, 0.05f);
    j->vy = 0.0f;
    float rx, ry;
    jelly_shape(j, &rx, &ry);
    for (int a = 0; a < j->arms; a++) {
        for (int n = 0; n < j->nodes; n++) {
            JellyNode *k = &j->arm[a][n];
            k->x = k->px = jelly_arm_x(j, a, rx);
            k->y = k->py = j->y + (float)n;
        }
    }
}

static void jellyfish_init(void)
{
    clear_current();
    jelly_current = 0.0f;
    jelly_count = clampi(W * H / 650, 3, NJELLIES);
    plankton_count = clampi(W * H / 130, 6, NPLANKTON);
    for (int i = 0; i < jelly_count; i++) {
        jelly_spawn(&jellies[i], 1);
        /* Repartidas en franjas, para no arrancar amontonadas. */
        jellies[i].x = ((float)i + rnd_range(0.25f, 0.75f)) * (float)W /
                       (float)jelly_count;
        float rx, ry;
        jelly_shape(&jellies[i], &rx, &ry);
        for (int a = 0; a < jellies[i].arms; a++)
            for (int n = 0; n < jellies[i].nodes; n++)
                jellies[i].arm[a][n].x = jellies[i].arm[a][n].px =
                    jelly_arm_x(&jellies[i], a, rx);
    }
    for (int i = 0; i < plankton_count; i++)
        plankton[i] = (Plankton){ rndf() * (float)W, rndf() * (float)H,
                                  rnd_range(0.02f, 0.07f), (uint8_t)RND(2) };
}

static void jelly_move(Jelly *j)
{
    j->phase += j->rate;
    if (j->phase >= 1.0f)
        j->phase -= 1.0f;
    /* Solo empuja al contraerse; el resto es rozamiento y peso. */
    if (j->phase < 0.25f)
        j->vy -= 0.075f;
    j->vy = j->vy * 0.90f + 0.006f;
    j->vx += lerp_sin(jelly_current + j->y * 3.0f + 256.0f) * 0.004f;
    j->vx *= 0.97f;
    j->x += j->vx;
    j->y += j->vy;
    if (j->x < j->size)              j->vx += 0.01f;
    if (j->x > (float)W - j->size)   j->vx -= 0.01f;

    float rx, ry;
    jelly_shape(j, &rx, &ry);
    for (int a = 0; a < j->arms; a++) {
        JellyNode *arm = j->arm[a];
        arm[0].x = jelly_arm_x(j, a, rx);
        arm[0].y = j->y + 0.6f;
        for (int n = 1; n < j->nodes; n++) {
            JellyNode *k = &arm[n];
            float x = k->x, y = k->y;
            float sway = lerp_sin(jelly_current * 2.0f + (float)(n * 22 + a * 37));
            k->x += (k->x - k->px) * 0.80f + sway * 0.045f;
            k->y += (k->y - k->py) * 0.80f + 0.03f;
            k->px = x;
            k->py = y;
            /* Eslabón de longitud fija: una fila, dos columnas. */
            float dx = k->x - arm[n - 1].x, dy = (k->y - arm[n - 1].y) * 2.0f;
            float len = fast_sqrt(dx * dx + dy * dy);
            if (len > 2.0f) {
                k->x = arm[n - 1].x + dx * 2.0f / len;
                k->y = arm[n - 1].y + dy / len;
            }
        }
    }
    if (j->y < -(float)j->nodes - 2.0f)
        jelly_spawn(j, 0);
}

static void jelly_draw(const Jelly *j)
{
    int color = COLOR_JELLY_BASE + j->family * 3;
    for (int a = 0; a < j->arms; a++) {
        for (int n = 1; n < j->nodes; n++) {
            const JellyNode *p = &j->arm[a][n - 1], *k = &j->arm[a][n];
            float dx = k->x - p->x;
            int glyph = dx > 0.55f ? 4 : dx < -0.55f ? 3 : (n + a) & 1 ? 1 : 0;
            int tone = color + (n * 2 < j->nodes ? 1 : 2);
            if (n == 1 && (int)k->y > (int)j->y + 1) /* sin hueco al borde */
                plot((int)p->x, (int)j->y + 1, JELLY_GLYPH_BASE, tone);
            plot((int)k->x, (int)k->y, JELLY_GLYPH_BASE + glyph, tone);
        }
    }

    float rx, ry;
    jelly_shape(j, &rx, &ry);
    int glow = jelly_squeeze(j) > 0.45f ? 0 : 1;
    int rows = clampi((int)(ry + 0.5f), 2, MAXH);
    int base = (int)j->y;
    for (int r = 0; r < rows; r++) {
        float t = ((float)r + 0.5f) / (float)rows; /* 0 = borde, 1 = cima */
        float up = ((float)r + 1.0f) / (float)rows;
        int half = (int)(rx * fast_sqrt(1.0f - t * t) + 0.5f);
        int above = up >= 1.0f ? 0 : (int)(rx * fast_sqrt(1.0f - (up + 0.5f / (float)rows) *
                                              (up + 0.5f / (float)rows)) + 0.5f);
        int y = base - r, x = (int)j->x;
        for (int d = -half; d <= half; d++) {
            int ad = d < 0 ? -d : d;
            int glyph, tone;
            if (ad == half) {
                int slope = half - above > 1 && r > 0;
                glyph = d < 0 ? (slope ? 3 : 1) : (slope ? 4 : 2);
                tone = glow;
            } else if (r == rows - 1 || ad > above) {
                glyph = 5; /* tejado de la campana */
                tone = glow;
            } else if (r == 0) {
                glyph = (d + x) & 1 ? 6 : 7; /* volante del borde */
                tone = 1;
            } else {
                /* Interior translúcido: deja ver lo que hay detrás. */
                if ((ad * 5 + r * 3) % 4 ||
                    y < 0 || y >= H || x + d < 0 || x + d >= W || cur_v[y][x + d])
                    continue;
                glyph = 8;
                tone = 2;
            }
            plot(x + d, y, JELLY_GLYPH_BASE + glyph, color + tone);
        }
    }
}

static void jellyfish_step(void)
{
    jelly_current += 0.9f;
    if (jelly_current >= 256.0f)
        jelly_current -= 256.0f;

    for (int i = 0; i < plankton_count; i++) {
        Plankton *p = &plankton[i];
        p->y = wrapf(p->y + p->vy, (float)H);
        p->x = wrapf(p->x + lerp_sin(jelly_current + p->y * 4.0f) * 0.05f,
                     (float)W);
        plot((int)p->x, (int)p->y, JELLY_GLYPH_BASE + 8,
             COLOR_PLANKTON_BASE + p->tone);
    }

    for (int i = 0; i < jelly_count; i++)
        jelly_move(&jellies[i]);
    /* Las pequeñas están más lejos: se pintan antes. */
    int order[NJELLIES];
    for (int i = 0; i < jelly_count; i++) {
        int k = i;
        for (; k > 0 && jellies[order[k - 1]].size > jellies[i].size; k--)
            order[k] = order[k - 1];
        order[k] = i;
    }
    for (int i = 0; i < jelly_count; i++)
        jelly_draw(&jellies[order[i]]);
}

/* ------------------------------------------------------------------ */
/* Orquestación de modos                                               */
/* ------------------------------------------------------------------ */
enum { M_PIPES, M_MATRIX, M_MAZE, M_LIFE, M_STARFIELD, M_FIRE,
       M_FIREWORKS, M_RAIN, M_BOIDS, M_TORUS, M_ANT,
       M_SLIME, M_FIREFLIES, M_JELLYFISH,
       MODE_COUNT, /* modos dibujables; los siguientes son metamodos */
       M_RANDOM = MODE_COUNT, M_CYCLE, M_INVALID };

static const char *mode_names[] = {
    "pipes", "matrix", "maze", "life", "starfield", "fire",
    "fireworks", "rain", "boids", "torus", "ant",
    "slime", "fireflies", "jellyfish",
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
    case M_FIREWORKS: fireworks_init(); break;
    case M_RAIN:      rain_init();      break;
    case M_BOIDS:     boids_init();     break;
    case M_TORUS:     torus_init();     break;
    case M_ANT:       ant_init();       break;
    case M_SLIME:     slime_init();     break;
    case M_FIREFLIES: fireflies_init(); break;
    case M_JELLYFISH: jellyfish_init(); break;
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
    case M_FIREWORKS: fireworks_step(); break;
    case M_RAIN:      rain_step();      break;
    case M_BOIDS:     boids_step();     break;
    case M_TORUS:     torus_step();     break;
    case M_ANT:       ant_step();       break;
    case M_SLIME:     slime_step();     break;
    case M_FIREFLIES: fireflies_step(); break;
    case M_JELLYFISH: jellyfish_step(); break;
    default: break;
    }
}

/* ------------------------------------------------------------------ */
/* Ritmo: fps máximos y presupuesto de CPU                             */
/* ------------------------------------------------------------------ */
#define CPU_BUDGET 0.004 /* fracción de un núcleo */

static int64_t clock_ns(clockid_t id)
{
    struct timespec t;
    clock_gettime(id, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

static double frame_cost; /* media móvil de CPU por frame, en ns; 0 = sin datos */

/* Intervalo hasta el próximo frame: el de los fps pedidos o, si los frames
 * salen caros, el que mantiene la media dentro del presupuesto. */
static int64_t frame_interval(int64_t cpu_ns, int64_t frame_ns)
{
    if (frame_cost <= 0.0)
        frame_cost = (double)cpu_ns;
    /* Sube rápido y baja despacio: así no se retrasa cuando la escena crece. */
    double diff = (double)cpu_ns - frame_cost;
    frame_cost += diff / (diff > 0.0 ? 4.0 : 16.0);
    int64_t budget_ns = (int64_t)(frame_cost / CPU_BUDGET);
    return budget_ns > frame_ns ? budget_ns : frame_ns;
}

/* Duerme hasta que pase ns, llegue una señal o haya una tecla (devuelve 1). */
static int wait_ns(int64_t ns, int watch_keys)
{
    if (ns <= 0)
        return 0;
    struct timespec ts = { (time_t)(ns / 1000000000), (long)(ns % 1000000000) };
    fd_set in;
    FD_ZERO(&in);
    if (watch_keys)
        FD_SET(STDIN_FILENO, &in);
    return pselect(watch_keys ? STDIN_FILENO + 1 : 0, watch_keys ? &in : NULL,
                   NULL, NULL, &ts, NULL) > 0;
}

/* ------------------------------------------------------------------ */
static void usage(const char *argv0)
{
    printf("termsaver — screensaver de terminal (figuras aleatorias infinitas)\n"
           "\n"
           "Uso: %s [-m MODO] [-f FPS] [--mono] [-h]\n"
           "\n"
           "  -m, --mode   pipes | matrix | maze | life | starfield | fire |\n"
           "               fireworks | rain | boids | torus | ant |\n"
           "               slime | fireflies | jellyfish |\n"
           "               random | cycle   (por defecto: random; cycle rota cada 90s)\n"
           "  -f, --fps    frames por segundo máximos, 1..60 (por defecto: 12); bajan\n"
           "               solos si hace falta para no pasar del 0,5 %% de CPU\n"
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
    trig_init();
    glyph_init();

    get_size();
    if (mode == M_RANDOM)
        mode = (int)RND(MODE_COUNT);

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
    int active = cycling ? (int)RND(MODE_COUNT) : mode;
    mode_init(active);
    struct timespec t_mode;
    clock_gettime(CLOCK_MONOTONIC, &t_mode);

    const int64_t frame_ns = 1000000000 / fps;
    int64_t cpu_mark = clock_ns(CLOCK_PROCESS_CPUTIME_ID);
    int watch_keys = raw_on, key_ready = 0;
    int first_frame = 1; /* repinta todo: no cuenta para la media */

    /* alarm de un solo disparo: si stdin no es un tty (pipes/redirect),
     * las señales de terminación se atienden como muy tarde en 1 s. */
    alarm(1);

    while (!stop_flag) {
        int64_t started = clock_ns(CLOCK_MONOTONIC);

        if (resize_flag) {
            resize_flag = 0;
            get_size();
            force_repaint();
            mode_init(active);
            first_frame = 1;
        }

        if (cycling) {
            struct timespec now;
            clock_gettime(CLOCK_MONOTONIC, &now);
            if (now.tv_sec - t_mode.tv_sec >= 90) {
                t_mode = now;
                active = (active + 1) % MODE_COUNT;
                force_repaint();
                mode_init(active);
                first_frame = 1;
            }
        }

        /* maze y ant construyen sobre un lienzo persistente; el resto
         * genera un frame completo desde cero. */
        if (active != M_MAZE && active != M_ANT)
            clear_current();
        mode_step(active);
        render();

        /* n avanza circularmente; cualquier otra tecla sale */
        if (raw_on) {
            char ch;
            int mode_changed = 0;
            int got_key = 0;
            while (read(STDIN_FILENO, &ch, 1) > 0) {
                got_key = 1;
                if (ch == 'n') {
                    active = (active + 1) % MODE_COUNT;
                    mode_changed = 1;
                } else {
                    stop_flag = 1;
                }
            }
            /* Listo para leer pero sin datos: el terminal se ha cerrado.
             * Sin esto, cada espera volvería al instante. */
            if (key_ready && !got_key)
                watch_keys = 0;
            key_ready = 0;
            if (mode_changed && !stop_flag) {
                force_repaint();
                mode_init(active);
                first_frame = 1;
                if (cycling)
                    clock_gettime(CLOCK_MONOTONIC, &t_mode);
                continue; /* el modo nuevo aparece sin esperar */
            }
        }

        if (stop_flag)
            break;

        int64_t cpu_now = clock_ns(CLOCK_PROCESS_CPUTIME_ID);
        int64_t interval = frame_ns;
        if (first_frame)
            frame_cost = 0.0;
        else
            interval = frame_interval(cpu_now - cpu_mark, frame_ns);
        cpu_mark = cpu_now;
        first_frame = 0;

        /* Duerme el resto del frame; se despierta antes ante una tecla,
         * SIGWINCH (resize) o cualquier otra señal. */
        key_ready = wait_ns(started + interval - clock_ns(CLOCK_MONOTONIC),
                            watch_keys);
    }

    term_restore();
    return 0;
}
