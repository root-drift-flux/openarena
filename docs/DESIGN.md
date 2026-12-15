# Design

openarena is a C11 library with two allocators. The arena is a bump allocator
over one contiguous byte range. The pool is a slab allocator of fixed-size,
aligned blocks. Both are opaque, both report status values explicitly, and both
route every library-owned allocation through a caller-selectable allocator
callback pair. This document describes the representation, the invariants the
code maintains, and the failure behavior.

## Scope

- Only power-of-two alignments from 1 through 256 are supported.
- Arena sizes are measured in bytes. Pool block sizes are measured in bytes.
- Memory is never zeroed by allocation, reset, or rollback.
- The library is not synchronized. Callers serialize access to each object.
- There is no `malloc` replacement, no interposition, and no OS virtual-memory
  API use.

## Allocator options

`struct oa_options` holds one `struct oa_allocator`: an `alloc(context, size)`
callback, a `free(context, ptr)` callback, and a `context` pointer.
`resolve_allocator` rejects options where exactly one callback is `NULL` with
`OA_INVALID_ARGUMENT`, before any allocation. When both are `NULL` it
substitutes `malloc` and `free`. The resolved pair is copied into the
object, so the options object does not need to outlive the create call.
The callback context must stay valid until the object is destroyed, because
destroy calls the stored free callback.

The library never calls `free` with `NULL`.

## Arena

### Representation

```c
struct oa_arena {
    struct oa_allocator allocator;
    unsigned char *buffer;      /* first usable byte, aligned for owned arenas */
    unsigned char *raw_buffer;  /* allocation to free, NULL for fixed arenas */
    size_t capacity;
    size_t offset;
};
```

An owned arena allocates `capacity + 255` bytes through the callback and sets
`buffer` to the first address that is a multiple of 256 inside that region.
Owned arenas therefore reserve up to 255 bytes that are never handed out. A
fixed arena stores the caller's pointer and leaves `raw_buffer` NULL.

`oa_arena_create` makes two allocator calls: one for the control block and one
for the backing buffer. If the second fails, the control block is freed before
returning. `oa_arena_create_fixed` makes one allocator call for the control
block.

### Invariants

- `0 <= offset <= capacity`.
- `capacity` is nonzero for every live arena.
- Every pointer returned by `oa_arena_alloc` lies in `[buffer, buffer + capacity)`
  and is aligned to the requested alignment.
- Bytes between `buffer + offset` and the end are unused.

### Allocation

For a valid size and alignment:

```text
position  = buffer + offset
padding   = (alignment - (position & (alignment - 1))) & (alignment - 1)
remaining = capacity - offset
fail when padding > remaining or size > remaining - padding
result    = position + padding, offset = offset + padding + size
```

`padding` is computed from the real address, so fixed buffers at any address are
supported. The padding is always less than `alignment`, which is at most 256. The
comparisons are written as subtractions from `remaining`, so they cannot overflow
for any `size` value including `SIZE_MAX`.

A failed allocation returns `OA_EXHAUSTED` and changes neither `offset` nor
`*out_ptr`. A zero size returns `OA_INVALID_ARGUMENT`. An unsupported alignment
returns `OA_ALIGNMENT_INVALID`. Argument checks run in this order: arena and
output pointer, size, then alignment.

### Checkpoints and rollback

A checkpoint is the pair `{offset, owner}`. Saving copies the current offset and
the arena address. Rollback succeeds when `owner` equals the target arena and
`checkpoint.offset <= offset`. On success the offset is set to the checkpoint
offset. Any other case returns `OA_INVALID_ARGUMENT` and leaves the arena
unchanged.

Rollback is not a general undo log. It rewinds bookkeeping only. Bytes that were
written remain in memory.

The library does not track reset epochs. After `oa_arena_reset`, a checkpoint
taken earlier is still accepted if its offset is not beyond the current offset.
Callers that need epoch safety must track it themselves. The unit tests cover
the case of a checkpoint taken before reset that lies beyond the new offset,
which is rejected.

### Reset and destroy

`oa_arena_reset` sets `offset` to zero and returns `OA_OK` for any non-NULL
arena. It does not change the buffer. Destroy frees the owned buffer when there
is one, then the control block. It never frees a fixed buffer. Destroying `NULL`
is a no-op.

## Pool

### Representation

```c
struct oa_pool {
    struct oa_allocator allocator;
    unsigned char *storage;     /* aligned start of block 0 */
    unsigned char *raw_storage; /* allocation to free */
    unsigned char *occupied;    /* one byte per block: 1 if allocated */
    size_t *free_stack;         /* indices of free blocks */
    size_t block_size;
    size_t stride;              /* block_size rounded up to alignment */
    size_t block_count;
    size_t alignment;
    size_t in_use;
    size_t free_count;
};
```

Block `i` starts at `storage + i * stride`. `stride` is a multiple of
`alignment`, and `storage` is aligned to `alignment`, so every block satisfies
the requested alignment.

### Creation

`oa_pool_create` validates `block_size` and `block_count` as nonzero, validates
the alignment, and then checks each product for overflow before any allocation:

1. `block_size + (alignment - 1)` must not overflow.
2. `stride = block_size` rounded up to `alignment`.
3. `block_count * stride` must not overflow.
4. `block_count * stride + (alignment - 1)` must not overflow.
5. `block_count * sizeof(size_t)` must not overflow.

Overflow returns `OA_INVALID_ARGUMENT` with no allocator call. After the checks,
creation makes four allocator calls, in this order: the control block, the
occupancy bytes, the free-index stack, and the raw storage. A failure at any step
frees everything allocated earlier, in reverse order, and leaves `*out_pool`
unchanged. The unit tests sweep an allocation failure at every one of these
points and check that the allocator sees no leaked blocks.

The free stack is initialized so that the first allocation returns block 0.
After reset it is initialized the same way.

### Allocation and free

`oa_pool_alloc` pops an index from `free_stack`, sets its occupancy byte to 1,
increments `in_use`, and returns `storage + index * stride`. When `free_count`
is zero it returns `OA_EXHAUSTED` and leaves `*out_ptr` unchanged. Allocation
and free are O(1).

`oa_pool_free` accepts a pointer only when all of these hold, in this order:

1. The pointer is not `NULL`.
2. The address is at or above `storage`.
3. `(address - storage)` is a multiple of `stride`.
4. The resulting index is below `block_count`.
5. The occupancy byte for that index is 1.

Any other case returns `OA_INVALID_FREE` and leaves the pool unchanged. Interior
pointers fail step 3. Pointers from other objects, such as other pools or stack
variables, cannot lie inside this pool's storage range, so they fail step 2 or
4. A double free fails step 5 because the first free cleared the occupancy
byte. The index is pushed
onto the free stack only after all checks pass, so the free stack cannot receive
a duplicate.

Because free pushes onto the stack, the most recently freed block is the next
one returned.

### Reset and destroy

`oa_pool_reset` clears all occupancy bytes, rebuilds the free stack, and sets
`in_use` to zero. It is O(block_count) and does not touch block memory. After a
reset, any previously returned pointer is no longer a valid argument to
`oa_pool_free` until it is allocated again.

`oa_pool_destroy` frees the raw storage, the occupancy bytes, the free stack,
and the control block, using the stored allocator. Destroying `NULL` is a no-op.

## Error behavior summary

| Operation | Failure | Status | State after failure |
| --- | --- | --- | --- |
| `oa_arena_create` | Allocator returns `NULL`, capacity overflows, or exactly one callback is `NULL` | `OA_OUT_OF_MEMORY` for allocator failure, otherwise `OA_INVALID_ARGUMENT` | Output pointer unchanged, no partial objects |
| `oa_arena_create_fixed` | Allocator returns `NULL`, buffer + capacity wraps the address space, or exactly one callback is `NULL` | `OA_OUT_OF_MEMORY` for allocator failure, otherwise `OA_INVALID_ARGUMENT` | Output pointer unchanged |
| `oa_arena_alloc` | Exhausted, invalid size or alignment | `OA_EXHAUSTED` when full; `OA_INVALID_ARGUMENT` or `OA_ALIGNMENT_INVALID` for arguments | Offset and output pointer unchanged |
| `oa_arena_rollback` | Wrong owner or future offset | `OA_INVALID_ARGUMENT` | Offset unchanged |
| `oa_pool_create` | Overflow, allocator failure, or exactly one callback is `NULL` | `OA_OUT_OF_MEMORY` for allocator failure, otherwise `OA_INVALID_ARGUMENT` | Output pointer unchanged, no partial objects |
| `oa_pool_alloc` | Exhausted | `OA_EXHAUSTED` when full; `OA_INVALID_ARGUMENT` for arguments | Output pointer unchanged |
| `oa_pool_free` | Invalid, foreign, interior, or double free | `OA_INVALID_FREE`; `OA_INVALID_ARGUMENT` for a NULL pool | Pool unchanged |

## Known limitations

- No thread safety.
- Fixed arenas cannot grow or relocate.
- No destructors. Rollback and reset do not run any object finalization.
- Owned arenas waste up to 255 bytes for base alignment.
- Pool creation and reset are O(block_count). Allocation and free are O(1).
- Pointer comparison uses `uintptr_t` on the addresses of distinct objects. This
  assumes a flat address space, which is true on the supported platforms.

## Tradeoffs

The arena is the simplest possible bump allocator. It has no per-allocation
headers, so the only overhead is padding. Its cost is that memory is reclaimed
only by reset or rollback, never by individual free.

The pool uses one byte of occupancy per block plus one `size_t` per free index.
A bitmap would use less memory, but a byte per block makes the double-free check
a single load without bit arithmetic. The free stack gives O(1) allocation and
free without scanning.

The design deliberately excludes variable-size allocation. Callers that need
general-purpose allocation should use `malloc` or another allocator.
