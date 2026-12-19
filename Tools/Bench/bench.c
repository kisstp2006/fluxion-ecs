/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The world, timed: making entities, walking them with a query, moving them
 * between archetypes, and writing the world down and reading it back.
 *
 *   zig build bench                              timings, printed
 *   zig build bench -- --out ecs.json            and written as fluxion-bench-v1
 *   zig build bench -- --only query --rounds 5   some of them, fewer times
 *
 * Every world is filled from a fixed seed through the same generator the Zig
 * library's bench uses (Xoshiro256++, seeded by SplitMix64, Zig's float and
 * shuffle), so both do the same work on the same values. Each round repeats
 * its operation until it has taken at least 30 ms; the figure reported is
 * per operation, the median and the 95th percentile of the rounds. */
#include "fluxion_ecs.h"
#include "fluxion_jobs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
# define WIN32_LEAN_AND_MEAN
# include <windows.h>
static uint64_t now_ns(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (uint64_t)((double)t.QuadPart * 1e9 / (double)f.QuadPart);
}
#else
# include <time.h>
static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}
#endif

enum { ENTITIES = 100000, LEADERS = 16, MAX_TAGS = 12, MAX_ROUNDS = 32, MAX_RESULTS = 64 };
#define SEED 0x5eedec5ull
#define ROUND_NS 30000000ull
#define FAIL(what) (fprintf(stderr, "%s failed at %s:%d\n", what, __FILE__, __LINE__), exit(1))
#define TRY(call) do { fx_ecs_status status_ = (call); if (status_) FAIL(fx_ecs_status_name(status_)); } while (0)

static volatile uint64_t sink;

/* ---- Zig's DefaultPrng and what the bench draws from it ------------------ */

typedef struct prng { uint64_t s[4]; } prng;

static uint64_t rotl(uint64_t x, int k) { return x << k | x >> (64 - k); }

static prng prng_init(uint64_t seed) {
    prng r;
    for (int i = 0; i < 4; i++) {
        uint64_t z = (seed += 0x9e3779b97f4a7c15ull);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        r.s[i] = z ^ (z >> 31);
    }
    return r;
}

static uint64_t next(prng *r) {
    uint64_t *s = r->s, result = rotl(s[0] + s[3], 23) + s[0], t = s[1] << 17;
    s[2] ^= s[0], s[3] ^= s[1], s[1] ^= s[2], s[0] ^= s[3], s[2] ^= t, s[3] = rotl(s[3], 45);
    return result;
}

static int clz64(uint64_t x) { return x ? __builtin_clzll(x) : 64; }

/* std.Random.float(f32): 23 bits of mantissa, the exponent from the rest. */
static float random_float(prng *r) {
    uint64_t bits = next(r);
    int lz = clz64(bits);
    if (lz >= 41) {
        lz = 41 + clz64(next(r));
        if (lz == 41 + 64) lz += __builtin_clz((uint32_t)next(r) | 0x7FF);
    }
    uint32_t word = (uint32_t)(126 - lz) << 23 | (uint32_t)(bits & 0x7FFFFF);
    float f;
    memcpy(&f, &word, sizeof f);
    return f;
}

/* std.Random.uintLessThan(u64): Lemire's, with the same rejections. */
static uint64_t less_than(prng *r, uint64_t n) {
    unsigned __int128 m = (unsigned __int128)next(r) * n;
    uint64_t l = (uint64_t)m;
    if (l < n) {
        uint64_t t = -n;
        if (t >= n) {
            t -= n;
            if (t >= n) t %= n;
        }
        while (l < t) m = (unsigned __int128)next(r) * n, l = (uint64_t)m;
    }
    return (uint64_t)(m >> 64);
}

static void shuffle(prng *r, fx_ecs_entity *items, size_t n) {
    for (size_t i = 0; n > 1 && i < n - 1; i++) {
        size_t j = i + (size_t)less_than(r, n - i);
        fx_ecs_entity t = items[i];
        items[i] = items[j], items[j] = t;
    }
}

/* ---- Worlds -------------------------------------------------------------- */

typedef struct Position { float x, y; } Position;
typedef struct Velocity { float x, y; } Velocity;
typedef struct Health { uint16_t points; bool regenerating; } Health;
typedef struct Escorting { fx_ecs_entity leader; } Escorting;
typedef struct Mass { float kilograms; } Mass;
typedef struct Colour { uint32_t rgba; } Colour;
typedef struct Team { uint8_t index; } Team;
typedef struct Tag { uint8_t mark; } Tag;

/* The components a world knows. The Zig library registers a type the first
 * time a world sees it, and a save lists every one registered, so each world
 * here registers what its Zig twin would, in that order. */
typedef struct parts {
    fx_ecs_world *w;
    fx_ecs_component position, velocity, health, escorting, mass, colour, team, tags[MAX_TAGS];
} parts;

static fx_ecs_component reg(fx_ecs_world *w, const char *name, const fx_ecs_type *type, size_t size) {
    fx_ecs_component id;
    TRY(fx_ecs_register(w, &(fx_ecs_component_desc){name, type, size, 0}, &id));
    return id;
}

enum { TWO, FIVE, THREE_SHAPES, TAGGED };

/* A world of one kind; `tags` for TAGGED. */
static parts open_world(int kind, int tags) {
    parts p;
    memset(&p, 0xFF, sizeof p);
    TRY(fx_ecs_world_create(&p.w));
    p.position = reg(p.w, "Position", FX_ECS_STRUCT({"x", FX_ECS_F32}, {"y", FX_ECS_F32}), sizeof(Position));
    p.velocity = reg(p.w, "Velocity", FX_ECS_STRUCT({"x", FX_ECS_F32}, {"y", FX_ECS_F32}), sizeof(Velocity));
    if (kind == FIVE) {
        p.mass = reg(p.w, "Mass", FX_ECS_STRUCT({"kilograms", FX_ECS_F32}), sizeof(Mass));
        p.colour = reg(p.w, "Colour", FX_ECS_STRUCT({"rgba", FX_ECS_U32}), sizeof(Colour));
        p.team = reg(p.w, "Team", FX_ECS_STRUCT({"index", FX_ECS_U8}), sizeof(Team));
    }
    /* add-remove puts a Health on every entity of TWO and FIVE. */
    if (kind != TAGGED) p.health = reg(p.w, "Health", FX_ECS_STRUCT({"points", FX_ECS_U16}, {"regenerating", FX_ECS_BOOL}), sizeof(Health));
    if (kind == THREE_SHAPES) p.escorting = reg(p.w, "Escorting", FX_ECS_STRUCT({"leader", FX_ECS_ENTITY}), sizeof(Escorting));
    for (int t = 0; kind == TAGGED && t < tags; t++) {
        char name[16];
        snprintf(name, sizeof name, "Tag%d", t);
        p.tags[t] = reg(p.w, name, FX_ECS_STRUCT({"mark", FX_ECS_U8}), sizeof(Tag));
    }
    return p;
}

static void random_motion(prng *r, Position *p, Velocity *v) {
    p->x = random_float(r) * 1000, p->y = random_float(r) * 1000;
    v->x = random_float(r) * 2 - 1, v->y = random_float(r) * 2 - 1;
}

static fx_ecs_entity spawn_two(parts *p, prng *r) {
    Position at;
    Velocity speed;
    random_motion(r, &at, &speed);
    fx_ecs_entity e;
    TRY(fx_ecs_spawn_with(p->w, (fx_ecs_component[]){p->position, p->velocity}, (const void *const[]){&at, &speed}, 2, &e));
    return e;
}

/* Position and velocity, and tag t on the entities whose index has bit t
 * set: 2^tags archetypes, the same number of entities in each. */
static void fill_tagged(parts *p, int tags) {
    prng r = prng_init(SEED);
    size_t archetypes = (size_t)1 << tags;
    for (size_t k = 0; k < ENTITIES; k++) {
        fx_ecs_entity e = spawn_two(p, &r);
        for (int t = 0; t < tags; t++)
            if ((k % archetypes) & ((size_t)1 << t)) TRY(fx_ecs_add(p->w, e, p->tags[t], &(Tag){(uint8_t)t}));
    }
}

/* The demo's world: three shapes, a third of them following one of sixteen
 * leaders. */
static void fill_three_shapes(parts *p) {
    prng r = prng_init(SEED);
    fx_ecs_entity leaders[LEADERS];
    for (int i = 0; i < LEADERS; i++) {
        Position at;
        Velocity speed;
        random_motion(&r, &at, &speed);
        TRY(fx_ecs_spawn_with(p->w, (fx_ecs_component[]){p->position, p->velocity, p->health},
                              (const void *const[]){&at, &speed, &(Health){1000, false}}, 3, &leaders[i]));
    }
    for (size_t k = 0; k < ENTITIES; k++) {
        Position at;
        Velocity speed;
        random_motion(&r, &at, &speed);
        fx_ecs_entity e;
        if (k % 3 == 0) TRY(fx_ecs_spawn_with(p->w, (fx_ecs_component[]){p->position, p->velocity}, (const void *const[]){&at, &speed}, 2, &e));
        else if (k % 3 == 1)
            TRY(fx_ecs_spawn_with(p->w, (fx_ecs_component[]){p->position, p->velocity, p->health},
                                  (const void *const[]){&at, &speed, &(Health){100, false}}, 3, &e));
        else
            TRY(fx_ecs_spawn_with(p->w, (fx_ecs_component[]){p->position, p->velocity, p->escorting},
                                  (const void *const[]){&at, &speed, &(Escorting){leaders[k % LEADERS]}}, 3, &e));
    }
}

static fx_ecs_entity *fill_two(parts *p) {
    prng r = prng_init(SEED);
    fx_ecs_entity *entities = malloc(ENTITIES * sizeof *entities);
    if (!entities) FAIL("malloc");
    for (size_t k = 0; k < ENTITIES; k++) entities[k] = spawn_two(p, &r);
    return entities;
}

static fx_ecs_entity *fill_five(parts *p) {
    prng r = prng_init(SEED);
    fx_ecs_entity *entities = malloc(ENTITIES * sizeof *entities);
    if (!entities) FAIL("malloc");
    for (size_t k = 0; k < ENTITIES; k++) {
        Position at;
        Velocity speed;
        random_motion(&r, &at, &speed);
        Mass mass = {random_float(&r)};
        Colour colour = {(uint32_t)next(&r)};
        TRY(fx_ecs_spawn_with(p->w, (fx_ecs_component[]){p->position, p->velocity, p->mass, p->colour, p->team},
                              (const void *const[]){&at, &speed, &mass, &colour, &(Team){(uint8_t)(k % 4)}}, 5, &entities[k]));
    }
    return entities;
}

/* ---- Operations ---------------------------------------------------------- */

typedef struct context {
    parts p;
    int shape;
    fx_ecs_entity *entities;
    fx_jobs_jobs *jobs;
    const uint8_t *bytes;
    size_t length;
    parts loaded;
} context;

typedef void (*op_fn)(context *);

static void spawn_setup(context *c) { c->p = open_world(c->shape == 2 ? TWO : c->shape == 5 ? FIVE : THREE_SHAPES, 0); }
static void spawn_teardown(context *c) { fx_ecs_world_destroy(c->p.w); }

static void spawn_run(context *c) {
    prng r = prng_init(SEED);
    if (c->shape == 2) {
        for (size_t k = 0; k < ENTITIES; k++) spawn_two(&c->p, &r);
    } else if (c->shape == 5) {
        for (size_t k = 0; k < ENTITIES; k++) {
            Position at;
            Velocity speed;
            random_motion(&r, &at, &speed);
            fx_ecs_entity e;
            TRY(fx_ecs_spawn_with(c->p.w, (fx_ecs_component[]){c->p.position, c->p.velocity, c->p.mass, c->p.colour, c->p.team},
                                  (const void *const[]){&at, &speed, &(Mass){1}, &(Colour){(uint32_t)k}, &(Team){(uint8_t)(k % 4)}}, 5, &e));
        }
    } else fill_three_shapes(&c->p);
    sink = fx_ecs_count(c->p.w);
}

static void despawn_setup(context *c) {
    c->p = open_world(TWO, 0);
    prng r = prng_init(SEED);
    c->entities = malloc(ENTITIES * sizeof *c->entities);
    if (!c->entities) FAIL("malloc");
    for (size_t k = 0; k < ENTITIES; k++) c->entities[k] = spawn_two(&c->p, &r);
    /* Despawned in a shuffled order, so rows go from the middle of the table,
     * as they do in a game. */
    shuffle(&r, c->entities, ENTITIES);
}

static void despawn_run(context *c) {
    for (size_t k = 0; k < ENTITIES; k++) fx_ecs_despawn(c->p.w, c->entities[k]);
    sink = fx_ecs_count(c->p.w);
}

static void despawn_teardown(context *c) {
    free(c->entities);
    fx_ecs_world_destroy(c->p.w);
}

static void move_rows(Position *restrict at, const Velocity *restrict speed, size_t n, float delta) {
    for (size_t i = 0; i < n; i++) at[i].x += speed[i].x * delta, at[i].y += speed[i].y * delta;
}

/* One pass of the movement system over everything, on this thread. */
static void iterate_movement(context *c) {
    fx_ecs_query q;
    TRY(fx_ecs_query_init(c->p.w, (fx_ecs_component[]){c->p.position, c->p.velocity}, 2, 0, &q));
    for (fx_ecs_chunk chunk; fx_ecs_query_next(&q, &chunk);) {
        move_rows(chunk.columns[0], chunk.columns[1], chunk.count, 1.0f / 60.0f);
        sink = (uintptr_t)chunk.columns[0];
    }
}

static void move_chunk(void *context, const fx_ecs_chunk *chunk) {
    (void)context;
    move_rows(chunk->columns[0], chunk->columns[1], chunk->count, 1.0f / 60.0f);
    sink = (uintptr_t)chunk->columns[0];
}

static void each_run(context *c) {
    fx_ecs_query q;
    TRY(fx_ecs_query_init(c->p.w, (fx_ecs_component[]){c->p.position, c->p.velocity}, 2, 0, &q));
    TRY(fx_ecs_each(&q, c->jobs, 0, move_chunk, NULL));
}

static void add_remove_run(context *c) {
    for (size_t k = 0; k < ENTITIES; k++) TRY(fx_ecs_add(c->p.w, c->entities[k], c->p.health, &(Health){10, false}));
    for (size_t k = 0; k < ENTITIES; k++) TRY(fx_ecs_remove(c->p.w, c->entities[k], c->p.health));
    sink = fx_ecs_count(c->p.w);
}

static void toggle_run(context *c) {
    for (size_t k = 0; k < ENTITIES; k++) TRY(fx_ecs_set_enabled(c->p.w, c->entities[k], c->p.velocity, false));
    for (size_t k = 0; k < ENTITIES; k++) TRY(fx_ecs_set_enabled(c->p.w, c->entities[k], c->p.velocity, true));
    sink = fx_ecs_count(c->p.w);
}

static void encode_run(context *c) {
    uint8_t *bytes;
    size_t length;
    TRY(fx_ecs_save(c->p.w, &bytes, &length));
    sink = (uintptr_t)bytes;
    fx_ecs_free(bytes);
}

/* The world read into knows what the Zig bench's decode names: Position,
 * Velocity, Health, Escorting. */
static void decode_setup(context *c) {
    fx_ecs_world *w;
    TRY(fx_ecs_world_create(&w));
    c->loaded.w = w;
    reg(w, "Position", FX_ECS_STRUCT({"x", FX_ECS_F32}, {"y", FX_ECS_F32}), sizeof(Position));
    reg(w, "Velocity", FX_ECS_STRUCT({"x", FX_ECS_F32}, {"y", FX_ECS_F32}), sizeof(Velocity));
    reg(w, "Health", FX_ECS_STRUCT({"points", FX_ECS_U16}, {"regenerating", FX_ECS_BOOL}), sizeof(Health));
    reg(w, "Escorting", FX_ECS_STRUCT({"leader", FX_ECS_ENTITY}), sizeof(Escorting));
}

static void decode_run(context *c) {
    TRY(fx_ecs_load(c->loaded.w, c->bytes, c->length));
    sink = fx_ecs_count(c->loaded.w);
}

static void decode_teardown(context *c) { fx_ecs_world_destroy(c->loaded.w); }

/* ---- Timing and the fluxion-bench-v1 file -------------------------------- */

typedef struct result {
    char name[48];
    uint64_t median, p95, iters, bytes;
    char extra[160];
} result;

static result results[MAX_RESULTS];
static int result_count, rounds = 9;
static const char *only;

static bool wants(const char *name) { return !only || strstr(name, only); }

static int compare(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static double spread(const result *r) { return 100.0 * ((double)r->p95 - (double)r->median) / (double)(r->median ? r->median : 1); }

static result *summarise(const char *name, uint64_t *samples, uint64_t reps, uint64_t bytes) {
    qsort(samples, (size_t)rounds, sizeof *samples, compare);
    int p95 = (rounds * 95 + 99) / 100 - 1;
    if (p95 > rounds - 1) p95 = rounds - 1;
    result *r = &results[result_count++];
    snprintf(r->name, sizeof r->name, "%s", name);
    r->median = samples[rounds / 2], r->p95 = samples[p95], r->iters = reps * (uint64_t)rounds, r->bytes = bytes;
    return r;
}

/* op back to back: enough times a round to take 30 ms, once first to warm up
 * and to find how many that is. */
static result *time_repeated(const char *name, context *c, op_fn op, uint64_t bytes) {
    uint64_t start = now_ns();
    op(c);
    uint64_t once = now_ns() - start, reps = ROUND_NS / (once ? once : 1), samples[MAX_ROUNDS];
    if (!reps) reps = 1;
    for (int round = 0; round < rounds; round++) {
        uint64_t t = now_ns();
        for (uint64_t i = 0; i < reps; i++) op(c);
        samples[round] = (now_ns() - t) / reps;
    }
    return summarise(name, samples, reps, bytes);
}

/* op timed alone, with setup before and teardown after each one left out of
 * the clock: for an operation that uses up what it works on. */
static result *time_with_setup(const char *name, context *c, op_fn setup, op_fn op, op_fn teardown, uint64_t bytes) {
    setup(c);
    uint64_t start = now_ns();
    op(c);
    uint64_t once = now_ns() - start, reps = ROUND_NS / (once ? once : 1), samples[MAX_ROUNDS];
    teardown(c);
    if (!reps) reps = 1;
    for (int round = 0; round < rounds; round++) {
        uint64_t total = 0;
        for (uint64_t i = 0; i < reps; i++) {
            setup(c);
            uint64_t t = now_ns();
            op(c);
            total += now_ns() - t;
            teardown(c);
        }
        samples[round] = total / reps;
    }
    return summarise(name, samples, reps, bytes);
}

static double ns_per(const result *r, uint64_t n) { return (double)r->median / (double)n; }
static double mb_per_second(const result *r, uint64_t bytes) { return (double)bytes / ((double)(r->median ? r->median : 1) / 1e9) / 1e6; }

static void report(result *r) {
    printf("%-34s%9.3f ms%9.3f ms%7.1f%%  %s\n", r->name, (double)r->median / 1e6, (double)r->p95 / 1e6, spread(r), r->extra);
    fflush(stdout);
}

static void per_entity(result *r, uint64_t n) {
    double per_second = (double)n / ((double)(r->median ? r->median : 1) / 1e9);
    snprintf(r->extra, sizeof r->extra, "\"entities\": %llu, \"ns_per_entity\": %.2f, \"entities_per_s\": %.0f", (unsigned long long)n, ns_per(r, n), per_second);
    report(r);
}

static void per_change(result *r) {
    snprintf(r->extra, sizeof r->extra, "\"entities\": %d, \"changes\": %d, \"ns_per_change\": %.2f", ENTITIES, 2 * ENTITIES, ns_per(r, 2 * ENTITIES));
    report(r);
}

static bool write_json(const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
#if defined(__x86_64__) || defined(_M_X64)
    const char *arch = "x86_64";
#elif defined(__aarch64__)
    const char *arch = "aarch64";
#else
    const char *arch = "other";
#endif
    fprintf(f, "{\"schema\": \"fluxion-bench-v1\", \"lib\": \"ecs\", \"machine\": {\"cpu\": \"native\", \"arch\": \"%s\", \"threads\": %u}, \"optimize\": \"ReleaseFast\", \"rounds\": %d,\n \"results\": [\n",
            arch, fx_jobs_cpu_count(), rounds);
    for (int i = 0; i < result_count; i++) {
        const result *r = &results[i];
        fprintf(f, "  {\"lib\": \"ecs\", \"case\": \"%s\", \"better\": \"lower\", \"ns_median\": %llu, \"ns_p95\": %llu, \"bytes\": %llu, \"iters\": %llu, \"extra\": {\"spread_pct\": %.2f%s%s}}%s\n",
                r->name, (unsigned long long)r->median, (unsigned long long)r->p95, (unsigned long long)r->bytes, (unsigned long long)r->iters, spread(r),
                r->extra[0] ? ", " : "", r->extra, i + 1 < result_count ? "," : "");
    }
    fputs(" ]}\n", f);
    fclose(f);
    printf("wrote %s\n", path);
    return true;
}

static fx_jobs_jobs *open_jobs(uint32_t workers) {
    fx_jobs_options options;
    fx_jobs_options_init(&options);
    options.workers = workers;
    /* Without workers, the scheduler with no locks: what the Zig bench's
     * scheduler with no Io is. */
    if (!workers) options.flags = 0;
    fx_jobs_jobs *jobs;
    if (fx_jobs_create(&options, &jobs)) FAIL("fx_jobs_create");
    return jobs;
}

int main(int argc, char **argv) {
    const char *out_path = NULL;
    for (int i = 1; i < argc; i++) {
        const char *value = i + 1 < argc ? argv[i + 1] : "";
        if (!strcmp(argv[i], "--out")) out_path = value, i++;
        else if (!strcmp(argv[i], "--only")) only = value, i++;
        else if (!strcmp(argv[i], "--rounds")) rounds = atoi(value), i++;
        else if (!strcmp(argv[i], "--quick")) rounds = 5;
        else return fprintf(stderr, "unknown argument: %s\n", argv[i]), 1;
    }
    rounds = rounds < 1 ? 1 : rounds > MAX_ROUNDS ? MAX_ROUNDS : rounds;
    printf("%-34s%12s%12s%8s  %s\n", "case", "median", "p95", "spread", "per entity");

    /* ---- spawning */
    static const struct { const char *name; int shape; } spawns[] = {
        {"spawn-100k-2comp", 2}, {"spawn-100k-5comp", 5}, {"spawn-100k-3shapes", 3}};
    for (size_t i = 0; i < sizeof spawns / sizeof *spawns; i++) {
        if (!wants(spawns[i].name)) continue;
        context c = {.shape = spawns[i].shape};
        per_entity(time_with_setup(spawns[i].name, &c, spawn_setup, spawn_run, spawn_teardown, 0), ENTITIES);
    }
    if (wants("despawn-100k")) {
        context c = {0};
        per_entity(time_with_setup("despawn-100k", &c, despawn_setup, despawn_run, despawn_teardown, 0), ENTITIES);
    }

    /* ---- queries: the same hundred thousand entities with a position and a
     * velocity, spread over more and more archetypes by tags the query does
     * not ask for. */
    for (int tags = 0; tags <= MAX_TAGS; tags += 2) {
        char name[48];
        snprintf(name, sizeof name, "query-iter-100k-arch%d", 1 << tags);
        if (!wants(name)) continue;
        context c = {.p = open_world(TAGGED, tags)};
        fill_tagged(&c.p, tags);
        result *r = time_repeated(name, &c, iterate_movement, 0);
        snprintf(r->extra, sizeof r->extra, "\"entities\": %d, \"archetypes\": %d, \"ns_per_entity\": %.3f", ENTITIES, 1 << tags, ns_per(r, ENTITIES));
        report(r);
        fx_ecs_world_destroy(c.p.w);
    }

    /* `each`, on a scheduler: the demo's world, the demo's system. */
    uint32_t cores = fx_jobs_cpu_count(), last = UINT32_MAX;
    uint32_t worker_counts[] = {0, 1, 3, (cores ? cores : 1) - 1};
    for (size_t i = 0; i < sizeof worker_counts / sizeof *worker_counts; i++) {
        if (worker_counts[i] == last) continue;
        last = worker_counts[i];
        char name[48];
        snprintf(name, sizeof name, "query-each-100k-w%u", worker_counts[i]);
        if (!wants(name)) continue;
        context c = {.p = open_world(THREE_SHAPES, 0), .jobs = open_jobs(worker_counts[i])};
        fill_three_shapes(&c.p);
        result *r = time_repeated(name, &c, each_run, 0);
        snprintf(r->extra, sizeof r->extra, "\"entities\": %d, \"workers\": %u, \"ns_per_entity\": %.3f", ENTITIES, fx_jobs_worker_count(c.jobs), ns_per(r, ENTITIES));
        report(r);
        fx_jobs_destroy(c.jobs);
        fx_ecs_world_destroy(c.p.w);
    }

    /* ---- changes: every entity gains a component and loses it again, two
     * moves each; the same from a wide archetype; and a component switched
     * off and on, a move under its twin and back. */
    if (wants("add-remove-100k")) {
        context c = {.p = open_world(TWO, 0)};
        c.entities = fill_two(&c.p);
        per_change(time_repeated("add-remove-100k", &c, add_remove_run, 0));
        free(c.entities);
        fx_ecs_world_destroy(c.p.w);
    }
    if (wants("add-remove-100k-wide")) {
        context c = {.p = open_world(FIVE, 0)};
        c.entities = fill_five(&c.p);
        per_change(time_repeated("add-remove-100k-wide", &c, add_remove_run, 0));
        free(c.entities);
        fx_ecs_world_destroy(c.p.w);
    }
    if (wants("disable-enable-100k")) {
        context c = {.p = open_world(TWO, 0)};
        c.entities = fill_two(&c.p);
        per_change(time_repeated("disable-enable-100k", &c, toggle_run, 0));
        free(c.entities);
        fx_ecs_world_destroy(c.p.w);
    }

    /* ---- saving */
    {
        context c = {.p = open_world(THREE_SHAPES, 0)};
        fill_three_shapes(&c.p);
        uint8_t *saved;
        TRY(fx_ecs_save(c.p.w, &saved, &c.length));
        c.bytes = saved;
        uint64_t n = ENTITIES + LEADERS;
        if (wants("save-encode-100k")) {
            result *r = time_repeated("save-encode-100k", &c, encode_run, c.length);
            snprintf(r->extra, sizeof r->extra, "\"entities\": %llu, \"ns_per_entity\": %.2f, \"mb_s\": %.1f", (unsigned long long)n, ns_per(r, n), mb_per_second(r, c.length));
            report(r);
        }
        if (wants("save-decode-100k")) {
            result *r = time_with_setup("save-decode-100k", &c, decode_setup, decode_run, decode_teardown, c.length);
            snprintf(r->extra, sizeof r->extra, "\"entities\": %llu, \"ns_per_entity\": %.2f, \"mb_s\": %.1f", (unsigned long long)n, ns_per(r, n), mb_per_second(r, c.length));
            report(r);
        }
        fx_ecs_free(saved);
        fx_ecs_world_destroy(c.p.w);
    }

    if (out_path && !write_json(out_path)) return fprintf(stderr, "%s could not be written\n", out_path), 1;
    return 0;
}
