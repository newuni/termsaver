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
    W = w;
    H = h;
    mode_init(m);
}

static void frame(int m)
{
    if (m != M_PIPES && m != M_MAZE && m != M_ANT)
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
                clear_current();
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

int main(void)
{
    trig_init();
    test_trig();
    test_all_modes();
    test_fireworks();
    test_rain();
    test_boids();
    test_torus();
    test_ant();
    printf("%s unitarios: %d modos, %d fallos\n",
           failures ? "FAIL" : "OK  ", (int)MODE_COUNT, failures);
    return failures != 0;
}
