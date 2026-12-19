/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* A world written down and read back: the Zig library's format, byte for
 * byte, a column at a time where the values allow it. */
#include "fluxion_ecs_internal.h"
#include "fluxion_data.h"

static const uint8_t magic[4] = {'F', 'X', 'W', 'D'};
#define FORMAT_VERSION 1u
#define HEADER_SIZE 8u

/* ---- One value's integers --------------------------------------------------- */

static uint64_t load(const uint8_t *at, uint32_t bytes) {
    uint64_t v = 0;
    memcpy(&v, at, bytes); /* little-endian: the low bytes */
    return v;
}

/* The low `bits` of v, zero- or sign-extended to 64: what is in a field
 * whatever its unused high bits hold. */
static uint64_t unsigned_bits(uint64_t v, uint32_t bits) { return bits >= 64 ? v : v & ((1ull << bits) - 1); }
static int64_t signed_bits(uint64_t v, uint32_t bits) {
    return bits >= 64 ? (int64_t)v : (int64_t)(v << (64 - bits)) >> (64 - bits);
}

/* One value's steps; `out` has room for the schema's max_written. */
static uint8_t *write_value(const ecs_schema *s, const uint8_t *value, uint8_t *out) {
    for (uint32_t i = 0; i < s->op_count; i++) {
        const ecs_op *op = &s->ops[i];
        const uint8_t *at = value + op->offset;
        switch (op->kind) {
        case ECS_RAW: memcpy(out, at, op->bytes), out += op->bytes; break;
        case ECS_BOOL: *out++ = *at != 0; break;
        default:
            if (op->bits > 64) {
                uint64_t half[2];
                memcpy(half, at, 16);
                half[1] = op->is_signed ? (uint64_t)signed_bits(half[1], op->bits - 64u) : unsigned_bits(half[1], op->bits - 64u);
                out += fx_data_encode_int128(out, half[0], half[1], op->bits, op->is_signed);
            } else if (op->is_signed) {
                out += fx_data_encode_int(out, signed_bits(load(at, op->bytes), op->bits), op->bits);
            } else {
                out += fx_data_encode_uint(out, unsigned_bits(load(at, op->bytes), op->bits), op->bits);
            }
        }
    }
    return out;
}

/* A component that is one integer of 8, 16, 32 or 64 bits and nothing else:
 * a column of them is one call to Fluxion Data. */
static const ecs_op *lone_integer(const ecs_schema *s) {
    if (s->op_count != 1) return NULL;
    const ecs_op *op = &s->ops[0];
    bool integer = op->kind == ECS_UINT || op->kind == ECS_INT || op->kind == ECS_ENTITY;
    return integer && op->bits <= 64 && op->bytes == s->size ? op : NULL;
}

/* ---- Writing ---------------------------------------------------------------- */

typedef struct buffer {
    uint8_t *bytes;
    size_t length, capacity;
} buffer;

static bool room(buffer *b, size_t more) {
    if (b->capacity - b->length >= more) return true;
    size_t capacity = b->capacity ? b->capacity * 2 : 4096;
    while (capacity - b->length < more) capacity *= 2;
    uint8_t *grown = realloc(b->bytes, capacity);
    if (!grown) return false;
    b->bytes = grown, b->capacity = capacity;
    return true;
}

static void put_length(buffer *b, uint64_t n) { b->length += fx_data_varint_put(b->bytes + b->length, n); }
static void put_u32(buffer *b, uint32_t v) {
    for (int i = 0; i < 4; i++) b->bytes[b->length++] = (uint8_t)(v >> (8 * i));
}

fx_ecs_status fx_ecs_save(const fx_ecs_world *w, uint8_t **bytes, size_t *length) {
    buffer b = {0};
#define ROOM(n)                                                                 \
    do {                                                                        \
        if (!room(&b, (n))) return free(b.bytes), FX_ECS_OUT_OF_MEMORY;          \
    } while (0)
    ROOM(HEADER_SIZE + FX_DATA_MAX_VARINT64_SIZE);
    memcpy(b.bytes, magic, 4);
    b.bytes[4] = FORMAT_VERSION, b.bytes[5] = b.bytes[6] = b.bytes[7] = 0;
    b.length = HEADER_SIZE;

    /* The components, in this world's order, so a table names them by index. */
    put_length(&b, w->component_count);
    for (uint32_t i = 0; i < w->component_count; i++) {
        const ecs_component *c = &w->components[i];
        ROOM(FX_DATA_MAX_VARINT64_SIZE + c->name_length + 8);
        put_length(&b, c->name_length);
        memcpy(b.bytes + b.length, c->name, c->name_length);
        b.length += c->name_length;
        uint64_t fingerprint = c->schema->fingerprint;
        put_u32(&b, (uint32_t)fingerprint), put_u32(&b, (uint32_t)(fingerprint >> 32));
    }

    /* The shapes: only tables holding something. */
    uint32_t live = 0;
    for (uint32_t i = 0; i < w->archetype_count; i++) live += w->archetypes[i].count != 0;
    ROOM(FX_DATA_MAX_VARINT64_SIZE);
    put_length(&b, live);
    for (uint32_t i = 0; i < w->archetype_count; i++) {
        const ecs_archetype *a = &w->archetypes[i];
        if (!a->count) continue;
        ROOM((size_t)(a->id_count + 2) * FX_DATA_MAX_VARINT64_SIZE + a->count * 8);
        put_length(&b, a->id_count);
        for (uint32_t k = 0; k < a->id_count; k++) put_length(&b, a->ids[k]);
        put_length(&b, a->count);
        for (size_t row = 0; row < a->count; row++) put_u32(&b, (uint32_t)a->entities[row]), put_u32(&b, (uint32_t)(a->entities[row] >> 32));
    }

    /* The values, a column at a time. */
    for (uint32_t i = 0; i < w->archetype_count; i++) {
        const ecs_archetype *a = &w->archetypes[i];
        if (!a->count) continue;
        for (uint32_t k = 0; k < a->id_count; k++) {
            const ecs_schema *s = w->components[a->ids[k]].schema;
            const ecs_column *c = &a->columns[k];
            ROOM(a->count * s->max_written);
            const ecs_op *op;
            if (s->raw) {
                memcpy(b.bytes + b.length, c->bytes, a->count * s->size);
                b.length += a->count * s->size;
            } else if ((op = lone_integer(s))) {
                size_t done, written;
                fx_data_encode_ints(b.bytes + b.length, b.capacity - b.length, c->bytes, a->count, s->size, op->bits, op->is_signed,
                                    &done, &written);
                b.length += written;
            } else {
                uint8_t *out = b.bytes + b.length;
                for (size_t row = 0; row < a->count; row++) out = write_value(s, c->bytes + row * c->stride, out);
                b.length = (size_t)(out - b.bytes);
            }
        }
    }
#undef ROOM
    *bytes = b.bytes, *length = b.length;
    return FX_ECS_OK;
}

void fx_ecs_free(void *bytes) { free(bytes); }

/* ---- Reading ---------------------------------------------------------------- */

typedef struct cursor {
    const uint8_t *at, *end;
} cursor;

static bool number(cursor *c, uint32_t bits, uint64_t *out) {
    size_t used;
    if (fx_data_decode_uint(c->at, (size_t)(c->end - c->at), bits, out, &used)) return false;
    c->at += used;
    return true;
}

static bool count_of(cursor *c, uint32_t *out) {
    uint64_t n;
    if (!number(c, 32, &n)) return false;
    *out = (uint32_t)n;
    return true;
}

static const uint8_t *take(cursor *c, size_t n) {
    if ((size_t)(c->end - c->at) < n) return NULL;
    const uint8_t *at = c->at;
    c->at += n;
    return at;
}

static void store(uint8_t *at, uint64_t v, uint32_t bytes) { memcpy(at, &v, bytes); }

/* One value's steps, every one checked. */
static bool read_value(const ecs_schema *s, cursor *c, uint8_t *value) {
    for (uint32_t i = 0; i < s->op_count; i++) {
        const ecs_op *op = &s->ops[i];
        uint8_t *at = value + op->offset;
        size_t left = (size_t)(c->end - c->at), used;
        if (op->kind == ECS_RAW) {
            const uint8_t *bytes = take(c, op->bytes);
            if (!bytes) return false;
            memcpy(at, bytes, op->bytes);
            continue;
        }
        if (op->kind == ECS_BOOL) {
            if (!left || *c->at > 1) return false;
            *at = *c->at++;
            continue;
        }
        if (op->bits > 64) {
            uint64_t half[2];
            if (fx_data_decode_int128(c->at, left, op->bits, op->is_signed, &half[0], &half[1], &used)) return false;
            memcpy(at, half, 16);
        } else if (op->is_signed) {
            int64_t v;
            if (fx_data_decode_int(c->at, left, op->bits, &v, &used)) return false;
            if (op->kind == ECS_ENUM && (v < 0 || (uint64_t)v >= op->members)) return false;
            store(at, (uint64_t)v, op->bytes);
        } else {
            uint64_t v;
            if (fx_data_decode_uint(c->at, left, op->bits, &v, &used)) return false;
            if (op->kind == ECS_ENUM && v >= op->members) return false;
            store(at, v, op->bytes);
        }
        c->at += used;
    }
    return true;
}

/* Saved entity -> the one this world made for it. */
typedef struct remap {
    uint64_t *keys, *values;
    size_t count, capacity;
} remap;

static bool remap_put(remap *m, uint64_t key, uint64_t value) {
    if ((m->count + 1) * 2 > m->capacity) {
        size_t capacity = m->capacity ? m->capacity * 2 : 1024;
        uint64_t *keys = calloc(capacity, sizeof *keys), *values = malloc(capacity * sizeof *values);
        if (!keys || !values) return free(keys), free(values), false;
        for (size_t i = 0; i < m->capacity; i++) {
            if (!m->keys[i]) continue;
            size_t at = (m->keys[i] * 0x9E3779B97F4A7C15ull >> 20) & (capacity - 1);
            while (keys[at]) at = (at + 1) & (capacity - 1);
            keys[at] = m->keys[i], values[at] = m->values[i];
        }
        free(m->keys), free(m->values);
        m->keys = keys, m->values = values, m->capacity = capacity;
    }
    size_t at = (key * 0x9E3779B97F4A7C15ull >> 20) & (m->capacity - 1);
    while (m->keys[at] && m->keys[at] != key) at = (at + 1) & (m->capacity - 1);
    m->count += !m->keys[at];
    m->keys[at] = key, m->values[at] = value;
    return true;
}

/* What `key` became, or none: an entity the file did not write is no entity,
 * not whoever holds that slot now. */
static uint64_t remap_get(const remap *m, uint64_t key) {
    if (!m->capacity) return FX_ECS_NONE;
    size_t at = (key * 0x9E3779B97F4A7C15ull >> 20) & (m->capacity - 1);
    for (; m->keys[at]; at = (at + 1) & (m->capacity - 1))
        if (m->keys[at] == key) return m->values[at];
    return FX_ECS_NONE;
}

static void remap_value(const ecs_schema *s, uint8_t *value, const remap *m) {
    for (uint32_t i = 0; i < s->op_count; i++) {
        if (s->ops[i].kind != ECS_ENTITY) continue;
        uint64_t e;
        memcpy(&e, value + s->ops[i].offset, 8);
        if (!FX_ECS_ENTITY_GENERATION(e)) continue;
        e = remap_get(m, e);
        memcpy(value + s->ops[i].offset, &e, 8);
    }
}

/* Which component here a name and fingerprint in the file are. */
static fx_ecs_status match(fx_ecs_world *w, const char *name, size_t length, uint64_t fingerprint, fx_ecs_component *out) {
    size_t prefix = sizeof FX_ECS_DISABLED_PREFIX - 1;
    if (length >= prefix && !memcmp(name, FX_ECS_DISABLED_PREFIX, prefix)) {
        fx_ecs_component held;
        fx_ecs_status r = match(w, name + prefix, length - prefix, fingerprint, &held);
        return r ? r : ecs_disabled_id(w, held, out);
    }
    fx_ecs_component id = FX_ECS_NO_COMPONENT;
    if (length == sizeof FX_ECS_INACTIVE_NAME - 1 && !memcmp(name, FX_ECS_INACTIVE_NAME, length)) {
        fx_ecs_status r = fx_ecs_inactive_id(w, &id);
        if (r) return r;
    } else {
        id = fx_ecs_find(w, name, length);
    }
    if (id == FX_ECS_NO_COMPONENT || w->components[id].disabled) return FX_ECS_UNKNOWN_COMPONENT;
    if (w->components[id].schema->fingerprint != fingerprint) return FX_ECS_COMPONENT_CHANGED;
    return *out = id, FX_ECS_OK;
}

/* One table as the file has it: its components in the file's numbering, and
 * the rows made for its entities. */
typedef struct shape {
    uint32_t *ids;
    uint32_t id_count, archetype;
    size_t first, rows;
} shape;

fx_ecs_status fx_ecs_load(fx_ecs_world *w, const uint8_t *bytes, size_t length) {
    if (!bytes || length < HEADER_SIZE || memcmp(bytes, magic, 4)) return FX_ECS_NOT_A_WORLD;
    if (bytes[4] != FORMAT_VERSION) return FX_ECS_UNSUPPORTED_VERSION;
    cursor c = {bytes + HEADER_SIZE, bytes + length};
    fx_ecs_status r = FX_ECS_OK;
    fx_ecs_component *matches = NULL;
    shape *shapes = NULL;
    uint32_t named = 0, shape_count = 0;
    remap m = {0};
#define FAIL(status)                                                            \
    do {                                                                        \
        r = (status);                                                           \
        goto done;                                                              \
    } while (0)

    /* What the file calls its components. */
    if (!count_of(&c, &named)) FAIL(FX_ECS_CORRUPT);
    if (named > FX_ECS_MAX_COMPONENTS) FAIL(FX_ECS_CORRUPT);
    if (!(matches = malloc((named ? named : 1) * sizeof *matches))) FAIL(FX_ECS_OUT_OF_MEMORY);
    for (uint32_t i = 0; i < named; i++) {
        uint32_t n;
        const uint8_t *name, *print;
        if (!count_of(&c, &n) || !(name = take(&c, n)) || !(print = take(&c, 8))) FAIL(FX_ECS_CORRUPT);
        uint64_t fingerprint;
        memcpy(&fingerprint, print, 8);
        if ((r = match(w, (const char *)name, n, fingerprint, &matches[i]))) goto done;
    }

    /* The shapes, and a row in this world for every entity. */
    if (!count_of(&c, &shape_count)) FAIL(FX_ECS_CORRUPT);
    if (shape_count > (size_t)(c.end - c.at)) FAIL(FX_ECS_CORRUPT);
    if (!(shapes = calloc(shape_count ? shape_count : 1, sizeof *shapes))) FAIL(FX_ECS_OUT_OF_MEMORY);
    for (uint32_t i = 0; i < shape_count; i++) {
        shape *s = &shapes[i];
        uint32_t rows;
        if (!count_of(&c, &s->id_count) || s->id_count > named) FAIL(FX_ECS_CORRUPT);
        if (!(s->ids = malloc((s->id_count ? s->id_count : 1) * sizeof *s->ids))) FAIL(FX_ECS_OUT_OF_MEMORY);
        fx_ecs_component here[FX_ECS_MAX_COMPONENTS];
        for (uint32_t k = 0; k < s->id_count; k++) {
            if (!count_of(&c, &s->ids[k]) || s->ids[k] >= named) FAIL(FX_ECS_CORRUPT);
            here[k] = matches[s->ids[k]];
        }
        ecs_sort(here, s->id_count);
        for (uint32_t k = 1; k < s->id_count; k++)
            if (here[k - 1] == here[k]) FAIL(FX_ECS_CORRUPT);
        if (!count_of(&c, &rows) || (size_t)(c.end - c.at) / 8 < rows) FAIL(FX_ECS_CORRUPT);
        if ((r = ecs_archetype_of(w, here, s->id_count, &s->archetype))) goto done;
        if ((r = ecs_reserve(&w->archetypes[s->archetype], rows))) goto done;
        s->first = w->archetypes[s->archetype].count, s->rows = rows;
        for (uint32_t k = 0; k < rows; k++) {
            const uint8_t *was = take(&c, 8);
            uint64_t saved;
            memcpy(&saved, was, 8);
            if (!saved) FAIL(FX_ECS_CORRUPT);
            fx_ecs_entity e;
            if ((r = ecs_spawn_into(w, s->archetype, &e))) goto done;
            if (!remap_put(&m, saved, e)) FAIL(FX_ECS_OUT_OF_MEMORY);
        }
    }

    /* The values, straight into the rows made for them. */
    for (uint32_t i = 0; i < shape_count; i++) {
        const shape *s = &shapes[i];
        ecs_archetype *a = &w->archetypes[s->archetype];
        for (uint32_t k = 0; k < s->id_count; k++) {
            fx_ecs_component id = matches[s->ids[k]];
            const ecs_schema *schema = w->components[id].schema;
            ecs_column *col = &a->columns[ecs_index_of(a, id)];
            uint8_t *first = col->bytes + s->first * col->stride;
            const ecs_op *op;
            if (schema->raw) {
                const uint8_t *values = take(&c, s->rows * schema->size);
                if (!values) FAIL(FX_ECS_CORRUPT);
                if (schema->size) memcpy(first, values, s->rows * schema->size);
            } else if ((op = lone_integer(schema))) {
                size_t done, used;
                if (fx_data_decode_ints(c.at, (size_t)(c.end - c.at), first, s->rows, schema->size, op->bits, op->is_signed, &done, &used))
                    FAIL(FX_ECS_CORRUPT);
                c.at += used;
            } else {
                for (size_t row = 0; row < s->rows; row++)
                    if (!read_value(schema, &c, first + row * col->stride)) FAIL(FX_ECS_CORRUPT);
            }
            if (schema->has_entities)
                for (size_t row = 0; row < s->rows; row++) remap_value(schema, first + row * col->stride, &m);
        }
    }
#undef FAIL
done:
    for (uint32_t i = 0; shapes && i < shape_count; i++) free(shapes[i].ids);
    free(shapes);
    free(matches);
    free(m.keys), free(m.values);
    return r;
}
