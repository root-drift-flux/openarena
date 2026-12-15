# openarena

A small C11 memory allocation library with two parts: a bump arena with aligned
allocation, checkpoints, rollback, and reset, and a fixed-size slab pool with
O(1) allocation, free, and invalid-free detection. Every library-owned
allocation goes through caller-selectable allocator callbacks.

## Features

- Bump arena over a library-owned buffer or a caller-owned fixed buffer
- Aligned allocation for every power of two from 1 through 256
- Checkpoints that rewind the arena to an earlier offset, with rejection of
  future offsets and checkpoints from other arenas
- Fixed-size slab pool with occupancy tracking, reset, and deterministic
  rejection of invalid, interior, foreign, and double frees
- Caller-selectable allocator callbacks, copied at creation time
- Explicit status codes for invalid arguments, invalid alignment, exhaustion,
  allocation failure, and invalid frees
- Accounting queries that return 0 for NULL handles
- No runtime dependencies. Standard C11 with no POSIX or Win32 headers in the
  library

## Requirements and portability

The supported baseline is a hosted ISO C11 implementation with 8-bit bytes and
`uintptr_t` available through `<stdint.h>`. The library refuses to compile
unless `CHAR_BIT` is 8 and `UINTPTR_MAX` is defined. The core source includes
only `<limits.h>`, `<stdint.h>`, `<stdlib.h>`, and `<string.h>`.

The CI workflow builds and tests the project with GCC and Clang on Linux, with
Clang on macOS, and with MSVC on Windows. A 32-bit Linux job is also included.

The library is not internally synchronized. Callers must provide external
synchronization if an arena or pool is shared between threads.

## Public API

Header: `openarena.h`. All public names use the `oa_` prefix.

```c
struct oa_allocator {
    void *(*alloc)(void *context, size_t size);
    void (*free)(void *context, void *ptr);
    void *context;
};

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

struct oa_arena;
struct oa_pool;

struct oa_arena_checkpoint {
    size_t offset;
    const struct oa_arena *owner;
};
```

### Status values

| Status | Meaning |
| --- | --- |
| `OA_OK` | Operation succeeded |
| `OA_INVALID_ARGUMENT` | A required pointer is `NULL`, a size is zero, or a checkpoint is invalid |
| `OA_OUT_OF_MEMORY` | An allocator callback failed, or a library-owned size overflowed |
| `OA_ALIGNMENT_INVALID` | Alignment is zero, not a power of two, or greater than 256 |
| `OA_INVALID_FREE` | Pool pointer is `NULL`, not a block start, foreign, or already free |
| `OA_EXHAUSTED` | A fixed-capacity arena or pool has no room |

`const char *oa_status_string(enum oa_status status)` returns a stable static
string, or `"unknown status"` for values outside the enumeration.

### Arena functions

| Function | Behavior |
| --- | --- |
| `oa_arena_create(capacity, options, &arena)` | Creates an arena that owns an aligned buffer of `capacity` bytes |
| `oa_arena_create_fixed(buffer, capacity, options, &arena)` | Creates an arena over a caller buffer that is never freed by the library |
| `oa_arena_destroy(arena)` | Frees the arena. Accepts `NULL`. Never frees a fixed buffer |
| `oa_arena_reset(arena)` | Sets the offset to zero |
| `oa_arena_alloc(arena, size, alignment, &ptr)` | Allocates aligned, uninitialized memory |
| `oa_arena_checkpoint_save(arena, &checkpoint)` | Records the current offset and owner |
| `oa_arena_rollback(arena, checkpoint)` | Restores an earlier offset from the same arena |
| `oa_arena_capacity`, `oa_arena_bytes_used`, `oa_arena_bytes_remaining` | Accounting getters, 0 for `NULL` |

### Pool functions

| Function | Behavior |
| --- | --- |
| `oa_pool_create(block_size, block_count, alignment, options, &pool)` | Creates a pool of aligned blocks |
| `oa_pool_destroy(pool)` | Frees the pool. Accepts `NULL` |
| `oa_pool_alloc(pool, &ptr)` | Returns one free block, or `OA_EXHAUSTED` |
| `oa_pool_free(pool, ptr)` | Returns a currently allocated block start to the pool |
| `oa_pool_reset(pool)` | Marks every block free without zeroing memory |
| `oa_pool_block_size`, `oa_pool_capacity`, `oa_pool_in_use`, `oa_pool_available` | Accounting getters, 0 for `NULL` |

Allocator options: passing `NULL` options uses `malloc` and `free`, as does
an allocator pair with both callbacks `NULL`. Supplying exactly one callback
is rejected with `OA_INVALID_ARGUMENT` before any allocation. The options
object is copied, so no pointer to it is retained.

See the header comments for the full contract of each function.

## Example

The program below is complete. It was compiled with
`-std=c11 -Wall -Wextra -Wpedantic -Werror` and run on the verification
machine:

```c
#include <stdio.h>

#include "openarena.h"

int main(void)
{
    struct oa_arena *arena = NULL;
    struct oa_pool *pool = NULL;
    void *scratch = NULL;
    void *block = NULL;
    struct oa_arena_checkpoint mark;
    enum oa_status status;

    status = oa_arena_create(4096, NULL, &arena);
    if (status != OA_OK) {
        printf("arena create: %s\n", oa_status_string(status));
        return 1;
    }

    status = oa_arena_alloc(arena, 100, 64, &scratch);
    printf("alloc 100 bytes: %s, used %zu\n", oa_status_string(status),
           oa_arena_bytes_used(arena));

    oa_arena_checkpoint_save(arena, &mark);
    status = oa_arena_alloc(arena, 32, 16, &scratch);
    printf("alloc 32 bytes: %s, used %zu\n", oa_status_string(status),
           oa_arena_bytes_used(arena));

    status = oa_arena_rollback(arena, mark);
    printf("rollback: %s, used %zu\n", oa_status_string(status),
           oa_arena_bytes_used(arena));
    oa_arena_destroy(arena);

    status = oa_pool_create(24, 2, 16, NULL, &pool);
    if (status != OA_OK) {
        printf("pool create: %s\n", oa_status_string(status));
        return 1;
    }

    oa_pool_alloc(pool, &block);
    status = oa_pool_alloc(pool, &scratch);
    printf("second block: %s\n", oa_status_string(status));
    status = oa_pool_alloc(pool, &scratch);
    printf("third block: %s\n", oa_status_string(status));

    status = oa_pool_free(pool, block);
    printf("free: %s, in use %zu\n", oa_status_string(status),
           oa_pool_in_use(pool));
    status = oa_pool_free(pool, block);
    printf("double free: %s\n", oa_status_string(status));

    oa_pool_destroy(pool);
    return 0;
}
```

Output on the verification machine:

```text
alloc 100 bytes: ok, used 100
alloc 32 bytes: ok, used 144
rollback: ok, used 100
second block: ok
third block: exhausted
free: ok, in use 1
double free: invalid free
```

## Building with CMake

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
cmake --install build --prefix /path/to/prefix
```

CMake options:

| Option | Default | Effect |
| --- | --- | --- |
| `OPENARENA_BUILD_TESTS` | ON at top level, OFF when embedded | Unit tests (`openarena_unit`) |
| `OPENARENA_BUILD_STRESS` | OFF | Stress test (`openarena_stress`), requires tests |
| `OPENARENA_BUILD_BENCHMARKS` | OFF | Benchmark runner, with smoke test `openarena_bench_smoke` when tests are on |
| `OPENARENA_BUILD_FUZZER` | OFF | libFuzzer target `fuzz_openarena`, requires Clang |
| `OPENARENA_WARNINGS_AS_ERRORS` | OFF | `-Werror` on GCC and Clang, `/WX` on MSVC |

The library target is `openarena` with alias `openarena::openarena`. The
install provides `openarena.h`, the static library, and
`openarenaConfig.cmake` with its version file.

Consumers:

```cmake
find_package(openarena 2.0 CONFIG REQUIRED)
target_link_libraries(your_target PRIVATE openarena::openarena)
```

`tests/package/` is a standalone project that builds a C11 consumer and a C++11
consumer against an installed prefix. Run it with:

```sh
cmake -S tests/package -B consumer-build -DCMAKE_PREFIX_PATH=/path/to/prefix
cmake --build consumer-build
./consumer-build/openarena_c_consumer
./consumer-build/openarena_cpp_consumer
```

## Building with Make

| Command | Purpose |
| --- | --- |
| `make all` | Build `libopenarena.a` |
| `make test` | Build and run the unit tests |
| `make stress` | Build and run the randomized stress test |
| `make bench` | Build and run the benchmark runner |
| `make fuzz` | Build the libFuzzer harness and run a bounded session |
| `make memcheck` | Run the unit tests and a bounded stress run under Valgrind |
| `make sanitize` | Run the unit and stress tests under ASan and UBSan |
| `make werror` | Build the tests, stress, and benchmark with `-Werror` |
| `make format-check` | Check formatting with `clang-format` |
| `make format` | Rewrite the sources in place with `clang-format` |
| `make tidy` | Run `clang-tidy` over the library, tests, harnesses, and consumers |
| `make clean` | Remove build outputs and the temporary fuzz corpus |

Variables: `STRESS_ARGS="0x12345678 100000"` selects the stress seed and step
count, `BENCH_RUNS=10` selects the benchmark sample count, and `FUZZ_TIME=5`
sets the bounded fuzzing time in seconds.

## Continuous integration

`.github/workflows/ci.yml` runs these jobs:

- `build-and-test`: GCC and Clang on Ubuntu, Clang on `macos-15-intel`, and MSVC
  on Windows. Release builds with tests, stress, benchmarks, and warnings as
  errors
- `sanitizers`: Clang with ASan and UBSan, Debug build with tests and stress
- `coverage`: GCC `--coverage -O0`, exact-count discovery of the library
  `.gcno` file, and a `.gcov` artifact
- `quality`: `make format-check`, `make tidy`, and `make werror`
- `fuzzing`: `make fuzz` for 5 seconds on a copy of the committed corpus
- `package-consumer`: install, then build and run the C and C++ consumers
- `linux-32-bit`: `-m32` build and tests with `gcc-multilib`

## Needs improvement

- `oa_arena_checkpoint` validation uses only the owning pointer and offset. A checkpoint is not safe across destroy, reset, or an arena reusing the same address; adding unique generations requires a public struct layout change.
- `oa_pool_free` cannot distinguish a stale pointer once its block has been allocated again. Per-block generations would add storage and complexity.
- Error statuses for impossible sizes are not fully consistent: `oa_arena_create` reports `OA_OUT_OF_MEMORY` for capacity overflow while `oa_arena_create_fixed` reports `OA_INVALID_ARGUMENT` for an address-space wrap.
- The static library is not built with position-independent code, so linking it into a shared library may require caller build flags.
- `.clang-tidy` excludes `clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling` because the Annex K replacements do not exist on glibc, musl, or macOS.

## Documentation

- [docs/DESIGN.md](docs/DESIGN.md): representation, invariants, algorithms, and
  error behavior
- [docs/TESTING.md](docs/TESTING.md): test layers, commands, fuzzing, stress,
  and CI
- [docs/BENCHMARKS.md](docs/BENCHMARKS.md): methodology and measured results

## Limitations

- Not thread-safe. No internal locking
- No growth or relocation of fixed arenas
- No destructors or finalization. Rollback and reset only rewind bookkeeping
- Memory is never zeroed by allocation, reset, or rollback
- Pool creation and reset take O(block_count) time
- Not a `malloc` replacement and does not interpose on `malloc`
- No variable-size free list, mmap, huge pages, or NUMA support

## License

openarena is released into the public domain under the Unlicense. See
[LICENSE](LICENSE).
