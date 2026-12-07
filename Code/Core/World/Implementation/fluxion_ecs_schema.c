/* SPDX-License-Identifier: BSL-1.0 */
/* A component's schema compiled: Fluxion Data's description with `entity`
 * spelled out, the C layout, and the steps that write and read one value. */
#include "fluxion_ecs_internal.h"
#include "fluxion_data.h"

static const char entity_description[] = "packed(u64){index:u32,generation:u32}";

typedef struct parser {
    const char *at;
    char *text; /* the description, `entity` spelled out */
    size_t length, capacity;
    ecs_op *ops;
    uint32_t op_count, op_capacity;
    bool failed;
} parser;

static void say(parser *p, const char *bytes, size_t n) {
    if (p->failed) return;
    if (p->length + n + 1 > p->capacity) {
        size_t capacity = (p->length + n + 1) * 2;
        char *grown = realloc(p->text, capacity);
        if (!grown) return (void)(p->failed = true);
        p->text = grown, p->capacity = capacity;
    }
    memcpy(p->text + p->length, bytes, n);
    p->length += n;
    p->text[p->length] = 0;
}

static void emit(parser *p, ecs_op op) {
    if (p->failed) return;
    if (p->op_count == p->op_capacity) {
        uint32_t capacity = p->op_capacity ? p->op_capacity * 2 : 8;
        ecs_op *grown = realloc(p->ops, capacity * sizeof *grown);
        if (!grown) return (void)(p->failed = true);
        p->ops = grown, p->op_capacity = capacity;
    }
    p->ops[p->op_count++] = op;
}

/* Whether the text starts with `word`, read no further than a difference. */
static bool starts(const char *at, const char *word) {
    while (*word && *at == *word) at++, word++;
    return !*word;
}

static bool take(parser *p, const char *word) {
    size_t n = strlen(word);
    if (!starts(p->at, word)) return false;
    say(p, p->at, n);
    p->at += n;
    return true;
}

static bool is_name_char(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }

static bool name(parser *p) {
    const char *start = p->at;
    while (is_name_char(*p->at)) p->at++;
    say(p, start, (size_t)(p->at - start));
    return p->at != start;
}

static bool number(parser *p, uint32_t *out) {
    const char *start = p->at;
    uint64_t n = 0;
    while (*p->at >= '0' && *p->at <= '9' && n <= FX_ECS_MAX_COMPONENT_SIZE * 8) n = n * 10 + (uint64_t)(*p->at++ - '0');
    if (p->at == start || n > FX_ECS_MAX_COMPONENT_SIZE * 8) return false;
    say(p, start, (size_t)(p->at - start));
    *out = (uint32_t)n;
    return true;
}

/* An integer of `bits` lies in the smallest of 1, 2, 4, 8, 16 bytes it fits. */
static uint32_t storage_of(uint32_t bits) { return bits <= 8 ? 1 : bits <= 16 ? 2 : bits <= 32 ? 4 : bits <= 64 ? 8 : 16; }

/* "u" or "i" and a width of 1..128: true with the width and its bytes. */
static bool integer(parser *p, uint32_t *bits, bool *is_signed) {
    if (*p->at != 'u' && *p->at != 'i') return false;
    *is_signed = *p->at == 'i';
    say(p, p->at++, 1);
    return number(p, bits) && *bits >= 1 && *bits <= 128;
}

static uint32_t align_up(uint32_t n, uint32_t alignment) { return (n + alignment - 1) / alignment * alignment; }

/* One type at `base`: its ops appended, its size and alignment out. */
static bool type(parser *p, uint32_t base, uint32_t *size, uint32_t *alignment, uint32_t depth) {
    if (depth > 32) return false;
    if (take(p, "bool")) {
        emit(p, (ecs_op){.kind = ECS_BOOL, .bits = 1, .bytes = 1, .offset = base});
        return *size = *alignment = 1, true;
    }
    if (starts(p->at, "entity") && !is_name_char(p->at[6])) {
        p->at += 6;
        say(p, entity_description, sizeof entity_description - 1);
        emit(p, (ecs_op){.kind = ECS_ENTITY, .bits = 64, .bytes = 8, .offset = base});
        return *size = *alignment = 8, true;
    }
    if (take(p, "f16") || take(p, "f32") || take(p, "f64")) {
        uint32_t bytes = p->at[-2] == '1' ? 2 : p->at[-2] == '3' ? 4 : 8;
        emit(p, (ecs_op){.kind = ECS_RAW, .bytes = bytes, .offset = base});
        return *size = *alignment = bytes, true;
    }
    if (take(p, "enum(")) {
        uint32_t bits, members = 0;
        bool is_signed;
        if (!integer(p, &bits, &is_signed) || bits > 64 || !take(p, "){")) return false;
        do {
            if (!name(p)) return false;
            members++;
        } while (take(p, ","));
        if (!take(p, "}")) return false;
        uint32_t bytes = storage_of(bits);
        emit(p, (ecs_op){.kind = ECS_ENUM, .bits = (uint8_t)bits, .is_signed = is_signed, .bytes = bytes, .offset = base, .members = members});
        return *size = *alignment = bytes, true;
    }
    if (take(p, "[")) {
        uint32_t count, element, element_alignment;
        if (!number(p, &count) || !take(p, "]")) return false;
        uint32_t first = p->op_count;
        if (!type(p, base, &element, &element_alignment, depth + 1)) return false;
        if ((uint64_t)count * element > FX_ECS_MAX_COMPONENT_SIZE) return false;
        /* The element's steps once more for each one after the first. */
        uint32_t last = p->op_count;
        for (uint32_t i = 1; i < count; i++)
            for (uint32_t k = first; k < last && !p->failed; k++) {
                ecs_op op = p->ops[k];
                op.offset += i * element;
                emit(p, op);
            }
        if (!count) p->op_count = first;
        *size = count * element, *alignment = element_alignment;
        return true;
    }
    if (take(p, "struct{")) {
        uint32_t at = 0, most = 1;
        if (!take(p, "}")) {
            do {
                uint32_t field, field_alignment;
                uint32_t first = p->op_count;
                if (!name(p) || !take(p, ":")) return false;
                if (!type(p, 0, &field, &field_alignment, depth + 1)) return false;
                at = align_up(at, field_alignment);
                for (uint32_t k = first; k < p->op_count; k++) p->ops[k].offset += base + at;
                at += field;
                if (field_alignment > most) most = field_alignment;
                if (at > FX_ECS_MAX_COMPONENT_SIZE) return false;
            } while (take(p, ","));
            if (!take(p, "}")) return false;
        }
        *size = at ? align_up(at, most) : 0, *alignment = most;
        return true;
    }
    uint32_t bits;
    bool is_signed;
    if (!integer(p, &bits, &is_signed)) return false;
    uint32_t bytes = storage_of(bits);
    /* A whole byte, either way, is the byte. */
    if (bits == 8) emit(p, (ecs_op){.kind = ECS_RAW, .bytes = 1, .offset = base});
    else emit(p, (ecs_op){.kind = is_signed ? ECS_INT : ECS_UINT, .bits = (uint8_t)bits, .is_signed = is_signed, .bytes = bytes, .offset = base});
    *size = *alignment = bytes;
    return true;
}

/* The most bytes one step writes. */
static uint32_t written_at_most(const ecs_op *op) {
    if (op->kind == ECS_RAW) return op->bytes;
    if (op->kind == ECS_BOOL || op->bits <= 8) return 1;
    return op->bits > 64 ? FX_DATA_MAX_INT_SIZE : (op->bits + 6) / 7;
}

fx_ecs_status ecs_schema_compile(const char *text, ecs_schema *out) {
    memset(out, 0, sizeof *out);
    if (!text) return FX_ECS_INVALID_ARGUMENT;
    parser p = {.at = text};
    uint32_t size = 0, alignment = 1;
    bool parsed = type(&p, 0, &size, &alignment, 0) && !*p.at;
    if (p.failed) return free(p.text), free(p.ops), FX_ECS_OUT_OF_MEMORY;
    fx_data_schema_info info;
    if (!parsed || !p.text || size > FX_ECS_MAX_COMPONENT_SIZE || fx_data_schema_inspect(p.text, p.length, &info) || info.allocates)
        return free(p.text), free(p.ops), FX_ECS_INVALID_ARGUMENT;

    /* Raw runs that meet are one copy. */
    uint32_t n = 0;
    for (uint32_t i = 0; i < p.op_count; i++) {
        ecs_op *last = n ? &p.ops[n - 1] : NULL;
        if (last && last->kind == ECS_RAW && p.ops[i].kind == ECS_RAW && last->offset + last->bytes == p.ops[i].offset)
            last->bytes += p.ops[i].bytes;
        else p.ops[n++] = p.ops[i];
    }
    *out = (ecs_schema){.description = p.text, .description_length = p.length, .fingerprint = info.fingerprint, .size = size,
                        .alignment = alignment, .ops = p.ops, .op_count = n};
    for (uint32_t i = 0; i < n; i++) {
        out->max_written += written_at_most(&p.ops[i]);
        if (p.ops[i].kind == ECS_ENTITY) out->has_entities = true;
    }
    out->raw = n == 0 || (n == 1 && p.ops[0].kind == ECS_RAW && p.ops[0].bytes == size);
    return FX_ECS_OK;
}

void ecs_schema_free(ecs_schema *schema) {
    free(schema->description);
    free(schema->ops);
    memset(schema, 0, sizeof *schema);
}
