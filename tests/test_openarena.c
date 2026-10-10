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

int main(void)
{
    test_status_strings();
    test_arena_null_arguments();
    test_arena_create_and_getters();
    test_arena_options_copied();
    puts("all openarena tests passed");
    return 0;
}
