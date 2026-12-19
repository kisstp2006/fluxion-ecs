/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The world: its registry of component types and its tables. */
#include "fluxion_ecs_internal.h"

uint32_t fx_ecs_abi_version(void) { return FX_ECS_ABI_VERSION; }

const char *fx_ecs_status_name(int status) {
    static const char *const names[] = {"ok", "out of memory", "too many components", "no such entity", "invalid argument",
                                        "not a world", "unsupported version", "component changed", "unknown component", "corrupt"};
    return status >= 0 && status < (int)(sizeof names / sizeof *names) ? names[status] : "unknown status";
}

fx_ecs_status fx_ecs_world_create(fx_ecs_world **out) {
    fx_ecs_world *w = calloc(1, sizeof *w);
    if (!w) return FX_ECS_OUT_OF_MEMORY;
    w->first_free = FX_ID_END;
    w->inactive = FX_ECS_NO_COMPONENT;
    w->table_size = sizeof(ecs_archetype);
    *out = w;
    return FX_ECS_OK;
}

static void free_archetype(ecs_archetype *a) {
    free(a->block); /* the columns, ids and rows: one block */
    free(a->edges);
}

void fx_ecs_world_destroy(fx_ecs_world *w) {
    if (!w) return;
    for (uint32_t i = 0; i < w->archetype_count; i++) free_archetype(&w->archetypes[i]);
    for (uint32_t i = 0; i < w->component_count; i++) {
        free(w->components[i].name);
        if (w->components[i].own) ecs_schema_free(w->components[i].own), free(w->components[i].own);
    }
    free(w->archetypes);
    free(w->by_signature);
    free(w->components);
    free(w->by_name);
    free(w->slots);
    free(w->pieces);
    free(w);
}

/* ---- Hash tables ---------------------------------------------------------- */

static uint64_t fnv(const void *bytes, size_t n, uint64_t h) {
    for (size_t i = 0; i < n; i++) h = (h ^ ((const uint8_t *)bytes)[i]) * 0x100000001b3ull;
    return h;
}
static uint64_t hash_name(const char *name, size_t n) { return fnv(name, n, 0xcbf29ce484222325ull); }

/* A sorted set's hash: what Zig's signature hash is, id by id. */
static uint64_t hash_ids(const fx_ecs_component *ids, uint32_t count) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint32_t i = 0; i < count; i++) h = (h ^ ids[i]) * 0x100000001b3ull;
    return h;
}

/* An open-addressing table of index + 1, grown at half full. */
static bool grow_slots(uint32_t **table, uint32_t *capacity, uint32_t count, uint64_t (*hash_of)(const void *, uint32_t),
                       const void *context) {
    if ((count + 1) * 2 <= *capacity) return true;
    uint32_t grown_capacity = *capacity ? *capacity * 2 : 64;
    uint32_t *grown = calloc(grown_capacity, sizeof *grown);
    if (!grown) return false;
    for (uint32_t i = 0; i < *capacity; i++) {
        if (!(*table)[i]) continue;
        uint32_t at = (uint32_t)hash_of(context, (*table)[i] - 1) & (grown_capacity - 1);
        while (grown[at]) at = (at + 1) & (grown_capacity - 1);
        grown[at] = (*table)[i];
    }
    free(*table);
    *table = grown, *capacity = grown_capacity;
    return true;
}

static uint64_t component_hash(const void *w, uint32_t id) {
    const ecs_component *c = &((const fx_ecs_world *)w)->components[id];
    return hash_name(c->name, c->name_length);
}
static uint64_t archetype_hash(const void *w, uint32_t at) { return ((const fx_ecs_world *)w)->archetypes[at].hash; }

/* ---- Components ----------------------------------------------------------- */

fx_ecs_component fx_ecs_find(const fx_ecs_world *w, const char *name, size_t length) {
    if (!w->by_name_capacity || !name) return FX_ECS_NO_COMPONENT;
    uint32_t mask = w->by_name_capacity - 1, at = (uint32_t)hash_name(name, length) & mask;
    for (; w->by_name[at]; at = (at + 1) & mask) {
        const ecs_component *c = &w->components[w->by_name[at] - 1];
        if (c->name_length == length && !memcmp(c->name, name, length)) return (fx_ecs_component)(w->by_name[at] - 1);
    }
    return FX_ECS_NO_COMPONENT;
}

/* A new component type under `name`; `schema` is taken over when `owned`,
 * else shared with the component it is a twin of. */
fx_ecs_status ecs_add_component(fx_ecs_world *w, const char *name, size_t name_length, const ecs_schema *schema, bool owned,
                                fx_ecs_component *out) {
    if (w->component_count >= FX_ECS_MAX_COMPONENTS) return FX_ECS_TOO_MANY_COMPONENTS;
    if (w->component_count == w->component_capacity) {
        uint32_t capacity = w->component_capacity ? w->component_capacity * 2 : 16;
        ecs_component *grown = realloc(w->components, capacity * sizeof *grown);
        if (!grown) return FX_ECS_OUT_OF_MEMORY;
        w->components = grown, w->component_capacity = capacity;
    }
    if (!grow_slots(&w->by_name, &w->by_name_capacity, w->component_count, component_hash, w)) return FX_ECS_OUT_OF_MEMORY;
    char *copy = malloc(name_length + 1);
    ecs_schema *own = owned ? malloc(sizeof *own) : NULL;
    if (!copy || (owned && !own)) return free(copy), free(own), FX_ECS_OUT_OF_MEMORY;
    memcpy(copy, name, name_length);
    copy[name_length] = 0;

    fx_ecs_component id = (fx_ecs_component)w->component_count++;
    ecs_component *c = &w->components[id];
    *c = (ecs_component){.name = copy, .name_length = name_length, .other = FX_ECS_NO_COMPONENT};
    if (owned) *own = *schema, c->own = own;
    c->schema = owned ? own : schema;
    uint32_t mask = w->by_name_capacity - 1, at = (uint32_t)hash_name(copy, name_length) & mask;
    while (w->by_name[at]) at = (at + 1) & mask;
    w->by_name[at] = (uint32_t)id + 1;
    *out = id;
    return FX_ECS_OK;
}

fx_ecs_status fx_ecs_register(fx_ecs_world *w, const fx_ecs_component_desc *desc, fx_ecs_component *out) {
    if (!desc || !desc->name || !out) return FX_ECS_INVALID_ARGUMENT;
    size_t length = strlen(desc->name);
    ecs_schema schema;
    fx_ecs_status r = ecs_schema_compile(desc->type, &schema);
    if (r) return r;
    if ((desc->size && desc->size != schema.size) || (desc->alignment && desc->alignment != schema.alignment))
        return ecs_schema_free(&schema), FX_ECS_INVALID_ARGUMENT;
    fx_ecs_component known = fx_ecs_find(w, desc->name, length);
    if (known != FX_ECS_NO_COMPONENT) {
        bool same = w->components[known].schema->fingerprint == schema.fingerprint && !w->components[known].disabled;
        ecs_schema_free(&schema);
        if (!same) return FX_ECS_INVALID_ARGUMENT;
        *out = known;
        return FX_ECS_OK;
    }
    r = ecs_add_component(w, desc->name, length, &schema, true, out);
    if (r) ecs_schema_free(&schema);
    return r;
}

uint32_t fx_ecs_component_count(const fx_ecs_world *w) { return w->component_count; }

fx_ecs_status fx_ecs_component_info_of(const fx_ecs_world *w, fx_ecs_component id, fx_ecs_component_info *out) {
    if (!ecs_known(w, id)) return FX_ECS_INVALID_ARGUMENT;
    const ecs_component *c = &w->components[id];
    *out = (fx_ecs_component_info){c->name, c->schema->fingerprint, c->schema->size, c->schema->alignment, c->other, c->disabled};
    return FX_ECS_OK;
}

fx_ecs_status fx_ecs_inactive_id(fx_ecs_world *w, fx_ecs_component *out) {
    if (w->inactive == FX_ECS_NO_COMPONENT) {
        fx_ecs_component_desc desc = {FX_ECS_INACTIVE_NAME, FX_ECS_STRUCT({"itself", FX_ECS_BOOL}), sizeof(fx_ecs_inactive), 0};
        fx_ecs_status r = fx_ecs_register(w, &desc, &w->inactive);
        if (r) return r;
    }
    *out = w->inactive;
    return FX_ECS_OK;
}

fx_ecs_status ecs_disabled_id(fx_ecs_world *w, fx_ecs_component id, fx_ecs_component *out) {
    ecs_component *c = &w->components[id];
    if (c->other != FX_ECS_NO_COMPONENT) return *out = c->other, FX_ECS_OK;
    size_t prefix = sizeof FX_ECS_DISABLED_PREFIX - 1, length = prefix + c->name_length;
    char *name = malloc(length);
    if (!name) return FX_ECS_OUT_OF_MEMORY;
    memcpy(name, FX_ECS_DISABLED_PREFIX, prefix);
    memcpy(name + prefix, c->name, c->name_length);
    fx_ecs_component twin;
    fx_ecs_status r = ecs_add_component(w, name, length, w->components[id].schema, false, &twin);
    free(name);
    if (r) return r;
    w->components[twin].other = id, w->components[twin].disabled = true;
    w->components[id].other = twin;
    return *out = twin, FX_ECS_OK;
}

fx_ecs_status fx_ecs_disabled_id_of(fx_ecs_world *w, fx_ecs_component id, fx_ecs_component *out) {
    if (!ecs_known(w, id) || w->components[id].disabled) return FX_ECS_INVALID_ARGUMENT;
    return ecs_disabled_id(w, id, out);
}

/* ---- Tables --------------------------------------------------------------- */

void ecs_sort(fx_ecs_component *ids, uint32_t count) {
    for (uint32_t i = 1; i < count; i++) {
        fx_ecs_component id = ids[i];
        uint32_t k = i;
        for (; k > 0 && ids[k - 1] > id; k--) ids[k] = ids[k - 1];
        ids[k] = id;
    }
}

static uintptr_t align_up(uintptr_t at, uint32_t alignment) { return (at + alignment - 1) & ~(uintptr_t)(alignment - 1); }

/* The bytes a table's headers take: its columns, then its ids. */
/* The columns' headers, then the ids and FX_ECS_NO_COMPONENT after them. */
static size_t header_of(uint32_t count) { return (count ? count : 1) * sizeof(ecs_column) + (count + 1) * sizeof(fx_ecs_component); }

/* Room for `more` rows past count, in every column. A table is one block:
 * the columns' headers and the ids, then the entities, then each column at
 * its alignment, so a small table is a few neighbouring cache lines rather
 * than an allocation per column. */
fx_ecs_status ecs_reserve(ecs_archetype *a, size_t more) {
    if (a->capacity - a->count >= more) return FX_ECS_OK;
    size_t capacity = a->capacity ? a->capacity * 2 : 8;
    while (capacity - a->count < more) capacity *= 2;
    size_t header = header_of(a->id_count), size = capacity * sizeof(fx_ecs_entity);
    for (uint32_t i = 0; i < a->id_count; i++)
        if (a->columns[i].stride) size = align_up(size, a->columns[i].alignment) + capacity * a->columns[i].stride;
    /* The rows start on a cache line, which is aligned for every column. */
    uint8_t *block = malloc(header + 64 + size);
    if (!block) return FX_ECS_OUT_OF_MEMORY;
    memcpy(block, a->columns, header);
    ecs_column *columns = (ecs_column *)block;
    uintptr_t base = align_up((uintptr_t)block + header, 64), at = base + capacity * sizeof(fx_ecs_entity);
    if (a->count) memcpy((void *)base, a->entities, a->count * sizeof(fx_ecs_entity));
    for (uint32_t i = 0; i < a->id_count; i++) {
        ecs_column *c = &columns[i];
        if (!c->stride) continue;
        at = align_up(at, c->alignment);
        if (a->count) memcpy((void *)at, c->bytes, a->count * c->stride);
        c->bytes = (uint8_t *)at;
        at += capacity * c->stride;
    }
    free(a->block);
    a->block = block, a->columns = columns, a->ids = (fx_ecs_component *)(columns + (a->id_count ? a->id_count : 1));
    a->entities = (fx_ecs_entity *)base, a->capacity = capacity;
    return FX_ECS_OK;
}

fx_ecs_status ecs_archetype_of(fx_ecs_world *w, const fx_ecs_component *sorted, uint32_t count, uint32_t *out) {
    uint64_t hash = hash_ids(sorted, count);
    if (w->by_signature_capacity) {
        uint32_t mask = w->by_signature_capacity - 1;
        for (uint32_t at = (uint32_t)hash & mask; w->by_signature[at]; at = (at + 1) & mask) {
            const ecs_archetype *a = &w->archetypes[w->by_signature[at] - 1];
            if (a->hash == hash && a->id_count == count && !memcmp(a->ids, sorted, count * sizeof *sorted))
                return *out = w->by_signature[at] - 1, FX_ECS_OK;
        }
    }
    if (w->archetype_count == w->archetype_capacity) {
        uint32_t capacity = w->archetype_capacity ? w->archetype_capacity * 2 : 16;
        ecs_archetype *grown = realloc(w->archetypes, capacity * sizeof *grown);
        if (!grown) return FX_ECS_OUT_OF_MEMORY;
        w->archetypes = grown, w->archetype_capacity = capacity;
    }
    if (!grow_slots(&w->by_signature, &w->by_signature_capacity, w->archetype_count, archetype_hash, w)) return FX_ECS_OUT_OF_MEMORY;
    ecs_archetype a = {.id_count = count, .hash = hash};
    /* The headers alone, until the first row: ecs_reserve puts the rows
     * after them. */
    a.block = a.columns = calloc(1, header_of(count));
    if (!a.columns) return FX_ECS_OUT_OF_MEMORY;
    a.ids = (fx_ecs_component *)(a.columns + (count ? count : 1));
    if (count) memcpy(a.ids, sorted, count * sizeof *sorted);
    /* Above every id: a reader going through them stops here without counting. */
    a.ids[count] = FX_ECS_NO_COMPONENT;
    for (uint32_t i = 0; i < count; i++) {
        const ecs_schema *s = w->components[sorted[i]].schema;
        /* A tag's column holds nothing, somewhere: a pointer that is not NULL. */
        static uint8_t nothing[16];
        a.columns[i] = (ecs_column){.bytes = s->size ? NULL : nothing, .stride = s->size, .alignment = s->alignment};
    }
    uint32_t at = w->archetype_count++;
    w->archetypes[at] = a;
    uint32_t mask = w->by_signature_capacity - 1, slot = (uint32_t)hash & mask;
    while (w->by_signature[slot]) slot = (slot + 1) & mask;
    w->by_signature[slot] = at + 1;
    return *out = at, FX_ECS_OK;
}

uint32_t fx_ecs_archetype_count(const fx_ecs_world *w) { return w->archetype_count; }

fx_ecs_status fx_ecs_archetype_info_of(const fx_ecs_world *w, uint32_t archetype, fx_ecs_archetype_info *out) {
    if (archetype >= w->archetype_count) return FX_ECS_INVALID_ARGUMENT;
    const ecs_archetype *a = &w->archetypes[archetype];
    *out = (fx_ecs_archetype_info){a->ids, a->id_count, a->entities, a->count};
    return FX_ECS_OK;
}

void *fx_ecs_archetype_column(const fx_ecs_world *w, uint32_t archetype, fx_ecs_component id) {
    if (archetype >= w->archetype_count) return NULL;
    const ecs_archetype *a = &w->archetypes[archetype];
    int32_t at = ecs_index_of(a, id);
    return at < 0 ? NULL : a->columns[at].bytes;
}

void fx_ecs_stats_of(const fx_ecs_world *w, fx_ecs_stats *out) {
    size_t bytes = 0;
    for (uint32_t i = 0; i < w->archetype_count; i++)
        for (uint32_t k = 0; k < w->archetypes[i].id_count; k++) bytes += w->archetypes[i].capacity * w->archetypes[i].columns[k].stride;
    *out = (fx_ecs_stats){w->live, w->archetype_count, w->component_count, bytes};
}
