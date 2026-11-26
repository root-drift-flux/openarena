/*
 * libFuzzer harness for openarena.
 *
 * Input bytes are decoded as a configuration header followed by operations.
 * Header: skew (1 byte), fixed/owned selector (1 byte), arena capacity
 * (1 byte), pool block size (1 byte), pool block count (1 byte), pool
 * alignment selector (1 byte). Each operation is one selector byte followed by
 * the operands it needs. Missing bytes read as zero. Every status is checked
 * against the rules in docs/DESIGN.md, and arena spans and pool occupancy are
 * compared with a model after each operation.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "openarena.h"

#define FUZZ_MAX_OPERATIONS 512u
#define FUZZ_FIXED_BYTES 256u
#define FUZZ_MAX_SPANS 64u
#define FUZZ_MAX_CHECKPOINTS 8u
#define FUZZ_MAX_BLOCKS 8u
#define FUZZ_RECENT 4u

#define FUZZ_CHECK(condition)                                               \
    do {                                                                    \
        if (!(condition)) {                                                 \
            fprintf(stderr, "fuzz check failed: %s at %s:%d\n", #condition, \
                    __FILE__, __LINE__);                                    \
            abort();                                                        \
        }                                                                   \
    } while (0)

static const size_t align_table[12] = { 0,  1,  2,  3,   4,   8,
                                        16, 32, 64, 128, 256, 512 };
static const size_t bad_alignment_table[6] = { 0, 3, 5, 6, 512, SIZE_MAX };

static _Alignas(256) unsigned char fuzz_storage[FUZZ_FIXED_BYTES + 16];
/* Non-NULL sentinel handles for output-untouched checks; never dereferenced. */
static unsigned char fuzz_marker[16];
static int stack_probe;

struct cursor {
    const uint8_t *data;
    size_t size;
    size_t pos;
};

static unsigned take(struct cursor *c)
{
    if (c->pos >= c->size) {
        return 0;
    }
    return c->data[c->pos++];
}

static int alignment_supported(size_t alignment)
{
    return alignment != 0 && alignment <= 256 &&
           (alignment & (alignment - 1)) == 0;
}

static size_t padding_for(uintptr_t address, size_t alignment)
{
    uintptr_t a = (uintptr_t)alignment;
    return (size_t)((a - (address & (a - 1))) & (a - 1));
}

struct span {
    size_t start;
    size_t end;
};

struct arena_state {
    struct oa_arena *arena;
    int is_fixed;
    uintptr_t base;
    size_t capacity;
    size_t offset;
    struct span spans[FUZZ_MAX_SPANS];
    size_t span_count;
    struct oa_arena_checkpoint cps[FUZZ_MAX_CHECKPOINTS];
    size_t cp_count;
};

struct pool_state {
    struct oa_pool *pool;
    size_t block_size;
    size_t block_count;
    size_t alignment;
    size_t stride;
    void *live[FUZZ_MAX_BLOCKS];
    size_t live_count;
    void *recent[FUZZ_RECENT];
    size_t recent_total;
};

struct fuzz_state {
    struct cursor c;
    struct arena_state am;
    struct pool_state pm;
    struct oa_arena *foreign_arena;
    struct oa_pool *foreign_pool;
    void *foreign_block;
};

static void arena_verify(const struct arena_state *a)
{
    FUZZ_CHECK(oa_arena_capacity(a->arena) == a->capacity);
    FUZZ_CHECK(oa_arena_bytes_used(a->arena) == a->offset);
    FUZZ_CHECK(oa_arena_bytes_remaining(a->arena) == a->capacity - a->offset);
}

static void arena_make(struct arena_state *a, struct cursor *c)
{
    size_t skew = take(c) % 16;
    unsigned fixed = take(c) & 1u;

    a->arena = NULL;
    a->offset = 0;
    a->span_count = 0;
    a->cp_count = 0;
    a->capacity = 1 + take(c) % FUZZ_FIXED_BYTES;
    if (fixed) {
        a->is_fixed = 1;
        a->base = (uintptr_t)(fuzz_storage + skew);
        FUZZ_CHECK(oa_arena_create_fixed(fuzz_storage + skew, a->capacity, NULL,
                                         &a->arena) == OA_OK);
    } else {
        a->is_fixed = 0;
        a->base = 0;
        FUZZ_CHECK(oa_arena_create(a->capacity, NULL, &a->arena) == OA_OK);
    }
    arena_verify(a);
}

static void arena_reset(struct arena_state *a)
{
    FUZZ_CHECK(oa_arena_reset(a->arena) == OA_OK);
    a->offset = 0;
    a->span_count = 0;
    arena_verify(a);
}

static void arena_alloc_op(struct arena_state *a, size_t size, size_t alignment)
{
    if (a->span_count >= FUZZ_MAX_SPANS) {
        arena_reset(a);
    }

    unsigned char sentinel = 0;
    void *out = &sentinel;
    enum oa_status expected;
    size_t padding = 0;
    if (size == 0) {
        expected = OA_INVALID_ARGUMENT;
    } else if (!alignment_supported(alignment)) {
        expected = OA_ALIGNMENT_INVALID;
    } else {
        padding = padding_for(a->base + a->offset, alignment);
        size_t remaining = a->capacity - a->offset;
        expected = (padding > remaining || size > remaining - padding)
                       ? OA_EXHAUSTED
                       : OA_OK;
    }

    enum oa_status status = oa_arena_alloc(a->arena, size, alignment, &out);
    FUZZ_CHECK(status == expected);
    if (status != OA_OK) {
        FUZZ_CHECK(out == &sentinel);
        arena_verify(a);
        return;
    }

    FUZZ_CHECK(out != NULL && out != &sentinel);
    FUZZ_CHECK(((uintptr_t)out % alignment) == 0);
    size_t start = a->offset + padding;
    size_t end = start + size;
    if (a->is_fixed) {
        FUZZ_CHECK((uintptr_t)out == a->base + start);
    }
    for (size_t i = 0; i < a->span_count; i++) {
        FUZZ_CHECK(end <= a->spans[i].start || start >= a->spans[i].end);
    }
    a->spans[a->span_count].start = start;
    a->spans[a->span_count].end = end;
    a->span_count++;
    a->offset = end;
    arena_verify(a);
}

static void arena_checkpoint_op(struct arena_state *a)
{
    struct oa_arena_checkpoint cp;
    FUZZ_CHECK(oa_arena_checkpoint_save(a->arena, &cp) == OA_OK);
    FUZZ_CHECK(cp.offset == a->offset && cp.owner == a->arena);
    if (a->cp_count < FUZZ_MAX_CHECKPOINTS) {
        a->cps[a->cp_count++] = cp;
    }
}

static void arena_rollback_op(struct arena_state *a, struct oa_arena *foreign,
                              struct cursor *c)
{
    struct oa_arena_checkpoint cp;
    unsigned sel = take(c) % 4;
    if (sel == 0 && a->cp_count > 0) {
        cp = a->cps[take(c) % a->cp_count];
    } else if (sel == 1) {
        FUZZ_CHECK(oa_arena_checkpoint_save(foreign, &cp) == OA_OK);
    } else if (sel == 2) {
        cp.offset = 0;
        cp.owner = NULL;
    } else {
        cp.offset = a->offset + 1 + take(c) % 3;
        cp.owner = a->arena;
    }

    enum oa_status expected = (cp.owner == a->arena && cp.offset <= a->offset)
                                  ? OA_OK
                                  : OA_INVALID_ARGUMENT;
    FUZZ_CHECK(oa_arena_rollback(a->arena, cp) == expected);
    if (expected == OA_OK) {
        a->offset = cp.offset;
        size_t kept = 0;
        for (size_t i = 0; i < a->span_count; i++) {
            if (a->spans[i].end <= a->offset) {
                a->spans[kept++] = a->spans[i];
            }
        }
        a->span_count = kept;
    }
    arena_verify(a);
}

static void pool_verify(const struct pool_state *p)
{
    FUZZ_CHECK(oa_pool_block_size(p->pool) == p->block_size);
    FUZZ_CHECK(oa_pool_capacity(p->pool) == p->block_count);
    FUZZ_CHECK(oa_pool_in_use(p->pool) == p->live_count);
    FUZZ_CHECK(oa_pool_available(p->pool) == p->block_count - p->live_count);
}

/* Creates a pool from three configuration bytes. Invalid configurations must
 * leave the handle NULL. */
static void pool_make(struct pool_state *p, struct cursor *c)
{
    if (p->pool != NULL) {
        oa_pool_destroy(p->pool);
    }
    p->pool = NULL;
    p->live_count = 0;
    p->recent_total = 0;

    size_t block_size = take(c) % 33;
    size_t block_count = take(c) % 9;
    size_t alignment = align_table[take(c) % 12];

    enum oa_status expected;
    if (block_size == 0 || block_count == 0) {
        expected = OA_INVALID_ARGUMENT;
    } else if (!alignment_supported(alignment)) {
        expected = OA_ALIGNMENT_INVALID;
    } else {
        expected = OA_OK;
    }

    struct oa_pool *out = NULL;
    FUZZ_CHECK(oa_pool_create(block_size, block_count, alignment, NULL, &out) ==
               expected);
    if (expected != OA_OK) {
        FUZZ_CHECK(out == NULL);
        return;
    }
    p->pool = out;
    p->block_size = block_size;
    p->block_count = block_count;
    p->alignment = alignment;
    p->stride = (block_size + alignment - 1) & ~(alignment - 1);
    pool_verify(p);
}

static void pool_alloc_op(struct pool_state *p)
{
    enum oa_status expected =
        (p->live_count == p->block_count) ? OA_EXHAUSTED : OA_OK;
    unsigned char sentinel = 0;
    void *out = &sentinel;
    enum oa_status status = oa_pool_alloc(p->pool, &out);
    FUZZ_CHECK(status == expected);
    if (status != OA_OK) {
        FUZZ_CHECK(out == &sentinel);
        pool_verify(p);
        return;
    }

    uintptr_t a = (uintptr_t)out;
    FUZZ_CHECK(out != NULL && a % p->alignment == 0);
    for (size_t i = 0; i < p->live_count; i++) {
        uintptr_t b = (uintptr_t)p->live[i];
        uintptr_t d = a > b ? a - b : b - a;
        FUZZ_CHECK(d != 0 && d % p->stride == 0);
    }
    FUZZ_CHECK(p->live_count < FUZZ_MAX_BLOCKS);
    p->live[p->live_count++] = out;
    pool_verify(p);
}

static size_t pool_find(const struct pool_state *p, const void *ptr)
{
    for (size_t i = 0; i < p->live_count; i++) {
        if (p->live[i] == ptr) {
            return i;
        }
    }
    return SIZE_MAX;
}

static void pool_free_op(struct pool_state *p, void *foreign_block,
                         struct cursor *c)
{
    void *ptr;
    unsigned sel = take(c) % 6;
    if (sel == 0 && p->live_count > 0) {
        ptr = p->live[take(c) % p->live_count];
    } else if (sel == 1 && p->recent_total > 0) {
        size_t known =
            p->recent_total < FUZZ_RECENT ? p->recent_total : FUZZ_RECENT;
        ptr = p->recent[take(c) % known];
    } else if (sel == 2 && p->live_count > 0 && p->stride > 1) {
        ptr = (unsigned char *)p->live[take(c) % p->live_count] + 1;
    } else if (sel == 3) {
        ptr = foreign_block;
    } else if (sel == 4) {
        ptr = NULL;
    } else {
        ptr = &stack_probe;
    }

    size_t index = pool_find(p, ptr);
    enum oa_status expected = (index == SIZE_MAX) ? OA_INVALID_FREE : OA_OK;
    FUZZ_CHECK(oa_pool_free(p->pool, ptr) == expected);
    if (expected == OA_OK) {
        p->live[index] = p->live[p->live_count - 1];
        p->live_count--;
        p->recent[p->recent_total % FUZZ_RECENT] = ptr;
        p->recent_total++;
    }
    pool_verify(p);
}

static void pool_reset_op(struct pool_state *p)
{
    FUZZ_CHECK(oa_pool_reset(p->pool) == OA_OK);
    p->live_count = 0;
    pool_verify(p);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    struct fuzz_state s;
    memset(&s, 0, sizeof(s));
    s.c.data = data;
    s.c.size = size;

    FUZZ_CHECK(oa_pool_create(8, 2, 8, NULL, &s.foreign_pool) == OA_OK);
    FUZZ_CHECK(oa_pool_alloc(s.foreign_pool, &s.foreign_block) == OA_OK);
    FUZZ_CHECK(oa_arena_create(32, NULL, &s.foreign_arena) == OA_OK);

    arena_make(&s.am, &s.c);
    pool_make(&s.pm, &s.c);

    for (unsigned ops = 0; s.c.pos < s.c.size && ops < FUZZ_MAX_OPERATIONS;
         ops++) {
        unsigned op = take(&s.c) % 13;
        switch (op) {
        case 0: {
            uint8_t b = (uint8_t)take(&s.c);
            size_t size_arg =
                (b & 0x80) ? SIZE_MAX - (size_t)(b & 7) : (size_t)(b % 40);
            arena_alloc_op(&s.am, size_arg, align_table[take(&s.c) % 12]);
            break;
        }
        case 1:
            arena_checkpoint_op(&s.am);
            break;
        case 2:
            arena_rollback_op(&s.am, s.foreign_arena, &s.c);
            break;
        case 3:
            arena_reset(&s.am);
            break;
        case 4:
            if (s.pm.pool != NULL) {
                pool_alloc_op(&s.pm);
            }
            break;
        case 5:
            if (s.pm.pool != NULL) {
                pool_free_op(&s.pm, s.foreign_block, &s.c);
            }
            break;
        case 6:
            if (s.pm.pool != NULL) {
                pool_reset_op(&s.pm);
            }
            break;
        case 7:
            pool_make(&s.pm, &s.c);
            break;
        case 8: {
            size_t size_arg = 1 + take(&s.c) % 8;
            size_t alignment = bad_alignment_table[take(&s.c) % 6];
            arena_alloc_op(&s.am, size_arg, alignment);
            break;
        }
        case 9:
            arena_alloc_op(&s.am, 0, align_table[take(&s.c) % 12]);
            break;
        case 10: {
            struct oa_arena *tmp = ((struct oa_arena *)&fuzz_marker[0]);
            FUZZ_CHECK(oa_arena_create_fixed(NULL, 16, NULL, &tmp) ==
                       OA_INVALID_ARGUMENT);
            FUZZ_CHECK(tmp == ((struct oa_arena *)&fuzz_marker[0]));
            FUZZ_CHECK(oa_arena_create_fixed(fuzz_storage, 0, NULL, &tmp) ==
                       OA_INVALID_ARGUMENT);
            FUZZ_CHECK(tmp == ((struct oa_arena *)&fuzz_marker[0]));
            break;
        }
        case 11: {
            size_t alignment = align_table[take(&s.c) % 12];
            struct oa_pool *tmp = ((struct oa_pool *)&fuzz_marker[0]);
            enum oa_status status = oa_pool_create(
                1 + take(&s.c) % 8, 1 + take(&s.c) % 4, alignment, NULL, &tmp);
            if (alignment_supported(alignment)) {
                FUZZ_CHECK(status == OA_OK);
                oa_pool_destroy(tmp);
            } else {
                FUZZ_CHECK(status == OA_ALIGNMENT_INVALID);
                FUZZ_CHECK(tmp == ((struct oa_pool *)&fuzz_marker[0]));
            }
            break;
        }
        default:
            arena_verify(&s.am);
            if (s.pm.pool != NULL) {
                pool_verify(&s.pm);
            }
            FUZZ_CHECK(oa_pool_in_use(s.foreign_pool) == 1);
            break;
        }
    }

    arena_verify(&s.am);
    if (s.pm.pool != NULL) {
        pool_verify(&s.pm);
    }
    FUZZ_CHECK(oa_pool_free(s.foreign_pool, s.foreign_block) == OA_OK);
    FUZZ_CHECK(oa_pool_free(s.foreign_pool, s.foreign_block) ==
               OA_INVALID_FREE);
    oa_pool_destroy(s.foreign_pool);
    oa_arena_destroy(s.foreign_arena);
    oa_arena_destroy(s.am.arena);
    oa_pool_destroy(s.pm.pool);
    return 0;
}
