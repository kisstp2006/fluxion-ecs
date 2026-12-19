/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* A component's type compiled: the C layout, the steps that write and read one
 * value, and Fluxion Data's description of it, `entity` spelled out, which the
 * fingerprint is the XXH64 of. */
#include "fluxion_ecs_internal.h"
#include "fluxion_data.h"

static const char entity_description[] = "packed(u64){index:u32,generation:u32}";

enum {
    /* How deep types may nest in one another. */
    MAX_DEPTH = 32,
    MAX_INTEGER_BITS = 128,
    MAX_TAG_BITS = 64,
    /* The most elements an array may have: one bit each fills a component. */
    MAX_ARRAY_LENGTH = FX_ECS_MAX_COMPONENT_SIZE * 8,
    DECIMAL_DIGITS = 10,
};

typedef struct compiler {
    char *text; /* the description */
    size_t length, capacity;
    ecs_op *ops;
    uint32_t op_count, op_capacity;
    bool out_of_memory;
} compiler;

static void say(compiler *c, const char *bytes, size_t length) {
    if (c->out_of_memory) return;
    if (c->length + length + 1 > c->capacity) {
        size_t capacity = (c->length + length + 1) * 2;
        char *grown = realloc(c->text, capacity);
        if (!grown) return (void)(c->out_of_memory = true);
        c->text = grown, c->capacity = capacity;
    }
    memcpy(c->text + c->length, bytes, length);
    c->length += length;
    c->text[c->length] = 0;
}

static void say_text(compiler *c, const char *text) { say(c, text, strlen(text)); }

static void say_number(compiler *c, uint32_t number) {
    char digits[DECIMAL_DIGITS];
    size_t at = sizeof digits;
    do digits[--at] = (char)('0' + number % 10);
    while (number /= 10);
    say(c, digits + at, sizeof digits - at);
}

/* An integer type's name in the description: "u" or "i" and its width. */
static void say_integer(compiler *c, bool is_signed, uint32_t bits) {
    say(c, is_signed ? "i" : "u", 1);
    say_number(c, bits);
}

static void emit(compiler *c, ecs_op op) {
    if (c->out_of_memory) return;
    if (c->op_count == c->op_capacity) {
        uint32_t capacity = c->op_capacity ? c->op_capacity * 2 : 8;
        ecs_op *grown = realloc(c->ops, capacity * sizeof *grown);
        if (!grown) return (void)(c->out_of_memory = true);
        c->ops = grown, c->op_capacity = capacity;
    }
    c->ops[c->op_count++] = op;
}

static bool is_name_char(char letter) {
    return (letter >= 'a' && letter <= 'z') || (letter >= 'A' && letter <= 'Z') || (letter >= '0' && letter <= '9') || letter == '_';
}

static bool is_name(const char *name) {
    if (!name || !*name) return false;
    for (; *name; name++)
        if (!is_name_char(*name)) return false;
    return true;
}

static bool same_name(const char *first, const char *second) {
    while (*first && *first == *second) first++, second++;
    return *first == *second;
}

/* Whether `name` is one of the first `count` of `names`, read through `stride`. */
static bool named_before(const char *name, const void *names, uint32_t count, size_t stride) {
    for (uint32_t index = 0; index < count; index++)
        if (same_name(*(const char *const *)((const char *)names + index * stride), name)) return true;
    return false;
}

/* An integer of `bits` lies in the smallest of 1, 2, 4, 8, 16 bytes it fits. */
static uint32_t storage_of(uint32_t bits) { return bits <= 8 ? 1 : bits <= 16 ? 2 : bits <= 32 ? 4 : bits <= 64 ? 8 : 16; }

static uint32_t align_up(uint32_t n, uint32_t alignment) { return (n + alignment - 1) / alignment * alignment; }

/* One type at `base`: its description said, its ops appended, its size and
 * alignment out; false for a type a component may not be. */
static bool compile(compiler *c, const fx_ecs_type *type, uint32_t base, uint32_t *size, uint32_t *alignment, uint32_t depth) {
    if (!type || depth > MAX_DEPTH) return false;
    switch (type->kind) {
    case FX_ECS_KIND_BOOL:
        say_text(c, "bool");
        emit(c, (ecs_op){.kind = ECS_BOOL, .bits = 1, .bytes = 1, .offset = base});
        return *size = *alignment = 1, true;
    case FX_ECS_KIND_ENTITY:
        say(c, entity_description, sizeof entity_description - 1);
        emit(c, (ecs_op){.kind = ECS_ENTITY, .bits = 64, .bytes = 8, .offset = base});
        return *size = *alignment = 8, true;
    case FX_ECS_KIND_FLOAT: {
        if (type->bits != 16 && type->bits != 32 && type->bits != 64) return false;
        uint32_t bytes = type->bits / 8;
        say(c, "f", 1);
        say_number(c, type->bits);
        emit(c, (ecs_op){.kind = ECS_RAW, .bytes = bytes, .offset = base});
        return *size = *alignment = bytes, true;
    }
    case FX_ECS_KIND_UINT:
    case FX_ECS_KIND_INT: {
        if (type->bits < 1 || type->bits > MAX_INTEGER_BITS) return false;
        bool is_signed = type->kind == FX_ECS_KIND_INT;
        uint32_t bytes = storage_of(type->bits);
        say_integer(c, is_signed, type->bits);
        /* A whole byte, either way, is the byte. */
        if (type->bits == 8) emit(c, (ecs_op){.kind = ECS_RAW, .bytes = 1, .offset = base});
        else emit(c, (ecs_op){.kind = is_signed ? ECS_INT : ECS_UINT, .bits = (uint8_t)type->bits, .is_signed = is_signed, .bytes = bytes, .offset = base});
        return *size = *alignment = bytes, true;
    }
    case FX_ECS_KIND_ENUM: {
        if (type->bits < 1 || type->bits > MAX_TAG_BITS || !type->count || !type->members) return false;
        say(c, "enum(", 5);
        say_integer(c, type->signed_tag, type->bits);
        say(c, "){", 2);
        for (uint32_t member = 0; member < type->count; member++) {
            const char *name = type->members[member];
            if (!is_name(name) || named_before(name, type->members, member, sizeof *type->members)) return false;
            if (member) say(c, ",", 1);
            say_text(c, name);
        }
        say(c, "}", 1);
        uint32_t bytes = storage_of(type->bits);
        emit(c, (ecs_op){.kind = ECS_ENUM, .bits = (uint8_t)type->bits, .is_signed = type->signed_tag, .bytes = bytes, .offset = base,
                         .members = type->count});
        return *size = *alignment = bytes, true;
    }
    case FX_ECS_KIND_ARRAY: {
        if (type->count > MAX_ARRAY_LENGTH) return false;
        say(c, "[", 1);
        say_number(c, type->count);
        say(c, "]", 1);
        uint32_t element_size, element_alignment, first = c->op_count;
        if (!compile(c, type->element, base, &element_size, &element_alignment, depth + 1)) return false;
        if ((uint64_t)type->count * element_size > FX_ECS_MAX_COMPONENT_SIZE) return false;
        /* The element's steps once more for each one after the first. */
        uint32_t last = c->op_count;
        for (uint32_t element = 1; element < type->count; element++)
            for (uint32_t step = first; step < last && !c->out_of_memory; step++) {
                ecs_op op = c->ops[step];
                op.offset += element * element_size;
                emit(c, op);
            }
        if (!type->count) c->op_count = first;
        *size = type->count * element_size, *alignment = element_alignment;
        return true;
    }
    case FX_ECS_KIND_STRUCT: {
        if (type->count && !type->fields) return false;
        uint32_t at = 0, most = 1;
        say(c, "struct{", 7);
        for (uint32_t index = 0; index < type->count; index++) {
            const fx_ecs_field *field = &type->fields[index];
            uint32_t field_size, field_alignment, first = c->op_count;
            if (!is_name(field->name) || named_before(field->name, &type->fields[0].name, index, sizeof *type->fields)) return false;
            if (index) say(c, ",", 1);
            say_text(c, field->name);
            say(c, ":", 1);
            if (!compile(c, field->type, 0, &field_size, &field_alignment, depth + 1)) return false;
            at = align_up(at, field_alignment);
            for (uint32_t step = first; step < c->op_count; step++) c->ops[step].offset += base + at;
            at += field_size;
            if (field_alignment > most) most = field_alignment;
            if (at > FX_ECS_MAX_COMPONENT_SIZE) return false;
        }
        say(c, "}", 1);
        *size = at ? align_up(at, most) : 0, *alignment = most;
        return true;
    }
    }
    return false;
}

/* The most bytes one step writes. */
static uint32_t written_at_most(const ecs_op *op) {
    if (op->kind == ECS_RAW) return op->bytes;
    if (op->kind == ECS_BOOL || op->bits <= 8) return 1;
    return op->bits > 64 ? FX_DATA_MAX_INT_SIZE : (op->bits + 6) / 7;
}

fx_ecs_status ecs_schema_compile(const fx_ecs_type *type, ecs_schema *out) {
    memset(out, 0, sizeof *out);
    if (!type) return FX_ECS_INVALID_ARGUMENT;
    compiler c = {0};
    uint32_t size = 0, alignment = 1;
    bool compiled = compile(&c, type, 0, &size, &alignment, 0);
    if (c.out_of_memory) return free(c.text), free(c.ops), FX_ECS_OUT_OF_MEMORY;
    fx_data_schema_info info;
    if (!compiled || !c.text || size > FX_ECS_MAX_COMPONENT_SIZE || fx_data_schema_inspect(c.text, c.length, &info) || info.allocates)
        return free(c.text), free(c.ops), FX_ECS_INVALID_ARGUMENT;

    /* Raw runs that meet are one copy. */
    uint32_t kept = 0;
    for (uint32_t step = 0; step < c.op_count; step++) {
        ecs_op *last = kept ? &c.ops[kept - 1] : NULL;
        if (last && last->kind == ECS_RAW && c.ops[step].kind == ECS_RAW && last->offset + last->bytes == c.ops[step].offset)
            last->bytes += c.ops[step].bytes;
        else c.ops[kept++] = c.ops[step];
    }
    *out = (ecs_schema){.description = c.text, .description_length = c.length, .fingerprint = info.fingerprint, .size = size,
                        .alignment = alignment, .ops = c.ops, .op_count = kept};
    for (uint32_t step = 0; step < kept; step++) {
        out->max_written += written_at_most(&c.ops[step]);
        if (c.ops[step].kind == ECS_ENTITY) out->has_entities = true;
    }
    out->raw = kept == 0 || (kept == 1 && c.ops[0].kind == ECS_RAW && c.ops[0].bytes == size);
    return FX_ECS_OK;
}

void ecs_schema_free(ecs_schema *schema) {
    free(schema->description);
    free(schema->ops);
    memset(schema, 0, sizeof *schema);
}
