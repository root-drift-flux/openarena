#include <openarena.h>

#include <cstdint>

int main()
{
    struct oa_arena *arena = nullptr;
    if (oa_arena_create(256, nullptr, &arena) != OA_OK) {
        return 1;
    }

    void *first = nullptr;
    void *aligned = nullptr;
    bool failed = oa_arena_alloc(arena, 5, 1, &first) != OA_OK ||
                  oa_arena_alloc(arena, 16, 32, &aligned) != OA_OK ||
                  reinterpret_cast<std::uintptr_t>(aligned) % 32 != 0 ||
                  oa_arena_bytes_used(arena) == 0;
    oa_arena_destroy(arena);

    struct oa_pool *pool = nullptr;
    void *block = nullptr;
    failed = failed || oa_pool_create(24, 2, 16, nullptr, &pool) != OA_OK ||
             oa_pool_alloc(pool, &block) != OA_OK ||
             reinterpret_cast<std::uintptr_t>(block) % 16 != 0 ||
             oa_pool_free(pool, block) != OA_OK ||
             oa_pool_free(pool, block) != OA_INVALID_FREE;
    oa_pool_destroy(pool);

    return failed ? 1 : 0;
}
