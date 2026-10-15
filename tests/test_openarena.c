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
#define MARKER_ARENA ((oa_arena *)&marker_storage[0])
#define MARKER_POOL ((oa_pool *)&marker_storage[0])
#define MARKER_VOID ((void *)&marker_storage[0])

/* Builds out-of-range status values without constant enum casts. */
static oa_status raw_status(int value)
{
    oa_status status;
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

typedef struct {
    size_t alloc_calls;
    size_t successful_allocs;
    size_t free_calls;
    size_t live_blocks;
    void *outstanding[TRACKED_MAX];
    size_t fail_after;
    int fail_enabled;
    int null_free_seen;
    int invalid_free_seen;
} tracking_allocator;

static void tracking_init(tracking_allocator *t)
{
    memset(t, 0, sizeof(*t));
}

static void tracking_arm(tracking_allocator *t, size_t fail_after)
{
    t->fail_after = fail_after;
    t->fail_enabled = 1;
}

static void *tracking_alloc(void *context, size_t size)
{
    tracking_allocator *t = context;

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
    tracking_allocator *t = context;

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

static void tracking_check_clean(const tracking_allocator *t)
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
    oa_arena *arena = MARKER_ARENA;
    void *out = MARKER_VOID;
    oa_arena_checkpoint checkpoint;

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
    oa_arena_checkpoint zero = { 0, NULL };
    assert(oa_arena_rollback(NULL, zero) == OA_INVALID_ARGUMENT);

    assert(oa_arena_capacity(NULL) == 0);
    assert(oa_arena_bytes_used(NULL) == 0);
    assert(oa_arena_bytes_remaining(NULL) == 0);
    oa_arena_destroy(NULL);
    assert(oa_status_string(OA_OK) != NULL);
}

static void test_arena_create_and_getters(void)
{
    oa_arena *arena = NULL;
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
    tracking_allocator t;
    tracking_init(&t);

    oa_options options;
    options.allocator.alloc = tracking_alloc;
    options.allocator.free = tracking_free;
    options.allocator.context = &t;

    oa_arena *arena = NULL;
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
        tracking_allocator t;
        tracking_init(&t);
        tracking_arm(&t, fail_at);

        oa_options options;
        options.allocator.alloc = tracking_alloc;
        options.allocator.free = tracking_free;
        options.allocator.context = &t;

        oa_arena *arena = MARKER_ARENA;
        oa_status status = oa_arena_create(128, &options, &arena);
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
        tracking_allocator t;
        tracking_init(&t);
        tracking_arm(&t, fail_at);

        oa_options options;
        options.allocator.alloc = tracking_alloc;
        options.allocator.free = tracking_free;
        options.allocator.context = &t;

        oa_arena *arena = MARKER_ARENA;
        oa_status status =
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

    oa_options options;
    options.allocator.alloc = always_null_alloc;
    options.allocator.free = always_null_free;
    options.allocator.context = NULL;

    oa_arena *arena = MARKER_ARENA;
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

static void test_arena_fallback_default_callbacks(void)
{
    oa_options options;

    /* Custom alloc with a NULL free callback must use free for cleanup. */
    fallback_reset();
    options.allocator.alloc = fallback_alloc;
    options.allocator.free = NULL;
    options.allocator.context = NULL;

    unsigned char buffer[32];
    oa_arena *arena = NULL;
    assert(oa_arena_create_fixed(buffer, sizeof(buffer), &options, &arena) ==
           OA_OK);
    assert(fallback_alloc_calls == 1);
    assert(fallback_free_calls == 0);
    oa_arena_destroy(arena);
    assert(fallback_free_calls == 0);
    assert(fallback_null_free_seen == 0);

    /* Custom free callback with a NULL alloc callback must see malloc data. */
    fallback_reset();
    options.allocator.alloc = NULL;
    options.allocator.free = fallback_free;
    options.allocator.context = NULL;

    arena = NULL;
    assert(oa_arena_create_fixed(buffer, sizeof(buffer), &options, &arena) ==
           OA_OK);
    assert(fallback_alloc_calls == 0);
    assert(fallback_free_calls == 0);
    oa_arena_destroy(arena);
    assert(fallback_free_calls == 1);
    assert(fallback_null_free_seen == 0);
}

static void test_arena_operations_never_allocate(void)
{
    tracking_allocator t;
    tracking_init(&t);

    oa_options options;
    options.allocator.alloc = tracking_alloc;
    options.allocator.free = tracking_free;
    options.allocator.context = &t;

    oa_arena *arena = NULL;
    assert(oa_arena_create(256, &options, &arena) == OA_OK);
    assert(t.alloc_calls == 2);

    tracking_arm(&t, 0);

    oa_arena_checkpoint cp;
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
        oa_arena *arena = NULL;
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
            oa_arena *arena = NULL;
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
            oa_arena *arena = NULL;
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
            oa_arena *arena = NULL;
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
            oa_arena *arena = NULL;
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
    oa_arena *arena = NULL;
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
}

static void test_arena_size_max_boundaries(void)
{
    void *sentinel = (void *)&sentinel;
    (void)sentinel;

    /* Owned creation with unusable capacities never reaches the allocator. */
    tracking_allocator t;
    tracking_init(&t);
    oa_options options;
    options.allocator.alloc = tracking_alloc;
    options.allocator.free = tracking_free;
    options.allocator.context = &t;

    oa_arena *arena = MARKER_ARENA;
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
    oa_arena *arena = NULL;
    assert(oa_arena_create_fixed(storage, sizeof(storage), NULL, &arena) ==
           OA_OK);

    oa_arena_checkpoint cp0;
    assert(oa_arena_checkpoint_save(arena, &cp0) == OA_OK);
    assert(cp0.offset == 0);
    assert(cp0.owner == arena);

    void *first = NULL;
    assert(oa_arena_alloc(arena, 16, 8, &first) == OA_OK);
    ((unsigned char *)first)[0] = 0x5A;
    assert(oa_arena_bytes_used(arena) == 16);

    oa_arena_checkpoint cp1;
    assert(oa_arena_checkpoint_save(arena, &cp1) == OA_OK);
    assert(cp1.offset == 16);

    void *second = NULL;
    assert(oa_arena_alloc(arena, 32, 16, &second) == OA_OK);
    assert(oa_arena_bytes_used(arena) == 48);

    oa_arena_checkpoint cp2;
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
    oa_arena *other = NULL;
    assert(oa_arena_create_fixed(storage, 64, NULL, &other) == OA_OK);
    oa_arena_checkpoint other_cp;
    assert(oa_arena_checkpoint_save(other, &other_cp) == OA_OK);
    assert(oa_arena_rollback(arena, other_cp) == OA_INVALID_ARGUMENT);
    assert(oa_arena_bytes_used(arena) == 4);
    assert(oa_arena_rollback(other, cp0) == OA_INVALID_ARGUMENT);
    assert(oa_arena_bytes_used(other) == 0);

    /* NULL arguments. */
    assert(oa_arena_checkpoint_save(arena, NULL) == OA_INVALID_ARGUMENT);
    oa_arena_checkpoint bad = { 0, NULL };
    assert(oa_arena_rollback(arena, bad) == OA_INVALID_ARGUMENT);
    assert(oa_arena_bytes_used(arena) == 4);

    /* A checkpoint taken before reset becomes a future offset. */
    oa_arena_checkpoint before_reset;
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
    oa_pool *pool = MARKER_POOL;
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
    oa_pool *real = NULL;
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
    tracking_allocator t;
    tracking_init(&t);
    oa_options options;
    options.allocator.alloc = tracking_alloc;
    options.allocator.free = tracking_free;
    options.allocator.context = &t;

    void *sentinel = (void *)&sentinel;
    (void)sentinel;
    oa_pool *pool = MARKER_POOL;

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
        tracking_allocator t;
        tracking_init(&t);
        tracking_arm(&t, fail_at);

        oa_options options;
        options.allocator.alloc = tracking_alloc;
        options.allocator.free = tracking_free;
        options.allocator.context = &t;

        oa_pool *pool = MARKER_POOL;
        oa_status status = oa_pool_create(13, 4, 256, &options, &pool);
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

    oa_options options;
    options.allocator.alloc = always_null_alloc;
    options.allocator.free = always_null_free;
    options.allocator.context = NULL;

    oa_pool *pool = MARKER_POOL;
    assert(oa_pool_create(16, 4, 8, &options, &pool) == OA_OUT_OF_MEMORY);
    assert(pool == MARKER_POOL);
    assert(always_null_calls == 1);
    assert(always_null_free_calls == 0);
    assert(always_null_nonnull_free_seen == 0);
}

static void test_pool_operations_never_allocate(void)
{
    tracking_allocator t;
    tracking_init(&t);

    oa_options options;
    options.allocator.alloc = tracking_alloc;
    options.allocator.free = tracking_free;
    options.allocator.context = &t;

    oa_pool *pool = NULL;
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

        oa_pool *pool = NULL;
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
        oa_pool *pool = NULL;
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
    oa_pool *pool = NULL;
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
    oa_pool *other = NULL;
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
    oa_pool *pool = NULL;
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
    tracking_allocator t;
    tracking_init(&t);

    oa_options options;
    options.allocator.alloc = tracking_alloc;
    options.allocator.free = tracking_free;
    options.allocator.context = &t;

    oa_pool *pool = NULL;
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

int main(void)
{
    test_status_strings();
    test_arena_null_arguments();
    test_arena_create_and_getters();
    test_arena_options_copied();
    test_arena_alignment_owned();
    test_arena_alignment_fixed();
    test_arena_exact_fit_one_byte_short_padding_exhaustion();
    test_arena_invalid_inputs();
    test_arena_size_max_boundaries();
    test_arena_checkpoints();
    test_pool_null_arguments();
    test_pool_alignment_and_stride();
    test_pool_every_alignment_returns_aligned_blocks();
    test_pool_options_copied();
    test_pool_free_reuse_and_invalid_frees();
    test_pool_reset_does_not_zero();
    test_arena_create_allocation_failure_sweep();
    test_arena_fixed_allocation_failure_sweep();
    test_arena_null_allocator_everywhere();
    test_arena_fallback_default_callbacks();
    test_arena_operations_never_allocate();
    test_pool_create_arithmetic_overflow();
    test_pool_create_allocation_failure_sweep();
    test_pool_null_allocator_everywhere();
    test_pool_operations_never_allocate();
    puts("all openarena tests passed");
    return 0;
}
