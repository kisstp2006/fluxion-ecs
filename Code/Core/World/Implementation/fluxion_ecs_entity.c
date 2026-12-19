/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* Entities: made, moved between tables as their components come and go,
 * switched on and off, and taken out. */
#include "fluxion_ecs_internal.h"

/* ---- Making and taking out ------------------------------------------------ */

/* A handle from fluxion-id's table, its slot pointing at nothing yet. */
static fx_ecs_status new_handle(fx_ecs_world *w, fx_ecs_entity *out) {
    if (w->first_free == FX_ID_END && w->slot_count == w->slot_capacity) {
        if (w->slot_capacity >= FX_ID_END) return FX_ECS_OUT_OF_MEMORY;
        size_t capacity = w->slot_capacity ? w->slot_capacity * 2 : 64;
        ecs_slot *slots = realloc(w->slots, capacity * sizeof *slots);
        if (!slots) return FX_ECS_OUT_OF_MEMORY;
        w->slots = slots, w->slot_capacity = capacity;
    }
    fx_id_table t = ecs_table(w);
    fx_id_table_add_unchecked(&t, out);
    w->slot_count = t.count, w->first_free = t.first_free, w->live = t.live;
    return FX_ECS_OK;
}

fx_ecs_status ecs_spawn_into(fx_ecs_world *w, uint32_t archetype, fx_ecs_entity *out) {
    ecs_archetype *a = &w->archetypes[archetype];
    fx_ecs_status r = ecs_reserve(a, 1);
    if (r || (r = new_handle(w, out))) return r;
    ecs_slot *slot = &w->slots[FX_ECS_ENTITY_INDEX(*out)];
    slot->archetype = archetype, slot->row = (uint32_t)a->count;
    a->entities[a->count++] = *out;
    w->structure++;
    return FX_ECS_OK;
}

fx_ecs_status fx_ecs_spawn(fx_ecs_world *w, fx_ecs_entity *out) {
    uint32_t empty;
    fx_ecs_status r = ecs_archetype_of(w, NULL, 0, &empty);
    return r ? r : ecs_spawn_into(w, empty, out);
}

/* The table for a set given in any order: sorted, checked, found or made. */
static fx_ecs_status shape_of(fx_ecs_world *w, const fx_ecs_component *ids, size_t count, uint32_t *out) {
    fx_ecs_component sorted[FX_ECS_MAX_COMPONENTS];
    if (count > FX_ECS_MAX_COMPONENTS || (count && !ids)) return FX_ECS_INVALID_ARGUMENT;
    for (size_t i = 0; i < count; i++) {
        if (!ecs_known(w, ids[i])) return FX_ECS_INVALID_ARGUMENT;
        sorted[i] = ids[i];
    }
    ecs_sort(sorted, (uint32_t)count);
    for (size_t i = 1; i < count; i++)
        if (sorted[i - 1] == sorted[i]) return FX_ECS_INVALID_ARGUMENT;
    return ecs_archetype_of(w, sorted, (uint32_t)count, out);
}

fx_ecs_status fx_ecs_spawn_with(fx_ecs_world *w, const fx_ecs_component *ids, const void *const *values, size_t count,
                                fx_ecs_entity *out) {
    uint32_t at;
    fx_ecs_status r = shape_of(w, ids, count, &at);
    if (r || (r = ecs_spawn_into(w, at, out))) return r;
    ecs_archetype *a = &w->archetypes[at];
    size_t row = a->count - 1;
    for (size_t i = 0; i < count; i++) {
        ecs_column *c = &a->columns[ecs_index_of(a, ids[i])];
        ecs_copy_cell(c->bytes + row * c->stride, values[i], c->stride);
    }
    return FX_ECS_OK;
}

fx_ecs_status fx_ecs_spawn_many(fx_ecs_world *w, const fx_ecs_component *ids, const void *const *columns, size_t count, size_t n,
                                fx_ecs_entity *out) {
    uint32_t at;
    fx_ecs_status r = shape_of(w, ids, count, &at);
    if (r || (r = ecs_reserve(&w->archetypes[at], n))) return r;
    ecs_archetype *a = &w->archetypes[at];
    size_t first = a->count;
    for (size_t i = 0; i < n; i++) {
        fx_ecs_entity e;
        if ((r = new_handle(w, &e))) return r;
        ecs_slot *slot = &w->slots[FX_ECS_ENTITY_INDEX(e)];
        slot->archetype = at, slot->row = (uint32_t)a->count;
        a->entities[a->count++] = e;
        if (out) out[i] = e;
    }
    w->structure += n;
    for (size_t i = 0; columns && i < count; i++) {
        ecs_column *c = &a->columns[ecs_index_of(a, ids[i])];
        if (columns[i]) memcpy(c->bytes + first * c->stride, columns[i], n * c->stride);
    }
    return FX_ECS_OK;
}

/* Take a row out of its table, the last row moved into the hole. */
static void remove_row(fx_ecs_world *w, uint32_t archetype, uint32_t row) {
    ecs_archetype *a = &w->archetypes[archetype];
    size_t last = a->count - 1;
    if (row != last) {
        for (uint32_t i = 0; i < a->id_count; i++) {
            ecs_column *c = &a->columns[i];
            ecs_copy_cell(c->bytes + row * c->stride, c->bytes + last * c->stride, c->stride);
        }
        a->entities[row] = a->entities[last];
        w->slots[FX_ECS_ENTITY_INDEX(a->entities[row])].row = row;
    }
    a->count--;
}

void fx_ecs_despawn(fx_ecs_world *w, fx_ecs_entity e) {
    ecs_slot *slot = ecs_slot_of(w, e);
    if (!slot) return;
    remove_row(w, slot->archetype, slot->row);
    fx_id_table t = ecs_table(w);
    fx_id_table_remove_unchecked(&t, e);
    w->first_free = t.first_free, w->live = t.live;
    w->structure++;
}

bool fx_ecs_is_alive(const fx_ecs_world *w, fx_ecs_entity e) { return ecs_slot_of(w, e) != NULL; }
size_t fx_ecs_count(const fx_ecs_world *w) { return w->live; }
uint64_t fx_ecs_structure(const fx_ecs_world *w) { return w->structure; }

/* ---- Moving between tables ------------------------------------------------ */

/* How a move changes the set: `remove` taken out, `add` put in, and with
 * `carry` the removed one's bytes are the added one's (switched on or off). */
typedef struct change {
    fx_ecs_component add, remove;
    bool carry;
} change;

/* The table a change leads to from `from`, remembered on the way. */
static fx_ecs_status target_of(fx_ecs_world *w, uint32_t from, change ch, uint32_t *out) {
    fx_ecs_component key = ch.remove != FX_ECS_NO_COMPONENT ? ch.remove : ch.add;
    ecs_archetype *a = &w->archetypes[from];
    ecs_edge *edge = NULL;
    for (uint32_t i = 0; i < a->edge_count && !edge; i++)
        if (a->edges[i].id == key) edge = &a->edges[i];
    uint32_t *known = !edge ? NULL : ch.carry ? &edge->swap : ch.remove != FX_ECS_NO_COMPONENT ? &edge->remove : &edge->add;
    if (known && *known != UINT32_MAX) return *out = *known, FX_ECS_OK;

    fx_ecs_component ids[FX_ECS_MAX_COMPONENTS];
    uint32_t n = 0;
    for (uint32_t i = 0; i < a->id_count; i++)
        if (a->ids[i] != ch.remove) ids[n++] = a->ids[i];
    if (ch.add != FX_ECS_NO_COMPONENT) ids[n++] = ch.add;
    ecs_sort(ids, n);
    fx_ecs_status r = ecs_archetype_of(w, ids, n, out);
    if (r) return r;

    a = &w->archetypes[from];
    if (!edge) {
        if (a->edge_count == a->edge_capacity) {
            uint32_t capacity = a->edge_capacity ? a->edge_capacity * 2 : 4;
            ecs_edge *grown = realloc(a->edges, capacity * sizeof *grown);
            if (!grown) return FX_ECS_OK; /* found, just not remembered */
            a->edges = grown, a->edge_capacity = capacity;
        }
        edge = &a->edges[a->edge_count++];
        *edge = (ecs_edge){key, UINT32_MAX, UINT32_MAX, UINT32_MAX};
    }
    *(ch.carry ? &edge->swap : ch.remove != FX_ECS_NO_COMPONENT ? &edge->remove : &edge->add) = *out;
    return FX_ECS_OK;
}

/* Move `e` to the table its set with `ch` made is, carrying every component
 * both tables have. Its new row comes back. */
static fx_ecs_status move(fx_ecs_world *w, fx_ecs_entity e, ecs_slot *slot, change ch, size_t *row) {
    uint32_t from = slot->archetype, source_row = slot->row, to;
    fx_ecs_status r = target_of(w, from, ch, &to);
    if (r || (r = ecs_reserve(&w->archetypes[to], 1))) return r;
    ecs_archetype *source = &w->archetypes[from], *target = &w->archetypes[to];
    *row = target->count;
    for (uint32_t i = 0; i < source->id_count; i++) {
        fx_ecs_component id = source->ids[i];
        if (id == ch.remove) {
            if (!ch.carry) continue;
            id = ch.add;
        }
        ecs_column *s = &source->columns[i], *t = &target->columns[ecs_index_of(target, id)];
        ecs_copy_cell(t->bytes + *row * t->stride, s->bytes + source_row * s->stride, s->stride);
    }
    target->entities[target->count++] = e;
    remove_row(w, from, source_row);
    slot->archetype = to, slot->row = (uint32_t)*row;
    w->structure++;
    return FX_ECS_OK;
}

/* The bytes of `id` on the entity in this slot, switched on or off, or NULL. */
static void *cell_even_disabled(const fx_ecs_world *w, const ecs_slot *slot, fx_ecs_component id) {
    const ecs_archetype *a = &w->archetypes[slot->archetype];
    void *cell = ecs_cell(a, id, slot->row);
    fx_ecs_component twin = w->components[id].other;
    if (!cell && twin != FX_ECS_NO_COMPONENT) cell = ecs_cell(a, twin, slot->row);
    return cell;
}

static bool slot_has(const fx_ecs_world *w, const ecs_slot *slot, fx_ecs_component id) {
    return id != FX_ECS_NO_COMPONENT && ecs_index_of(&w->archetypes[slot->archetype], id) >= 0;
}

fx_ecs_status fx_ecs_add(fx_ecs_world *w, fx_ecs_entity e, fx_ecs_component id, const void *value) {
    if (!ecs_known(w, id)) return FX_ECS_INVALID_ARGUMENT;
    ecs_slot *slot = ecs_slot_of(w, e);
    if (!slot) return FX_ECS_NO_SUCH_ENTITY;
    uint32_t size = w->components[id].schema->size;
    void *cell = cell_even_disabled(w, slot, id);
    if (cell) return memcpy(cell, value, size), FX_ECS_OK;
    size_t row;
    fx_ecs_status r = move(w, e, slot, (change){id, FX_ECS_NO_COMPONENT, false}, &row);
    if (r) return r;
    memcpy(ecs_cell(&w->archetypes[slot->archetype], id, row), value, size);
    return FX_ECS_OK;
}

fx_ecs_status fx_ecs_remove(fx_ecs_world *w, fx_ecs_entity e, fx_ecs_component id) {
    ecs_slot *slot = ecs_slot_of(w, e);
    if (!slot || !ecs_known(w, id)) return FX_ECS_OK;
    if (!slot_has(w, slot, id)) id = w->components[id].other;
    if (!slot_has(w, slot, id)) return FX_ECS_OK;
    size_t row;
    return move(w, e, slot, (change){FX_ECS_NO_COMPONENT, id, false}, &row);
}

fx_ecs_status fx_ecs_set_enabled(fx_ecs_world *w, fx_ecs_entity e, fx_ecs_component id, bool on) {
    if (!ecs_known(w, id) || w->components[id].disabled) return FX_ECS_INVALID_ARGUMENT;
    ecs_slot *slot = ecs_slot_of(w, e);
    if (!slot) return FX_ECS_OK;
    fx_ecs_component twin = w->components[id].other;
    size_t row;
    if (on) return slot_has(w, slot, twin) ? move(w, e, slot, (change){id, twin, true}, &row) : FX_ECS_OK;
    if (!slot_has(w, slot, id)) return FX_ECS_OK;
    fx_ecs_status r = ecs_disabled_id(w, id, &twin);
    return r ? r : move(w, e, slot, (change){twin, id, true}, &row);
}

bool fx_ecs_is_disabled(const fx_ecs_world *w, fx_ecs_entity e, fx_ecs_component id) {
    const ecs_slot *slot = ecs_slot_of(w, e);
    return slot && ecs_known(w, id) && slot_has(w, slot, w->components[id].other);
}

/* ---- Reading -------------------------------------------------------------- */

void *fx_ecs_get(const fx_ecs_world *w, fx_ecs_entity e, fx_ecs_component id) {
    const ecs_slot *slot = ecs_slot_of(w, e);
    return slot ? ecs_cell(&w->archetypes[slot->archetype], id, slot->row) : NULL;
}

void *fx_ecs_get_even_disabled(const fx_ecs_world *w, fx_ecs_entity e, fx_ecs_component id) {
    const ecs_slot *slot = ecs_slot_of(w, e);
    return slot && ecs_known(w, id) ? cell_even_disabled(w, slot, id) : NULL;
}

bool fx_ecs_has(const fx_ecs_world *w, fx_ecs_entity e, fx_ecs_component id) {
    const ecs_slot *slot = ecs_slot_of(w, e);
    return slot && slot_has(w, slot, id);
}

bool fx_ecs_is_active(const fx_ecs_world *w, fx_ecs_entity e) {
    const ecs_slot *slot = ecs_slot_of(w, e);
    return slot && !slot_has(w, slot, w->inactive);
}

const fx_ecs_view *fx_ecs_view_of(const fx_ecs_world *w) {
    return (const fx_ecs_view *)w;
}
