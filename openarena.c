#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "openarena.h"

#if CHAR_BIT != 8
#error "openarena requires 8-bit bytes"
#endif

#if !defined(UINTPTR_MAX)
#error "openarena requires uintptr_t"
#endif

#define OA_MAX_ALIGNMENT ((size_t)256)

/*
 * Private probe covering the fundamental alignment requirements of C types.
 * max_align_t is not used because MSVC does not provide it in C mode.
 */
union oa_alignment_probe {
    long long integer;
    long double floating;
    void *pointer;
    void (*function)(void);
};

_Static_assert(_Alignof(union oa_alignment_probe) <= OA_MAX_ALIGNMENT,
               "openarena maximum alignment must cover fundamental types");

struct oa_arena {
    struct oa_allocator allocator;
    unsigned char *buffer;
    unsigned char *raw_buffer;
    size_t capacity;
    size_t offset;
};

struct oa_pool {
    struct oa_allocator allocator;
    unsigned char *storage;
    unsigned char *raw_storage;
    unsigned char *occupied;
    size_t *free_stack;
    size_t block_size;
    size_t stride;
    size_t block_count;
    size_t alignment;
    size_t in_use;
    size_t free_count;
};

static void *default_alloc(void *context, size_t size)
{
    (void)context;
    return malloc(size);
}

static void default_free(void *context, void *ptr)
{
    (void)context;
    free(ptr);
}

/*
 * Resolves options into a callback pair. NULL options, or a pair with both
 * callbacks NULL, selects malloc and free. Exactly one NULL callback is
 * rejected, because pairing one callback with the other default would free
 * through the wrong allocator. No allocation happens here.
 */
static enum oa_status resolve_allocator(const struct oa_options *options,
                                        struct oa_allocator *out_allocator)
{
    struct oa_allocator allocator;

    if (options == NULL) {
        allocator.alloc = default_alloc;
        allocator.free = default_free;
        allocator.context = NULL;
    } else {
        allocator = options->allocator;
        if ((allocator.alloc == NULL) != (allocator.free == NULL)) {
            return OA_INVALID_ARGUMENT;
        }
        if (allocator.alloc == NULL) {
            allocator.alloc = default_alloc;
            allocator.free = default_free;
        }
    }

    *out_allocator = allocator;
    return OA_OK;
}

static enum oa_status validate_alignment(size_t alignment)
{
    if (alignment == 0 || alignment > OA_MAX_ALIGNMENT ||
        (alignment & (alignment - 1)) != 0) {
        return OA_ALIGNMENT_INVALID;
    }
    return OA_OK;
}

static size_t alignment_padding(const void *address, size_t alignment)
{
    size_t remainder =
        (size_t)((uintptr_t)address & (uintptr_t)(alignment - 1));
    return (alignment - remainder) & (alignment - 1);
}

/*
 * Returns raw advanced to the next alignment boundary. The padding is
 * always below alignment, so the allocation covering raw must reserve
 * alignment - 1 extra bytes for it.
 */
static unsigned char *align_pointer(unsigned char *raw, size_t alignment)
{
    return raw + alignment_padding(raw, alignment);
}

/*
 * Fills an arena control block. buffer is the usable start of the range;
 * raw_buffer is the allocation to free on destroy, or NULL for fixed
 * arenas, which never free the caller's buffer.
 */
static void arena_init(struct oa_arena *arena, struct oa_allocator allocator,
                       unsigned char *buffer, unsigned char *raw_buffer,
                       size_t capacity)
{
    arena->allocator = allocator;
    arena->buffer = buffer;
    arena->raw_buffer = raw_buffer;
    arena->capacity = capacity;
    arena->offset = 0;
}

const char *oa_status_string(enum oa_status status)
{
    switch (status) {
    case OA_OK:
        return "ok";
    case OA_INVALID_ARGUMENT:
        return "invalid argument";
    case OA_OUT_OF_MEMORY:
        return "out of memory";
    case OA_ALIGNMENT_INVALID:
        return "invalid alignment";
    case OA_INVALID_FREE:
        return "invalid free";
    case OA_EXHAUSTED:
        return "exhausted";
    default:
        return "unknown status";
    }
}

enum oa_status oa_arena_create(size_t capacity,
                               const struct oa_options *options,
                               struct oa_arena **out_arena)
{
    if (out_arena == NULL || capacity == 0) {
        return OA_INVALID_ARGUMENT;
    }
    if (capacity > SIZE_MAX - (OA_MAX_ALIGNMENT - 1)) {
        return OA_OUT_OF_MEMORY;
    }

    struct oa_allocator allocator;
    enum oa_status status = resolve_allocator(options, &allocator);
    if (status != OA_OK) {
        return status;
    }

    struct oa_arena *arena = allocator.alloc(allocator.context, sizeof(*arena));
    if (arena == NULL) {
        return OA_OUT_OF_MEMORY;
    }

    size_t backing_size = capacity + (OA_MAX_ALIGNMENT - 1);
    unsigned char *raw = allocator.alloc(allocator.context, backing_size);
    if (raw == NULL) {
        allocator.free(allocator.context, arena);
        return OA_OUT_OF_MEMORY;
    }

    arena_init(arena, allocator, align_pointer(raw, OA_MAX_ALIGNMENT), raw,
               capacity);
    *out_arena = arena;
    return OA_OK;
}

enum oa_status oa_arena_create_fixed(void *buffer, size_t capacity,
                                     const struct oa_options *options,
                                     struct oa_arena **out_arena)
{
    if (buffer == NULL || capacity == 0 || out_arena == NULL) {
        return OA_INVALID_ARGUMENT;
    }

    /*
     * Reject a range whose end would wrap past the top of the address
     * space. Otherwise buffer + offset wraps and alloc hands out
     * pointers below buffer.
     */
    uintptr_t top = (uintptr_t)buffer;
    if ((uintptr_t)capacity > UINTPTR_MAX - top) {
        return OA_INVALID_ARGUMENT;
    }

    struct oa_allocator allocator;
    enum oa_status status = resolve_allocator(options, &allocator);
    if (status != OA_OK) {
        return status;
    }

    struct oa_arena *arena = allocator.alloc(allocator.context, sizeof(*arena));
    if (arena == NULL) {
        return OA_OUT_OF_MEMORY;
    }

    arena_init(arena, allocator, buffer, NULL, capacity);
    *out_arena = arena;
    return OA_OK;
}

void oa_arena_destroy(struct oa_arena *arena)
{
    if (arena == NULL) {
        return;
    }

    struct oa_allocator allocator = arena->allocator;
    if (arena->raw_buffer != NULL) {
        allocator.free(allocator.context, arena->raw_buffer);
    }
    allocator.free(allocator.context, arena);
}

enum oa_status oa_arena_reset(struct oa_arena *arena)
{
    if (arena == NULL) {
        return OA_INVALID_ARGUMENT;
    }

    arena->offset = 0;
    return OA_OK;
}

enum oa_status oa_arena_alloc(struct oa_arena *arena, size_t size,
                              size_t alignment, void **out_ptr)
{
    if (arena == NULL || out_ptr == NULL || size == 0) {
        return OA_INVALID_ARGUMENT;
    }

    enum oa_status status = validate_alignment(alignment);
    if (status != OA_OK) {
        return status;
    }

    unsigned char *position = arena->buffer + arena->offset;
    size_t padding = alignment_padding(position, alignment);
    size_t remaining = arena->capacity - arena->offset;
    if (padding > remaining || size > remaining - padding) {
        return OA_EXHAUSTED;
    }

    arena->offset += padding + size;
    *out_ptr = position + padding;
    return OA_OK;
}

enum oa_status
oa_arena_checkpoint_save(const struct oa_arena *arena,
                         struct oa_arena_checkpoint *out_checkpoint)
{
    if (arena == NULL || out_checkpoint == NULL) {
        return OA_INVALID_ARGUMENT;
    }

    out_checkpoint->offset = arena->offset;
    out_checkpoint->owner = arena;
    return OA_OK;
}

enum oa_status oa_arena_rollback(struct oa_arena *arena,
                                 struct oa_arena_checkpoint checkpoint)
{
    if (arena == NULL || checkpoint.owner != arena ||
        checkpoint.offset > arena->offset) {
        return OA_INVALID_ARGUMENT;
    }

    arena->offset = checkpoint.offset;
    return OA_OK;
}

size_t oa_arena_capacity(const struct oa_arena *arena)
{
    return arena == NULL ? 0 : arena->capacity;
}

size_t oa_arena_bytes_used(const struct oa_arena *arena)
{
    return arena == NULL ? 0 : arena->offset;
}

size_t oa_arena_bytes_remaining(const struct oa_arena *arena)
{
    return arena == NULL ? 0 : arena->capacity - arena->offset;
}

enum oa_status oa_pool_create(size_t block_size, size_t block_count,
                              size_t alignment,
                              const struct oa_options *options,
                              struct oa_pool **out_pool)
{
    if (out_pool == NULL || block_size == 0 || block_count == 0) {
        return OA_INVALID_ARGUMENT;
    }

    enum oa_status status = validate_alignment(alignment);
    if (status != OA_OK) {
        return status;
    }

    if (block_size > SIZE_MAX - (alignment - 1)) {
        return OA_OUT_OF_MEMORY;
    }
    size_t stride = (block_size + (alignment - 1)) & ~(alignment - 1);
    if (block_count > SIZE_MAX / stride) {
        return OA_OUT_OF_MEMORY;
    }
    size_t storage_bytes = stride * block_count;
    if (storage_bytes > SIZE_MAX - (alignment - 1)) {
        return OA_OUT_OF_MEMORY;
    }
    if (block_count > SIZE_MAX / sizeof(size_t)) {
        return OA_OUT_OF_MEMORY;
    }

    struct oa_allocator allocator;
    status = resolve_allocator(options, &allocator);
    if (status != OA_OK) {
        return status;
    }

    struct oa_pool *pool = allocator.alloc(allocator.context, sizeof(*pool));
    if (pool == NULL) {
        return OA_OUT_OF_MEMORY;
    }

    unsigned char *occupied = allocator.alloc(allocator.context, block_count);
    if (occupied == NULL) {
        goto err_pool;
    }
    memset(occupied, 0, block_count);

    size_t *free_stack =
        allocator.alloc(allocator.context, block_count * sizeof(*free_stack));
    if (free_stack == NULL) {
        goto err_occupied;
    }
    for (size_t i = 0; i < block_count; i++) {
        free_stack[i] = block_count - 1 - i;
    }

    unsigned char *raw =
        allocator.alloc(allocator.context, storage_bytes + (alignment - 1));
    if (raw == NULL) {
        goto err_free_stack;
    }

    pool->allocator = allocator;
    pool->storage = align_pointer(raw, alignment);
    pool->raw_storage = raw;
    pool->occupied = occupied;
    pool->free_stack = free_stack;
    pool->block_size = block_size;
    pool->stride = stride;
    pool->block_count = block_count;
    pool->alignment = alignment;
    pool->in_use = 0;
    pool->free_count = block_count;
    *out_pool = pool;
    return OA_OK;

err_free_stack:
    allocator.free(allocator.context, free_stack);
err_occupied:
    allocator.free(allocator.context, occupied);
err_pool:
    allocator.free(allocator.context, pool);
    return OA_OUT_OF_MEMORY;
}

void oa_pool_destroy(struct oa_pool *pool)
{
    if (pool == NULL) {
        return;
    }

    struct oa_allocator allocator = pool->allocator;
    allocator.free(allocator.context, pool->raw_storage);
    allocator.free(allocator.context, pool->occupied);
    allocator.free(allocator.context, pool->free_stack);
    allocator.free(allocator.context, pool);
}

enum oa_status oa_pool_alloc(struct oa_pool *pool, void **out_ptr)
{
    if (pool == NULL || out_ptr == NULL) {
        return OA_INVALID_ARGUMENT;
    }
    if (pool->free_count == 0) {
        return OA_EXHAUSTED;
    }

    size_t index = pool->free_stack[--pool->free_count];
    pool->occupied[index] = 1;
    pool->in_use++;
    *out_ptr = pool->storage + index * pool->stride;
    return OA_OK;
}

enum oa_status oa_pool_free(struct oa_pool *pool, void *ptr)
{
    if (pool == NULL) {
        return OA_INVALID_ARGUMENT;
    }
    if (ptr == NULL) {
        return OA_INVALID_FREE;
    }

    uintptr_t address = (uintptr_t)ptr;
    uintptr_t base = (uintptr_t)pool->storage;
    if (address < base) {
        return OA_INVALID_FREE;
    }
    uintptr_t offset = address - base;
    if (offset % pool->stride != 0) {
        return OA_INVALID_FREE;
    }
    uintptr_t index = offset / pool->stride;
    if (index >= (uintptr_t)pool->block_count) {
        return OA_INVALID_FREE;
    }
    if (pool->occupied[index] == 0) {
        return OA_INVALID_FREE;
    }

    pool->occupied[index] = 0;
    pool->in_use--;
    pool->free_stack[pool->free_count++] = (size_t)index;
    return OA_OK;
}

enum oa_status oa_pool_reset(struct oa_pool *pool)
{
    if (pool == NULL) {
        return OA_INVALID_ARGUMENT;
    }

    memset(pool->occupied, 0, pool->block_count);
    for (size_t i = 0; i < pool->block_count; i++) {
        pool->free_stack[i] = pool->block_count - 1 - i;
    }
    pool->free_count = pool->block_count;
    pool->in_use = 0;
    return OA_OK;
}

size_t oa_pool_block_size(const struct oa_pool *pool)
{
    return pool == NULL ? 0 : pool->block_size;
}

size_t oa_pool_capacity(const struct oa_pool *pool)
{
    return pool == NULL ? 0 : pool->block_count;
}

size_t oa_pool_in_use(const struct oa_pool *pool)
{
    return pool == NULL ? 0 : pool->in_use;
}

size_t oa_pool_available(const struct oa_pool *pool)
{
    return pool == NULL ? 0 : pool->block_count - pool->in_use;
}
