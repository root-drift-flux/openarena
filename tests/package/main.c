#include <openarena.h>

int main(void)
{
    struct oa_arena *arena = NULL;
    if (oa_arena_create(256, NULL, &arena) != OA_OK) {
        return 1;
    }

    void *first = NULL;
    void *aligned = NULL;
    int failed = oa_arena_alloc(arena, 3, 1, &first) != OA_OK ||
                 oa_arena_alloc(arena, 8, 64, &aligned) != OA_OK ||
                 ((size_t)(unsigned char *)aligned % 64) != 0 ||
                 oa_arena_alloc(arena, 0, 8, &aligned) != OA_INVALID_ARGUMENT ||
                 oa_arena_alloc(arena, 8, 3, &aligned) != OA_ALIGNMENT_INVALID;
    oa_arena_destroy(arena);

    struct oa_pool *pool = NULL;
    void *block = NULL;
    failed = failed || oa_pool_create(24, 2, 16, NULL, &pool) != OA_OK ||
             oa_pool_alloc(pool, &block) != OA_OK ||
             ((size_t)(unsigned char *)block % 16) != 0 ||
             oa_pool_free(pool, block) != OA_OK ||
             oa_pool_free(pool, block) != OA_INVALID_FREE;
    oa_pool_destroy(pool);

    return failed;
}
