/* Tests de los generadores sin terminal: incluye termsaver.c para acceder a
 * su estado estático y simula el bucle principal sobre los buffers. */
#define main termsaver_main
#include "../termsaver.c"
#undef main

static int failures;

#define CHECK(cond, ...)                                       \
    do {                                                       \
        if (!(cond)) {                                         \
            failures++;                                        \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);        \
            printf(__VA_ARGS__);                               \
            printf("\n");                                      \
        }                                                      \
    } while (0)

static void start(int m, int w, int h)
{
    memset(cur_v, 0, sizeof cur_v); /* sin restos de un tamaño mayor */
    memset(cur_c, 0, sizeof cur_c);
    W = w;
    H = h;
    mode_init(m);
}

static void frame(int m)
{
    if (m != M_MAZE && m != M_ANT)
        clear_current();
    mode_step(m);
}

static int visible_cells(void)
{
    int n = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            n += cur_v[y][x] != 0;
    return n;
}

/* Celdas escritas fuera de W x H, pero dentro de los arrays. */
static int stray_cells(void)
{
    int n = 0;
    for (int y = 0; y < MAXH; y++)
        for (int x = 0; x < MAXW; x++)
            if ((x >= W || y >= H) && cur_v[y][x])
                n++;
    return n;
}

static void check_frame(int m)
{
    CHECK(stray_cells() == 0, "%s %dx%d escribe fuera", mode_names[m], W, H);
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            uint8_t v = cur_v[y][x], c = cur_c[y][x];
            if (!v)
                continue;
            int color = cell_color(v, c);
            if (mono)
                CHECK(color >= 232 && color <= 255, "%s mono usa el color %d",
                      mode_names[m], color);
            else
                CHECK(color >= 16 && color <= 255, "%s usa el color %d",
                      mode_names[m], color);
            CHECK(v <= RAMP_MAX || strcmp(cell_glyph(v), "?"),
                  "%s: valor %d sin glifo", mode_names[m], v);
        }
    }
}

static void test_all_modes(void)
{
    static const int sizes[][2] = {
        { 80, 24 }, { 8, 4 }, { 10, 5 }, { 20, 10 }, { 120, 40 },
        { 9, 200 }, { 400, 6 }, { MAXW, MAXH }
    };
    for (int m = 0; m < MODE_COUNT; m++) {
        for (mono = 0; mono < 2; mono++) {
            for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
                int seen = 0;
                start(m, sizes[i][0], sizes[i][1]);
                for (int f = 0; f < 100; f++) {
                    frame(m);
                    check_frame(m);
                    seen += visible_cells();
                }
                CHECK(seen > 0, "%s %dx%d no dibuja nada", mode_names[m], W, H);
            }
        }
    }
    mono = 0;
}

/* Terminal mínimo: aplica outbuf sobre una pantalla de glifo y color. */
static struct { char s[4]; int color; } screen[MAXH][MAXW];

static void screen_apply(void)
{
    static int color;
    int x = 0, y = 0;
    for (size_t i = 0; i < outlen;) {
        if (outbuf[i] == '\033') {
            int arg[3] = { 0, 0, 0 }, n = 0;
            for (i += 2; outbuf[i] >= '0' && outbuf[i] <= ';'; i++) {
                if (outbuf[i] == ';')
                    n++;
                else
                    arg[n] = arg[n] * 10 + outbuf[i] - '0';
            }
            char op = outbuf[i++];
            if (op == 'H') {
                y = arg[0] - 1;
                x = arg[1] - 1;
            } else if (op == 'G') {
                x = arg[0] - 1;
            } else if (op == 'm') {
                color = arg[2];
            } else if (op == 'J') {
                memset(screen, 0, sizeof screen);
            }
            continue;
        }
        size_t len = 1;
        while (i + len < outlen && (outbuf[i + len] & 0xC0) == 0x80)
            len++;
        CHECK(x >= 0 && x < W && y >= 0 && y < H && len < 4,
              "render escribe en %d,%d", x, y);
        memset(screen[y][x].s, 0, 4);
        memcpy(screen[y][x].s, outbuf + i, len);
        screen[y][x].color = color;
        /* Tras un glifo no ASCII la columna es dudosa: si el render no
         * recoloca el cursor, la siguiente celda caerá mal. */
        x += len == 1 ? 1 : MAXW;
        i += len;
    }
    outlen = 0;
}

/* Lo que se ve tras los diffs debe ser siempre el frame actual. */
static void test_render(void)
{
    for (int m = 0; m < MODE_COUNT; m++) {
        int bad = 0;
        start(m, 90, 30);
        outlen = 0;
        force_repaint();
        for (int f = 0; f < 120; f++) {
            frame(m);
            render_diff();
            screen_apply();
            for (int y = 0; y < H; y++) {
                for (int x = 0; x < W; x++) {
                    uint8_t v = cur_v[y][x];
                    if (x == W - 1 && y == H - 1)
                        continue;
                    const char *s = screen[y][x].s[0] ? screen[y][x].s : " ";
                    bad += strcmp(s, glyph_tab[v].s) != 0 ||
                           (v && screen[y][x].color != cell_color(v, cur_c[y][x]));
                }
            }
        }
        CHECK(bad == 0, "%s: %d celdas mal pintadas", mode_names[m], bad);
    }
}

/* Con frames caros, la pausa mantiene la CPU dentro del presupuesto. */
static void test_governor(void)
{
    frame_cost = 0.0;
    CHECK(frame_interval(1000, 83000000) == 83000000, "frena sin necesidad");
    double cpu = 0.0, wall = 0.0;
    for (int i = 0; i < 2000; i++) {
        int64_t cost = 1000000 + (int64_t)RND(3000000);
        cpu += (double)cost;
        wall += (double)frame_interval(cost, 83000000);
    }
    CHECK(cpu / wall < 0.0045, "regulador: %.2f%% de CPU", 100.0 * cpu / wall);
}

static void test_trig(void)
{
    static const float expected[4] = { 0.0f, 1.0f, 0.0f, -1.0f };
    for (int i = 0; i < 4; i++) {
        float d = lut_sin(i * 64) - expected[i];
        CHECK(d < 1e-3f && d > -1e-3f, "sin(%d) = %f", i * 64,
              (double)lut_sin(i * 64));
    }
    for (int a = 0; a < 256; a++) {
        float one = lut_sin(a) * lut_sin(a) + lut_cos(a) * lut_cos(a);
        CHECK(one > 0.999f && one < 1.001f, "sin2+cos2(%d) = %f", a, (double)one);
    }
    for (float r = 0.001f; r < 1000.0f; r *= 1.7f) {
        float q = fast_sqrt(r * r) / r;
        CHECK(q > 0.999f && q < 1.001f, "sqrt(%f) falla", (double)(r * r));
    }
}

static void test_pipes(void)
{
    int births = 0, crossings = 0;
    start(M_PIPES, 110, 34);
    for (int f = 1; f <= 4000; f++) {
        frame(M_PIPES);
        int used[2] = { 0, 0 }, owned[2] = { 0, 0 };
        for (int i = 0; i < npipes; i++) {
            const Pipe *p = &pipes[i];
            births += p->head == 1;
            for (int k = p->tail; k < p->head; k++) {
                crossings += p->under[k % PIPE_LEN];
                owned[p->back] += !p->under[k % PIPE_LEN];
            }
        }
        for (int b = 0; b < 2; b++) {
            for (int y = 0; y < H; y++)
                for (int x = 0; x < W / 2; x++)
                    used[b] += pipe_grid[b][y][x] != 0;
            CHECK(used[b] == owned[b], "pipes: %d tramos ocupados y %d con tubo",
                  used[b], owned[b]);
        }
        int percent = visible_cells() * 100 / (W * H);
        CHECK(f < 100 || (percent >= 5 && percent <= 90),
              "pipes: %d%% cubierto en %d", percent, f);
    }
    CHECK(births > 20 && crossings > 0, "pipes: %d tubos, %d cruces", births,
          crossings);
}

static void test_maze(void)
{
    static const int sizes[][2] = { { 80, 24 }, { 8, 4 }, { 200, 60 } };
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        int cells, links = 0, f = 0;
        start(M_MAZE, sizes[i][0], sizes[i][1]);
        cells = maze_cols * maze_rows;
        while (maze_phase == MAZE_CARVE && f++ < 1000)
            frame(M_MAZE);
        /* Laberinto perfecto: todo conectado y sin bucles. */
        for (int c = 0; c < MAZE_CELLS_MAX; c++)
            for (int d = 0; d < 4; d++)
                links += maze_links[c] >> d & 1;
        CHECK(maze_count == cells && links == 2 * (cells - 1),
              "maze %dx%d: %d de %d celdas, %d enlaces", W, H, maze_count,
              cells, links);
        for (int c = 0; c < maze_count; c++)
            CHECK(maze_dist[maze_order[c]] != 0xFFFF, "maze: celda aislada");
        CHECK(maze_on_route[maze_order[0]] &&
              maze_on_route[maze_order[maze_count - 1]] &&
              maze_len == maze_dist[maze_order[maze_count - 1]] + 1,
              "maze: la salida mide %d", maze_len);
        while (maze_phase != MAZE_CARVE && f++ < 1500)
            frame(M_MAZE);
        CHECK(maze_phase == MAZE_CARVE && visible_cells() == 0,
              "maze %dx%d: no vuelve a empezar limpio", W, H);
    }
}

static int star_trails(void)
{
    int n = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            n += cur_v[y][x] >= STAR_GLYPH_BASE + STAR_DUST &&
                 cur_v[y][x] < STAR_GLYPH_BASE + STAR_DUST + 4;
    return n;
}

static void test_starfield(void)
{
    int cruise = 0, warp = 0;
    start(M_STARFIELD, 110, 34);
    for (int f = 0; f < 3000; f++) {
        frame(M_STARFIELD);
        int t = star_clock % 300;
        if (t >= 100 && t < 140)
            cruise += star_trails();
        else if (t >= 240 && t < 280)
            warp += star_trails();
        CHECK(visible_cells() > star_count / 4, "starfield: casi vacío en %d", f);
    }
    CHECK(warp > cruise * 3, "starfield: estelas %d en crucero, %d en salto",
          cruise, warp);
}

static void test_fireworks(void)
{
    int peak = 0;
    start(M_FIREWORKS, 80, 24);
    for (int f = 0; f < 60; f++) {
        int alive = 0;
        frame(M_FIREWORKS);
        for (int i = 0; i < NSPARKS; i++)
            alive += sparks[i].active;
        if (alive > peak)
            peak = alive;
    }
    CHECK(peak >= 36, "fireworks: solo %d chispas en 60 frames", peak);
}

static void test_rain(void)
{
    int splashes = 0;
    start(M_RAIN, 80, 24);
    frame(M_RAIN);
    CHECK(visible_cells() > 10, "rain: primer frame casi vacío");
    for (int f = 0; f < 40; f++) {
        frame(M_RAIN);
        for (int i = 0; i < NRIPPLES; i++) {
            if (!ripples[i].active)
                continue;
            splashes++;
            CHECK(ripples[i].y >= H * 72 / 100, "rain: onda en la fila %d",
                  ripples[i].y);
        }
    }
    CHECK(splashes > 0, "rain: sin ondas en 40 frames");
}

static void test_boids(void)
{
    start(M_BOIDS, 80, 24);
    for (int f = 0; f < 2000; f++) {
        frame(M_BOIDS);
        for (int i = 0; i < boid_count; i++) {
            const Boid *b = &boids[i];
            float s2 = b->vx * b->vx + b->vy * b->vy;
            /* Las comparaciones negadas también detectan NaN. */
            CHECK(b->x >= 0.0f && b->x <= (float)(W - 1) && b->y >= 0.0f &&
                  b->y <= (float)(H - 1), "boids: agente %d fuera", i);
            CHECK(s2 >= 0.54f * 0.54f && s2 <= 1.36f * 1.36f,
                  "boids: velocidad^2 %f", (double)s2);
        }
    }
}

static void test_torus(void)
{
    static const int sizes[][2] = { { 80, 24 }, { 200, 60 }, { MAXW, MAXH } };
    static uint8_t first[MAXH][MAXW];

    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        start(M_TORUS, sizes[i][0], sizes[i][1]);
        int holes = 0, edge = 0;
        for (int f = 0; f < 60; f++) {
            frame(M_TORUS);
            if (f == 0)
                memcpy(first, cur_v, sizeof first);
            for (int x = 0; x < W; x++)
                edge += cur_v[0][x] || cur_v[H - 1][x];
            for (int y = 1; y < H - 1; y++)
                for (int x = 1; x < W - 1; x++)
                    holes += !cur_v[y][x] && cur_v[y][x - 1] &&
                             cur_v[y][x + 1] && cur_v[y - 1][x] &&
                             cur_v[y + 1][x];
        }
        CHECK(memcmp(first, cur_v, sizeof first), "torus: no rota");
        CHECK(edge == 0, "torus %dx%d: se sale por arriba o abajo", W, H);
        /* Margen de uno por frame: en el contorno y en el agujero central
         * puede quedar alguna celda vacía legítima. */
        CHECK(holes <= 60, "torus %dx%d: %d huecos de muestreo", W, H, holes);
    }
}

static void test_ant(void)
{
    start(M_ANT, 80, 24);
    CHECK(ant_count == 4, "ant: %d hormigas en 80x24", ant_count);
    for (int f = 1; f <= 5; f++) {
        frame(M_ANT);
        CHECK(ant_total_steps == (uint32_t)(f * ant_steps_per_frame),
              "ant: %u pasos en el frame %d", ant_total_steps, f);
    }

    /* El lienzo incremental debe coincidir con la rejilla. */
    int heads = 0, mismatched = 0;
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            if (cur_v[y][x] > ANT_GLYPH_BASE)
                heads++;
            else
                mismatched += (cur_v[y][x] != 0) != (ant_grid[y][x] != 0);
        }
    }
    CHECK(heads >= 1 && heads <= ant_count, "ant: %d cabezas", heads);
    CHECK(mismatched == 0, "ant: %d celdas desincronizadas", mismatched);

    ant_total_steps = ANT_STEPS_MAX;
    frame(M_ANT);
    CHECK(ant_total_steps == 0, "ant: no se reinicia");
}

static void test_slime(void)
{
    start(M_SLIME, 110, 34);
    for (int f = 1; f <= 4000; f++) {
        frame(M_SLIME);
        /* La red no debe morir, llenarlo todo ni reducirse a unas líneas. */
        if (f >= 100 && f % 100 == 0) {
            int percent = visible_cells() * 100 / (W * H);
            CHECK(percent >= 15 && percent <= 70, "slime: %d%% cubierto en %d",
                  percent, f);
        }
    }
    for (int i = 0; i < slime_count; i++)
        CHECK(slime[i].x >= 0.0f && slime[i].x < (float)W &&
              slime[i].y >= 0.0f && slime[i].y < (float)H,
              "slime: célula %d fuera", i);
}

static void test_fireflies(void)
{
    static const int sizes[][2] = { { 80, 24 }, { 200, 60 } };
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        int synced = 0, scared = 0;
        start(M_FIREFLIES, sizes[i][0], sizes[i][1]);
        for (int f = 1; f <= 4000 && !scared; f++) {
            frame(M_FIREFLIES);
            if (!synced && fireflies_order() > 0.8f)
                synced = f;
            scared = firefly_scare > 0;
        }
        CHECK(synced > 60, "fireflies %dx%d: en fase en el frame %d", W, H,
              synced);
        CHECK(scared && fireflies_order() < 0.5f,
              "fireflies %dx%d: no se dispersan", W, H);
    }
}

static void test_jellyfish(void)
{
    int empty = 0, respawns = 0;
    float last[NJELLIES] = { 0 };
    start(M_JELLYFISH, 110, 34);
    for (int f = 0; f < 6000; f++) {
        int shown = 0;
        frame(M_JELLYFISH);
        for (int i = 0; i < jelly_count; i++) {
            const Jelly *j = &jellies[i];
            /* Se ve algo: la campana o, al salir por arriba, los tentáculos. */
            shown |= j->y + (float)j->nodes > 2.0f &&
                     j->y - j->size * 0.5f < (float)H;
            respawns += j->y > last[i] + (float)H * 0.5f && f > 0;
            last[i] = j->y;
            CHECK(j->x > -(float)W && j->x < (float)(2 * W) &&
                  j->y > -40.0f && j->y < (float)H + 40.0f,
                  "jellyfish: medusa %d en %f,%f", i, (double)j->x, (double)j->y);
            for (int a = 0; a < j->arms; a++) {
                for (int n = 1; n < j->nodes; n++) {
                    float dx = j->arm[a][n].x - j->arm[a][n - 1].x;
                    float dy = (j->arm[a][n].y - j->arm[a][n - 1].y) * 2.0f;
                    CHECK(dx * dx + dy * dy < 4.05f,
                          "jellyfish: tentáculo estirado %f",
                          (double)(dx * dx + dy * dy));
                }
            }
        }
        empty += !shown;
    }
    CHECK(respawns > 3, "jellyfish: solo %d reapariciones", respawns);
    CHECK(empty < 600, "jellyfish: %d de 6000 frames sin medusas", empty);
}

int main(void)
{
    trig_init();
    glyph_init();
    test_trig();
    test_render();
    test_governor();
    test_all_modes();
    test_pipes();
    test_maze();
    test_starfield();
    test_fireworks();
    test_rain();
    test_boids();
    test_torus();
    test_ant();
    test_slime();
    test_fireflies();
    test_jellyfish();
    printf("%s unitarios: %d modos, %d fallos\n",
           failures ? "FAIL" : "OK  ", (int)MODE_COUNT, failures);
    return failures != 0;
}
