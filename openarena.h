#ifndef OPENARENA_H
#define OPENARENA_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif /* __cplusplus */

/*
 * Allocator callbacks used for every allocation made by the library.
 * Both callbacks must be set, or both must be NULL; a NULL pair selects
 * malloc and free. Supplying exactly one callback is rejected with
 * OA_INVALID_ARGUMENT by the create functions, before any allocation.
 * The context pointer is passed to the callbacks unchanged. The callback
 * pair and context must stay valid for the lifetime of any object created
 * with them. The library never calls free with a NULL pointer.
 */
struct oa_allocator {
	void *(*alloc)(void *context, size_t size);
	void (*free)(void *context, void *ptr);
	void *context;
};

/*
 * Options copied by create functions. Passing NULL options selects the
 * default malloc/free allocator, as does an allocator pair with both
 * callbacks NULL. See struct oa_allocator for the pair rule. No pointer
 * to the options object is kept.
 */
struct oa_options {
	struct oa_allocator allocator;
};

enum oa_status {
	OA_OK = 0,
	OA_INVALID_ARGUMENT = -1,
	OA_OUT_OF_MEMORY = -2,
	OA_ALIGNMENT_INVALID = -3,
	OA_INVALID_FREE = -4,
	OA_EXHAUSTED = -5
};

/* Opaque bump arena. Not internally synchronized. */
struct oa_arena;

/* Opaque fixed-size slab pool. Not internally synchronized. */
struct oa_pool;

/*
 * Checkpoint value returned by oa_arena_checkpoint_save. owner identifies
 * the arena that produced the checkpoint; callers must treat it as opaque
 * data and pass the checkpoint back unchanged. A checkpoint is valid only
 * while that arena instance is alive. Do not reuse it after
 * oa_arena_destroy, oa_arena_reset, or when a new arena occupies the same
 * address; generation is not tracked.
 */
struct oa_arena_checkpoint {
	size_t offset;
	const struct oa_arena *owner;
};

/*
 * Returns a stable static string for each status value, or
 * "unknown status" for a value not listed in enum oa_status.
 */
const char *oa_status_string(enum oa_status status);

/*
 * Creates a library-owned arena with room for capacity bytes.
 * capacity must be nonzero. The control block and an aligned backing buffer
 * are allocated through options. On failure *out_arena is not modified.
 * OA_INVALID_ARGUMENT is returned when out_arena is NULL, capacity is zero
 * or so large that capacity plus alignment padding overflows size_t, or
 * exactly one allocator callback is NULL. OA_OUT_OF_MEMORY is returned when
 * an allocation fails.
 */
enum oa_status oa_arena_create(size_t capacity,
			       const struct oa_options *options,
			       struct oa_arena **out_arena);

/*
 * Creates an arena over a caller-provided buffer of capacity bytes.
 * buffer must be non-NULL, capacity must be nonzero, and buffer + capacity
 * must not wrap the address space. The allocator pair must be both set or
 * both NULL. Only the arena control block is allocated through options. The
 * caller must keep buffer alive and unmodified until oa_arena_destroy; the
 * buffer is never freed by the library. Alignment padding is computed from
 * the actual buffer address and counts against capacity, so any buffer
 * address is supported. On failure *out_arena is not modified.
 */
enum oa_status oa_arena_create_fixed(void *buffer, size_t capacity,
				     const struct oa_options *options,
				     struct oa_arena **out_arena);

/* Destroys an arena created by either create function. NULL is allowed. */
void oa_arena_destroy(struct oa_arena *arena);

/* Restores the bump offset to zero. Returns OA_INVALID_ARGUMENT when NULL. */
enum oa_status oa_arena_reset(struct oa_arena *arena);

/*
 * Allocates size bytes aligned to alignment and stores the address in
 * *out_ptr. Supported alignments are nonzero powers of two up to and
 * including 256. Memory is not zeroed. Returns:
 *   OA_INVALID_ARGUMENT when arena or out_ptr is NULL, or size is zero
 *   OA_ALIGNMENT_INVALID when alignment is zero, not a power of two, or
 *     greater than 256
 *   OA_EXHAUSTED when the arena does not have enough space
 * On failure the arena offset is unchanged and *out_ptr is not modified.
 */
enum oa_status oa_arena_alloc(struct oa_arena *arena, size_t size,
			      size_t alignment, void **out_ptr);

/*
 * Records the current offset and owning arena in *out_checkpoint.
 * Returns OA_INVALID_ARGUMENT when arena or out_checkpoint is NULL.
 */
enum oa_status
oa_arena_checkpoint_save(const struct oa_arena *arena,
			 struct oa_arena_checkpoint *out_checkpoint);

/*
 * Restores the arena offset to checkpoint.offset. The checkpoint must come
 * from arena and its offset must not exceed the current offset. Returns
 * OA_INVALID_ARGUMENT otherwise, leaving the arena unchanged. Repeated
 * rollback to the same checkpoint succeeds.
 */
enum oa_status oa_arena_rollback(struct oa_arena *arena,
				 struct oa_arena_checkpoint checkpoint);

/* Return 0 when arena is NULL. */
size_t oa_arena_capacity(const struct oa_arena *arena);
size_t oa_arena_bytes_used(const struct oa_arena *arena);
size_t oa_arena_bytes_remaining(const struct oa_arena *arena);

/*
 * Creates a pool of block_count blocks, each with block_size usable bytes,
 * aligned to alignment. block_size, block_count, and alignment must be
 * nonzero; alignment must be a power of two up to 256. The internal stride
 * is block_size rounded up to a multiple of alignment. Storage and metadata
 * are allocated through options. Returns OA_INVALID_ARGUMENT for NULL
 * required arguments, zero block_size/block_count, sizes whose padded or
 * multiplied totals overflow size_t, or exactly one allocator callback
 * being NULL; OA_ALIGNMENT_INVALID for invalid alignment; and
 * OA_OUT_OF_MEMORY for allocation failure. On failure *out_pool is not
 * modified.
 */
enum oa_status oa_pool_create(size_t block_size, size_t block_count,
			      size_t alignment,
			      const struct oa_options *options,
			      struct oa_pool **out_pool);

/* Destroys a pool. NULL is allowed. */
void oa_pool_destroy(struct oa_pool *pool);

/*
 * Returns one aligned block from the pool. Memory is not zeroed.
 * Returns OA_INVALID_ARGUMENT when pool or out_ptr is NULL, OA_EXHAUSTED
 * when no block is free, and OA_OK on success. On failure *out_ptr is not
 * modified.
 */
enum oa_status oa_pool_alloc(struct oa_pool *pool, void **out_ptr);

/*
 * Returns a block to the pool. Returns OA_INVALID_ARGUMENT when pool is
 * NULL. Returns OA_INVALID_FREE when ptr is NULL, is not the exact start of
 * a currently allocated block in this pool, or was already freed. On failure
 * the pool is unchanged. Once a block is allocated again, an old pointer to
 * it is indistinguishable from the new allocation; callers must not reuse
 * pointers after free or oa_pool_reset.
 */
enum oa_status oa_pool_free(struct oa_pool *pool, void *ptr);

/*
 * Marks all blocks free without zeroing block memory. Returns
 * OA_INVALID_ARGUMENT when pool is NULL.
 */
enum oa_status oa_pool_reset(struct oa_pool *pool);

/* Return 0 when pool is NULL. */
size_t oa_pool_block_size(const struct oa_pool *pool);
size_t oa_pool_capacity(const struct oa_pool *pool);
size_t oa_pool_in_use(const struct oa_pool *pool);
size_t oa_pool_available(const struct oa_pool *pool);

#ifdef __cplusplus
}
#endif /* __cplusplus */

#endif /* OPENARENA_H */
