#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <inttypes.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "openarena.h"

/*
 * Non-NULL sentinel handles. They are never dereferenced. Tests compare them
 * to confirm that failed calls leave output handles untouched.
 */
static unsigned char marker_storage[16];
/* Volatile so the analyzer cannot fold these into enum-range constants. */
static volatile int raw_status_values[2] = { 12345, -99 };
#define MARKER_ARENA ((struct oa_arena *)&marker_storage[0])
#define MARKER_POOL ((struct oa_pool *)&marker_storage[0])
#define MARKER_VOID ((void *)&marker_storage[0])

/* Builds out-of-range status values without constant enum casts. */
static enum oa_status raw_status(int value)
{
    enum oa_status status;
    memcpy(&status, &value, sizeof(status));
    return status;
}

enum {
    RANDOM_SEED_COUNT = 4,
    MODEL_STEPS = 5000,
    MODEL_MAX_LIVE = 256,
    MODEL_CHECKPOINT_COUNT = 16,
    POOL_MODEL_MAX = 16,
    TRACKED_MAX = 64
};

static uint32_t current_seed;

#define REQUIRE(condition)                                                     \
    do {                                                                       \
        if (!(condition)) {                                                    \
            fprintf(stderr,                                                    \
                    "model test failed (seed 0x%08" PRIx32 "): %s at %s:%d\n", \
                    current_seed, #condition, __FILE__, __LINE__);             \
            abort();                                                           \
        }                                                                      \
    } while (0)

static const size_t valid_alignments[] = { 1, 2, 4, 8, 16, 32, 64, 128, 256 };
enum {
    VALID_ALIGNMENT_COUNT =
        sizeof(valid_alignments) / sizeof(valid_alignments[0])
};

static const size_t invalid_alignments[] = { 0,   3,   5,   6,    7,       12,
                                             255, 257, 512, 1024, SIZE_MAX };
enum {
    INVALID_ALIGNMENT_COUNT =
        sizeof(invalid_alignments) / sizeof(invalid_alignments[0])
};

/* ------------------------------------------------------------------ */
/* Tracking allocator                                                  */
/* ------------------------------------------------------------------ */

struct tracking_allocator {
    size_t alloc_calls;
    size_t successful_allocs;
    size_t free_calls;
    size_t live_blocks;
    void *outstanding[TRACKED_MAX];
    size_t fail_after;
    int fail_enabled;
    int null_free_seen;
    int invalid_free_seen;
};

static void tracking_init(struct tracking_allocator *t)
{
    memset(t, 0, sizeof(*t));
}

static void tracking_arm(struct tracking_allocator *t, size_t fail_after)
{
    t->fail_after = fail_after;
    t->fail_enabled = 1;
}

static void *tracking_alloc(void *context, size_t size)
{
    struct tracking_allocator *t = context;

    t->alloc_calls++;
    if (t->fail_enabled && t->successful_allocs == t->fail_after) {
        return NULL;
    }
    if (t->live_blocks >= TRACKED_MAX) {
        return NULL;
    }

    void *ptr = malloc(size);
    if (ptr == NULL) {
        return NULL;
    }
    t->outstanding[t->live_blocks++] = ptr;
    t->successful_allocs++;
    return ptr;
}

static void tracking_free(void *context, void *ptr)
{
    struct tracking_allocator *t = context;

    t->free_calls++;
    if (ptr == NULL) {
        t->null_free_seen = 1;
        return;
    }

    for (size_t i = 0; i < t->live_blocks; i++) {
        if (t->outstanding[i] == ptr) {
            t->outstanding[i] = t->outstanding[t->live_blocks - 1];
            t->live_blocks--;
            free(ptr);
            return;
        }
    }
    t->invalid_free_seen = 1;
}

static void tracking_check_clean(const struct tracking_allocator *t)
{
    assert(t->null_free_seen == 0);
    assert(t->invalid_free_seen == 0);
    assert(t->live_blocks == 0);
}

/* One-sided default fallback counters. */
static int fallback_alloc_calls;
static int fallback_free_calls;
static int fallback_null_free_seen;

static void fallback_reset(void)
{
    fallback_alloc_calls = 0;
    fallback_free_calls = 0;
    fallback_null_free_seen = 0;
}

static void *fallback_alloc(void *context, size_t size)
{
    (void)context;
    fallback_alloc_calls++;
    return malloc(size);
}

static void fallback_free(void *context, void *ptr)
{
    (void)context;
    fallback_free_calls++;
    if (ptr == NULL) {
        fallback_null_free_seen = 1;
        return;
    }
    free(ptr);
}

static int always_null_calls;
static int always_null_free_calls;
static int always_null_nonnull_free_seen;

static void *always_null_alloc(void *context, size_t size)
{
    (void)context;
    (void)size;
    always_null_calls++;
    return NULL;
}

static void always_null_free(void *context, void *ptr)
{
    (void)context;
    always_null_free_calls++;
    if (ptr == NULL) {
        return;
    }
    always_null_nonnull_free_seen = 1;
}

static uint32_t next_random(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

/* ------------------------------------------------------------------ */
/* Arena unit tests                                                    */
/* ------------------------------------------------------------------ */

static void test_status_strings(void)
{
    assert(strcmp(oa_status_string(OA_OK), "ok") == 0);
    assert(strcmp(oa_status_string(OA_INVALID_ARGUMENT), "invalid argument") ==
           0);
    assert(strcmp(oa_status_string(OA_OUT_OF_MEMORY), "out of memory") == 0);
    assert(strcmp(oa_status_string(OA_ALIGNMENT_INVALID),
                  "invalid alignment") == 0);
    assert(strcmp(oa_status_string(OA_INVALID_FREE), "invalid free") == 0);
    assert(strcmp(oa_status_string(OA_EXHAUSTED), "exhausted") == 0);
    assert(strcmp(oa_status_string(raw_status(raw_status_values[0])),
                  "unknown status") == 0);
    assert(strcmp(oa_status_string(raw_status(raw_status_values[1])),
                  "unknown status") == 0);
    assert(oa_status_string(OA_OK) == oa_status_string(OA_OK));
}

static void test_arena_null_arguments(void)
{
    struct oa_arena *arena = MARKER_ARENA;
    void *out = MARKER_VOID;
    struct oa_arena_checkpoint checkpoint;

    assert(oa_arena_create(0, NULL, &arena) == OA_INVALID_ARGUMENT);
    assert(arena == MARKER_ARENA);
    assert(oa_arena_create(16, NULL, NULL) == OA_INVALID_ARGUMENT);
    assert(oa_arena_create_fixed(NULL, 16, NULL, &arena) ==
           OA_INVALID_ARGUMENT);
    assert(oa_arena_create_fixed(arena, 0, NULL, &arena) ==
           OA_INVALID_ARGUMENT);
    assert(arena == MARKER_ARENA);
    assert(oa_arena_create_fixed(MARKER_VOID, 16, NULL, NULL) ==
           OA_INVALID_ARGUMENT);

    assert(oa_arena_reset(NULL) == OA_INVALID_ARGUMENT);
    assert(oa_arena_alloc(NULL, 1, 1, &out) == OA_INVALID_ARGUMENT);
    assert(oa_arena_checkpoint_save(NULL, &checkpoint) == OA_INVALID_ARGUMENT);
    struct oa_arena_checkpoint zero = { 0, NULL };
    assert(oa_arena_rollback(NULL, zero) == OA_INVALID_ARGUMENT);

    assert(oa_arena_capacity(NULL) == 0);
    assert(oa_arena_bytes_used(NULL) == 0);
    assert(oa_arena_bytes_remaining(NULL) == 0);
    oa_arena_destroy(NULL);
    assert(oa_status_string(OA_OK) != NULL);
}

static void test_arena_create_and_getters(void)
{
    struct oa_arena *arena = NULL;
    assert(oa_arena_create(1024, NULL, &arena) == OA_OK);
    assert(arena != NULL);
    assert(oa_arena_capacity(arena) == 1024);
    assert(oa_arena_bytes_used(arena) == 0);
    assert(oa_arena_bytes_remaining(arena) == 1024);
    oa_arena_destroy(arena);

    unsigned char buffer[256];
    memset(buffer, 0, sizeof(buffer));
    arena = NULL;
    assert(oa_arena_create_fixed(buffer, 256, NULL, &arena) == OA_OK);
    assert(arena != NULL);
    assert(oa_arena_capacity(arena) == 256);
    assert(oa_arena_bytes_used(arena) == 0);
    assert(oa_arena_bytes_remaining(arena) == 256);
    oa_arena_destroy(arena);
}

static void test_arena_options_copied(void)
{
    struct tracking_allocator t;
    tracking_init(&t);

    struct oa_options options;
    options.allocator.alloc = tracking_alloc;
    options.allocator.free = tracking_free;
    options.allocator.context = &t;

    struct oa_arena *arena = NULL;
    assert(oa_arena_create(128, &options, &arena) == OA_OK);
    assert(t.alloc_calls == 2);
    assert(t.live_blocks == 2);

    /* The options object is copied, so mutating it must not matter. */
    options.allocator.alloc = NULL;
    options.allocator.free = NULL;
    options.allocator.context = NULL;

    void *ptr = NULL;
    assert(oa_arena_alloc(arena, 8, 8, &ptr) == OA_OK);
    assert(t.alloc_calls == 2);
    assert(t.free_calls == 0);

    oa_arena_destroy(arena);
    assert(t.free_calls == 2);
    assert(t.live_blocks == 0);
    tracking_check_clean(&t);
}

static void test_arena_create_allocation_failure_sweep(void)
{
    for (size_t fail_at = 0; fail_at < 16; fail_at++) {
        struct tracking_allocator t;
        tracking_init(&t);
        tracking_arm(&t, fail_at);

        struct oa_options options;
        options.allocator.alloc = tracking_alloc;
        options.allocator.free = tracking_free;
        options.allocator.context = &t;

        struct oa_arena *arena = MARKER_ARENA;
        enum oa_status status = oa_arena_create(128, &options, &arena);
        if (status == OA_OK) {
            assert(fail_at == 2);
            assert(arena != MARKER_ARENA);
            assert(t.alloc_calls == 2);
            assert(t.free_calls == 0);
            assert(t.live_blocks == 2);
            oa_arena_destroy(arena);
            assert(t.free_calls == 2);
            assert(t.live_blocks == 0);
            tracking_check_clean(&t);
            break;
        }

        assert(status == OA_OUT_OF_MEMORY);
        assert(arena == MARKER_ARENA);
        assert(t.alloc_calls == fail_at + 1);
        assert(t.free_calls == fail_at);
        assert(t.live_blocks == 0);
        tracking_check_clean(&t);
    }
}

static void test_arena_fixed_allocation_failure_sweep(void)
{
    unsigned char buffer[64];

    for (size_t fail_at = 0; fail_at < 16; fail_at++) {
        struct tracking_allocator t;
        tracking_init(&t);
        tracking_arm(&t, fail_at);

        struct oa_options options;
        options.allocator.alloc = tracking_alloc;
        options.allocator.free = tracking_free;
        options.allocator.context = &t;

        struct oa_arena *arena = MARKER_ARENA;
        enum oa_status status =
            oa_arena_create_fixed(buffer, sizeof(buffer), &options, &arena);
        if (status == OA_OK) {
            assert(fail_at == 1);
            assert(arena != MARKER_ARENA);
            assert(t.alloc_calls == 1);
            assert(t.live_blocks == 1);
            oa_arena_destroy(arena);
            /* The caller buffer must never be freed. */
            assert(t.free_calls == 1);
            assert(t.live_blocks == 0);
            tracking_check_clean(&t);
            break;
        }

        assert(status == OA_OUT_OF_MEMORY);
        assert(arena == MARKER_ARENA);
        assert(t.alloc_calls == fail_at + 1);
        assert(t.free_calls == fail_at);
        assert(t.live_blocks == 0);
        tracking_check_clean(&t);
    }
}

static void test_arena_null_allocator_everywhere(void)
{
    always_null_calls = 0;
    always_null_free_calls = 0;
    always_null_nonnull_free_seen = 0;

    struct oa_options options;
    options.allocator.alloc = always_null_alloc;
    options.allocator.free = always_null_free;
    options.allocator.context = NULL;

    struct oa_arena *arena = MARKER_ARENA;
    assert(oa_arena_create(64, &options, &arena) == OA_OUT_OF_MEMORY);
    assert(arena == MARKER_ARENA);
    assert(always_null_calls == 1);
    assert(always_null_free_calls == 0);

    unsigned char buffer[16];
    arena = MARKER_ARENA;
    assert(oa_arena_create_fixed(buffer, sizeof(buffer), &options, &arena) ==
           OA_OUT_OF_MEMORY);
    assert(arena == MARKER_ARENA);
    assert(always_null_calls == 2);
    assert(always_null_free_calls == 0);
    assert(always_null_nonnull_free_seen == 0);
}

/*
 * The allocator callbacks must be a matching pair: both NULL selects
 * malloc and free, both set uses the custom pair, and exactly one NULL is
 * rejected by every create function before any allocation.
 */
static void test_allocator_pair_contract(void)
{
    unsigned char buffer[64];
    struct oa_arena *arena = MARKER_ARENA;
    struct oa_pool *pool = MARKER_POOL;
    struct oa_options options;

    /* Alloc without free is rejected before any allocation. */
    fallback_reset();
    options.allocator.alloc = fallback_alloc;
    options.allocator.free = NULL;
    options.allocator.context = NULL;
    assert(oa_arena_create(64, &options, &arena) == OA_INVALID_ARGUMENT);
    assert(arena == MARKER_ARENA);
    assert(oa_arena_create_fixed(buffer, sizeof(buffer), &options, &arena) ==
           OA_INVALID_ARGUMENT);
    assert(arena == MARKER_ARENA);
    assert(oa_pool_create(16, 2, 8, &options, &pool) == OA_INVALID_ARGUMENT);
    assert(pool == MARKER_POOL);
    assert(fallback_alloc_calls == 0);

    /* Free without alloc is rejected before any allocation. */
    options.allocator.alloc = NULL;
    options.allocator.free = fallback_free;
    assert(oa_arena_create(64, &options, &arena) == OA_INVALID_ARGUMENT);
    assert(arena == MARKER_ARENA);
    assert(oa_arena_create_fixed(buffer, sizeof(buffer), &options, &arena) ==
           OA_INVALID_ARGUMENT);
    assert(arena == MARKER_ARENA);
    assert(oa_pool_create(16, 2, 8, &options, &pool) == OA_INVALID_ARGUMENT);
    assert(pool == MARKER_POOL);
    assert(fallback_alloc_calls == 0);
    assert(fallback_free_calls == 0);

    /* Both callbacks NULL selects the default malloc/free pair. */
    options.allocator.alloc = NULL;
    options.allocator.free = NULL;
    options.allocator.context = NULL;
    fallback_reset();
    arena = NULL;
    assert(oa_arena_create(64, &options, &arena) == OA_OK);
    assert(fallback_alloc_calls == 0);
    void *ptr = NULL;
    assert(oa_arena_alloc(arena, 8, 8, &ptr) == OA_OK);
    oa_arena_destroy(arena);

    pool = NULL;
    assert(oa_pool_create(16, 2, 8, &options, &pool) == OA_OK);
    assert(fallback_alloc_calls == 0);
    oa_pool_destroy(pool);
    assert(fallback_free_calls == 0);

    /* Both callbacks set uses the custom pair. */
    fallback_reset();
    options.allocator.alloc = fallback_alloc;
    options.allocator.free = fallback_free;
    options.allocator.context = NULL;
    arena = NULL;
    assert(oa_arena_create(64, &options, &arena) == OA_OK);
    assert(fallback_alloc_calls == 2);
    oa_arena_destroy(arena);
    assert(fallback_free_calls == 2);
    assert(fallback_null_free_seen == 0);

    pool = NULL;
    assert(oa_pool_create(16, 2, 8, &options, &pool) == OA_OK);
    assert(fallback_alloc_calls == 6);
    oa_pool_destroy(pool);
    assert(fallback_free_calls == 6);
    assert(fallback_null_free_seen == 0);
}

static void test_arena_operations_never_allocate(void)
{
    struct tracking_allocator t;
    tracking_init(&t);

    struct oa_options options;
    options.allocator.alloc = tracking_alloc;
    options.allocator.free = tracking_free;
    options.allocator.context = &t;

    struct oa_arena *arena = NULL;
    assert(oa_arena_create(256, &options, &arena) == OA_OK);
    assert(t.alloc_calls == 2);

    tracking_arm(&t, 0);

    struct oa_arena_checkpoint cp;
    void *ptr = NULL;
    void *ptr2 = NULL;
    assert(oa_arena_alloc(arena, 16, 16, &ptr) == OA_OK);
    assert(oa_arena_alloc(arena, 8, 32, &ptr2) == OA_OK);
    assert(oa_arena_checkpoint_save(arena, &cp) == OA_OK);
    assert(oa_arena_rollback(arena, cp) == OA_OK);
    assert(oa_arena_rollback(arena, cp) == OA_OK);
    assert(oa_arena_reset(arena) == OA_OK);
    assert(oa_arena_capacity(arena) == 256);
    assert(oa_arena_bytes_used(arena) == 0);
    assert(oa_arena_bytes_remaining(arena) == 256);
    assert(t.alloc_calls == 2);
    assert(t.free_calls == 0);

    oa_arena_destroy(arena);
    assert(t.free_calls == 2);
    assert(t.live_blocks == 0);
    tracking_check_clean(&t);
}

static size_t expected_padding(unsigned char *base, size_t offset,
                               size_t alignment)
{
    uintptr_t address = (uintptr_t)(base + offset);
    uintptr_t remainder = address & (uintptr_t)(alignment - 1);
    return (size_t)((alignment - remainder) & (alignment - 1));
}

static void test_arena_alignment_owned(void)
{
    void *sentinel = (void *)&sentinel;
    (void)sentinel;

    for (size_t a = 0; a < VALID_ALIGNMENT_COUNT; a++) {
        size_t alignment = valid_alignments[a];
        struct oa_arena *arena = NULL;
        assert(oa_arena_create(4096, NULL, &arena) == OA_OK);

        void *first = NULL;
        assert(oa_arena_alloc(arena, 1, 1, &first) == OA_OK);
        unsigned char *base = (unsigned char *)first;
        assert(((uintptr_t)base % 256) == 0);
        base[0] = 0x5A;

        void *second = NULL;
        assert(oa_arena_alloc(arena, 13, alignment, &second) == OA_OK);
        size_t padding = expected_padding(base, 1, alignment);
        assert(second == (void *)(base + 1 + padding));
        assert(((uintptr_t)second % alignment) == 0);
        assert(oa_arena_bytes_used(arena) == 1 + padding + 13);
        assert(oa_arena_bytes_remaining(arena) == 4096 - (1 + padding + 13));

        void *third = NULL;
        assert(oa_arena_alloc(arena, 5, 1, &third) == OA_OK);
        assert(third == (void *)(base + 1 + padding + 13));
        assert(oa_arena_bytes_used(arena) == 1 + padding + 13 + 5);

        assert(oa_arena_reset(arena) == OA_OK);
        assert(oa_arena_bytes_used(arena) == 0);
        assert(oa_arena_bytes_remaining(arena) == 4096);

        void *again = NULL;
        assert(oa_arena_alloc(arena, 7, 1, &again) == OA_OK);
        assert(again == first);
        /* Reset does not zero previously written memory. */
        assert(((unsigned char *)first)[0] != 0);
        oa_arena_destroy(arena);
    }
}

static void test_arena_alignment_fixed(void)
{
    _Alignas(256) unsigned char storage[2048 + 256];
    void *sentinel = (void *)&sentinel;
    (void)sentinel;

    static const size_t skews[] = { 0, 1, 2, 3, 5, 7, 8, 15, 16, 17 };
    for (size_t s = 0; s < sizeof(skews) / sizeof(skews[0]); s++) {
        unsigned char *buffer = storage + skews[s];
        for (size_t a = 0; a < VALID_ALIGNMENT_COUNT; a++) {
            size_t alignment = valid_alignments[a];
            struct oa_arena *arena = NULL;
            assert(oa_arena_create_fixed(buffer, 1500, NULL, &arena) == OA_OK);

            void *first = NULL;
            assert(oa_arena_alloc(arena, 1, 1, &first) == OA_OK);
            unsigned char *base = (unsigned char *)first;
            assert(base == buffer);
            base[0] = 0xAB;

            void *second = NULL;
            assert(oa_arena_alloc(arena, 11, alignment, &second) == OA_OK);
            size_t padding = expected_padding(base, 1, alignment);
            assert(second == (void *)(base + 1 + padding));
            assert(((uintptr_t)second % alignment) == 0);
            assert(oa_arena_bytes_used(arena) == 1 + padding + 11);
            assert(oa_arena_bytes_remaining(arena) ==
                   1500 - (1 + padding + 11));
            assert(base[0] == 0xAB);

            oa_arena_destroy(arena);
        }
    }
}

static void test_arena_exact_fit_one_byte_short_padding_exhaustion(void)
{
    _Alignas(256) unsigned char storage[1024 + 256];

    for (size_t a = 0; a < VALID_ALIGNMENT_COUNT; a++) {
        size_t alignment = valid_alignments[a];
        unsigned char *base = storage;
        size_t padding = expected_padding(base + 1, 0, alignment);

        /* Exact fit: 1 byte at offset 0, then padding + 5 bytes. */
        {
            struct oa_arena *arena = NULL;
            size_t capacity = 1 + padding + 5;
            assert(oa_arena_create_fixed(base, capacity, NULL, &arena) ==
                   OA_OK);
            void *first = NULL;
            assert(oa_arena_alloc(arena, 1, 1, &first) == OA_OK);
            assert(first == (void *)base);

            void *second = NULL;
            assert(oa_arena_alloc(arena, 5, alignment, &second) == OA_OK);
            assert(second == (void *)(base + 1 + padding));
            assert(((uintptr_t)second % alignment) == 0);
            assert(oa_arena_bytes_used(arena) == capacity);
            assert(oa_arena_bytes_remaining(arena) == 0);

            void *sentinel = (void *)&sentinel;
            assert(oa_arena_alloc(arena, 1, 1, &sentinel) == OA_EXHAUSTED);
            assert(sentinel == (void *)&sentinel);
            assert(oa_arena_bytes_used(arena) == capacity);
            oa_arena_destroy(arena);
        }

        /* One byte short: size 5 cannot fit, size 4 fits exactly. */
        {
            struct oa_arena *arena = NULL;
            size_t capacity = 1 + padding + 4;
            assert(oa_arena_create_fixed(base, capacity, NULL, &arena) ==
                   OA_OK);
            void *first = NULL;
            assert(oa_arena_alloc(arena, 1, 1, &first) == OA_OK);

            void *sentinel = (void *)&sentinel;
            assert(oa_arena_alloc(arena, 5, alignment, &sentinel) ==
                   OA_EXHAUSTED);
            assert(sentinel == (void *)&sentinel);
            assert(oa_arena_bytes_used(arena) == 1);

            void *four = NULL;
            assert(oa_arena_alloc(arena, 4, alignment, &four) == OA_OK);
            assert(((uintptr_t)four % alignment) == 0);
            assert(oa_arena_bytes_used(arena) == capacity);
            oa_arena_destroy(arena);
        }

        /* Padding exhaustion: room for the size but not the padding. */
        if (padding > 0) {
            struct oa_arena *arena = NULL;
            size_t capacity = 1 + padding - 1;
            assert(oa_arena_create_fixed(base, capacity, NULL, &arena) ==
                   OA_OK);
            void *first = NULL;
            assert(oa_arena_alloc(arena, 1, 1, &first) == OA_OK);
            assert(oa_arena_bytes_used(arena) == 1);

            void *sentinel = (void *)&sentinel;
            assert(oa_arena_alloc(arena, 1, alignment, &sentinel) ==
                   OA_EXHAUSTED);
            assert(sentinel == (void *)&sentinel);
            assert(oa_arena_bytes_used(arena) == 1);
            oa_arena_destroy(arena);
        }
    }
}

static void test_arena_invalid_inputs(void)
{
    unsigned char buffer[64];
    struct oa_arena *arena = NULL;
    assert(oa_arena_create_fixed(buffer, sizeof(buffer), NULL, &arena) ==
           OA_OK);

    void *sentinel = (void *)&sentinel;
    (void)sentinel;

    for (size_t i = 0; i < INVALID_ALIGNMENT_COUNT; i++) {
        void *out = (void *)&sentinel;
        assert(oa_arena_alloc(arena, 1, invalid_alignments[i], &out) ==
               OA_ALIGNMENT_INVALID);
        assert(out == (void *)&sentinel);
    }

    size_t largest_power = (size_t)1 << (sizeof(size_t) * CHAR_BIT - 1);
    void *out = (void *)&sentinel;
    assert(oa_arena_alloc(arena, 1, largest_power, &out) ==
           OA_ALIGNMENT_INVALID);
    assert(out == (void *)&sentinel);

    assert(oa_arena_alloc(arena, 0, 8, &sentinel) == OA_INVALID_ARGUMENT);
    assert(sentinel == (void *)&sentinel);
    assert(oa_arena_alloc(arena, 1, 8, NULL) == OA_INVALID_ARGUMENT);
    assert(oa_arena_bytes_used(arena) == 0);

    oa_arena_destroy(arena);

    /* A fixed range whose end wraps past the top is rejected. */
    struct oa_arena *wrap = MARKER_ARENA;
    assert(oa_arena_create_fixed(buffer, SIZE_MAX, NULL, &wrap) ==
           OA_INVALID_ARGUMENT);
    assert(wrap == MARKER_ARENA);
}

static void test_arena_size_max_boundaries(void)
{
    void *sentinel = (void *)&sentinel;
    (void)sentinel;

    /* Owned creation with unusable capacities never reaches the allocator. */
    struct tracking_allocator t;
    tracking_init(&t);
    struct oa_options options;
    options.allocator.alloc = tracking_alloc;
    options.allocator.free = tracking_free;
    options.allocator.context = &t;

    struct oa_arena *arena = MARKER_ARENA;
    assert(oa_arena_create(SIZE_MAX, &options, &arena) == OA_OUT_OF_MEMORY);
    assert(arena == MARKER_ARENA);
    assert(t.alloc_calls == 0);
    arena = MARKER_ARENA;
    assert(oa_arena_create(SIZE_MAX - 254, &options, &arena) ==
           OA_OUT_OF_MEMORY);
    assert(arena == MARKER_ARENA);
    assert(t.alloc_calls == 0);

    /* Tiny fixed arena: near-SIZE_MAX requests must fail without overflow. */
    unsigned char buffer[64];
    arena = NULL;
    assert(oa_arena_create_fixed(buffer, sizeof(buffer), NULL, &arena) ==
           OA_OK);

    static const size_t huge_sizes[] = { SIZE_MAX,      SIZE_MAX - 1,
                                         SIZE_MAX / 2,  SIZE_MAX / 2 + 1,
                                         SIZE_MAX - 63, SIZE_MAX - 100 };
    for (size_t i = 0; i < sizeof(huge_sizes) / sizeof(huge_sizes[0]); i++) {
        void *out = (void *)&sentinel;
        assert(oa_arena_alloc(arena, huge_sizes[i], 1, &out) == OA_EXHAUSTED);
        assert(out == (void *)&sentinel);
        assert(oa_arena_bytes_used(arena) == 0);
        assert(oa_arena_bytes_remaining(arena) == 64);

        void *out2 = (void *)&sentinel;
        assert(oa_arena_alloc(arena, huge_sizes[i], 256, &out2) ==
               OA_EXHAUSTED);
        assert(out2 == (void *)&sentinel);
        assert(oa_arena_bytes_used(arena) == 0);
    }

    /* Exact boundary: capacity 64, offset 1 after the first allocation. */
    void *first = NULL;
    assert(oa_arena_alloc(arena, 1, 1, &first) == OA_OK);
    void *rest = NULL;
    assert(oa_arena_alloc(arena, 63, 1, &rest) == OA_OK);
    assert(rest == (void *)(((unsigned char *)first) + 1));
    assert(oa_arena_bytes_used(arena) == 64);
    assert(oa_arena_bytes_remaining(arena) == 0);

    void *out3 = (void *)&sentinel;
    assert(oa_arena_alloc(arena, 1, 1, &out3) == OA_EXHAUSTED);
    assert(out3 == (void *)&sentinel);
    assert(oa_arena_bytes_used(arena) == 64);

    assert(oa_arena_reset(arena) == OA_OK);
    void *out4 = (void *)&sentinel;
    assert(oa_arena_alloc(arena, SIZE_MAX, 8, &out4) == OA_EXHAUSTED);
    assert(out4 == (void *)&sentinel);
    assert(oa_arena_bytes_used(arena) == 0);

    oa_arena_destroy(arena);
}

static void test_arena_checkpoints(void)
{
    _Alignas(64) unsigned char storage[512];
    struct oa_arena *arena = NULL;
    assert(oa_arena_create_fixed(storage, sizeof(storage), NULL, &arena) ==
           OA_OK);

    struct oa_arena_checkpoint cp0;
    assert(oa_arena_checkpoint_save(arena, &cp0) == OA_OK);
    assert(cp0.offset == 0);
    assert(cp0.owner == arena);

    void *first = NULL;
    assert(oa_arena_alloc(arena, 16, 8, &first) == OA_OK);
    ((unsigned char *)first)[0] = 0x5A;
    assert(oa_arena_bytes_used(arena) == 16);

    struct oa_arena_checkpoint cp1;
    assert(oa_arena_checkpoint_save(arena, &cp1) == OA_OK);
    assert(cp1.offset == 16);

    void *second = NULL;
    assert(oa_arena_alloc(arena, 32, 16, &second) == OA_OK);
    assert(oa_arena_bytes_used(arena) == 48);

    struct oa_arena_checkpoint cp2;
    assert(oa_arena_checkpoint_save(arena, &cp2) == OA_OK);
    assert(cp2.offset == 48);

    void *third = NULL;
    assert(oa_arena_alloc(arena, 8, 1, &third) == OA_OK);
    assert(oa_arena_bytes_used(arena) == 56);

    /* Successful rollback discards only later allocations. */
    assert(oa_arena_rollback(arena, cp1) == OA_OK);
    assert(oa_arena_bytes_used(arena) == 16);
    assert(oa_arena_bytes_remaining(arena) == 496);
    assert(((unsigned char *)first)[0] == 0x5A);

    /* Repeated rollback to the same checkpoint succeeds. */
    assert(oa_arena_rollback(arena, cp1) == OA_OK);
    assert(oa_arena_bytes_used(arena) == 16);
    assert(oa_arena_rollback(arena, cp0) == OA_OK);
    assert(oa_arena_bytes_used(arena) == 0);

    /* Allocation from offset 0 gives the first address again. */
    void *again = NULL;
    assert(oa_arena_alloc(arena, 4, 1, &again) == OA_OK);
    assert(again == first);
    assert(oa_arena_bytes_used(arena) == 4);

    /* Future checkpoints are rejected and leave the arena unchanged. */
    assert(oa_arena_rollback(arena, cp1) == OA_INVALID_ARGUMENT);
    assert(oa_arena_bytes_used(arena) == 4);
    assert(oa_arena_rollback(arena, cp2) == OA_INVALID_ARGUMENT);
    assert(oa_arena_bytes_used(arena) == 4);

    /* Wrong-arena checkpoints are rejected. */
    struct oa_arena *other = NULL;
    assert(oa_arena_create_fixed(storage, 64, NULL, &other) == OA_OK);
    struct oa_arena_checkpoint other_cp;
    assert(oa_arena_checkpoint_save(other, &other_cp) == OA_OK);
    assert(oa_arena_rollback(arena, other_cp) == OA_INVALID_ARGUMENT);
    assert(oa_arena_bytes_used(arena) == 4);
    assert(oa_arena_rollback(other, cp0) == OA_INVALID_ARGUMENT);
    assert(oa_arena_bytes_used(other) == 0);

    /* NULL arguments. */
    assert(oa_arena_checkpoint_save(arena, NULL) == OA_INVALID_ARGUMENT);
    struct oa_arena_checkpoint bad = { 0, NULL };
    assert(oa_arena_rollback(arena, bad) == OA_INVALID_ARGUMENT);
    assert(oa_arena_bytes_used(arena) == 4);

    /* A checkpoint taken before reset becomes a future offset. */
    struct oa_arena_checkpoint before_reset;
    assert(oa_arena_checkpoint_save(arena, &before_reset) == OA_OK);
    assert(before_reset.offset == 4);
    assert(oa_arena_reset(arena) == OA_OK);
    assert(oa_arena_bytes_used(arena) == 0);
    assert(oa_arena_rollback(arena, before_reset) == OA_INVALID_ARGUMENT);
    assert(oa_arena_bytes_used(arena) == 0);

    oa_arena_destroy(arena);
    oa_arena_destroy(other);
}

/* ------------------------------------------------------------------ */
/* Pool unit tests                                                     */
/* ------------------------------------------------------------------ */

static void test_pool_null_arguments(void)
{
    struct oa_pool *pool = MARKER_POOL;
    void *out = MARKER_VOID;

    assert(oa_pool_create(0, 4, 1, NULL, &pool) == OA_INVALID_ARGUMENT);
    assert(oa_pool_create(16, 0, 1, NULL, &pool) == OA_INVALID_ARGUMENT);
    assert(oa_pool_create(16, 4, 1, NULL, NULL) == OA_INVALID_ARGUMENT);
    assert(oa_pool_create(16, 4, 0, NULL, &pool) == OA_ALIGNMENT_INVALID);
    assert(oa_pool_create(16, 4, 3, NULL, &pool) == OA_ALIGNMENT_INVALID);
    assert(oa_pool_create(16, 4, 512, NULL, &pool) == OA_ALIGNMENT_INVALID);
    assert(oa_pool_create(16, 4, SIZE_MAX, NULL, &pool) ==
           OA_ALIGNMENT_INVALID);
    assert(pool == MARKER_POOL);

    assert(oa_pool_alloc(NULL, &out) == OA_INVALID_ARGUMENT);
    struct oa_pool *real = NULL;
    assert(oa_pool_create(16, 2, 8, NULL, &real) == OA_OK);
    assert(oa_pool_alloc(real, NULL) == OA_INVALID_ARGUMENT);
    assert(oa_pool_free(NULL, out) == OA_INVALID_ARGUMENT);
    assert(oa_pool_free(real, NULL) == OA_INVALID_FREE);
    assert(oa_pool_reset(NULL) == OA_INVALID_ARGUMENT);

    assert(oa_pool_block_size(NULL) == 0);
    assert(oa_pool_capacity(NULL) == 0);
    assert(oa_pool_in_use(NULL) == 0);
    assert(oa_pool_available(NULL) == 0);
    oa_pool_destroy(NULL);
    oa_pool_destroy(real);
}

static void test_pool_create_arithmetic_overflow(void)
{
    struct tracking_allocator t;
    tracking_init(&t);
    struct oa_options options;
    options.allocator.alloc = tracking_alloc;
    options.allocator.free = tracking_free;
    options.allocator.context = &t;

    void *sentinel = (void *)&sentinel;
    (void)sentinel;
    struct oa_pool *pool = MARKER_POOL;

    static const struct {
        size_t block_size;
        size_t block_count;
        size_t alignment;
    } cases[] = {
        { SIZE_MAX, 2, 1 },
        { SIZE_MAX, 1, 256 },
        { SIZE_MAX - 100, 2, 256 },
        { 1, SIZE_MAX, 1 },
        { 1, SIZE_MAX - 1, 1 },
        { 8, SIZE_MAX / 8 + 1, 1 },
        { 512, SIZE_MAX / 512 + 1, 256 },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        pool = MARKER_POOL;
        assert(oa_pool_create(cases[i].block_size, cases[i].block_count,
                              cases[i].alignment, &options,
                              &pool) == OA_OUT_OF_MEMORY);
        assert(pool == MARKER_POOL);
        /* The overflow check happens before any allocation. */
        assert(t.alloc_calls == 0);
        assert(t.free_calls == 0);
        assert(t.live_blocks == 0);
        tracking_check_clean(&t);
    }
}

static void test_pool_create_allocation_failure_sweep(void)
{
    for (size_t fail_at = 0; fail_at < 16; fail_at++) {
        struct tracking_allocator t;
        tracking_init(&t);
        tracking_arm(&t, fail_at);

        struct oa_options options;
        options.allocator.alloc = tracking_alloc;
        options.allocator.free = tracking_free;
        options.allocator.context = &t;

        struct oa_pool *pool = MARKER_POOL;
        enum oa_status status = oa_pool_create(13, 4, 256, &options, &pool);
        if (status == OA_OK) {
            assert(fail_at == 4);
            assert(pool != MARKER_POOL);
            assert(t.alloc_calls == 4);
            assert(t.free_calls == 0);
            assert(t.live_blocks == 4);
            oa_pool_destroy(pool);
            assert(t.free_calls == 4);
            assert(t.live_blocks == 0);
            tracking_check_clean(&t);
            break;
        }

        assert(status == OA_OUT_OF_MEMORY);
        assert(pool == MARKER_POOL);
        assert(t.alloc_calls == fail_at + 1);
        assert(t.free_calls == fail_at);
        assert(t.live_blocks == 0);
        tracking_check_clean(&t);
    }
}

static void test_pool_null_allocator_everywhere(void)
{
    always_null_calls = 0;
    always_null_free_calls = 0;
    always_null_nonnull_free_seen = 0;

    struct oa_options options;
    options.allocator.alloc = always_null_alloc;
    options.allocator.free = always_null_free;
    options.allocator.context = NULL;

    struct oa_pool *pool = MARKER_POOL;
    assert(oa_pool_create(16, 4, 8, &options, &pool) == OA_OUT_OF_MEMORY);
    assert(pool == MARKER_POOL);
    assert(always_null_calls == 1);
    assert(always_null_free_calls == 0);
    assert(always_null_nonnull_free_seen == 0);
}

static void test_pool_operations_never_allocate(void)
{
    struct tracking_allocator t;
    tracking_init(&t);

    struct oa_options options;
    options.allocator.alloc = tracking_alloc;
    options.allocator.free = tracking_free;
    options.allocator.context = &t;

    struct oa_pool *pool = NULL;
    assert(oa_pool_create(24, 4, 16, &options, &pool) == OA_OK);
    assert(t.alloc_calls == 4);

    tracking_arm(&t, 0);

    void *blocks[4];
    for (size_t i = 0; i < 4; i++) {
        assert(oa_pool_alloc(pool, &blocks[i]) == OA_OK);
    }
    void *extra = MARKER_VOID;
    assert(oa_pool_alloc(pool, &extra) == OA_EXHAUSTED);
    assert(extra == MARKER_VOID);
    assert(oa_pool_free(pool, blocks[3]) == OA_OK);
    assert(oa_pool_free(pool, blocks[3]) == OA_INVALID_FREE);
    assert(oa_pool_free(pool, NULL) == OA_INVALID_FREE);
    assert(oa_pool_free(NULL, blocks[0]) == OA_INVALID_ARGUMENT);
    assert(oa_pool_reset(pool) == OA_OK);
    assert(oa_pool_block_size(pool) == 24);
    assert(oa_pool_capacity(pool) == 4);
    assert(oa_pool_in_use(pool) == 0);
    assert(oa_pool_available(pool) == 4);
    assert(t.alloc_calls == 4);
    assert(t.free_calls == 0);

    oa_pool_destroy(pool);
    assert(t.free_calls == 4);
    assert(t.live_blocks == 0);
    tracking_check_clean(&t);
}

static void test_pool_alignment_and_stride(void)
{
    static const struct {
        size_t block_size;
        size_t alignment;
    } cases[] = {
        { 1, 1 },    { 1, 2 },     { 1, 256 },   { 13, 1 },
        { 13, 16 },  { 13, 32 },   { 7, 8 },     { 64, 64 },
        { 64, 128 }, { 128, 256 }, { 256, 256 },
    };

    void *sentinel = (void *)&sentinel;
    (void)sentinel;

    for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
        size_t block_size = cases[c].block_size;
        size_t alignment = cases[c].alignment;
        size_t stride = (block_size + alignment - 1) & ~(alignment - 1);

        struct oa_pool *pool = NULL;
        assert(oa_pool_create(block_size, 3, alignment, NULL, &pool) == OA_OK);
        assert(oa_pool_block_size(pool) == block_size);
        assert(oa_pool_capacity(pool) == 3);
        assert(oa_pool_in_use(pool) == 0);
        assert(oa_pool_available(pool) == 3);

        void *blocks[3];
        for (size_t i = 0; i < 3; i++) {
            assert(oa_pool_alloc(pool, &blocks[i]) == OA_OK);
            assert(blocks[i] != NULL);
            assert(((uintptr_t)blocks[i] % alignment) == 0);
            assert(oa_pool_in_use(pool) == i + 1);
            assert(oa_pool_available(pool) == 3 - (i + 1));
            for (size_t j = 0; j < i; j++) {
                uintptr_t a = (uintptr_t)blocks[j];
                uintptr_t b = (uintptr_t)blocks[i];
                assert(a + block_size <= b || b + block_size <= a);
            }
        }

        /* Sort addresses to verify the exact stride between neighbors. */
        for (size_t i = 1; i < 3; i++) {
            void *value = blocks[i];
            size_t j = i;
            while (j > 0 && (uintptr_t)blocks[j - 1] > (uintptr_t)value) {
                blocks[j] = blocks[j - 1];
                j--;
            }
            blocks[j] = value;
        }
        for (size_t i = 1; i < 3; i++) {
            assert((uintptr_t)blocks[i] - (uintptr_t)blocks[i - 1] == stride);
        }

        void *extra = (void *)&sentinel;
        assert(oa_pool_alloc(pool, &extra) == OA_EXHAUSTED);
        assert(extra == (void *)&sentinel);
        assert(oa_pool_in_use(pool) == 3);

        for (size_t i = 0; i < 3; i++) {
            assert(oa_pool_free(pool, blocks[i]) == OA_OK);
            assert(oa_pool_available(pool) == i + 1);
        }
        for (size_t i = 0; i < 3; i++) {
            assert(oa_pool_free(pool, blocks[i]) == OA_INVALID_FREE);
        }
        assert(oa_pool_in_use(pool) == 0);

        assert(oa_pool_reset(pool) == OA_OK);
        void *again = NULL;
        assert(oa_pool_alloc(pool, &again) == OA_OK);
        assert(((uintptr_t)again % alignment) == 0);
        oa_pool_destroy(pool);
    }
}

static void test_pool_every_alignment_returns_aligned_blocks(void)
{
    for (size_t a = 0; a < VALID_ALIGNMENT_COUNT; a++) {
        size_t alignment = valid_alignments[a];
        struct oa_pool *pool = NULL;
        assert(oa_pool_create(13, 5, alignment, NULL, &pool) == OA_OK);

        void *blocks[5];
        for (size_t i = 0; i < 5; i++) {
            assert(oa_pool_alloc(pool, &blocks[i]) == OA_OK);
            assert(((uintptr_t)blocks[i] % alignment) == 0);
            for (size_t j = 0; j < i; j++) {
                uintptr_t x = (uintptr_t)blocks[j];
                uintptr_t y = (uintptr_t)blocks[i];
                assert(x + 13 <= y || y + 13 <= x);
            }
        }
        void *sentinel = (void *)&sentinel;
        assert(oa_pool_alloc(pool, &sentinel) == OA_EXHAUSTED);
        assert(sentinel == (void *)&sentinel);
        for (size_t i = 0; i < 5; i++) {
            assert(oa_pool_free(pool, blocks[i]) == OA_OK);
        }
        assert(oa_pool_in_use(pool) == 0);
        assert(oa_pool_available(pool) == 5);
        oa_pool_destroy(pool);
    }
}

static void test_pool_free_reuse_and_invalid_frees(void)
{
    struct oa_pool *pool = NULL;
    assert(oa_pool_create(24, 4, 16, NULL, &pool) == OA_OK);

    void *blocks[4];
    for (size_t i = 0; i < 4; i++) {
        assert(oa_pool_alloc(pool, &blocks[i]) == OA_OK);
    }
    assert(oa_pool_in_use(pool) == 4);
    assert(oa_pool_available(pool) == 0);

    void *sentinel = (void *)&sentinel;
    (void)sentinel;

    /* Exhaustion leaves *out_ptr untouched. */
    void *extra = (void *)&sentinel;
    assert(oa_pool_alloc(pool, &extra) == OA_EXHAUSTED);
    assert(extra == (void *)&sentinel);
    assert(oa_pool_in_use(pool) == 4);

    /* Free then reuse: the freed block is handed out again. */
    assert(oa_pool_free(pool, blocks[2]) == OA_OK);
    assert(oa_pool_in_use(pool) == 3);
    assert(oa_pool_available(pool) == 1);
    assert(oa_pool_free(pool, blocks[2]) == OA_INVALID_FREE);
    assert(oa_pool_in_use(pool) == 3);

    void *reused = NULL;
    assert(oa_pool_alloc(pool, &reused) == OA_OK);
    assert(reused == blocks[2]);
    assert(oa_pool_in_use(pool) == 4);

    /* Invalid free arguments. */
    int foreign = 0;
    void *stack_ptr = &foreign;
    assert(oa_pool_free(pool, stack_ptr) == OA_INVALID_FREE);
    assert(oa_pool_in_use(pool) == 4);

    unsigned char *first = (unsigned char *)blocks[0];
    assert(oa_pool_free(pool, first + 1) == OA_INVALID_FREE);
    assert(oa_pool_free(pool, first + 16) == OA_INVALID_FREE);
    assert(oa_pool_free(pool, first + 24) == OA_INVALID_FREE);
    assert(oa_pool_free(pool, first + 31) == OA_INVALID_FREE);
    assert(oa_pool_in_use(pool) == 4);

    /* Foreign pool block. */
    struct oa_pool *other = NULL;
    assert(oa_pool_create(24, 4, 16, NULL, &other) == OA_OK);
    void *foreign_block = NULL;
    assert(oa_pool_alloc(other, &foreign_block) == OA_OK);
    assert(oa_pool_free(pool, foreign_block) == OA_INVALID_FREE);
    assert(oa_pool_in_use(pool) == 4);
    assert(oa_pool_in_use(other) == 1);
    assert(oa_pool_free(other, foreign_block) == OA_OK);
    oa_pool_destroy(other);

    /* A pointer one stride past the last block is out of range. */
    /* Block stride is 32 here, so these point at the slot after the last
     * block and at an interior byte of the first block. */
    void *max_block = blocks[0];
    void *min_block = blocks[0];
    for (size_t i = 1; i < 4; i++) {
        if ((uintptr_t)blocks[i] > (uintptr_t)max_block) {
            max_block = blocks[i];
        }
        if ((uintptr_t)blocks[i] < (uintptr_t)min_block) {
            min_block = blocks[i];
        }
    }
    assert(oa_pool_free(pool, (unsigned char *)max_block + 32) ==
           OA_INVALID_FREE);
    assert(oa_pool_free(pool, (unsigned char *)min_block + 16) ==
           OA_INVALID_FREE);
    assert(oa_pool_in_use(pool) == 4);

    /* Double free must not corrupt the free-list accounting. */
    assert(oa_pool_free(pool, blocks[0]) == OA_OK);
    assert(oa_pool_free(pool, blocks[0]) == OA_INVALID_FREE);
    void *re = NULL;
    assert(oa_pool_alloc(pool, &re) == OA_OK);
    assert(re == blocks[0]);
    assert(oa_pool_free(pool, re) == OA_OK);
    assert(oa_pool_free(pool, blocks[1]) == OA_OK);
    assert(oa_pool_free(pool, blocks[2]) == OA_OK);
    assert(oa_pool_free(pool, blocks[3]) == OA_OK);
    assert(oa_pool_free(pool, blocks[0]) == OA_INVALID_FREE);
    assert(oa_pool_free(pool, blocks[1]) == OA_INVALID_FREE);
    assert(oa_pool_free(pool, blocks[2]) == OA_INVALID_FREE);
    assert(oa_pool_free(pool, blocks[3]) == OA_INVALID_FREE);

    void *reblocks[4];
    for (size_t i = 0; i < 4; i++) {
        assert(oa_pool_alloc(pool, &reblocks[i]) == OA_OK);
    }
    void *extra2 = (void *)&sentinel;
    assert(oa_pool_alloc(pool, &extra2) == OA_EXHAUSTED);
    assert(extra2 == (void *)&sentinel);

    for (size_t i = 0; i < 4; i++) {
        assert(oa_pool_free(pool, reblocks[i]) == OA_OK);
    }
    oa_pool_destroy(pool);
}

static void test_pool_reset_does_not_zero(void)
{
    struct oa_pool *pool = NULL;
    assert(oa_pool_create(32, 4, 8, NULL, &pool) == OA_OK);

    void *blocks[4];
    for (size_t i = 0; i < 4; i++) {
        assert(oa_pool_alloc(pool, &blocks[i]) == OA_OK);
        memset(blocks[i], 0xA5, 32);
    }
    assert(oa_pool_reset(pool) == OA_OK);
    assert(oa_pool_in_use(pool) == 0);
    assert(oa_pool_available(pool) == 4);

    for (size_t i = 0; i < 4; i++) {
        assert(oa_pool_alloc(pool, &blocks[i]) == OA_OK);
    }
    for (size_t i = 0; i < 4; i++) {
        const unsigned char *bytes = (const unsigned char *)blocks[i];
        assert(bytes[0] == 0xA5);
        assert(bytes[15] == 0xA5);
        assert(bytes[31] == 0xA5);
    }

    /* After reset, previously allocated pointers are invalid to free. */
    void *old[4];
    for (size_t i = 0; i < 4; i++) {
        old[i] = blocks[i];
    }
    assert(oa_pool_reset(pool) == OA_OK);
    for (size_t i = 0; i < 4; i++) {
        assert(oa_pool_free(pool, old[i]) == OA_INVALID_FREE);
    }
    assert(oa_pool_in_use(pool) == 0);

    oa_pool_destroy(pool);
}

static void test_pool_options_copied(void)
{
    struct tracking_allocator t;
    tracking_init(&t);

    struct oa_options options;
    options.allocator.alloc = tracking_alloc;
    options.allocator.free = tracking_free;
    options.allocator.context = &t;

    struct oa_pool *pool = NULL;
    assert(oa_pool_create(13, 4, 256, &options, &pool) == OA_OK);
    assert(t.alloc_calls == 4);
    assert(t.live_blocks == 4);

    options.allocator.alloc = NULL;
    options.allocator.free = NULL;
    options.allocator.context = NULL;

    void *block = NULL;
    assert(oa_pool_alloc(pool, &block) == OA_OK);
    assert(((uintptr_t)block % 256) == 0);
    assert(oa_pool_free(pool, block) == OA_OK);
    assert(t.alloc_calls == 4);
    assert(t.free_calls == 0);

    oa_pool_destroy(pool);
    assert(t.free_calls == 4);
    assert(t.live_blocks == 0);
    tracking_check_clean(&t);
}

/* ------------------------------------------------------------------ */
/* Randomized reference model                                          */
/* ------------------------------------------------------------------ */

struct model_span {
    size_t start;
    size_t end;
};

struct model_state {
    struct oa_arena *arena;
    unsigned char *base;
    size_t capacity;
    size_t offset;
    int is_fixed;
    struct model_span live[MODEL_MAX_LIVE];
    size_t live_count;
    struct oa_arena_checkpoint checkpoints[MODEL_CHECKPOINT_COUNT];
    size_t checkpoint_count;
    struct oa_pool *pool;
    void *pool_live[POOL_MODEL_MAX];
    size_t pool_live_count;
    void *last_freed;
    struct oa_arena *foreign_arena;
    unsigned char *foreign_buffer;
    void *foreign;
    size_t pool_alignment;
    uint32_t rng;
};

static int alignment_supported(size_t alignment)
{
    return alignment != 0 && alignment <= 256 &&
           (alignment & (alignment - 1)) == 0;
}

static void model_check_arena(const struct model_state *m)
{
    REQUIRE(m->arena != NULL);
    REQUIRE(oa_arena_capacity(m->arena) == m->capacity);
    REQUIRE(oa_arena_bytes_used(m->arena) == m->offset);
    REQUIRE(oa_arena_bytes_remaining(m->arena) == m->capacity - m->offset);
}

static void model_check_pool(const struct model_state *m)
{
    if (m->pool == NULL) {
        REQUIRE(oa_pool_block_size(NULL) == 0);
        REQUIRE(oa_pool_capacity(NULL) == 0);
        REQUIRE(oa_pool_in_use(NULL) == 0);
        REQUIRE(oa_pool_available(NULL) == 0);
        return;
    }
    REQUIRE(oa_pool_in_use(m->pool) == m->pool_live_count);
    REQUIRE(oa_pool_available(m->pool) ==
            oa_pool_capacity(m->pool) - m->pool_live_count);
}

static void model_arena_create_fixed(struct model_state *m,
                                     unsigned char *buffer, size_t capacity)
{
    m->base = buffer;
    m->capacity = capacity;
    m->offset = 0;
    m->is_fixed = 1;
    m->live_count = 0;
    m->checkpoint_count = 0;
    REQUIRE(oa_arena_create_fixed(buffer, capacity, NULL, &m->arena) == OA_OK);
    model_check_arena(m);
}

static void model_arena_create_owned(struct model_state *m, size_t capacity)
{
    m->base = NULL;
    m->capacity = capacity;
    m->offset = 0;
    m->is_fixed = 0;
    m->live_count = 0;
    m->checkpoint_count = 0;
    REQUIRE(oa_arena_create(capacity, NULL, &m->arena) == OA_OK);
    model_check_arena(m);
}

static void model_arena_destroy(struct model_state *m)
{
    oa_arena_destroy(m->arena);
    m->arena = NULL;
    m->base = NULL;
    m->live_count = 0;
    m->checkpoint_count = 0;
}

static void model_arena_alloc(struct model_state *m, size_t size,
                              size_t alignment)
{
    unsigned char sentinel = 0;
    void *out = &sentinel;

    if (m->arena == NULL) {
        REQUIRE(oa_arena_alloc(NULL, size, alignment, &out) ==
                OA_INVALID_ARGUMENT);
        REQUIRE(out == &sentinel);
        return;
    }

    enum oa_status expected;
    size_t padding = 0;
    if (size == 0) {
        expected = OA_INVALID_ARGUMENT;
    } else if (!alignment_supported(alignment)) {
        expected = OA_ALIGNMENT_INVALID;
    } else {
        if (m->is_fixed) {
            padding = expected_padding(m->base, m->offset, alignment);
        } else {
            /* Owned buffers are aligned to 256, so offset math applies. */
            padding =
                (alignment - (m->offset & (alignment - 1))) & (alignment - 1);
        }
        size_t remaining = m->capacity - m->offset;
        if (padding > remaining || size > remaining - padding) {
            expected = OA_EXHAUSTED;
        } else {
            expected = OA_OK;
        }
    }

    enum oa_status status = oa_arena_alloc(m->arena, size, alignment, &out);
    REQUIRE(status == expected);

    if (status == OA_OK) {
        REQUIRE(out != &sentinel);
        REQUIRE(out != NULL);
        REQUIRE(((uintptr_t)out % alignment) == 0);
        if (m->is_fixed) {
            REQUIRE(out == (void *)(m->base + m->offset + padding));
        } else {
            if (m->base == NULL) {
                m->base = (unsigned char *)out - (m->offset + padding);
            }
            REQUIRE(out == (void *)(m->base + m->offset + padding));
        }

        size_t start = m->offset + padding;
        size_t end = start + size;
        for (size_t i = 0; i < m->live_count; i++) {
            REQUIRE(end <= m->live[i].start || start >= m->live[i].end);
        }
        REQUIRE(m->live_count < MODEL_MAX_LIVE);
        m->live[m->live_count].start = start;
        m->live[m->live_count].end = end;
        m->live_count++;
        m->offset = end;
    } else {
        REQUIRE(out == &sentinel);
    }

    model_check_arena(m);
}

static void model_arena_checkpoint_save(struct model_state *m)
{
    size_t slot;
    struct oa_arena_checkpoint cp;
    if (m->arena == NULL) {
        REQUIRE(oa_arena_checkpoint_save(NULL, &cp) == OA_INVALID_ARGUMENT);
        return;
    }
    REQUIRE(oa_arena_checkpoint_save(m->arena, &cp) == OA_OK);
    REQUIRE(cp.offset == m->offset);
    REQUIRE(cp.owner == m->arena);

    if (m->checkpoint_count < MODEL_CHECKPOINT_COUNT) {
        slot = m->checkpoint_count++;
    } else {
        slot = next_random(&m->rng) % MODEL_CHECKPOINT_COUNT;
    }
    m->checkpoints[slot] = cp;
}

static void model_arena_rollback(struct model_state *m,
                                 struct oa_arena_checkpoint cp)
{
    if (m->arena == NULL) {
        REQUIRE(oa_arena_rollback(NULL, cp) == OA_INVALID_ARGUMENT);
        return;
    }
    enum oa_status expected = (cp.owner == m->arena && cp.offset <= m->offset)
                                  ? OA_OK
                                  : OA_INVALID_ARGUMENT;
    enum oa_status status = oa_arena_rollback(m->arena, cp);
    REQUIRE(status == expected);

    if (status == OA_OK) {
        m->offset = cp.offset;
        size_t kept = 0;
        for (size_t i = 0; i < m->live_count; i++) {
            if (m->live[i].end <= m->offset) {
                m->live[kept++] = m->live[i];
            }
        }
        m->live_count = kept;
    }
    model_check_arena(m);
}

static void model_arena_reset(struct model_state *m)
{
    if (m->arena == NULL) {
        REQUIRE(oa_arena_reset(NULL) == OA_INVALID_ARGUMENT);
        return;
    }
    REQUIRE(oa_arena_reset(m->arena) == OA_OK);
    m->offset = 0;
    m->live_count = 0;
    model_check_arena(m);
}

static void model_pool_create(struct model_state *m)
{
    if (m->pool != NULL) {
        oa_pool_destroy(m->pool);
        m->pool = NULL;
        m->pool_live_count = 0;
    }

    size_t block_size = (size_t)(next_random(&m->rng) % 32) + 1;
    size_t block_count = (size_t)(next_random(&m->rng) % 12) + 1;
    size_t alignment =
        valid_alignments[next_random(&m->rng) % VALID_ALIGNMENT_COUNT];

    REQUIRE(oa_pool_create(block_size, block_count, alignment, NULL,
                           &m->pool) == OA_OK);
    m->pool_alignment = alignment;
    REQUIRE(oa_pool_block_size(m->pool) == block_size);
    REQUIRE(oa_pool_capacity(m->pool) == block_count);
    REQUIRE(oa_pool_in_use(m->pool) == 0);
    REQUIRE(oa_pool_available(m->pool) == block_count);
    m->pool_live_count = 0;
    m->last_freed = NULL;
}

static void model_pool_destroy(struct model_state *m)
{
    oa_pool_destroy(m->pool);
    m->pool = NULL;
    m->pool_live_count = 0;
    m->last_freed = NULL;
    model_check_pool(m);
}

static void model_pool_alloc(struct model_state *m)
{
    size_t block_size = oa_pool_block_size(m->pool);
    size_t alignment = m->pool_alignment;
    void **live = m->pool_live;
    unsigned char sentinel = 0;
    void *out = &sentinel;

    enum oa_status expected = (m->pool_live_count == oa_pool_capacity(m->pool))
                                  ? OA_EXHAUSTED
                                  : OA_OK;
    enum oa_status status = oa_pool_alloc(m->pool, &out);
    REQUIRE(status == expected);

    if (status == OA_OK) {
        REQUIRE(out != &sentinel);
        REQUIRE(out != NULL);
        REQUIRE(((uintptr_t)out % alignment) == 0);
        uintptr_t start = (uintptr_t)out;
        for (size_t i = 0; i < m->pool_live_count; i++) {
            uintptr_t other = (uintptr_t)live[i];
            REQUIRE(start + block_size <= other || other + block_size <= start);
        }
        REQUIRE(m->pool_live_count < POOL_MODEL_MAX);
        live[m->pool_live_count++] = out;
        if (m->last_freed == out) {
            m->last_freed = NULL;
        }
    } else {
        REQUIRE(out == &sentinel);
    }
    model_check_pool(m);
}

static void model_pool_free(struct model_state *m, void *ptr)
{
    size_t index = SIZE_MAX;
    for (size_t i = 0; i < m->pool_live_count; i++) {
        if (m->pool_live[i] == ptr) {
            index = i;
            break;
        }
    }

    enum oa_status expected = (index == SIZE_MAX) ? OA_INVALID_FREE : OA_OK;
    enum oa_status status = oa_pool_free(m->pool, ptr);
    REQUIRE(status == expected);

    if (status == OA_OK) {
        m->last_freed = ptr;
        m->pool_live[index] = m->pool_live[m->pool_live_count - 1];
        m->pool_live_count--;
    }
    model_check_pool(m);
}

static void model_pool_reset(struct model_state *m)
{
    if (m->pool_live_count > 0) {
        m->last_freed = m->pool_live[0];
    }
    REQUIRE(oa_pool_reset(m->pool) == OA_OK);
    m->pool_live_count = 0;
    model_check_pool(m);
}

static void model_step(struct model_state *m, uint32_t operation)
{
    if (operation < 20) {
        size_t size;
        uint32_t size_roll = next_random(&m->rng) % 100;
        if (size_roll == 0) {
            size = 0;
        } else if (size_roll < 4) {
            size = SIZE_MAX;
        } else {
            size = (size_t)(next_random(&m->rng) % 64) + 1;
        }

        size_t alignment;
        uint32_t align_roll = next_random(&m->rng) % 20;
        if (align_roll == 0) {
            alignment = invalid_alignments[next_random(&m->rng) %
                                           INVALID_ALIGNMENT_COUNT];
        } else {
            alignment =
                valid_alignments[next_random(&m->rng) % VALID_ALIGNMENT_COUNT];
        }
        model_arena_alloc(m, size, alignment);
    } else if (operation < 24) {
        model_arena_checkpoint_save(m);
    } else if (operation < 30) {
        struct oa_arena_checkpoint cp;
        uint32_t roll = next_random(&m->rng);
        if (roll % 4 == 0) {
            struct oa_arena_checkpoint foreign;
            REQUIRE(oa_arena_checkpoint_save(m->foreign_arena, &foreign) ==
                    OA_OK);
            model_arena_rollback(m, foreign);
        } else if (m->checkpoint_count > 0) {
            cp = m->checkpoints[next_random(&m->rng) % m->checkpoint_count];
            model_arena_rollback(m, cp);
        } else {
            struct oa_arena_checkpoint null_cp = { 0, NULL };
            model_arena_rollback(m, null_cp);
        }
    } else if (operation < 33) {
        model_arena_reset(m);
    } else if (operation < 35) {
        model_arena_destroy(m);
    } else if (operation < 38) {
        if (m->arena == NULL) {
            if (next_random(&m->rng) % 2 == 0) {
                model_arena_create_owned(
                    m, (size_t)(next_random(&m->rng) % 240) + 16);
            } else {
                unsigned char *buffer = m->foreign_buffer;
                size_t skew = (size_t)(next_random(&m->rng) % 16);
                size_t capacity = (size_t)(next_random(&m->rng) % 240) + 16;
                model_arena_create_fixed(m, buffer + skew, capacity);
            }
        }
    } else if (operation < 55) {
        if (m->pool == NULL) {
            model_pool_create(m);
        } else {
            model_pool_alloc(m);
        }
    } else if (operation < 75) {
        if (m->pool != NULL) {
            void *ptr;
            uint32_t roll = next_random(&m->rng);
            if (m->pool_live_count > 0 && roll % 5 != 0) {
                ptr = m->pool_live[next_random(&m->rng) % m->pool_live_count];
            } else if (roll % 5 == 1) {
                ptr = m->last_freed;
            } else if (roll % 5 == 2 && m->pool_live_count > 0) {
                ptr = (void *)((unsigned char *)m->pool_live[0] + 1);
            } else if (roll % 5 == 3) {
                ptr = m->foreign;
            } else {
                ptr = NULL;
            }
            model_pool_free(m, ptr);
        }
    } else if (operation < 78) {
        if (m->pool != NULL) {
            model_pool_reset(m);
        }
    } else if (operation < 80) {
        if (m->pool != NULL) {
            model_pool_destroy(m);
        }
    } else if (operation < 83) {
        if (m->pool == NULL) {
            model_pool_create(m);
        }
    } else if (operation < 85) {
        if (m->arena != NULL) {
            model_check_arena(m);
        }
        model_check_pool(m);
    } else {
        model_arena_alloc(
            m, (size_t)(next_random(&m->rng) % 32) + 1,
            valid_alignments[next_random(&m->rng) % VALID_ALIGNMENT_COUNT]);
    }
}

unsigned char foreign_buffer_storage[256 + 16];
int foreign_int;

static void run_model(uint32_t seed)
{
    current_seed = seed;
    struct model_state m;
    memset(&m, 0, sizeof(m));
    m.rng = seed;
    m.foreign_buffer = foreign_buffer_storage;
    m.foreign = &foreign_int;

    REQUIRE(oa_arena_create_fixed(m.foreign_buffer, 64, NULL,
                                  &m.foreign_arena) == OA_OK);
    model_arena_create_fixed(&m, m.foreign_buffer + 16, 240);
    model_pool_create(&m);

    for (size_t step = 0; step < MODEL_STEPS; step++) {
        uint32_t operation = (uint32_t)(next_random(&m.rng) % 100);
        model_step(&m, operation);
        REQUIRE(m.arena == NULL || oa_arena_capacity(m.arena) == m.capacity);
        REQUIRE(m.pool == NULL || oa_pool_in_use(m.pool) == m.pool_live_count);
    }

    if (m.arena != NULL) {
        model_arena_destroy(&m);
    }
    if (m.pool != NULL) {
        model_pool_destroy(&m);
    }
    oa_arena_destroy(m.foreign_arena);
}

static int parse_seed(const char *text, uint32_t *out_seed)
{
    char *end = NULL;
    unsigned long long value = strtoull(text, &end, 0);
    if (text[0] == '\0' || end == NULL || *end != '\0' || value == 0 ||
        value > UINT32_MAX) {
        return -1;
    }
    *out_seed = (uint32_t)value;
    return 0;
}

int main(int argc, char **argv)
{
    test_status_strings();
    test_arena_null_arguments();
    test_arena_create_and_getters();
    test_arena_options_copied();
    test_arena_create_allocation_failure_sweep();
    test_arena_fixed_allocation_failure_sweep();
    test_arena_null_allocator_everywhere();
    test_allocator_pair_contract();
    test_arena_operations_never_allocate();
    test_arena_alignment_owned();
    test_arena_alignment_fixed();
    test_arena_exact_fit_one_byte_short_padding_exhaustion();
    test_arena_invalid_inputs();
    test_arena_size_max_boundaries();
    test_arena_checkpoints();
    test_pool_null_arguments();
    test_pool_create_arithmetic_overflow();
    test_pool_create_allocation_failure_sweep();
    test_pool_null_allocator_everywhere();
    test_pool_operations_never_allocate();
    test_pool_alignment_and_stride();
    test_pool_every_alignment_returns_aligned_blocks();
    test_pool_free_reuse_and_invalid_frees();
    test_pool_reset_does_not_zero();
    test_pool_options_copied();

    if (argc > 2) {
        fprintf(stderr, "usage: %s [seed]\n", argv[0]);
        return 1;
    }

    if (argc == 2) {
        uint32_t seed = 0;
        if (parse_seed(argv[1], &seed) != 0) {
            fprintf(stderr, "invalid seed: %s\n", argv[1]);
            return 1;
        }
        run_model(seed);
    } else {
        static const uint32_t seeds[] = { UINT32_C(0x6d2b79f5),
                                          UINT32_C(0x1b873593),
                                          UINT32_C(0x85ebca6b),
                                          UINT32_C(0x9e3779b9) };
        for (size_t i = 0; i < RANDOM_SEED_COUNT; i++) {
            run_model(seeds[i]);
        }
    }

    puts("all openarena tests passed");
    return 0;
}
