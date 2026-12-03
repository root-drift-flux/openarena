#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "openarena.h"

#define MAX_RUNS 100
#define CYCLES 200u
#define ARENA_BYTES ((size_t)1 << 20)

#define OA_BENCH_STRINGIFY_IMPL(value) #value
#define OA_BENCH_STRINGIFY(value) OA_BENCH_STRINGIFY_IMPL(value)

enum scenario_kind { KIND_ARENA, KIND_POOL, KIND_MALLOC };

struct scenario {
    const char *name;
    size_t size;
    size_t alignment;
    unsigned count;
    enum scenario_kind kind;
};

struct bench_result {
    double seconds;
    unsigned long long operations;
    unsigned long long checksum;
};

static const struct scenario scenarios[] = {
    { "arena_burst_24_align8", 24, 8, 4096, KIND_ARENA },
    { "malloc_burst_24", 24, 0, 4096, KIND_MALLOC },
    { "arena_burst_200_align64", 200, 64, 2048, KIND_ARENA },
    { "malloc_burst_200", 200, 0, 2048, KIND_MALLOC },
    { "pool_32_align16", 32, 16, 1024, KIND_POOL },
    { "malloc_pool_32", 32, 0, 1024, KIND_MALLOC },
    { "pool_200_align256", 200, 256, 1024, KIND_POOL },
    { "malloc_pool_200", 200, 0, 1024, KIND_MALLOC },
};

static void fail(const char *message)
{
    fprintf(stderr, "benchmark failure: %s\n", message);
    exit(1);
}

static void check_status(enum oa_status status)
{
    if (status != OA_OK) {
        fail("openarena operation returned an error");
    }
}

static void *xmalloc(size_t size)
{
    void *ptr = malloc(size);
    if (ptr == NULL) {
        fail("out of memory");
    }
    return ptr;
}

static double now_seconds(void)
{
    struct timespec ts;
    if (timespec_get(&ts, TIME_UTC) != TIME_UTC) {
        fail("timespec_get failed");
    }
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static unsigned char touch(void *ptr, unsigned value)
{
    unsigned char *bytes = ptr;
    bytes[0] = (unsigned char)value;
    return bytes[0];
}

static struct bench_result bench_arena(const struct scenario *s)
{
    struct oa_arena *arena = NULL;
    check_status(oa_arena_create(ARENA_BYTES, NULL, &arena));

    unsigned long long checksum = 0;
    double start = now_seconds();
    for (unsigned cycle = 0; cycle < CYCLES; cycle++) {
        check_status(oa_arena_reset(arena));
        for (unsigned i = 0; i < s->count; i++) {
            void *ptr = NULL;
            check_status(oa_arena_alloc(arena, s->size, s->alignment, &ptr));
            checksum += touch(ptr, i);
        }
    }
    double elapsed = now_seconds() - start;

    checksum += oa_arena_bytes_used(arena);
    oa_arena_destroy(arena);
    return (struct bench_result){ elapsed,
                                  (unsigned long long)CYCLES * s->count,
                                  checksum };
}

static struct bench_result bench_pool(const struct scenario *s)
{
    struct oa_pool *pool = NULL;
    check_status(oa_pool_create(s->size, s->count, s->alignment, NULL, &pool));
    void **ptrs = (void **)xmalloc(s->count * sizeof(*ptrs));

    unsigned long long checksum = 0;
    double start = now_seconds();
    for (unsigned cycle = 0; cycle < CYCLES; cycle++) {
        for (unsigned i = 0; i < s->count; i++) {
            check_status(oa_pool_alloc(pool, &ptrs[i]));
            checksum += touch(ptrs[i], i);
        }
        for (unsigned i = s->count; i > 0; i--) {
            check_status(oa_pool_free(pool, ptrs[i - 1]));
        }
    }
    double elapsed = now_seconds() - start;

    checksum += oa_pool_available(pool);
    free((void *)ptrs);
    oa_pool_destroy(pool);
    return (struct bench_result){ elapsed,
                                  (unsigned long long)CYCLES * s->count,
                                  checksum };
}

static struct bench_result bench_malloc(const struct scenario *s)
{
    void **ptrs = (void **)xmalloc(s->count * sizeof(*ptrs));

    unsigned long long checksum = 0;
    double start = now_seconds();
    for (unsigned cycle = 0; cycle < CYCLES; cycle++) {
        for (unsigned i = 0; i < s->count; i++) {
            ptrs[i] = xmalloc(s->size);
            checksum += touch(ptrs[i], i);
        }
        for (unsigned i = s->count; i > 0; i--) {
            free(ptrs[i - 1]);
        }
    }
    double elapsed = now_seconds() - start;

    free((void *)ptrs);
    return (struct bench_result){ elapsed,
                                  (unsigned long long)CYCLES * s->count,
                                  checksum };
}

static struct bench_result run_scenario(const struct scenario *s)
{
    if (s->kind != KIND_ARENA && s->kind != KIND_POOL &&
        s->kind != KIND_MALLOC) {
        fail("unknown scenario kind");
    }
    if (s->kind == KIND_ARENA) {
        return bench_arena(s);
    }
    if (s->kind == KIND_POOL) {
        return bench_pool(s);
    }
    return bench_malloc(s);
}

static int compare_double(const void *left, const void *right)
{
    double a = *(const double *)left;
    double b = *(const double *)right;
    return (a > b) - (a < b);
}

static const char *compiler_description(void)
{
#if defined(__clang__)
    return "Clang " __clang_version__;
#elif defined(_MSC_VER)
    return "MSVC " OA_BENCH_STRINGIFY(_MSC_VER);
#elif defined(__GNUC__)
    return "GCC " __VERSION__;
#else
    return "unknown";
#endif /* __clang__ */
}

static const char *optimization_status(void)
{
#if defined(__OPTIMIZE__)
    return "enabled";
#elif defined(__GNUC__) || defined(__clang__)
    return "disabled";
#else
    return "not reported";
#endif /* __OPTIMIZE__ */
}

int main(int argc, char **argv)
{
    int runs = 5;

    if (argc > 2) {
        fprintf(stderr, "usage: %s [runs]\n", argv[0]);
        return 1;
    }
    if (argc == 2) {
        char *end = NULL;
        long value = strtol(argv[1], &end, 10);
        if (argv[1][0] == '\0' || end == NULL || *end != '\0' || value < 1 ||
            value > MAX_RUNS) {
            fprintf(stderr, "invalid run count: %s\n", argv[1]);
            return 1;
        }
        runs = (int)value;
    }

    printf("compiler: %s\n", compiler_description());
    printf("optimization: %s\n", optimization_status());
    printf("runs: %d (median)\n", runs);
    printf("cycles per run: %u\n", CYCLES);
    printf("%-26s %12s %14s %14s %12s\n", "benchmark", "median_ms",
           "operations", "ns_per_op", "checksum");

    for (size_t b = 0; b < sizeof(scenarios) / sizeof(scenarios[0]); b++) {
        double times[MAX_RUNS];
        unsigned long long operations = 0;
        unsigned long long checksum = 0;
        for (int run = 0; run < runs; run++) {
            struct bench_result result = run_scenario(&scenarios[b]);
            times[run] = result.seconds;
            operations = result.operations;
            checksum = result.checksum;
        }
        qsort(times, (size_t)runs, sizeof(times[0]), compare_double);
        double median = times[runs / 2];
        double ns_per_op =
            operations == 0 ? 0.0 : median * 1e9 / (double)operations;
        printf("%-26s %12.3f %14llu %14.2f %12llu\n", scenarios[b].name,
               median * 1000.0, operations, ns_per_op, checksum);
    }

    return 0;
}
