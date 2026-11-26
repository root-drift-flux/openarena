#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "openarena.h"

#define STRESS_DEFAULT_STEPS 2000000UL
#define FIXED_BYTES 4096u
#define FIXED_SLACK 256u
#define MAX_SPANS 512u
#define MAX_CHECKPOINTS 8u
#define MAX_POOL_BLOCKS 64u
#define RECENT_FREES 8u

static uint32_t stress_seed;
static unsigned long stress_step;

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            fprintf(stderr,                                                    \
                    "stress test failed (seed 0x%08" PRIx32 ", step %lu): "    \
                    "%s at %s:%d\n",                                           \
                    stress_seed, stress_step, #condition, __FILE__, __LINE__); \
            abort();                                                           \
        }                                                                      \
    } while (0)

static const size_t valid_alignments[] = { 1, 2, 4, 8, 16, 32, 64, 128, 256 };
static const size_t invalid_alignments[] = { 0,   3,   6,   12,
                                             255, 257, 512, SIZE_MAX };
#define VALID_COUNT (sizeof(valid_alignments) / sizeof(valid_alignments[0]))
#define INVALID_COUNT \
    (sizeof(invalid_alignments) / sizeof(invalid_alignments[0]))

static _Alignas(256) unsigned char fixed_storage[FIXED_BYTES + FIXED_SLACK];
static int stack_probe;

static uint32_t rng_next(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static uint32_t rng_below(uint32_t *state, uint32_t bound)
{
    return rng_next(state) % bound;
}

static int alignment_supported(size_t alignment)
{
    return alignment != 0 && alignment <= 256 &&
           (alignment & (alignment - 1)) == 0;
}

/* Padding from the actual address; base 0 models a 256-aligned owned buffer. */
static size_t padding_for(uintptr_t address, size_t alignment)
{
    uintptr_t a = (uintptr_t)alignment;
    return (size_t)((a - (address & (a - 1))) & (a - 1));
}

/* ------------------------------------------------------------------ */
/* Arena model                                                         */
/* ------------------------------------------------------------------ */

struct span {
    size_t start;
    size_t end;
};

struct arena_model {
    struct oa_arena *arena;
    int is_fixed;
    uintptr_t base;
    size_t capacity;
    size_t offset;
    struct span spans[MAX_SPANS];
    size_t span_count;
    struct oa_arena_checkpoint checkpoints[MAX_CHECKPOINTS];
    size_t checkpoint_count;
};

static void arena_check(const struct arena_model *am)
{
    CHECK(oa_arena_capacity(am->arena) == am->capacity);
    CHECK(oa_arena_bytes_used(am->arena) == am->offset);
    CHECK(oa_arena_bytes_remaining(am->arena) == am->capacity - am->offset);
}

static void arena_reset_op(struct arena_model *am)
{
    CHECK(oa_arena_reset(am->arena) == OA_OK);
    am->offset = 0;
    am->span_count = 0;
    arena_check(am);
}

static void arena_replace(struct arena_model *am, uint32_t *rs)
{
    if (am->arena != NULL) {
        oa_arena_destroy(am->arena);
    }
    am->arena = NULL;
    am->offset = 0;
    am->span_count = 0;
    am->checkpoint_count = 0;
    am->capacity = 1 + rng_below(rs, FIXED_BYTES);

    if (rng_below(rs, 2) == 0) {
        am->is_fixed = 0;
        am->base = 0;
        CHECK(oa_arena_create(am->capacity, NULL, &am->arena) == OA_OK);
    } else {
        size_t skew = rng_below(rs, 16);
        am->is_fixed = 1;
        am->base = (uintptr_t)(fixed_storage + skew);
        CHECK(oa_arena_create_fixed(fixed_storage + skew, am->capacity, NULL,
                                    &am->arena) == OA_OK);
    }
    arena_check(am);
}

static void arena_alloc_op(struct arena_model *am, uint32_t *rs)
{
    if (am->span_count >= MAX_SPANS) {
        arena_reset_op(am);
    }

    size_t size;
    uint32_t roll = rng_below(rs, 100);
    if (roll < 4) {
        size = 0;
    } else if (roll < 8) {
        size = SIZE_MAX - rng_below(rs, 4);
    } else if (roll < 12) {
        size = am->capacity + 1 + rng_below(rs, 8);
    } else {
        size = 1 + rng_below(rs, 96);
    }

    size_t alignment;
    if (rng_below(rs, 10) == 0) {
        alignment = invalid_alignments[rng_below(rs, INVALID_COUNT)];
    } else {
        alignment = valid_alignments[rng_below(rs, VALID_COUNT)];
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
        padding = padding_for(am->base + am->offset, alignment);
        size_t remaining = am->capacity - am->offset;
        expected = (padding > remaining || size > remaining - padding)
                       ? OA_EXHAUSTED
                       : OA_OK;
    }

    enum oa_status status = oa_arena_alloc(am->arena, size, alignment, &out);
    CHECK(status == expected);
    if (status != OA_OK) {
        CHECK(out == &sentinel);
        arena_check(am);
        return;
    }

    CHECK(out != NULL && out != &sentinel);
    CHECK(((uintptr_t)out % alignment) == 0);
    size_t start = am->offset + padding;
    size_t end = start + size;
    if (am->is_fixed) {
        CHECK((uintptr_t)out == am->base + start);
    }
    for (size_t i = 0; i < am->span_count; i++) {
        CHECK(end <= am->spans[i].start || start >= am->spans[i].end);
    }
    CHECK(am->span_count < MAX_SPANS);
    am->spans[am->span_count].start = start;
    am->spans[am->span_count].end = end;
    am->span_count++;
    am->offset = end;
    arena_check(am);
}

static void arena_checkpoint_op(struct arena_model *am, uint32_t *rs)
{
    struct oa_arena_checkpoint cp;
    CHECK(oa_arena_checkpoint_save(am->arena, &cp) == OA_OK);
    CHECK(cp.offset == am->offset);
    CHECK(cp.owner == am->arena);

    if (am->checkpoint_count < MAX_CHECKPOINTS) {
        am->checkpoints[am->checkpoint_count++] = cp;
    } else {
        am->checkpoints[rng_below(rs, MAX_CHECKPOINTS)] = cp;
    }
}

static void arena_rollback_op(struct arena_model *am, struct oa_arena *foreign,
                              uint32_t *rs)
{
    struct oa_arena_checkpoint cp;
    uint32_t roll = rng_below(rs, 5);
    if (roll == 0) {
        CHECK(oa_arena_checkpoint_save(foreign, &cp) == OA_OK);
    } else if (roll == 1 && am->checkpoint_count > 0) {
        cp = am->checkpoints[rng_below(rs, (uint32_t)am->checkpoint_count)];
    } else if (roll == 2) {
        cp.offset = 0;
        cp.owner = NULL;
    } else {
        cp.offset = am->offset + 1 + rng_below(rs, 4);
        cp.owner = am->arena;
    }

    enum oa_status expected = (cp.owner == am->arena && cp.offset <= am->offset)
                                  ? OA_OK
                                  : OA_INVALID_ARGUMENT;
    CHECK(oa_arena_rollback(am->arena, cp) == expected);

    if (expected == OA_OK) {
        am->offset = cp.offset;
        size_t kept = 0;
        for (size_t i = 0; i < am->span_count; i++) {
            if (am->spans[i].end <= am->offset) {
                am->spans[kept++] = am->spans[i];
            }
        }
        am->span_count = kept;
    }
    arena_check(am);
}

/* ------------------------------------------------------------------ */
/* Pool model                                                          */
/* ------------------------------------------------------------------ */

struct pool_model {
    struct oa_pool *pool;
    size_t block_size;
    size_t block_count;
    size_t alignment;
    size_t stride;
    void *live[MAX_POOL_BLOCKS];
    size_t live_count;
    void *recent[RECENT_FREES];
    size_t recent_total;
};

static void pool_check(const struct pool_model *pm)
{
    CHECK(oa_pool_block_size(pm->pool) == pm->block_size);
    CHECK(oa_pool_capacity(pm->pool) == pm->block_count);
    CHECK(oa_pool_in_use(pm->pool) == pm->live_count);
    CHECK(oa_pool_available(pm->pool) == pm->block_count - pm->live_count);
}

static void pool_recreate(struct pool_model *pm, uint32_t *rs)
{
    if (pm->pool != NULL) {
        oa_pool_destroy(pm->pool);
    }
    pm->pool = NULL;
    pm->block_size = 1 + rng_below(rs, 64);
    pm->block_count = 1 + rng_below(rs, MAX_POOL_BLOCKS);
    pm->alignment = valid_alignments[rng_below(rs, VALID_COUNT)];
    pm->stride = (pm->block_size + pm->alignment - 1) & ~(pm->alignment - 1);
    pm->live_count = 0;
    pm->recent_total = 0;
    CHECK(oa_pool_create(pm->block_size, pm->block_count, pm->alignment, NULL,
                         &pm->pool) == OA_OK);
    pool_check(pm);
}

static void pool_alloc_op(struct pool_model *pm)
{
    enum oa_status expected =
        (pm->live_count == pm->block_count) ? OA_EXHAUSTED : OA_OK;
    unsigned char sentinel = 0;
    void *out = &sentinel;
    enum oa_status status = oa_pool_alloc(pm->pool, &out);
    CHECK(status == expected);
    if (status != OA_OK) {
        CHECK(out == &sentinel);
        pool_check(pm);
        return;
    }

    CHECK(out != NULL && out != &sentinel);
    uintptr_t a = (uintptr_t)out;
    CHECK(a % pm->alignment == 0);
    for (size_t i = 0; i < pm->live_count; i++) {
        uintptr_t b = (uintptr_t)pm->live[i];
        uintptr_t d = a > b ? a - b : b - a;
        /* Blocks sit at base + k * stride, so pairwise distances are stride
         * multiples. Nonzero multiples of stride cannot overlap. */
        CHECK(d != 0 && d % pm->stride == 0);
    }
    CHECK(pm->live_count < MAX_POOL_BLOCKS);
    pm->live[pm->live_count++] = out;
    pool_check(pm);
}

static size_t pool_find(const struct pool_model *pm, const void *ptr)
{
    for (size_t i = 0; i < pm->live_count; i++) {
        if (pm->live[i] == ptr) {
            return i;
        }
    }
    return SIZE_MAX;
}

static void pool_free_op(struct pool_model *pm, void *foreign_ptr, uint32_t *rs)
{
    void *ptr;
    uint32_t roll = rng_below(rs, 10);
    if (roll < 4 && pm->live_count > 0) {
        ptr = pm->live[rng_below(rs, (uint32_t)pm->live_count)];
    } else if (roll < 6 && pm->recent_total > 0) {
        size_t known =
            pm->recent_total < RECENT_FREES ? pm->recent_total : RECENT_FREES;
        ptr = pm->recent[rng_below(rs, (uint32_t)known)];
    } else if (roll == 6 && pm->live_count > 0 && pm->stride > 1) {
        ptr =
            (unsigned char *)pm->live[rng_below(rs, (uint32_t)pm->live_count)] +
            1;
    } else if (roll == 7) {
        ptr = foreign_ptr;
    } else if (roll == 8) {
        ptr = NULL;
    } else {
        ptr = &stack_probe;
    }

    size_t index = pool_find(pm, ptr);
    enum oa_status expected = (index == SIZE_MAX) ? OA_INVALID_FREE : OA_OK;
    CHECK(oa_pool_free(pm->pool, ptr) == expected);

    if (expected == OA_OK) {
        pm->live[index] = pm->live[pm->live_count - 1];
        pm->live_count--;
        pm->recent[pm->recent_total % RECENT_FREES] = ptr;
        pm->recent_total++;
    }
    pool_check(pm);
}

static void pool_reset_op(struct pool_model *pm)
{
    CHECK(oa_pool_reset(pm->pool) == OA_OK);
    pm->live_count = 0;
    pool_check(pm);
}

/* ------------------------------------------------------------------ */
/* Driver                                                              */
/* ------------------------------------------------------------------ */

static int parse_u32(const char *text, uint32_t *out_value)
{
    char *end = NULL;
    unsigned long long value = strtoull(text, &end, 0);
    if (text[0] == '\0' || end == NULL || *end != '\0' || value == 0 ||
        value > UINT32_MAX) {
        return -1;
    }
    *out_value = (uint32_t)value;
    return 0;
}

static int parse_steps(const char *text, unsigned long *out_steps)
{
    char *end = NULL;
    unsigned long value = strtoul(text, &end, 0);
    if (text[0] == '\0' || end == NULL || *end != '\0' || value == 0) {
        return -1;
    }
    *out_steps = value;
    return 0;
}

int main(int argc, char **argv)
{
    uint32_t seed = UINT32_C(0x9e3779b9);
    unsigned long steps = STRESS_DEFAULT_STEPS;

    if (argc > 3) {
        fprintf(stderr, "usage: %s [seed [steps]]\n", argv[0]);
        return 1;
    }
    if (argc >= 2 && parse_u32(argv[1], &seed) != 0) {
        fprintf(stderr, "invalid seed: %s\n", argv[1]);
        return 1;
    }
    if (argc >= 3 && parse_steps(argv[2], &steps) != 0) {
        fprintf(stderr, "invalid step count: %s\n", argv[2]);
        return 1;
    }

    stress_seed = seed;
    uint32_t rs = seed;

    /* A pool that stays alive for the whole run; its blocks are foreign to
     * the main pool and must always be rejected by oa_pool_free. */
    struct oa_pool *foreign_pool = NULL;
    CHECK(oa_pool_create(16, 8, 16, NULL, &foreign_pool) == OA_OK);
    void *foreign_ptr = NULL;
    CHECK(oa_pool_alloc(foreign_pool, &foreign_ptr) == OA_OK);

    struct oa_arena *foreign_arena = NULL;
    CHECK(oa_arena_create(64, NULL, &foreign_arena) == OA_OK);

    struct arena_model am;
    memset(&am, 0, sizeof(am));
    arena_replace(&am, &rs);

    struct pool_model pm;
    memset(&pm, 0, sizeof(pm));
    pool_recreate(&pm, &rs);

    for (stress_step = 0; stress_step < steps; stress_step++) {
        uint32_t op = rng_below(&rs, 100);
        if (op < 30) {
            arena_alloc_op(&am, &rs);
        } else if (op < 38) {
            arena_checkpoint_op(&am, &rs);
        } else if (op < 50) {
            arena_rollback_op(&am, foreign_arena, &rs);
        } else if (op < 54) {
            arena_reset_op(&am);
        } else if (op < 56) {
            arena_replace(&am, &rs);
        } else if (op < 75) {
            pool_alloc_op(&pm);
        } else if (op < 92) {
            pool_free_op(&pm, foreign_ptr, &rs);
        } else if (op < 95) {
            pool_reset_op(&pm);
        } else if (op < 97) {
            pool_recreate(&pm, &rs);
        } else if (op < 99) {
            arena_check(&am);
            pool_check(&pm);
        } else {
            arena_check(&am);
            pool_check(&pm);
            CHECK(oa_pool_in_use(foreign_pool) == 1);
            CHECK(oa_pool_available(foreign_pool) == 7);
        }
    }

    CHECK(oa_pool_free(foreign_pool, foreign_ptr) == OA_OK);
    CHECK(oa_pool_free(foreign_pool, foreign_ptr) == OA_INVALID_FREE);
    CHECK(oa_pool_in_use(foreign_pool) == 0);
    oa_pool_destroy(foreign_pool);
    oa_arena_destroy(foreign_arena);
    oa_arena_destroy(am.arena);
    oa_pool_destroy(pm.pool);

    printf("stress test passed (seed 0x%08" PRIx32 ", steps %lu)\n", seed,
           steps);
    return 0;
}
