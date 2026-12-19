/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* What the parts of the core share: the world, its tables, its registry. */
#ifndef FLUXION_ECS_INTERNAL_H
#define FLUXION_ECS_INTERNAL_H

#include "fluxion_ecs.h"
#include "fluxion_id.h"

#include <stdlib.h>
#include <string.h>

/* ---- Types: fluxion_ecs_schema.c ---------------------------------------- */

/* One step of writing or reading a value, at `offset` in it. */
typedef enum ecs_op_kind {
    ECS_RAW,    /* `bytes` bytes as they lie: floats, 8-bit integers */
    ECS_BOOL,   /* one byte, 0 or 1 */
    ECS_UINT,   /* `bits` wide, in `bytes` bytes */
    ECS_INT,
    ECS_ENUM,   /* a `bits`-wide tag below `members` */
    ECS_ENTITY, /* a u64 varint, rewritten on load */
} ecs_op_kind;

typedef struct ecs_op {
    uint8_t kind, bits, is_signed, reserved;
    uint32_t bytes, offset, members;
} ecs_op;

/* A component's type compiled: what the bytes are, where they are, how to
 * write them. */
typedef struct ecs_schema {
    char *description; /* Fluxion Data's, `entity` spelled out: what the fingerprint is of */
    size_t description_length;
    uint64_t fingerprint;
    uint32_t size, alignment;
    ecs_op *ops;
    uint32_t op_count;
    /* The most bytes one value can take written down. */
    uint32_t max_written;
    /* Every byte of a value is written as it lies: a column is one memcpy. */
    bool raw;
    bool has_entities;
} ecs_schema;

fx_ecs_status ecs_schema_compile(const fx_ecs_type *type, ecs_schema *out);
void ecs_schema_free(ecs_schema *schema);

/* ---- The world ------------------------------------------------------------ */

typedef struct ecs_component {
    char *name;
    size_t name_length;
    const ecs_schema *schema; /* a twin's is its component's */
    /* Its own schema, on the heap so it stays put as the array grows; NULL
     * for a twin. */
    ecs_schema *own;
    fx_ecs_component other;
    bool disabled;
} ecs_component;

/* The tables a component added, taken off, or swapped for the other of its
 * pair leads to from this one; UINT32_MAX where not known yet. */
typedef struct ecs_edge {
    fx_ecs_component id;
    uint32_t add, remove, swap;
} ecs_edge;

typedef struct ecs_column {
    uint8_t *bytes; /* aligned for the component, inside the table's block */
    uint32_t stride, alignment;
} ecs_column;

/* Every entity with exactly this set of components: one row each, the rows of
 * every column lined up, one capacity for them all. */
typedef struct ecs_archetype {
    fx_ecs_component *ids; /* sorted, FX_ECS_NO_COMPONENT after them */
    uint32_t id_count;
    ecs_column *columns;
    fx_ecs_entity *entities;
    size_t count, capacity;
    /* One allocation: the columns' headers, the ids, then the entities and
     * every column's values, so a query visiting a table touches one place. */
    void *block;
    uint64_t hash;
    ecs_edge *edges;
    uint32_t edge_count, edge_capacity;
} ecs_archetype;

/* An entity's slot, sixteen bytes: fluxion-id's generation and occupied
 * words, and where its row is. fluxion-id's free-list link is the row's word,
 * read only while the slot is free, when there is no row. */
typedef struct ecs_slot {
    uint32_t generation, occupied, row, archetype;
} ecs_slot;

/* fx_ecs_view hands these out as the header's slots, columns and tables. */
_Static_assert(sizeof(ecs_slot) == sizeof(fx_ecs_slot) && offsetof(ecs_slot, generation) == offsetof(fx_ecs_slot, generation) &&
                   offsetof(ecs_slot, occupied) == offsetof(fx_ecs_slot, occupied) && offsetof(ecs_slot, row) == offsetof(fx_ecs_slot, row) &&
                   offsetof(ecs_slot, archetype) == offsetof(fx_ecs_slot, table),
               "a slot as the header has it");
_Static_assert(sizeof(ecs_column) == sizeof(fx_ecs_column) && offsetof(ecs_column, bytes) == offsetof(fx_ecs_column, bytes) &&
                   offsetof(ecs_column, stride) == offsetof(fx_ecs_column, stride),
               "a column as the header has it");
_Static_assert(offsetof(ecs_archetype, ids) == offsetof(fx_ecs_table_head, ids) &&
                   offsetof(ecs_archetype, id_count) == offsetof(fx_ecs_table_head, id_count) &&
                   offsetof(ecs_archetype, columns) == offsetof(fx_ecs_table_head, columns),
               "a table starts as the header has it");

struct fx_ecs_world {
    /* fx_ecs_view, in place: see the asserts after. */
    ecs_slot *slots;
    size_t slot_count;
    ecs_archetype *archetypes;
    size_t live;
    uint64_t structure;
    uint32_t table_size;

    size_t slot_capacity;
    uint32_t first_free;

    ecs_component *components;
    uint32_t component_count, component_capacity;
    uint32_t *by_name; /* open addressing: component id + 1, 0 empty */
    uint32_t by_name_capacity;

    uint32_t archetype_count, archetype_capacity;
    uint32_t *by_signature; /* open addressing: archetype + 1, 0 empty */
    uint32_t by_signature_capacity;

    fx_ecs_component inactive;

    /* fx_ecs_each's pieces, kept for the next pass. */
    fx_ecs_chunk *pieces;
    size_t piece_capacity;
};

/* A world starts with what fx_ecs_view_of hands out. */
_Static_assert(offsetof(fx_ecs_world, slots) == offsetof(fx_ecs_view, slots) &&
                   offsetof(fx_ecs_world, slot_count) == offsetof(fx_ecs_view, slot_count) &&
                   offsetof(fx_ecs_world, archetypes) == offsetof(fx_ecs_view, tables) &&
                   offsetof(fx_ecs_world, live) == offsetof(fx_ecs_view, live) &&
                   offsetof(fx_ecs_world, structure) == offsetof(fx_ecs_view, structure) &&
                   offsetof(fx_ecs_world, table_size) == offsetof(fx_ecs_view, table_size),
               "a world as the header's view has it");

/* The slots as fluxion-id's table sees them, to call its inline functions. */
static inline fx_id_table ecs_table(const fx_ecs_world *w) {
    return (fx_id_table){.slots = w->slots, .capacity = w->slot_capacity, .count = w->slot_count, .stride = sizeof(ecs_slot),
                         .generation_offset = offsetof(ecs_slot, generation), .next_offset = offsetof(ecs_slot, row),
                         .occupied_offset = offsetof(ecs_slot, occupied), .live = w->live, .first_free = w->first_free};
}

/* The live entity's slot, or NULL. */
static FX_ALWAYS_INLINE ecs_slot *ecs_slot_of(const fx_ecs_world *w, fx_ecs_entity e) {
    fx_id_table t = ecs_table(w);
    return fx_id_table_contains_unchecked(&t, e) ? &w->slots[FX_ECS_ENTITY_INDEX(e)] : NULL;
}

/* Where `id` is among a table's sorted ids, or -1. */
static FX_ALWAYS_INLINE int32_t ecs_index_of(const ecs_archetype *a, fx_ecs_component id) {
    uint32_t low = 0, high = a->id_count;
    while (low < high) {
        uint32_t middle = (low + high) / 2;
        if (a->ids[middle] < id) low = middle + 1;
        else if (a->ids[middle] > id) high = middle;
        else return (int32_t)middle;
    }
    return -1;
}

static inline void *ecs_cell(const ecs_archetype *a, fx_ecs_component id, size_t row) {
    int32_t at = ecs_index_of(a, id);
    return at < 0 ? NULL : a->columns[at].bytes + row * a->columns[at].stride;
}

/* One value moved from one row to another: the common sizes as plain loads
 * and stores, not a call. */
static FX_ALWAYS_INLINE void ecs_copy_cell(uint8_t *to, const uint8_t *from, uint32_t stride) {
    switch (stride) {
    case 0: return;
    case 1: *to = *from; return;
    case 2: memcpy(to, from, 2); return;
    case 4: memcpy(to, from, 4); return;
    case 8: memcpy(to, from, 8); return;
    case 12: memcpy(to, from, 12); return;
    case 16: memcpy(to, from, 16); return;
    default: memcpy(to, from, stride);
    }
}

static inline bool ecs_known(const fx_ecs_world *w, fx_ecs_component id) { return id < w->component_count; }

/* fluxion_ecs_world.c */
fx_ecs_status ecs_archetype_of(fx_ecs_world *w, const fx_ecs_component *sorted, uint32_t count, uint32_t *out);
fx_ecs_status ecs_reserve(ecs_archetype *a, size_t more);
fx_ecs_status ecs_add_component(fx_ecs_world *w, const char *name, size_t name_length, const ecs_schema *schema, bool owned,
                                fx_ecs_component *out);
fx_ecs_status ecs_disabled_id(fx_ecs_world *w, fx_ecs_component id, fx_ecs_component *out);
void ecs_sort(fx_ecs_component *ids, uint32_t count);

/* fluxion_ecs_entity.c */
fx_ecs_status ecs_spawn_into(fx_ecs_world *w, uint32_t archetype, fx_ecs_entity *out);

#endif
