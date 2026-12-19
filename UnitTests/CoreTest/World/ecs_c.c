/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The world as a whole, through the C API: entities changing shape, queries
 * over them, the same work on every core and on none, a world written down
 * and read back, and a world the Zig library wrote read byte for byte. */
#include <stdio.h>
#include <string.h>

#include "fluxion_ecs.h"
#include "fluxion_jobs.h"
#include "fluxion_test.h"

typedef struct Position { float x, y; } Position;
typedef struct Velocity { float x, y; } Velocity;
typedef struct Health { uint16_t points; bool regenerating; } Health;
/* A component that refers to another entity, which is what makes saving one
 * interesting. */
typedef struct Owner { fx_ecs_entity entity; uint32_t since; } Owner;

enum { POSITION, VELOCITY, HEALTH, OWNER, MARKED };
static const fx_ecs_component_desc known[] = {
    {"Position", FX_ECS_STRUCT({"x", FX_ECS_F32}, {"y", FX_ECS_F32}), sizeof(Position), _Alignof(Position)},
    {"Velocity", FX_ECS_STRUCT({"x", FX_ECS_F32}, {"y", FX_ECS_F32}), sizeof(Velocity), _Alignof(Velocity)},
    {"Health", FX_ECS_STRUCT({"points", FX_ECS_U16}, {"regenerating", FX_ECS_BOOL}), sizeof(Health), _Alignof(Health)},
    {"Owner", FX_ECS_STRUCT({"entity", FX_ECS_ENTITY}, {"since", FX_ECS_U32}), sizeof(Owner), _Alignof(Owner)},
    {"Marked", FX_ECS_TAG, 0, 1},
};

/* A known component's id, registered the first time it is asked for. */
static fx_ecs_component id_of(fx_ecs_world *w, int which) {
    fx_ecs_component id;
    FX_REQUIRE(fx_ecs_register(w, &known[which], &id) == FX_ECS_OK);
    return id;
}

static fx_ecs_world *open_world(void) {
    fx_ecs_world *w;
    FX_REQUIRE(fx_ecs_world_create(&w) == FX_ECS_OK);
    return w;
}

typedef struct term { int which; const void *value; } term;
#define POS(a, b) {POSITION, &(Position){(float)(a), (float)(b)}}
#define VEL(a, b) {VELOCITY, &(Velocity){(float)(a), (float)(b)}}
#define HP(p, r) {HEALTH, &(Health){(uint16_t)(p), (r)}}
#define OWN(e, s) {OWNER, &(Owner){(e), (uint32_t)(s)}}
#define MARK {MARKED, &(char){0}}

static fx_ecs_entity spawn_of(fx_ecs_world *w, const term *terms, size_t n) {
    fx_ecs_component ids[8];
    const void *values[8];
    for (size_t i = 0; i < n; i++) ids[i] = id_of(w, terms[i].which), values[i] = terms[i].value;
    fx_ecs_entity e = FX_ECS_NONE;
    FX_REQUIRE(fx_ecs_spawn_with(w, ids, values, n, &e) == FX_ECS_OK);
    return e;
}
#define SPAWN(w, ...) spawn_of(w, (const term[]){__VA_ARGS__}, sizeof((const term[]){__VA_ARGS__}) / sizeof(term))
#define ADD(w, e, t) add_of(w, e, (term)t)
static fx_ecs_status add_of(fx_ecs_world *w, fx_ecs_entity e, term t) { return fx_ecs_add(w, e, id_of(w, t.which), t.value); }

#define GET(w, e, which, T) ((T *)fx_ecs_get(w, e, id_of(w, which)))
#define GET_ALL(w, e, which, T) ((T *)fx_ecs_get_even_disabled(w, e, id_of(w, which)))

static size_t count_of(fx_ecs_world *w, uint32_t flags, const fx_ecs_component *ids, size_t n) {
    fx_ecs_query q;
    FX_REQUIRE(fx_ecs_query_init(w, ids, n, flags, &q) == FX_ECS_OK);
    return fx_ecs_query_count(&q);
}
#define IDS(...) (const fx_ecs_component[]){__VA_ARGS__}, sizeof((const fx_ecs_component[]){__VA_ARGS__}) / sizeof(fx_ecs_component)
#define COUNT(w, ...) count_of(w, 0, IDS(__VA_ARGS__))
#define QUERY(w, q, ...) FX_REQUIRE(fx_ecs_query_init(w, IDS(__VA_ARGS__), 0, q) == FX_ECS_OK)

/* The world saved, then read into a new one that knows `which`. */
static fx_ecs_world *reloaded(fx_ecs_world *w, const int *which, size_t n) {
    uint8_t *bytes;
    size_t length;
    FX_REQUIRE(fx_ecs_save(w, &bytes, &length) == FX_ECS_OK);
    fx_ecs_world *loaded = open_world();
    for (size_t i = 0; i < n; i++) id_of(loaded, which[i]);
    FX_REQUIRE(fx_ecs_load(loaded, bytes, length) == FX_ECS_OK);
    fx_ecs_free(bytes);
    return loaded;
}
#define RELOADED(w, ...) reloaded(w, (const int[]){__VA_ARGS__}, sizeof((const int[]){__VA_ARGS__}) / sizeof(int))

/* ---- Types --------------------------------------------------------------- */

static void types_lay_out_as_c_does(void) {
    fx_ecs_world *w = open_world();
    fx_ecs_component id;
    fx_ecs_component_info info;

    typedef struct Look {
        uint8_t tint;
        float scale[3];
        int32_t layer;
        uint64_t wide;
        int8_t tiny;
        struct { uint32_t a; int16_t b; } pair;
    } Look;
    fx_ecs_component_desc look = {"Look",
                                  FX_ECS_STRUCT({"tint", FX_ECS_ENUM(8, "red", "green", "blue")}, {"scale", FX_ECS_ARRAY(3, FX_ECS_F32)},
                                                {"layer", FX_ECS_I32}, {"wide", FX_ECS_U64}, {"tiny", FX_ECS_I8},
                                                {"pair", FX_ECS_STRUCT({"a", FX_ECS_U32}, {"b", FX_ECS_I16})}),
                                  sizeof(Look), _Alignof(Look)};
    FX_CHECK(fx_ecs_register(w, &look, &id) == FX_ECS_OK);
    FX_CHECK(fx_ecs_component_info_of(w, id, &info) == FX_ECS_OK && info.size == sizeof(Look) && !info.disabled);

    /* An entity is eight bytes, aligned as eight; odd widths take the next size up. */
    typedef struct Odd { uint8_t a; fx_ecs_entity e; uint32_t b; uint16_t c; } Odd;
    fx_ecs_component_desc odd = {"Odd", FX_ECS_STRUCT({"a", FX_ECS_UINT(3)}, {"e", FX_ECS_ENTITY}, {"b", FX_ECS_INT(24)}, {"c", FX_ECS_UINT(9)}),
                                 sizeof(Odd), _Alignof(Odd)};
    FX_CHECK(fx_ecs_register(w, &odd, &id) == FX_ECS_OK);

    /* The same name again: the same type is the same id, another refused. */
    fx_ecs_component again;
    FX_CHECK(fx_ecs_register(w, &look, &again) == FX_ECS_OK && again != FX_ECS_NO_COMPONENT);
    fx_ecs_component_desc changed = look;
    changed.type = FX_ECS_STRUCT({"tint", FX_ECS_U8}), changed.size = 1, changed.alignment = 1;
    FX_CHECK(fx_ecs_register(w, &changed, &again) == FX_ECS_INVALID_ARGUMENT);
    FX_CHECK(fx_ecs_find(w, "Look", 4) == fx_ecs_find(w, "Look", 4) && fx_ecs_find(w, "Nope", 4) == FX_ECS_NO_COMPONENT);

    /* A size that is not the type's says the struct and its description drifted. */
    fx_ecs_component_desc drifted = {"Drifted", FX_ECS_STRUCT({"x", FX_ECS_F32}, {"y", FX_ECS_F32}), 12, 0};
    FX_CHECK(fx_ecs_register(w, &drifted, &id) == FX_ECS_INVALID_ARGUMENT);

    /* What a component may not be. */
    const fx_ecs_type *deep = FX_ECS_U8;
    for (int depth = 0; depth < 40; depth++) {
        static fx_ecs_type nested[40];
        nested[depth] = (fx_ecs_type){.kind = FX_ECS_KIND_ARRAY, .count = 1, .element = deep};
        deep = &nested[depth];
    }
    const fx_ecs_type *const refused[] = {
        NULL,
        FX_ECS_UINT(0),
        FX_ECS_UINT(129),
        FX_ECS_INT(0),
        FX_ECS_FLOAT(24),
        FX_ECS_FLOAT(128),
        &(const fx_ecs_type){.kind = (fx_ecs_kind)99},
        &(const fx_ecs_type){.kind = FX_ECS_KIND_ENUM, .bits = 8},
        &(const fx_ecs_type){.kind = FX_ECS_KIND_ENUM, .bits = 65, .count = 1, .members = (const char *const[]){"one"}},
        FX_ECS_ENUM(8, "fine", "not fine"),
        FX_ECS_ENUM(8, "fine", ""),
        FX_ECS_ARRAY(5000, FX_ECS_U8),
        FX_ECS_ARRAY(2, NULL),
        FX_ECS_STRUCT({"x", FX_ECS_F32}, {"x:y", FX_ECS_F32}),
        FX_ECS_STRUCT({"x", FX_ECS_F32}, {NULL, FX_ECS_F32}),
        FX_ECS_STRUCT({"x", NULL}),
        FX_ECS_STRUCT({"x", FX_ECS_F32}, {"x", FX_ECS_F32}),
        FX_ECS_ENUM(8, "same", "same"),
        &(const fx_ecs_type){.kind = FX_ECS_KIND_STRUCT, .count = 2},
        deep,
    };
    for (size_t i = 0; i < sizeof refused / sizeof *refused; i++) {
        fx_ecs_component_desc bad = {"Bad", refused[i], 0, 0};
        FX_CHECK(fx_ecs_register(w, &bad, &id) == FX_ECS_INVALID_ARGUMENT);
    }
    FX_CHECK(fx_ecs_component_count(w) == 2);
    fx_ecs_world_destroy(w);
}

/* Many component types: the array they are kept in grows under the first
 * ones, and their compiled types must not move with it. */
static void many_component_types(void) {
    fx_ecs_world *w = open_world();
    fx_ecs_component first = id_of(w, HEALTH), id = first;
    for (int i = 0; i < 100; i++) {
        char name[16];
        snprintf(name, sizeof name, "Many%d", i);
        FX_REQUIRE(fx_ecs_register(w, &(fx_ecs_component_desc){name, FX_ECS_STRUCT({"v", FX_ECS_U32}), 4, 4}, &id) == FX_ECS_OK);
        fx_ecs_component twin;
        if (i % 7 == 0) FX_REQUIRE(fx_ecs_disabled_id_of(w, id, &twin) == FX_ECS_OK);
    }
    fx_ecs_component_info info;
    FX_CHECK(fx_ecs_component_info_of(w, first, &info) == FX_ECS_OK && info.size == sizeof(Health) && info.alignment == 2);
    fx_ecs_entity e = SPAWN(w, HP(3, true));
    FX_CHECK(fx_ecs_add(w, e, id, &(uint32_t){77}) == FX_ECS_OK && *(uint32_t *)fx_ecs_get(w, e, id) == 77);
    FX_CHECK(fx_ecs_set_enabled(w, e, first, false) == FX_ECS_OK && GET_ALL(w, e, HEALTH, Health)->points == 3);
    fx_ecs_world *loaded = open_world();
    id_of(loaded, HEALTH);
    for (int i = 0; i < 100; i++) {
        char name[16];
        snprintf(name, sizeof name, "Many%d", i);
        FX_REQUIRE(fx_ecs_register(loaded, &(fx_ecs_component_desc){name, FX_ECS_STRUCT({"v", FX_ECS_U32}), 4, 4}, &id) == FX_ECS_OK);
    }
    uint8_t *bytes;
    size_t length;
    FX_REQUIRE(fx_ecs_save(w, &bytes, &length) == FX_ECS_OK);
    FX_CHECK(fx_ecs_load(loaded, bytes, length) == FX_ECS_OK && fx_ecs_count(loaded) == 1);
    fx_ecs_free(bytes);
    fx_ecs_world_destroy(loaded);
    fx_ecs_world_destroy(w);
}

/* ---- Entities and their shape ------------------------------------------ */

static void an_entity_is_born_with_nothing(void) {
    fx_ecs_world *w = open_world();
    fx_ecs_entity e;
    FX_REQUIRE(fx_ecs_spawn(w, &e) == FX_ECS_OK);
    FX_CHECK(fx_ecs_is_alive(w, e));
    FX_CHECK(!fx_ecs_has(w, e, id_of(w, POSITION)));
    FX_CHECK(!GET(w, e, POSITION, Position));

    FX_CHECK(ADD(w, e, POS(1, 2)) == FX_ECS_OK);
    FX_CHECK(fx_ecs_has(w, e, id_of(w, POSITION)));
    FX_CHECK(GET(w, e, POSITION, Position)->x == 1);

    /* Adding one it already has overwrites rather than moving it. */
    uint32_t archetypes = fx_ecs_archetype_count(w);
    FX_CHECK(ADD(w, e, POS(9, 9)) == FX_ECS_OK);
    FX_CHECK(GET(w, e, POSITION, Position)->x == 9);
    FX_CHECK(fx_ecs_archetype_count(w) == archetypes);
    FX_CHECK(fx_ecs_count(w) == 1);
    fx_ecs_world_destroy(w);
}

static void the_structure_count_moves_with_shape_not_value(void) {
    fx_ecs_world *w = open_world();
    uint64_t seen = fx_ecs_structure(w);
    fx_ecs_entity e;
    FX_REQUIRE(fx_ecs_spawn(w, &e) == FX_ECS_OK);
    FX_CHECK(fx_ecs_structure(w) != seen);
    seen = fx_ecs_structure(w);
    fx_ecs_entity f = SPAWN(w, POS(0, 0));
    FX_CHECK(fx_ecs_structure(w) != seen);
    seen = fx_ecs_structure(w);

    FX_CHECK(ADD(w, e, HP(3, false)) == FX_ECS_OK);
    FX_CHECK(fx_ecs_structure(w) != seen);
    seen = fx_ecs_structure(w);

    /* A value written, by add over one it has or through get, is no change of shape. */
    FX_CHECK(ADD(w, e, HP(4, false)) == FX_ECS_OK);
    GET(w, f, POSITION, Position)->x = 9;
    FX_CHECK(fx_ecs_structure(w) == seen);

    FX_CHECK(fx_ecs_remove(w, e, id_of(w, HEALTH)) == FX_ECS_OK);
    FX_CHECK(fx_ecs_structure(w) != seen);
    seen = fx_ecs_structure(w);
    FX_CHECK(fx_ecs_remove(w, e, id_of(w, HEALTH)) == FX_ECS_OK);
    FX_CHECK(fx_ecs_structure(w) == seen);

    fx_ecs_despawn(w, f);
    FX_CHECK(fx_ecs_structure(w) != seen);
    seen = fx_ecs_structure(w);
    fx_ecs_despawn(w, f);
    FX_CHECK(fx_ecs_structure(w) == seen);
    fx_ecs_world_destroy(w);
}

static void components_come_and_go(void) {
    fx_ecs_world *w = open_world();
    fx_ecs_entity e;
    FX_REQUIRE(fx_ecs_spawn(w, &e) == FX_ECS_OK);
    FX_CHECK(ADD(w, e, POS(1, 2)) == FX_ECS_OK);
    FX_CHECK(ADD(w, e, VEL(3, 4)) == FX_ECS_OK);
    FX_CHECK(ADD(w, e, HP(100, false)) == FX_ECS_OK);

    /* Taking the middle one out leaves the other two untouched. */
    FX_CHECK(fx_ecs_remove(w, e, id_of(w, VELOCITY)) == FX_ECS_OK);
    FX_CHECK(!fx_ecs_has(w, e, id_of(w, VELOCITY)));
    FX_CHECK(GET(w, e, POSITION, Position)->x == 1 && GET(w, e, POSITION, Position)->y == 2);
    FX_CHECK(GET(w, e, HEALTH, Health)->points == 100);
    FX_CHECK(fx_ecs_remove(w, e, id_of(w, VELOCITY)) == FX_ECS_OK);
    FX_CHECK(fx_ecs_remove(w, e, id_of(w, VELOCITY)) == FX_ECS_OK);
    FX_CHECK(fx_ecs_is_alive(w, e));
    fx_ecs_world_destroy(w);
}

static void spawning_with_components_lands_in_one_archetype(void) {
    fx_ecs_world *w = open_world();
    fx_ecs_entity one = SPAWN(w, POS(1, 1), VEL(2, 2), HP(50, false));
    FX_CHECK(fx_ecs_archetype_count(w) == 1);
    FX_CHECK(GET(w, one, VELOCITY, Velocity)->x == 2);
    SPAWN(w, POS(3, 3), VEL(4, 4), HP(60, false));
    FX_CHECK(fx_ecs_archetype_count(w) == 1);
    /* The order components are given in does not make a different shape. */
    SPAWN(w, HP(70, false), POS(5, 5), VEL(6, 6));
    FX_CHECK(fx_ecs_archetype_count(w) == 1);
    FX_CHECK(fx_ecs_count(w) == 3);

    /* The same component twice is no shape at all. */
    fx_ecs_component p = id_of(w, POSITION);
    fx_ecs_entity e;
    FX_CHECK(fx_ecs_spawn_with(w, (const fx_ecs_component[]){p, p}, (const void *const[]){&(Position){0, 0}, &(Position){0, 0}}, 2, &e) ==
             FX_ECS_INVALID_ARGUMENT);
    FX_CHECK(fx_ecs_count(w) == 3);
    fx_ecs_world_destroy(w);
}

static void spawning_many_at_once(void) {
    fx_ecs_world *w = open_world();
    Position at[100];
    Health health[100];
    for (int i = 0; i < 100; i++) at[i] = (Position){(float)i, (float)-i}, health[i] = (Health){(uint16_t)i, i % 2 == 0};
    fx_ecs_entity made[100];
    fx_ecs_component shape[] = {id_of(w, HEALTH), id_of(w, POSITION)};
    uint64_t seen = fx_ecs_structure(w);
    FX_REQUIRE(fx_ecs_spawn_many(w, shape, (const void *const[]){health, at}, 2, 100, made) == FX_ECS_OK);
    FX_CHECK(fx_ecs_structure(w) != seen);
    FX_CHECK(fx_ecs_count(w) == 100 && fx_ecs_archetype_count(w) == 1);
    bool right = true;
    for (int i = 0; i < 100; i++) {
        const Position *p = GET(w, made[i], POSITION, Position);
        const Health *h = GET(w, made[i], HEALTH, Health);
        right &= p && h && p->x == (float)i && p->y == (float)-i && h->points == i && h->regenerating == (i % 2 == 0);
    }
    FX_CHECK(right);
    /* Columns left for the caller, and no entities asked for back. */
    FX_CHECK(fx_ecs_spawn_many(w, shape, NULL, 2, 10, NULL) == FX_ECS_OK);
    FX_CHECK(fx_ecs_count(w) == 110);
    fx_ecs_world_destroy(w);
}

static void a_dead_entity_stays_dead(void) {
    fx_ecs_world *w = open_world();
    fx_ecs_entity first = SPAWN(w, POS(1, 1));
    fx_ecs_despawn(w, first);
    FX_CHECK(!fx_ecs_is_alive(w, first));
    FX_CHECK(!GET(w, first, POSITION, Position));
    FX_CHECK(!fx_ecs_has(w, first, id_of(w, POSITION)));
    FX_CHECK(fx_ecs_count(w) == 0);
    fx_ecs_despawn(w, first);

    /* The next entity takes the same slot with a stepped generation. */
    fx_ecs_entity second = SPAWN(w, POS(2, 2));
    FX_CHECK(FX_ECS_ENTITY_INDEX(first) == FX_ECS_ENTITY_INDEX(second));
    FX_CHECK(FX_ECS_ENTITY_GENERATION(first) != FX_ECS_ENTITY_GENERATION(second));
    FX_CHECK(!fx_ecs_is_alive(w, first) && fx_ecs_is_alive(w, second));
    FX_CHECK(GET(w, second, POSITION, Position)->x == 2);
    FX_CHECK(ADD(w, first, HP(1, false)) == FX_ECS_NO_SUCH_ENTITY);
    FX_CHECK(!fx_ecs_is_alive(w, FX_ECS_NONE) && !fx_ecs_is_alive(w, (fx_ecs_entity)1 << 32 | 77));
    fx_ecs_world_destroy(w);
}

static void removing_a_row_keeps_everyone_findable(void) {
    fx_ecs_world *w = open_world();
    fx_ecs_entity made[64];
    for (int i = 0; i < 64; i++) made[i] = SPAWN(w, POS(i, 0));
    size_t alive = 0;
    for (int i = 0; i < 64; i++) {
        if (i % 3 == 0) fx_ecs_despawn(w, made[i]);
        else alive++;
    }
    FX_CHECK(fx_ecs_count(w) == alive);
    for (int i = 0; i < 64; i++) {
        if (i % 3 == 0) FX_CHECK(!fx_ecs_is_alive(w, made[i]));
        else FX_CHECK(GET(w, made[i], POSITION, Position)->x == (float)i);
    }
    fx_ecs_world_destroy(w);
}

static void changing_shape_keeps_everyones_values(void) {
    fx_ecs_world *w = open_world();
    fx_ecs_entity made[32];
    for (int i = 0; i < 32; i++) made[i] = SPAWN(w, POS(i, 0), HP(i, false));
    for (int i = 0; i < 32; i += 2) FX_CHECK(ADD(w, made[i], VEL(i * 2, 0)) == FX_ECS_OK);
    for (int i = 0; i < 32; i++) {
        FX_CHECK(GET(w, made[i], POSITION, Position)->x == (float)i);
        FX_CHECK(GET(w, made[i], HEALTH, Health)->points == i);
        if (i % 2 == 0) FX_CHECK(GET(w, made[i], VELOCITY, Velocity)->x == (float)(i * 2));
        else FX_CHECK(!fx_ecs_has(w, made[i], id_of(w, VELOCITY)));
    }
    fx_ecs_world_destroy(w);
}

/* ---- Queries ------------------------------------------------------------ */

static void a_query_finds_every_match(void) {
    fx_ecs_world *w = open_world();
    for (int i = 0; i < 10; i++) SPAWN(w, POS(i, 0), VEL(1, 0));
    for (int i = 0; i < 5; i++) SPAWN(w, POS(i, 0), VEL(1, 0), HP(1, false));
    for (int i = 0; i < 7; i++) SPAWN(w, POS(0, 0));
    fx_ecs_component p = id_of(w, POSITION), v = id_of(w, VELOCITY), h = id_of(w, HEALTH);
    FX_CHECK(COUNT(w, p, v) == 15);
    FX_CHECK(COUNT(w, p) == 22);
    FX_CHECK(COUNT(w, p, h) == 5);

    size_t chunks = 0, rows = 0;
    fx_ecs_query q;
    QUERY(w, &q, v, p);
    for (fx_ecs_chunk chunk; fx_ecs_query_next(&q, &chunk);) {
        chunks++, rows += chunk.count;
        /* The columns come in the order asked for. */
        const Velocity *speed = chunk.columns[0];
        for (size_t i = 0; i < chunk.count; i++) FX_CHECK(speed[i].x == 1);
        FX_CHECK((fx_ecs_chunk_optional(w, &chunk, h) != NULL) == (chunk.count == 5));
    }
    FX_CHECK(chunks == 2 && rows == 15);

    /* What a query may not be. */
    FX_CHECK(fx_ecs_query_init(w, IDS(p, p), 0, &q) == FX_ECS_INVALID_ARGUMENT);
    FX_CHECK(fx_ecs_query_init(w, IDS(p, 999), 0, &q) == FX_ECS_INVALID_ARGUMENT);
    FX_CHECK(fx_ecs_query_init(w, &p, 0, 0, &q) == FX_ECS_INVALID_ARGUMENT);
    fx_ecs_world_destroy(w);
}

static void an_emptied_archetype_is_skipped(void) {
    fx_ecs_world *w = open_world();
    fx_ecs_entity only = SPAWN(w, POS(1, 1), VEL(1, 1));
    fx_ecs_component p = id_of(w, POSITION), v = id_of(w, VELOCITY);
    FX_CHECK(COUNT(w, p, v) == 1);
    fx_ecs_despawn(w, only);
    FX_CHECK(fx_ecs_archetype_count(w) >= 1);
    FX_CHECK(COUNT(w, p, v) == 0);
    fx_ecs_query q;
    fx_ecs_chunk chunk;
    QUERY(w, &q, p, v);
    FX_CHECK(!fx_ecs_query_next(&q, &chunk));
    fx_ecs_world_destroy(w);
}

/* ---- On every core, and on none ---------------------------------------- */

static void step(void *context, const fx_ecs_chunk *chunk) {
    float delta = *(const float *)context;
    Position *at = chunk->columns[0];
    const Velocity *speed = chunk->columns[1];
    for (size_t i = 0; i < chunk->count; i++) at[i].x += speed[i].x * delta, at[i].y += speed[i].y * delta;
}

static fx_jobs_jobs *open_jobs(uint32_t workers) {
    fx_jobs_options options;
    fx_jobs_options_init(&options);
    options.workers = workers;
    fx_jobs_jobs *jobs;
    FX_REQUIRE(fx_jobs_create(&options, &jobs) == FX_JOBS_OK);
    return jobs;
}

static void the_same_work_on_every_core_and_on_none(void) {
    for (int mode = 0; mode < 3; mode++) {
        fx_ecs_world *w = open_world();
        for (int i = 0; i < 5000; i++) SPAWN(w, POS(i, 0), VEL(1, 2));
        for (int i = 0; i < 3000; i++) SPAWN(w, POS(i, 0), VEL(-1, 0), HP(1, false));
        fx_jobs_jobs *jobs = mode == 2 ? NULL : open_jobs(mode == 0 ? FX_JOBS_WORKERS_AUTO : 0);
        fx_ecs_component p = id_of(w, POSITION), v = id_of(w, VELOCITY);
        fx_ecs_query q;
        QUERY(w, &q, p, v);
        float delta = 0.5f;
        FX_CHECK(fx_ecs_each(&q, jobs, 256, step, &delta) == FX_ECS_OK);

        size_t checked = 0;
        bool right = true;
        QUERY(w, &q, p, v);
        for (fx_ecs_chunk chunk; fx_ecs_query_next(&q, &chunk);) {
            const Position *at = chunk.columns[0];
            const Velocity *speed = chunk.columns[1];
            for (size_t i = 0; i < chunk.count; i++, checked++) right &= at[i].y == speed[i].y * 0.5f;
        }
        FX_CHECK(right && checked == 8000);
        if (jobs) fx_jobs_destroy(jobs);
        fx_ecs_world_destroy(w);
    }
}

static void a_grain_of_one_is_a_job_per_row(void) {
    fx_ecs_world *w = open_world();
    for (int i = 0; i < 64; i++) SPAWN(w, POS(i, 0), VEL(1, 0));
    fx_jobs_jobs *jobs = open_jobs(FX_JOBS_WORKERS_AUTO);
    fx_ecs_component p = id_of(w, POSITION), v = id_of(w, VELOCITY);
    fx_ecs_query q;
    QUERY(w, &q, p, v);
    float delta = 1;
    FX_CHECK(fx_ecs_each(&q, jobs, 1, step, &delta) == FX_ECS_OK);
    QUERY(w, &q, p, v);
    for (fx_ecs_chunk chunk; fx_ecs_query_next(&q, &chunk);) {
        const Position *at = chunk.columns[0];
        for (size_t i = 0; i < chunk.count; i++) FX_CHECK(at[i].x >= 1 && at[i].x <= 64);
    }
    FX_CHECK(fx_jobs_pending(jobs) == 0);
    fx_jobs_destroy(jobs);
    fx_ecs_world_destroy(w);
}

static void running_over_nothing_is_not_an_error(void) {
    fx_ecs_world *w = open_world();
    fx_jobs_jobs *jobs = open_jobs(0);
    fx_ecs_component p = id_of(w, POSITION), v = id_of(w, VELOCITY);
    fx_ecs_query q;
    QUERY(w, &q, p, v);
    float delta = 1;
    FX_CHECK(fx_ecs_each(&q, jobs, 0, step, &delta) == FX_ECS_OK);
    FX_CHECK(COUNT(w, p, v) == 0);
    fx_jobs_destroy(jobs);
    fx_ecs_world_destroy(w);
}

static void a_tag_is_a_component_in_no_bytes(void) {
    fx_ecs_world *w = open_world();
    fx_ecs_entity tagged = SPAWN(w, POS(1, 0), MARK);
    fx_ecs_entity plain = SPAWN(w, POS(2, 0));
    fx_ecs_component m = id_of(w, MARKED), p = id_of(w, POSITION);
    FX_CHECK(fx_ecs_add(w, plain, m, NULL) == FX_ECS_OK);
    FX_CHECK(fx_ecs_remove(w, plain, m) == FX_ECS_OK);
    FX_CHECK(fx_ecs_has(w, tagged, m) && !fx_ecs_has(w, plain, m));
    FX_CHECK(fx_ecs_get(w, tagged, m) != NULL);
    FX_CHECK(COUNT(w, p, m) == 1);
    fx_ecs_query q;
    fx_ecs_chunk chunk;
    QUERY(w, &q, m, p);
    FX_REQUIRE(fx_ecs_query_next(&q, &chunk));
    FX_CHECK(chunk.count == 1 && chunk.columns[0] && ((Position *)chunk.columns[1])[0].x == 1);

    FX_CHECK(fx_ecs_set_enabled(w, tagged, m, false) == FX_ECS_OK);
    FX_CHECK(COUNT(w, m) == 0);
    FX_CHECK(fx_ecs_set_enabled(w, tagged, m, true) == FX_ECS_OK);
    for (int i = 0; i < 100; i++) SPAWN(w, MARK);
    FX_CHECK(COUNT(w, m) == 101);

    fx_ecs_world *loaded = RELOADED(w, POSITION, MARKED);
    FX_CHECK(COUNT(loaded, id_of(loaded, MARKED)) == 101);
    fx_ecs_world_destroy(loaded);
    fx_ecs_world_destroy(w);
}

/* ---- Switching off ------------------------------------------------------ */

static void an_entity_switched_off_is_passed_over(void) {
    fx_ecs_world *w = open_world();
    fx_ecs_entity on = SPAWN(w, POS(1, 0), VEL(1, 0));
    fx_ecs_entity off = SPAWN(w, POS(2, 0), VEL(1, 0));
    fx_ecs_component p = id_of(w, POSITION), v = id_of(w, VELOCITY), inactive;
    FX_CHECK(COUNT(w, p, v) == 2);

    FX_REQUIRE(fx_ecs_inactive_id(w, &inactive) == FX_ECS_OK);
    FX_CHECK(fx_ecs_add(w, off, inactive, &(fx_ecs_inactive){true}) == FX_ECS_OK);
    FX_CHECK(!fx_ecs_is_active(w, off) && fx_ecs_is_active(w, on));
    FX_CHECK(COUNT(w, p, v) == 1);
    fx_ecs_query q;
    QUERY(w, &q, p, v);
    for (fx_ecs_chunk chunk; fx_ecs_query_next(&q, &chunk);)
        for (size_t i = 0; i < chunk.count; i++) FX_CHECK(chunk.entities[i] == on);

    /* Its components are read as ever, and found by what asks for all. */
    FX_CHECK(GET(w, off, POSITION, Position)->x == 2);
    FX_CHECK(count_of(w, FX_ECS_QUERY_ALL, IDS(p, v)) == 2);
    /* A query naming it visits only what is switched off. */
    FX_CHECK(COUNT(w, p, inactive) == 1);

    FX_CHECK(fx_ecs_remove(w, off, inactive) == FX_ECS_OK);
    FX_CHECK(COUNT(w, p, v) == 2);
    fx_ecs_world_destroy(w);
}

static void a_component_switched_off_comes_back_as_it_was(void) {
    fx_ecs_world *w = open_world();
    fx_ecs_entity e = SPAWN(w, POS(3, 4), HP(9, false));
    fx_ecs_component h = id_of(w, HEALTH), p = id_of(w, POSITION);
    FX_CHECK(fx_ecs_set_enabled(w, e, h, false) == FX_ECS_OK);
    FX_CHECK(!fx_ecs_has(w, e, h) && !fx_ecs_get(w, e, h));
    FX_CHECK(fx_ecs_is_disabled(w, e, h));
    FX_CHECK(COUNT(w, h) == 0 && COUNT(w, p) == 1);
    FX_CHECK(GET_ALL(w, e, HEALTH, Health)->points == 9);

    /* Written while off, it stays off; switching it off twice is once. */
    FX_CHECK(ADD(w, e, HP(5, false)) == FX_ECS_OK);
    FX_CHECK(fx_ecs_set_enabled(w, e, h, false) == FX_ECS_OK);
    FX_CHECK(!fx_ecs_get(w, e, h));
    FX_CHECK(GET_ALL(w, e, HEALTH, Health)->points == 5);

    /* The twin is an id of its own, and says whose it is. */
    fx_ecs_component twin;
    fx_ecs_component_info info;
    FX_REQUIRE(fx_ecs_disabled_id_of(w, h, &twin) == FX_ECS_OK);
    FX_CHECK(fx_ecs_component_info_of(w, twin, &info) == FX_ECS_OK && info.disabled && info.other == h);
    FX_CHECK(!strcmp(info.name, FX_ECS_DISABLED_PREFIX "Health"));
    FX_CHECK(fx_ecs_component_info_of(w, h, &info) == FX_ECS_OK && !info.disabled && info.other == twin);
    fx_ecs_component twice;
    FX_CHECK(fx_ecs_disabled_id_of(w, h, &twice) == FX_ECS_OK && twice == twin);
    FX_CHECK(fx_ecs_disabled_id_of(w, twin, &twice) == FX_ECS_INVALID_ARGUMENT);

    FX_CHECK(fx_ecs_set_enabled(w, e, h, true) == FX_ECS_OK);
    FX_CHECK(GET(w, e, HEALTH, Health)->points == 5);
    FX_CHECK(!fx_ecs_is_disabled(w, e, h));
    FX_CHECK(GET(w, e, POSITION, Position)->y == 4);

    /* Taken off while off, it is gone. */
    FX_CHECK(fx_ecs_set_enabled(w, e, h, false) == FX_ECS_OK);
    FX_CHECK(fx_ecs_remove(w, e, h) == FX_ECS_OK);
    FX_CHECK(!fx_ecs_get_even_disabled(w, e, h));
    fx_ecs_world_destroy(w);
}

/* ---- Saving ------------------------------------------------------------- */

static void what_is_switched_off_is_read_back_switched_off(void) {
    fx_ecs_world *w = open_world();
    fx_ecs_entity quiet = SPAWN(w, POS(1, 2), HP(7, false));
    FX_CHECK(fx_ecs_set_enabled(w, quiet, id_of(w, HEALTH), false) == FX_ECS_OK);
    fx_ecs_entity asleep = SPAWN(w, POS(5, 6));
    fx_ecs_component inactive;
    FX_REQUIRE(fx_ecs_inactive_id(w, &inactive) == FX_ECS_OK);
    FX_CHECK(fx_ecs_add(w, asleep, inactive, &(fx_ecs_inactive){false}) == FX_ECS_OK);

    fx_ecs_world *loaded = RELOADED(w, POSITION, HEALTH);
    fx_ecs_component p = id_of(loaded, POSITION), h = id_of(loaded, HEALTH), off;
    FX_REQUIRE(fx_ecs_inactive_id(loaded, &off) == FX_ECS_OK);
    FX_CHECK(COUNT(loaded, p) == 1 && COUNT(loaded, h) == 0);
    fx_ecs_query q;
    fx_ecs_chunk chunk;
    QUERY(loaded, &q, p, off);
    FX_REQUIRE(fx_ecs_query_next(&q, &chunk));
    FX_CHECK(((Position *)chunk.columns[0])[0].y == 6 && !((fx_ecs_inactive *)chunk.columns[1])[0].itself);
    QUERY(loaded, &q, p);
    FX_REQUIRE(fx_ecs_query_next(&q, &chunk));
    FX_CHECK(GET_ALL(loaded, chunk.entities[0], HEALTH, Health)->points == 7);
    fx_ecs_world_destroy(loaded);
    fx_ecs_world_destroy(w);
}

static void a_world_read_back_is_the_same_world(void) {
    fx_ecs_world *w = open_world();
    fx_ecs_entity made[50];
    for (int i = 0; i < 50; i++) {
        made[i] = SPAWN(w, POS(i, i * 2), HP(i, i % 2 == 0));
        if (i % 3 == 0) FX_CHECK(ADD(w, made[i], VEL(1, -1)) == FX_ECS_OK);
    }
    /* A hole in the middle, so the file is not simply zero to fifty. */
    fx_ecs_despawn(w, made[7]);
    fx_ecs_despawn(w, made[8]);

    fx_ecs_world *loaded = RELOADED(w, POSITION, VELOCITY, HEALTH);
    FX_CHECK(fx_ecs_count(w) == fx_ecs_count(loaded));
    size_t found = 0;
    bool right = true;
    fx_ecs_query q;
    QUERY(loaded, &q, id_of(loaded, POSITION), id_of(loaded, HEALTH));
    for (fx_ecs_chunk chunk; fx_ecs_query_next(&q, &chunk);) {
        const Position *at = chunk.columns[0];
        const Health *health = chunk.columns[1];
        for (size_t i = 0; i < chunk.count; i++, found++)
            right &= at[i].x == (float)health[i].points && at[i].y == at[i].x * 2 && health[i].regenerating == (health[i].points % 2 == 0);
    }
    FX_CHECK(right && found == 48);
    FX_CHECK(COUNT(w, id_of(w, VELOCITY)) == COUNT(loaded, id_of(loaded, VELOCITY)));

    /* The same world saves to the same bytes again. */
    uint8_t *first, *second;
    size_t first_length, second_length;
    fx_ecs_world *again = RELOADED(loaded, POSITION, VELOCITY, HEALTH);
    FX_REQUIRE(fx_ecs_save(loaded, &first, &first_length) == FX_ECS_OK);
    FX_REQUIRE(fx_ecs_save(again, &second, &second_length) == FX_ECS_OK);
    FX_CHECK(first_length == second_length && !memcmp(first, second, first_length));
    fx_ecs_free(first);
    fx_ecs_free(second);
    fx_ecs_world_destroy(again);
    fx_ecs_world_destroy(loaded);
    fx_ecs_world_destroy(w);
}

static void an_entity_pointed_at_is_still_the_right_one(void) {
    fx_ecs_world *w = open_world();
    fx_ecs_entity captain = SPAWN(w, HP(200, false));
    for (int i = 0; i < 5; i++) SPAWN(w, POS(i, 0), OWN(captain, i));
    /* One that points at nobody, which must stay nobody. */
    SPAWN(w, POS(99, 0), OWN(FX_ECS_NONE, 0));

    fx_ecs_world *loaded = RELOADED(w, POSITION, HEALTH, OWNER);
    fx_ecs_entity captains[8];
    size_t n = 0, nobody = 0;
    fx_ecs_query q;
    QUERY(loaded, &q, id_of(loaded, POSITION), id_of(loaded, OWNER));
    for (fx_ecs_chunk chunk; fx_ecs_query_next(&q, &chunk);) {
        const Owner *owner = chunk.columns[1];
        for (size_t i = 0; i < chunk.count; i++) {
            if (owner[i].entity == FX_ECS_NONE) {
                nobody++;
                continue;
            }
            FX_CHECK(fx_ecs_is_alive(loaded, owner[i].entity));
            FX_CHECK(GET(loaded, owner[i].entity, HEALTH, Health)->points == 200);
            if (n < 8) captains[n++] = owner[i].entity;
        }
    }
    FX_CHECK(n == 5 && nobody == 1);
    for (size_t i = 0; i < n; i++) FX_CHECK(captains[i] == captains[0]);
    fx_ecs_world_destroy(loaded);
    fx_ecs_world_destroy(w);
}

static void a_file_that_is_not_a_world(void) {
    fx_ecs_world *w = open_world();
    SPAWN(w, POS(1, 2));
    uint8_t *bytes;
    size_t length;
    FX_REQUIRE(fx_ecs_save(w, &bytes, &length) == FX_ECS_OK);
    fx_ecs_world *loaded = open_world();
    id_of(loaded, POSITION);

    static const uint8_t zeros[32];
    FX_CHECK(fx_ecs_load(loaded, (const uint8_t *)"no", 2) == FX_ECS_NOT_A_WORLD);
    FX_CHECK(fx_ecs_load(loaded, zeros, sizeof zeros) == FX_ECS_NOT_A_WORLD);
    bytes[4] = 99;
    FX_CHECK(fx_ecs_load(loaded, bytes, length) == FX_ECS_UNSUPPORTED_VERSION);
    bytes[4] = 1;

    /* A component the reader does not have at all. */
    fx_ecs_world *other = open_world();
    id_of(other, HEALTH);
    FX_CHECK(fx_ecs_load(other, bytes, length) == FX_ECS_UNKNOWN_COMPONENT);
    FX_CHECK(fx_ecs_count(other) == 0);

    /* Every file cut short is refused, never read past its end. */
    bool refused = true;
    for (size_t cut = 0; cut < length; cut++) {
        fx_ecs_world *part = open_world();
        id_of(part, POSITION);
        refused &= fx_ecs_load(part, bytes, cut) != FX_ECS_OK;
        fx_ecs_world_destroy(part);
    }
    FX_CHECK(refused);
    /* Every byte bent is read as something or refused; nothing crashes. */
    for (size_t at = 0; at < length; at++) {
        for (int flip = 1; flip < 256; flip <<= 1) {
            fx_ecs_world *part = open_world();
            id_of(part, POSITION);
            bytes[at] ^= (uint8_t)flip;
            (void)fx_ecs_load(part, bytes, length);
            bytes[at] ^= (uint8_t)flip;
            fx_ecs_world_destroy(part);
        }
    }
    FX_CHECK(fx_ecs_load(loaded, bytes, length) == FX_ECS_OK && fx_ecs_count(loaded) == 1);
    fx_ecs_free(bytes);
    fx_ecs_world_destroy(other);
    fx_ecs_world_destroy(loaded);
    fx_ecs_world_destroy(w);
}

static void a_component_whose_fields_changed_is_refused(void) {
    typedef struct { uint32_t a; } Thing1;
    typedef struct { uint32_t a, b; } Thing2;
    fx_ecs_component_desc v1 = {"Thing", FX_ECS_STRUCT({"a", FX_ECS_U32}), sizeof(Thing1), 0};
    fx_ecs_component_desc v2 = {"Thing", FX_ECS_STRUCT({"a", FX_ECS_U32}, {"b", FX_ECS_U32}), sizeof(Thing2), 0};
    fx_ecs_world *w = open_world();
    fx_ecs_component id;
    FX_REQUIRE(fx_ecs_register(w, &v1, &id) == FX_ECS_OK);
    fx_ecs_entity e;
    FX_REQUIRE(fx_ecs_spawn_with(w, &id, (const void *const[]){&(Thing1){7}}, 1, &e) == FX_ECS_OK);
    uint8_t *bytes;
    size_t length;
    FX_REQUIRE(fx_ecs_save(w, &bytes, &length) == FX_ECS_OK);

    fx_ecs_world *same = open_world(), *changed = open_world();
    FX_REQUIRE(fx_ecs_register(same, &v1, &id) == FX_ECS_OK);
    FX_CHECK(fx_ecs_load(same, bytes, length) == FX_ECS_OK && fx_ecs_count(same) == 1);
    FX_REQUIRE(fx_ecs_register(changed, &v2, &id) == FX_ECS_OK);
    FX_CHECK(fx_ecs_load(changed, bytes, length) == FX_ECS_COMPONENT_CHANGED);
    fx_ecs_free(bytes);
    fx_ecs_world_destroy(changed);
    fx_ecs_world_destroy(same);
    fx_ecs_world_destroy(w);
}

static void an_empty_world_loads_empty(void) {
    fx_ecs_world *w = open_world();
    fx_ecs_world *loaded = RELOADED(w, POSITION);
    FX_CHECK(fx_ecs_count(loaded) == 0);
    fx_ecs_world_destroy(loaded);
    fx_ecs_world_destroy(w);
}

static void the_world_says_what_it_holds(void) {
    fx_ecs_world *w = open_world();
    for (int i = 0; i < 100; i++) SPAWN(w, POS(i, 0), VEL(0, 0));
    fx_ecs_stats stats;
    fx_ecs_stats_of(w, &stats);
    FX_CHECK(stats.entities == 100 && stats.components == 2 && stats.archetypes == 1);
    FX_CHECK(stats.column_bytes >= 100 * (sizeof(Position) + sizeof(Velocity)));
    fx_ecs_archetype_info info;
    FX_CHECK(fx_ecs_archetype_info_of(w, 0, &info) == FX_ECS_OK && info.id_count == 2 && info.count == 100);
    const Position *at = fx_ecs_archetype_column(w, 0, id_of(w, POSITION));
    FX_CHECK(at && at[99].x == 99);
    FX_CHECK(fx_ecs_archetype_info_of(w, 1, &info) == FX_ECS_INVALID_ARGUMENT);
    fx_ecs_world_destroy(w);
}

/* ---- A world the Zig library wrote -------------------------------------- */

typedef struct Escorting { fx_ecs_entity leader; } Escorting;
typedef struct Look {
    uint8_t tint;
    float scale[3];
    int32_t layer;
    uint64_t wide;
    int8_t tiny;
    struct { uint32_t a; int16_t b; } pair;
} Look;

typedef struct fixture { fx_ecs_component position, velocity, health, escorting, marker, look, inactive; } fixture;

static fixture fixture_components(fx_ecs_world *w) {
    fixture f;
    FX_REQUIRE(fx_ecs_register(w, &(fx_ecs_component_desc){"fixture.Position", FX_ECS_STRUCT({"x", FX_ECS_F32}, {"y", FX_ECS_F32}), sizeof(Position), 0}, &f.position) == FX_ECS_OK);
    FX_REQUIRE(fx_ecs_register(w, &(fx_ecs_component_desc){"fixture.Velocity", FX_ECS_STRUCT({"x", FX_ECS_F32}, {"y", FX_ECS_F32}), sizeof(Velocity), 0}, &f.velocity) == FX_ECS_OK);
    FX_REQUIRE(fx_ecs_register(w, &(fx_ecs_component_desc){"fixture.Health", FX_ECS_STRUCT({"points", FX_ECS_U16}, {"regenerating", FX_ECS_BOOL}), sizeof(Health), 0}, &f.health) == FX_ECS_OK);
    FX_REQUIRE(fx_ecs_register(w, &(fx_ecs_component_desc){"fixture.Escorting", FX_ECS_STRUCT({"leader", FX_ECS_ENTITY}), sizeof(Escorting), 0}, &f.escorting) == FX_ECS_OK);
    FX_REQUIRE(fx_ecs_register(w, &(fx_ecs_component_desc){"fixture.Marker", FX_ECS_TAG, 0, 0}, &f.marker) == FX_ECS_OK);
    FX_REQUIRE(fx_ecs_register(w, &(fx_ecs_component_desc){"fixture.Look", FX_ECS_STRUCT({"tint", FX_ECS_ENUM(8, "red", "green", "blue")}, {"scale", FX_ECS_ARRAY(3, FX_ECS_F32)}, {"layer", FX_ECS_I32},
                             {"wide", FX_ECS_U64}, {"tiny", FX_ECS_I8}, {"pair", FX_ECS_STRUCT({"a", FX_ECS_U32}, {"b", FX_ECS_I16})}), sizeof(Look), 0}, &f.look) == FX_ECS_OK);
    FX_REQUIRE(fx_ecs_inactive_id(w, &f.inactive) == FX_ECS_OK);
    return f;
}

static void the_zig_librarys_world(const char *path) {
    FILE *file = fopen(path, "rb");
    FX_REQUIRE(file);
    static uint8_t zig[4096];
    size_t zig_length = fread(zig, 1, sizeof zig, file);
    fclose(file);
    FX_REQUIRE(zig_length > 8 && zig_length < sizeof zig);

    /* The fingerprints are the Zig library's for the same types. */
    fx_ecs_world *w = open_world();
    fixture f = fixture_components(w);
    static const uint64_t fingerprints[] = {0x3616ccc192931c57, 0x3616ccc192931c57, 0xe085d66687cfd936, 0x4b902bcfea8dcb95,
                                            0xa6d4ae0e73da85a9, 0xfccab125af1915be, 0xb6f740b376cd62e0};
    const fx_ecs_component *ids = &f.position;
    for (int i = 0; i < 7; i++) {
        fx_ecs_component_info info;
        FX_CHECK(fx_ecs_component_info_of(w, ids[i], &info) == FX_ECS_OK && info.fingerprint == fingerprints[i]);
    }

    /* The same world, made the same way, is the same bytes. */
    fx_ecs_entity gone, leader, follower, marked, sleeping, stopped;
    FX_REQUIRE(fx_ecs_spawn_with(w, &f.position, (const void *const[]){&(Position){9, 9}}, 1, &gone) == FX_ECS_OK);
    FX_REQUIRE(fx_ecs_spawn_with(w, (fx_ecs_component[]){f.position, f.velocity, f.health},
                                 (const void *const[]){&(Position){1, 2}, &(Velocity){0.5f, -0.25f}, &(Health){1000, true}}, 3, &leader) == FX_ECS_OK);
    fx_ecs_despawn(w, gone);
    FX_REQUIRE(fx_ecs_spawn_with(w, (fx_ecs_component[]){f.position, f.escorting}, (const void *const[]){&(Position){3, 4}, &(Escorting){leader}}, 2,
                                 &follower) == FX_ECS_OK);
    FX_REQUIRE(fx_ecs_spawn(w, &marked) == FX_ECS_OK);
    FX_REQUIRE(fx_ecs_add(w, marked, f.marker, NULL) == FX_ECS_OK);
    FX_REQUIRE(fx_ecs_add(w, marked, f.look, &(Look){2, {1, 2, 3}, -7, (uint64_t)1 << 40, -3, {300, -300}}) == FX_ECS_OK);
    FX_REQUIRE(fx_ecs_spawn_with(w, (fx_ecs_component[]){f.position, f.velocity}, (const void *const[]){&(Position){5, 6}, &(Velocity){1, 1}}, 2,
                                 &sleeping) == FX_ECS_OK);
    FX_REQUIRE(fx_ecs_add(w, sleeping, f.inactive, &(fx_ecs_inactive){false}) == FX_ECS_OK);
    FX_REQUIRE(fx_ecs_spawn_with(w, (fx_ecs_component[]){f.position, f.velocity}, (const void *const[]){&(Position){7, 8}, &(Velocity){2, 2}}, 2,
                                 &stopped) == FX_ECS_OK);
    FX_REQUIRE(fx_ecs_set_enabled(w, stopped, f.velocity, false) == FX_ECS_OK);
    uint8_t *bytes;
    size_t length;
    FX_REQUIRE(fx_ecs_save(w, &bytes, &length) == FX_ECS_OK);
    FX_CHECK(length == zig_length && !memcmp(bytes, zig, length));
    fx_ecs_free(bytes);
    fx_ecs_world_destroy(w);

    /* And the Zig library's file reads as that world. */
    w = open_world();
    f = fixture_components(w);
    FX_REQUIRE(fx_ecs_load(w, zig, zig_length) == FX_ECS_OK);
    FX_CHECK(fx_ecs_count(w) == 5);
    fx_ecs_query q;
    fx_ecs_chunk chunk;
    QUERY(w, &q, f.escorting);
    FX_REQUIRE(fx_ecs_query_next(&q, &chunk));
    fx_ecs_entity boss = ((Escorting *)chunk.columns[0])[0].leader;
    const Health *health = fx_ecs_get(w, boss, f.health);
    const Velocity *speed = fx_ecs_get(w, boss, f.velocity);
    FX_CHECK(health && health->points == 1000 && health->regenerating && speed && speed->y == -0.25f);
    QUERY(w, &q, f.look, f.marker);
    FX_REQUIRE(fx_ecs_query_next(&q, &chunk));
    const Look *look = chunk.columns[0];
    FX_CHECK(look->tint == 2 && look->scale[2] == 3 && look->layer == -7 && look->wide == (uint64_t)1 << 40 && look->tiny == -3 &&
             look->pair.a == 300 && look->pair.b == -300);
    FX_CHECK(count_of(w, 0, IDS(f.position, f.velocity)) == 1);
    FX_CHECK(count_of(w, FX_ECS_QUERY_ALL, IDS(f.position, f.velocity)) == 2);
    QUERY(w, &q, f.position);
    size_t disabled = 0;
    for (; fx_ecs_query_next(&q, &chunk);)
        for (size_t i = 0; i < chunk.count; i++) disabled += fx_ecs_is_disabled(w, chunk.entities[i], f.velocity);
    FX_CHECK(disabled == 1);
    fx_ecs_world_destroy(w);

    /* Bent anywhere, the file is read as something or refused. */
    for (size_t at = 0; at < zig_length; at++) {
        for (int flip = 1; flip < 256; flip <<= 1) {
            w = open_world();
            fixture_components(w);
            zig[at] ^= (uint8_t)flip;
            (void)fx_ecs_load(w, zig, zig_length);
            zig[at] ^= (uint8_t)flip;
            fx_ecs_world_destroy(w);
        }
    }
}

/* ---- Reading in place ----------------------------------------------------- */

/* What fx_ecs_view says, followed by hand as a binding would. */
static void *read_in_place(const fx_ecs_view *v, fx_ecs_entity e, fx_ecs_component id) {
    uint32_t index = (uint32_t)e, generation = (uint32_t)(e >> 32);
    if (!generation || index >= v->slot_count) return NULL;
    const fx_ecs_slot *slot = &v->slots[index];
    if (slot->generation != generation || !slot->occupied) return NULL;
    const fx_ecs_table_head *table = (const fx_ecs_table_head *)((const uint8_t *)v->tables + (size_t)slot->table * v->table_size);
    for (uint32_t at = 0; at < table->id_count; at++)
        if (table->ids[at] == id) return table->columns[at].bytes + (size_t)slot->row * table->columns[at].stride;
    return NULL;
}

static void the_view_finds_what_get_finds(void) {
    fx_ecs_world *w = open_world();
    /* Taken before anything is spawned: it follows the world as it grows. */
    const fx_ecs_view *r = fx_ecs_view_of(w);
    fx_ecs_entity made[64];
    for (int i = 0; i < 64; i++) made[i] = i % 3 ? SPAWN(w, POS(i, -i), VEL(1, 2)) : SPAWN(w, HP(i, 1));
    fx_ecs_despawn(w, made[7]);
    FX_CHECK(ADD(w, made[8], HP(8, 2)) == FX_ECS_OK);
    for (int i = 0; i < 64; i++) {
        for (int which = POSITION; which <= HEALTH; which++)
            FX_CHECK(read_in_place(r, made[i], id_of(w, which)) == fx_ecs_get(w, made[i], id_of(w, which)));
    }
    FX_CHECK(!read_in_place(r, made[7], id_of(w, POSITION)) && !read_in_place(r, FX_ECS_NONE, id_of(w, POSITION)));
    FX_CHECK(((Position *)read_in_place(r, made[10], id_of(w, POSITION)))->x == 10.0f);
    FX_CHECK(r->live == fx_ecs_count(w) && r->structure == fx_ecs_structure(w));
    /* Every table's ids end in FX_ECS_NO_COMPONENT, the empty one's too. */
    for (uint32_t t = 0; t < fx_ecs_archetype_count(w); t++) {
        const fx_ecs_table_head *table = (const fx_ecs_table_head *)((const uint8_t *)r->tables + t * r->table_size);
        FX_CHECK(table->ids[table->id_count] == FX_ECS_NO_COMPONENT);
    }
    fx_ecs_world_destroy(w);
}

int main(int argc, char **argv) {
    types_lay_out_as_c_does();
    many_component_types();
    an_entity_is_born_with_nothing();
    the_structure_count_moves_with_shape_not_value();
    components_come_and_go();
    spawning_with_components_lands_in_one_archetype();
    spawning_many_at_once();
    a_dead_entity_stays_dead();
    removing_a_row_keeps_everyone_findable();
    changing_shape_keeps_everyones_values();
    a_query_finds_every_match();
    an_emptied_archetype_is_skipped();
    the_same_work_on_every_core_and_on_none();
    a_grain_of_one_is_a_job_per_row();
    running_over_nothing_is_not_an_error();
    a_tag_is_a_component_in_no_bytes();
    an_entity_switched_off_is_passed_over();
    a_component_switched_off_comes_back_as_it_was();
    what_is_switched_off_is_read_back_switched_off();
    a_world_read_back_is_the_same_world();
    an_entity_pointed_at_is_still_the_right_one();
    a_file_that_is_not_a_world();
    a_component_whose_fields_changed_is_refused();
    an_empty_world_loads_empty();
    the_world_says_what_it_holds();
    the_view_finds_what_get_finds();
    FX_REQUIRE(argc > 1);
    the_zig_librarys_world(argv[1]);
    return fx_test_result("fluxion_ecs.h");
}
