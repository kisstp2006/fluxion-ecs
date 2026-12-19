/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/*
 * Fluxion ECS - the world, and everything in it.
 *
 *     fx_ecs_world *world;
 *     fx_ecs_world_create(&world);
 *
 *     fx_ecs_component position, velocity;
 *     fx_ecs_register(world, &(fx_ecs_component_desc){"Position", FX_ECS_STRUCT({"x", FX_ECS_F32}, {"y", FX_ECS_F32}), sizeof(Position)}, &position);
 *     fx_ecs_register(world, &(fx_ecs_component_desc){"Velocity", FX_ECS_STRUCT({"x", FX_ECS_F32}, {"y", FX_ECS_F32}), sizeof(Velocity)}, &velocity);
 *
 *     fx_ecs_component shape[] = {position, velocity};
 *     const void *values[] = {&(Position){0, 0}, &(Velocity){1, 0}};
 *     fx_ecs_entity ship;
 *     fx_ecs_spawn_with(world, shape, values, 2, &ship);
 *
 *     fx_ecs_query q;
 *     fx_ecs_query_init(world, shape, 2, 0, &q);
 *     for (fx_ecs_chunk chunk; fx_ecs_query_next(&q, &chunk);) {
 *         Position *at = chunk.columns[0];
 *         const Velocity *speed = chunk.columns[1];
 *         for (size_t i = 0; i < chunk.count; i++) at[i].x += speed[i].x * delta;
 *     }
 *
 * Entities are grouped by what they are made of. Everything with exactly the
 * same set of components lives in one table, an archetype, in rows that line
 * up, so a query hands out plain arrays and the loop over them is an ordinary
 * loop. Adding a component moves the entity to the table with the larger set:
 * a few memcpys, and the price of that layout.
 *
 * A component is plain data, described once when it is registered: a name and
 * its type, given as a tree of fx_ecs_type values. From that one description
 * come the bytes a save writes (the same as the Zig library's for the same
 * type), the layout C, C3 and C# lay the struct out in, and where the
 * entities in it are, to be rewritten when a world is loaded. See
 * fx_ecs_component_desc.
 *
 * An entity is eight bytes with a generation in them (a Fluxion Id handle,
 * fluxion_id.h): a handle to something that died reads as dead for ever.
 * Zero is no entity, so a component that was zeroed holds none.
 *
 * Nothing here is thread-safe: a world is changed from one thread. The work
 * that runs on many is reading and writing component values inside a query,
 * where each chunk belongs to one job (fx_ecs_each).
 */
#ifndef FLUXION_ECS_H
#define FLUXION_ECS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "fluxion_basics.h"

#if !defined(FX_ECS_SHARED)
# define FX_ECS_API
#elif defined(FX_ECS_BUILD)
# define FX_ECS_API FX_EXPORT
#else
# define FX_ECS_API FX_IMPORT
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define FX_ECS_ABI_VERSION 3u

typedef enum fx_ecs_status {
    FX_ECS_OK = 0,
    FX_ECS_OUT_OF_MEMORY = 1,
    /* More component types than one world may know: FX_ECS_MAX_COMPONENTS. */
    FX_ECS_TOO_MANY_COMPONENTS = 2,
    /* The entity is not alive. */
    FX_ECS_NO_SUCH_ENTITY = 3,
    /* A caller's mistake: a type that describes what a component may not be,
     * a size that is not the type's, a component id the world never gave, the
     * same component twice in one set. */
    FX_ECS_INVALID_ARGUMENT = 4,
    /* fx_ecs_load: the first four bytes are not a world's. */
    FX_ECS_NOT_A_WORLD = 5,
    /* fx_ecs_load: a container version this build cannot read. */
    FX_ECS_UNSUPPORTED_VERSION = 6,
    /* fx_ecs_load: a component of this name has a different type here. */
    FX_ECS_COMPONENT_CHANGED = 7,
    /* fx_ecs_load: a component this world has not registered. */
    FX_ECS_UNKNOWN_COMPONENT = 8,
    /* fx_ecs_load: the file says something that cannot be true of itself. */
    FX_ECS_CORRUPT = 9
} fx_ecs_status;

FX_ECS_API uint32_t fx_ecs_abi_version(void);
FX_ECS_API const char *fx_ecs_status_name(int status);

/* ---- Entities and components ------------------------------------------- */

/* index in the low 32 bits, generation in the high; 0 is none. */
typedef uint64_t fx_ecs_entity;
#define FX_ECS_NONE ((fx_ecs_entity)0)
#define FX_ECS_ENTITY_INDEX(e) ((uint32_t)(e))
#define FX_ECS_ENTITY_GENERATION(e) ((uint32_t)((e) >> 32))

/* Which component, inside one world: handed out in the order they are
 * registered, so it means nothing to another world or another run. */
typedef uint16_t fx_ecs_component;
#define FX_ECS_NO_COMPONENT ((fx_ecs_component)0xFFFF)
#define FX_ECS_MAX_COMPONENTS 1024u
/* The largest one value may be. */
#define FX_ECS_MAX_COMPONENT_SIZE 4096u

/*
 * What a component's bytes are: a tree of these, most often a struct at its
 * root.
 *
 *   FX_ECS_KIND_BOOL     one byte, 0 or 1
 *   FX_ECS_KIND_UINT     `bits` wide (1 to 128), in the smallest of 1, 2, 4,
 *   FX_ECS_KIND_INT      8 or 16 bytes it fits
 *   FX_ECS_KIND_FLOAT    `bits` 16, 32 or 64
 *   FX_ECS_KIND_ENTITY   an fx_ecs_entity, rewritten when a world is loaded
 *   FX_ECS_KIND_ENUM     a tag `bits` wide (1 to 64, `signed_tag` for a signed
 *                        one) below `count`: `members` are its names, worth 0,
 *                        1, 2...
 *   FX_ECS_KIND_ARRAY    `count` of `element`, one after another
 *   FX_ECS_KIND_STRUCT   `count` `fields`, each at the next multiple of its
 *                        alignment, as C lays out the matching struct
 *
 * No pointers, slices, optionals or unions: a component is plain data, moved
 * by memcpy. Names are letters, digits and `_`. The tree is read while the
 * call that takes it runs and kept no longer. The macros below write one in
 * place:
 *
 *     FX_ECS_STRUCT({"tint", FX_ECS_ENUM(8, "red", "green", "blue")},
 *                   {"scale", FX_ECS_ARRAY(3, FX_ECS_F32)},
 *                   {"owner", FX_ECS_ENTITY})
 */
typedef enum fx_ecs_kind {
    FX_ECS_KIND_BOOL = 0,
    FX_ECS_KIND_UINT = 1,
    FX_ECS_KIND_INT = 2,
    FX_ECS_KIND_FLOAT = 3,
    FX_ECS_KIND_ENTITY = 4,
    FX_ECS_KIND_ENUM = 5,
    FX_ECS_KIND_ARRAY = 6,
    FX_ECS_KIND_STRUCT = 7
} fx_ecs_kind;

typedef struct fx_ecs_type fx_ecs_type;

/* One field of a struct: its name and its type. */
typedef struct fx_ecs_field {
    const char *name;
    const fx_ecs_type *type;
} fx_ecs_field;

struct fx_ecs_type {
    fx_ecs_kind kind;
    uint32_t bits;
    /* FX_ECS_KIND_ENUM: its tag is signed. */
    bool signed_tag;
    /* Elements of an array, members of an enum, fields of a struct. */
    uint32_t count;
    const fx_ecs_type *element;
    const char *const *members;
    const fx_ecs_field *fields;
};

#define FX_ECS_COUNT_OF(type, ...) ((uint32_t)(sizeof((type[]){__VA_ARGS__}) / sizeof(type)))
#define FX_ECS_BOOL (&(const fx_ecs_type){.kind = FX_ECS_KIND_BOOL})
#define FX_ECS_UINT(width) (&(const fx_ecs_type){.kind = FX_ECS_KIND_UINT, .bits = (width)})
#define FX_ECS_INT(width) (&(const fx_ecs_type){.kind = FX_ECS_KIND_INT, .bits = (width)})
#define FX_ECS_FLOAT(width) (&(const fx_ecs_type){.kind = FX_ECS_KIND_FLOAT, .bits = (width)})
#define FX_ECS_U8 FX_ECS_UINT(8)
#define FX_ECS_U16 FX_ECS_UINT(16)
#define FX_ECS_U32 FX_ECS_UINT(32)
#define FX_ECS_U64 FX_ECS_UINT(64)
#define FX_ECS_I8 FX_ECS_INT(8)
#define FX_ECS_I16 FX_ECS_INT(16)
#define FX_ECS_I32 FX_ECS_INT(32)
#define FX_ECS_I64 FX_ECS_INT(64)
#define FX_ECS_F16 FX_ECS_FLOAT(16)
#define FX_ECS_F32 FX_ECS_FLOAT(32)
#define FX_ECS_F64 FX_ECS_FLOAT(64)
#define FX_ECS_ENTITY (&(const fx_ecs_type){.kind = FX_ECS_KIND_ENTITY})
/* An enum with an unsigned tag `width` bits wide, its member names after. */
#define FX_ECS_ENUM(width, ...) \
    (&(const fx_ecs_type){.kind = FX_ECS_KIND_ENUM, .bits = (width), .count = FX_ECS_COUNT_OF(const char *, __VA_ARGS__), \
                          .members = (const char *const[]){__VA_ARGS__}})
/* The same with a signed tag. */
#define FX_ECS_SIGNED_ENUM(width, ...) \
    (&(const fx_ecs_type){.kind = FX_ECS_KIND_ENUM, .bits = (width), .signed_tag = true, \
                          .count = FX_ECS_COUNT_OF(const char *, __VA_ARGS__), .members = (const char *const[]){__VA_ARGS__}})
#define FX_ECS_ARRAY(length, of) (&(const fx_ecs_type){.kind = FX_ECS_KIND_ARRAY, .count = (length), .element = (of)})
/* A struct of `{"name", type}` fields, in order. */
#define FX_ECS_STRUCT(...) \
    (&(const fx_ecs_type){.kind = FX_ECS_KIND_STRUCT, .count = FX_ECS_COUNT_OF(fx_ecs_field, __VA_ARGS__), \
                          .fields = (const fx_ecs_field[]){__VA_ARGS__}})
/* A struct of no fields: a tag, in no bytes. */
#define FX_ECS_TAG (&(const fx_ecs_type){.kind = FX_ECS_KIND_STRUCT})

/*
 * A component type.
 *
 * `name` is what a save is keyed on: unique in the program, stable across
 * runs. `type` is what it is made of.
 *
 * `size` and `alignment`, when not 0, are checked against the type's: what
 * catches a struct and its description that have drifted apart.
 */
typedef struct fx_ecs_component_desc {
    const char *name;
    const fx_ecs_type *type;
    size_t size, alignment;
} fx_ecs_component_desc;

/* What the world remembers about a component type. */
typedef struct fx_ecs_component_info {
    const char *name;
    /* Fluxion Data's fingerprint of the type: XXH64 over Fluxion Data's
     * description of it, `entity` spelled out as the handle it is. What a
     * save checks the layout by; the same as the Zig library's. */
    uint64_t fingerprint;
    uint32_t size, alignment;
    /* The component it is the other half of: a disabled twin's component, a
     * component's disabled twin; FX_ECS_NO_COMPONENT where none is made yet. */
    fx_ecs_component other;
    bool disabled;
} fx_ecs_component_info;

typedef struct fx_ecs_world fx_ecs_world;

FX_ECS_API fx_ecs_status fx_ecs_world_create(fx_ecs_world **out);
FX_ECS_API void fx_ecs_world_destroy(fx_ecs_world *world);

/* The id for this component type, given the first time its name is seen.
 * The same name again with the same type is the same id; with another,
 * FX_ECS_INVALID_ARGUMENT. */
FX_ECS_API fx_ecs_status fx_ecs_register(fx_ecs_world *world, const fx_ecs_component_desc *desc, fx_ecs_component *out);
/* The id a name has, or FX_ECS_NO_COMPONENT. */
FX_ECS_API fx_ecs_component fx_ecs_find(const fx_ecs_world *world, const char *name, size_t length);
FX_ECS_API uint32_t fx_ecs_component_count(const fx_ecs_world *world);
FX_ECS_API fx_ecs_status fx_ecs_component_info_of(const fx_ecs_world *world, fx_ecs_component id, fx_ecs_component_info *out);

/* What an entity switched off has on it, for every query to pass over:
 * named "World.Inactive", a struct of one bool `itself`, registered the first
 * time it is asked for. `itself` says it was switched off itself rather than
 * for being part of something switched off; nothing here reads it. */
#define FX_ECS_INACTIVE_NAME "World.Inactive"
typedef struct fx_ecs_inactive {
    bool itself;
} fx_ecs_inactive;
FX_ECS_API fx_ecs_status fx_ecs_inactive_id(fx_ecs_world *world, fx_ecs_component *out);

/* A switched-off component is held under its disabled twin: the same bytes
 * under another id, named "disabled:" and its component's name. */
#define FX_ECS_DISABLED_PREFIX "disabled:"
FX_ECS_API fx_ecs_status fx_ecs_disabled_id_of(fx_ecs_world *world, fx_ecs_component id, fx_ecs_component *out);

/* A new entity with no components. */
FX_ECS_API fx_ecs_status fx_ecs_spawn(fx_ecs_world *world, fx_ecs_entity *out);
/* A new entity with these components, put straight into its final table:
 * values[i] is the value of ids[i]. */
FX_ECS_API fx_ecs_status fx_ecs_spawn_with(fx_ecs_world *world, const fx_ecs_component *ids, const void *const *values,
                                           size_t count, fx_ecs_entity *out);
/* `n` entities of one shape at once: columns[i] holds n values of ids[i] one
 * after another (NULL leaves them for the caller to write), out[] gets the
 * entities (or NULL). */
FX_ECS_API fx_ecs_status fx_ecs_spawn_many(fx_ecs_world *world, const fx_ecs_component *ids, const void *const *columns,
                                           size_t count, size_t n, fx_ecs_entity *out);
/* Take an entity and everything on it out of the world. Gone already: nothing. */
FX_ECS_API void fx_ecs_despawn(fx_ecs_world *world, fx_ecs_entity entity);
FX_ECS_API bool fx_ecs_is_alive(const fx_ecs_world *world, fx_ecs_entity entity);
/* How many entities are alive. */
FX_ECS_API size_t fx_ecs_count(const fx_ecs_world *world);
/* Moves on every spawn, despawn, and component added or taken off; not when a
 * value is written. What something kept beside the world is checked against. */
FX_ECS_API uint64_t fx_ecs_structure(const fx_ecs_world *world);

/* Put `value` on `entity`, moving it to the table that has this component
 * too; one it has already (switched off or on) is overwritten where it is. */
FX_ECS_API fx_ecs_status fx_ecs_add(fx_ecs_world *world, fx_ecs_entity entity, fx_ecs_component id, const void *value);
/* Take a component off, switched on or off. One it has not got: nothing. */
FX_ECS_API fx_ecs_status fx_ecs_remove(fx_ecs_world *world, fx_ecs_entity entity, fx_ecs_component id);
/* Switch a component off (held under its twin, invisible to get, has and
 * queries) or back on, the value it was. One it has not got: nothing. */
FX_ECS_API fx_ecs_status fx_ecs_set_enabled(fx_ecs_world *world, fx_ecs_entity entity, fx_ecs_component id, bool on);
FX_ECS_API bool fx_ecs_is_disabled(const fx_ecs_world *world, fx_ecs_entity entity, fx_ecs_component id);

/* The component's bytes on `entity`, to read or write, or NULL when it has
 * none (or has it switched off). Good until the next spawn, despawn, add or
 * remove in the world. */
FX_ECS_API void *fx_ecs_get(const fx_ecs_world *world, fx_ecs_entity entity, fx_ecs_component id);
/* fx_ecs_get, finding one switched off too. */
FX_ECS_API void *fx_ecs_get_even_disabled(const fx_ecs_world *world, fx_ecs_entity entity, fx_ecs_component id);
FX_ECS_API bool fx_ecs_has(const fx_ecs_world *world, fx_ecs_entity entity, fx_ecs_component id);
/* Alive and without an inactive on it. */
FX_ECS_API bool fx_ecs_is_active(const fx_ecs_world *world, fx_ecs_entity entity);

/* ---- Reading in place --------------------------------------------------- */

/* An entity's slot: its generation (never 0), whether it is taken (1) or
 * free (0), and its row in its table. */
typedef struct fx_ecs_slot {
    uint32_t generation, occupied, row, table;
} fx_ecs_slot;

/* A table's column: its first row's bytes, and how far apart rows are. */
typedef struct fx_ecs_column {
    uint8_t *bytes;
    uint32_t stride, alignment;
} fx_ecs_column;

/* How every table starts: its sorted ids, followed by FX_ECS_NO_COMPONENT,
 * which is above them all, how many there are, and a column for each, in the
 * same order. */
typedef struct fx_ecs_table_head {
    const fx_ecs_component *ids;
    uint32_t id_count;
    const fx_ecs_column *columns;
} fx_ecs_table_head;

/* What fx_ecs_is_alive, fx_ecs_get, fx_ecs_count and fx_ecs_structure read,
 * for a binding that would rather read it itself than call each time: the
 * world's own fields, at an address that stays put while it lives, kept up to
 * date by the world. What slots and tables point at moves when the world
 * changes shape, so a reader reads them again each time. An entity is alive
 * when its index is below the slot count and its slot is taken with its
 * generation (so FX_ECS_NONE never is); its component is the column at the
 * id's place among its table's ids, at its row, the table being table_size
 * bytes on from the one before. Nothing here is written by a reader. */
typedef struct fx_ecs_view {
    const fx_ecs_slot *slots;
    size_t slot_count;
    const void *tables;
    size_t live;
    uint64_t structure;
    uint32_t table_size;
} fx_ecs_view;
FX_ECS_API const fx_ecs_view *fx_ecs_view_of(const fx_ecs_world *world);

/* ---- Queries ------------------------------------------------------------ */

#define FX_ECS_MAX_TERMS 16u

/* fx_ecs_query_init flags: visit entities switched off too. A query that
 * names the inactive component visits them anyway. */
#define FX_ECS_QUERY_ALL 1u

/* A walk over every table that has all of `ids`, whatever else it has. Made
 * on the stack for one pass; no world changes while it runs. */
typedef struct fx_ecs_query {
    fx_ecs_world *world;
    uint32_t count, at;
    fx_ecs_component ids[FX_ECS_MAX_TERMS];
    fx_ecs_component skip;
    uint32_t strides[FX_ECS_MAX_TERMS];
} fx_ecs_query;

/* Rows of one table that have every component asked for: columns[i] is
 * `count` values of ids[i], lined up with `entities`. */
typedef struct fx_ecs_chunk {
    const fx_ecs_entity *entities;
    size_t count;
    void *columns[FX_ECS_MAX_TERMS];
    /* Which table, and which of its rows entities[0] is. */
    uint32_t archetype;
    size_t first;
} fx_ecs_chunk;

FX_ECS_API fx_ecs_status fx_ecs_query_init(fx_ecs_world *world, const fx_ecs_component *ids, size_t count, uint32_t flags,
                                           fx_ecs_query *out);
/* The next non-empty table, or false. */
FX_ECS_API bool fx_ecs_query_next(fx_ecs_query *query, fx_ecs_chunk *out);
/* How many entities the query matches: no pass over the rows. */
FX_ECS_API size_t fx_ecs_query_count(fx_ecs_query *query);
/* Rows [from, to) of a chunk, as a chunk of their own. */
FX_ECS_API void fx_ecs_chunk_part(const fx_ecs_query *query, const fx_ecs_chunk *chunk, size_t from, size_t to, fx_ecs_chunk *out);
/* This chunk's values of a component the query does not ask for, when its
 * rows have one; NULL when they have not. */
FX_ECS_API void *fx_ecs_chunk_optional(const fx_ecs_world *world, const fx_ecs_chunk *chunk, fx_ecs_component id);

/* fn over every chunk of the query, at most `grain` rows each (0: 1024), on
 * `jobs` (a fluxion_jobs.h scheduler; NULL: this thread, in order). Chunks do
 * not overlap, so nothing locks; fn must not change the world. */
typedef void (*fx_ecs_chunk_fn)(void *context, const fx_ecs_chunk *chunk);
struct fx_jobs_jobs;
FX_ECS_API fx_ecs_status fx_ecs_each(fx_ecs_query *query, struct fx_jobs_jobs *jobs, size_t grain, fx_ecs_chunk_fn fn, void *context);

/* ---- Tables ------------------------------------------------------------- */

/* Every set of components any entity has had, for what shows a whole world. */
typedef struct fx_ecs_archetype_info {
    const fx_ecs_component *ids;
    uint32_t id_count;
    const fx_ecs_entity *entities;
    size_t count;
} fx_ecs_archetype_info;
FX_ECS_API uint32_t fx_ecs_archetype_count(const fx_ecs_world *world);
FX_ECS_API fx_ecs_status fx_ecs_archetype_info_of(const fx_ecs_world *world, uint32_t archetype, fx_ecs_archetype_info *out);
/* A table's values of one component, or NULL. */
FX_ECS_API void *fx_ecs_archetype_column(const fx_ecs_world *world, uint32_t archetype, fx_ecs_component id);

typedef struct fx_ecs_stats {
    size_t entities, archetypes, components;
    /* Bytes the columns hold room for: the part that grows with the world. */
    size_t column_bytes;
} fx_ecs_stats;
FX_ECS_API void fx_ecs_stats_of(const fx_ecs_world *world, fx_ecs_stats *out);

/* ---- Saving ------------------------------------------------------------- */

/*
 *   FXWD, version 1, three zero bytes
 *   components   each one's name and fingerprint, in this world's order
 *   shapes       every table holding something: its components, its entities
 *   values       every table's columns, through Fluxion Data's rules
 *
 * The shapes come first, so every entity exists before the first value is
 * read and an entity in a component is rewritten to the one this world made.
 * The same world saves to the same bytes as the Zig library.
 */
/* Write the world into fresh memory; give it back with fx_ecs_free. */
FX_ECS_API fx_ecs_status fx_ecs_save(const fx_ecs_world *world, uint8_t **bytes, size_t *length);
FX_ECS_API void fx_ecs_free(void *bytes);
/* Read a world into `world` (empty, its components registered): a component
 * found by name, checked by fingerprint; entities made anew and every entity
 * inside a component rewritten to match. */
FX_ECS_API fx_ecs_status fx_ecs_load(fx_ecs_world *world, const uint8_t *bytes, size_t length);

#ifdef __cplusplus
}
#endif
#endif
