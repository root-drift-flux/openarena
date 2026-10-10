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
    oa_allocator allocator;
    unsigned char *buffer;
    unsigned char *raw_buffer;
    size_t capacity;
    size_t offset;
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

static oa_allocator resolve_allocator(const oa_options *options)
{
    oa_allocator allocator;

    if (options == NULL) {
        allocator.alloc = default_alloc;
        allocator.free = default_free;
        allocator.context = NULL;
        return allocator;
    }

    allocator = options->allocator;
    if (allocator.alloc == NULL) {
        allocator.alloc = default_alloc;
    }
    if (allocator.free == NULL) {
        allocator.free = default_free;
    }
    return allocator;
}

static oa_status validate_alignment(size_t alignment)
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
 * Advances raw to the next multiple of alignment using pointer arithmetic.
 * The padding is below alignment, so callers must reserve alignment - 1
 * extra bytes after raw.
 */
static unsigned char *align_pointer(unsigned char *raw, size_t alignment)
{
    return raw + alignment_padding(raw, alignment);
}

const char *oa_status_string(oa_status status)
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

oa_status oa_arena_create(size_t capacity, const oa_options *options,
                          oa_arena **out_arena)
{
    if (out_arena == NULL || capacity == 0) {
        return OA_INVALID_ARGUMENT;
    }
    if (capacity > SIZE_MAX - (OA_MAX_ALIGNMENT - 1)) {
        return OA_OUT_OF_MEMORY;
    }

    oa_allocator allocator = resolve_allocator(options);
    oa_arena *arena = allocator.alloc(allocator.context, sizeof(*arena));
    if (arena == NULL) {
        return OA_OUT_OF_MEMORY;
    }

    size_t backing_size = capacity + (OA_MAX_ALIGNMENT - 1);
    unsigned char *raw = allocator.alloc(allocator.context, backing_size);
    if (raw == NULL) {
        allocator.free(allocator.context, arena);
        return OA_OUT_OF_MEMORY;
    }

    arena->allocator = allocator;
    arena->raw_buffer = raw;
    arena->buffer = align_pointer(raw, OA_MAX_ALIGNMENT);
    arena->capacity = capacity;
    arena->offset = 0;
    *out_arena = arena;
    return OA_OK;
}

oa_status oa_arena_create_fixed(void *buffer, size_t capacity,
                                const oa_options *options, oa_arena **out_arena)
{
    if (buffer == NULL || capacity == 0 || out_arena == NULL) {
        return OA_INVALID_ARGUMENT;
    }

    oa_allocator allocator = resolve_allocator(options);
    oa_arena *arena = allocator.alloc(allocator.context, sizeof(*arena));
    if (arena == NULL) {
        return OA_OUT_OF_MEMORY;
    }

    arena->allocator = allocator;
    arena->buffer = (unsigned char *)buffer;
    arena->raw_buffer = NULL;
    arena->capacity = capacity;
    arena->offset = 0;
    *out_arena = arena;
    return OA_OK;
}

void oa_arena_destroy(oa_arena *arena)
{
    if (arena == NULL) {
        return;
    }

    oa_allocator allocator = arena->allocator;
    if (arena->raw_buffer != NULL) {
        allocator.free(allocator.context, arena->raw_buffer);
    }
    allocator.free(allocator.context, arena);
}

oa_status oa_arena_reset(oa_arena *arena)
{
    if (arena == NULL) {
        return OA_INVALID_ARGUMENT;
    }

    arena->offset = 0;
    return OA_OK;
}

oa_status oa_arena_alloc(oa_arena *arena, size_t size, size_t alignment,
                         void **out_ptr)
{
    if (arena == NULL || out_ptr == NULL || size == 0) {
        return OA_INVALID_ARGUMENT;
    }

    oa_status status = validate_alignment(alignment);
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

oa_status oa_arena_checkpoint_save(const oa_arena *arena,
                                   oa_arena_checkpoint *out_checkpoint)
{
    if (arena == NULL || out_checkpoint == NULL) {
        return OA_INVALID_ARGUMENT;
    }

    out_checkpoint->offset = arena->offset;
    out_checkpoint->owner = arena;
    return OA_OK;
}

oa_status oa_arena_rollback(oa_arena *arena, oa_arena_checkpoint checkpoint)
{
    if (arena == NULL || checkpoint.owner != arena ||
        checkpoint.offset > arena->offset) {
        return OA_INVALID_ARGUMENT;
    }

    arena->offset = checkpoint.offset;
    return OA_OK;
}

size_t oa_arena_capacity(const oa_arena *arena)
{
    return arena == NULL ? 0 : arena->capacity;
}

size_t oa_arena_bytes_used(const oa_arena *arena)
{
    return arena == NULL ? 0 : arena->offset;
}

size_t oa_arena_bytes_remaining(const oa_arena *arena)
{
    return arena == NULL ? 0 : arena->capacity - arena->offset;
}
