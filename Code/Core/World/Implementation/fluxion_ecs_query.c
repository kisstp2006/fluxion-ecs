/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* Everything with a set of components, a table at a time; and the same split
 * into pieces for a scheduler. */
#include "fluxion_ecs_internal.h"
#include "fluxion_jobs.h"

fx_ecs_status fx_ecs_query_init(fx_ecs_world *w, const fx_ecs_component *ids, size_t count, uint32_t flags, fx_ecs_query *out) {
    if (!count || count > FX_ECS_MAX_TERMS || !ids || !out) return FX_ECS_INVALID_ARGUMENT;
    *out = (fx_ecs_query){.world = w, .count = (uint32_t)count, .skip = w->inactive};
    for (size_t i = 0; i < count; i++) {
        if (!ecs_known(w, ids[i])) return FX_ECS_INVALID_ARGUMENT;
        for (size_t k = 0; k < i; k++)
            if (ids[k] == ids[i]) return FX_ECS_INVALID_ARGUMENT;
        out->ids[i] = ids[i];
        out->strides[i] = w->components[ids[i]].schema->size;
        /* Asking for what is switched off by name is asking to visit it. */
        if (ids[i] == w->inactive) out->skip = FX_ECS_NO_COMPONENT;
    }
    if (flags & FX_ECS_QUERY_ALL) out->skip = FX_ECS_NO_COMPONENT;
    return FX_ECS_OK;
}

bool fx_ecs_query_next(fx_ecs_query *q, fx_ecs_chunk *out) {
    const fx_ecs_world *w = q->world;
    while (q->at < w->archetype_count) {
        uint32_t at = q->at++;
        const ecs_archetype *a = &w->archetypes[at];
        /* An empty table is a shape some entity had once. */
        if (!a->count || a->id_count < q->count) continue;
        if (q->skip != FX_ECS_NO_COMPONENT && ecs_index_of(a, q->skip) >= 0) continue;
        uint32_t i = 0;
        for (; i < q->count; i++) {
            int32_t column = ecs_index_of(a, q->ids[i]);
            if (column < 0) break;
            out->columns[i] = a->columns[column].bytes;
        }
        if (i < q->count) continue;
        out->entities = a->entities, out->count = a->count, out->archetype = at, out->first = 0;
        /* The next table's block is somewhere else on the heap: ask for it
         * now, while the caller works through this one. */
        if (q->at < w->archetype_count) {
            const uint8_t *next = w->archetypes[q->at].block;
            __builtin_prefetch(next);
            __builtin_prefetch(next + 64);
            __builtin_prefetch(next + 128);
        }
        return true;
    }
    return false;
}

size_t fx_ecs_query_count(fx_ecs_query *q) {
    size_t total = 0;
    for (fx_ecs_chunk chunk; fx_ecs_query_next(q, &chunk);) total += chunk.count;
    return total;
}

void fx_ecs_chunk_part(const fx_ecs_query *q, const fx_ecs_chunk *chunk, size_t from, size_t to, fx_ecs_chunk *out) {
    fx_ecs_chunk part = *chunk;
    for (uint32_t i = 0; i < q->count; i++) part.columns[i] = (uint8_t *)chunk->columns[i] + from * q->strides[i];
    part.entities = chunk->entities + from, part.count = to - from, part.first = chunk->first + from;
    *out = part;
}

void *fx_ecs_chunk_optional(const fx_ecs_world *w, const fx_ecs_chunk *chunk, fx_ecs_component id) {
    const ecs_archetype *a = &w->archetypes[chunk->archetype];
    int32_t at = ecs_index_of(a, id);
    return at < 0 ? NULL : a->columns[at].bytes + chunk->first * a->columns[at].stride;
}

typedef struct each_job {
    const fx_ecs_chunk *pieces;
    fx_ecs_chunk_fn fn;
    void *context;
} each_job;

static void run_pieces(void *context, size_t begin, size_t end) {
    const each_job *job = context;
    for (size_t i = begin; i < end; i++) job->fn(job->context, &job->pieces[i]);
}

fx_ecs_status fx_ecs_each(fx_ecs_query *q, struct fx_jobs_jobs *jobs, size_t grain, fx_ecs_chunk_fn fn, void *context) {
    fx_ecs_world *w = q->world;
    if (!grain) grain = 1024;
    size_t n = 0;
    for (fx_ecs_chunk chunk; fx_ecs_query_next(q, &chunk);) {
        for (size_t from = 0; from < chunk.count; from += grain) {
            size_t to = chunk.count - from > grain ? from + grain : chunk.count;
            /* With nobody to hand it to, a piece is run as soon as it is cut. */
            if (!jobs) {
                fx_ecs_chunk part;
                fx_ecs_chunk_part(q, &chunk, from, to, &part);
                fn(context, &part);
                continue;
            }
            if (n == w->piece_capacity) {
                size_t capacity = w->piece_capacity ? w->piece_capacity * 2 : 64;
                fx_ecs_chunk *grown = realloc(w->pieces, capacity * sizeof *grown);
                if (!grown) return FX_ECS_OUT_OF_MEMORY;
                w->pieces = grown, w->piece_capacity = capacity;
            }
            fx_ecs_chunk_part(q, &chunk, from, to, &w->pieces[n++]);
        }
    }
    if (n) {
        each_job job = {w->pieces, fn, context};
        fx_jobs_for_each(jobs, n, 1, run_pieces, &job);
    }
    return FX_ECS_OK;
}
