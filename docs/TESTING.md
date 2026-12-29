# Testing

The test suite combines deterministic unit tests, a seeded reference-model test,
a long randomized stress harness, a libFuzzer harness with a committed seed
corpus, sanitizer and Valgrind runs, coverage collection, installed-package
consumers, and formatting, static-analysis, and warnings-as-errors checks.

## Test layers

### Unit tests

`tests/test_openarena.c` contains 25 test functions. It includes only the
public `openarena.h` header and undefines `NDEBUG` so `assert` checks remain
active in Release builds. The tests cover:

- Status strings, including out-of-range values
- Argument handling: `NULL` handles, `NULL` output pointers, zero sizes, and
  invalid alignments (0, 3, 5, 6, 7, 12, 255, 257, 512, 1024, `SIZE_MAX`)
- Owned and fixed arena creation, custom allocators, copied options, and
  the allocator pair rule: both callbacks `NULL` selects `malloc`/`free`,
  exactly one `NULL` is rejected by every create function
- Every power-of-two alignment from 1 through 256 for arena and pool,
  including odd current offsets, exact fit, one byte short, and padding
  exhaustion
- Fixed buffers at skewed addresses from 0 to 17 bytes past a 256-byte boundary
- Arithmetic boundaries near `SIZE_MAX` using tiny buffers, so no large memory
  is requested
- Checkpoints: successful rollback, repeated rollback, future offsets, wrong
  owner, `NULL` checkpoints, and a checkpoint taken before reset
- Allocation-failure sweeps: every allocator call during arena and pool
  creation fails in turn, and the allocator must see every block freed
- Allocators that always return `NULL`, and checks that no non-NULL free is
  made for a failed allocation
- Arena and pool operations that must not allocate
- Pool free, reuse, reset, invalid frees, double frees, foreign-pool blocks,
  stack pointers, `NULL`, and interior pointers
- Pool and arena accounting before and after each operation

Failures print the failing expression and line, then abort.

### Reference model

The same file runs a seeded randomized command stream against a model of
arena offsets, live arena spans, checkpoints, and pool occupancy. Each run
executes 5,000 steps. The default run uses four fixed seeds. A seed can be
given on the command line:

```sh
./test_openarena
./test_openarena 0xc1839192
```

The model checks every returned pointer for alignment and non-overlap with live
blocks, every status against the documented rules, and the accounting getters
after each step. Failures print the seed that reproduces them.

### Stress harness

`tests/stress_openarena.c` runs randomized arena and pool operations. The
default is 2,000,000 steps with seed `0x9e3779b9`. The harness keeps:

- A fixed arena of up to 4,096 bytes at a random skew, or an owned arena of the
  same size
- Up to 512 live spans before a forced reset
- A pool of up to 64 blocks with a random block size, count, and alignment
- A foreign pool whose block must always be rejected by the main pool
- A foreign arena whose checkpoints must always be rejected

```sh
make stress
make stress STRESS_ARGS="0x12345678 100000"
```

Failures print the seed and the step number.

### Fuzz harness

`fuzz/fuzz_openarena.c` is a libFuzzer target built with
`-fsanitize=fuzzer,address,undefined`. The input format is:

- Six header bytes: arena skew, fixed or owned selector, arena capacity, pool
  block size, pool block count, and pool alignment selector
- A sequence of operations, at most 512. Each starts with a selector byte taken
  modulo 13. The selectors cover arena allocation, checkpoint save, rollback,
  reset, pool allocation, free, reset, pool recreation, invalid-alignment
  allocation, zero-size allocation, invalid creation arguments, and a full
  invariant check

Every status is checked against the rules, and arena spans and pool occupancy
are compared with the model after each operation. The harness writes no files.
Fixed buffers are static, so the harness does not allocate for them.

The seed corpus in `fuzz/corpus/` has seven files:

| File | Covers |
| --- | --- |
| `edge_alignments` | Alignments 0, 1, 2, 3, 4, 8, 256, and 512 |
| `exhaustion` | Arena and pool exhaustion |
| `rollback` | Checkpoint save and rollback, including future and wrong-owner cases |
| `double_free` | Repeated frees, recent-free reuse, and `NULL` frees |
| `interior_foreign` | Interior pointers and foreign-pool blocks |
| `random_stream_1`, `random_stream_2` | Random byte streams |

```sh
make fuzz FUZZ_TIME=10
```

`make fuzz` copies the corpus to `.fuzz-corpus` and runs against the copy, so
the committed seeds are never modified.

### Sanitizers and Valgrind

```sh
make sanitize
make memcheck
```

`make sanitize` rebuilds the unit and stress tests with ASan and UBSan, then
cleans. `make memcheck` runs the unit tests and a 20,000-step stress run under
Valgrind with full leak checking. Valgrind exits non-zero on any memory error
or on a definite or possible leak.

### Coverage

CI builds the library with GCC `--coverage -O0`, runs the tests, and requires
exactly one `openarena.c.gcno` file under the library build directory. It then
runs `gcov -b -c` and uploads the reports. The library measured 99.57 percent
line coverage (230 of 231 lines) and 100 percent branch coverage with GCC 15.3.0.
The single uncovered line is a defensive guard in `pool_create`. It rejects a
`storage_bytes` value above `SIZE_MAX - (alignment - 1)`, which cannot occur
because `storage_bytes` is a multiple of a power-of-two alignment.

### Installed-package consumers

`tests/package/` builds a C11 consumer and a C++11 consumer against an installed
prefix through `find_package(openarena 2.0 CONFIG REQUIRED)`. Both consumers run
arena and pool calls and check their results. The CI job installs the library
first.

The same project also builds `openarena_pic_probe`, a shared library that links
the installed static library, and the link fails when the library's objects are
not position independent. On Linux a non-PIC object cannot be linked into a
shared object, which is what this check detects. Toolchains that default to
`-fPIE` produce position-independent objects with or without the build flag.

### Formatting, static analysis, and warnings

```sh
make format-check
make tidy
make werror
```

`make format-check` runs `clang-format --dry-run --Werror` on every C and C++
source in the project. `make tidy` runs the checks in `.clang-tidy` over the
library, tests, stress harness, fuzz harness, benchmark, and consumers.
`make werror` rebuilds the tests, stress harness, and benchmark with `-Werror`.

## Commands

| Command | Layer |
| --- | --- |
| `make test` | Unit and model tests |
| `make stress` | Stress harness |
| `make bench` | Benchmarks |
| `make fuzz` | Bounded fuzzing |
| `make memcheck` | Valgrind on tests and a bounded stress run |
| `make sanitize` | ASan and UBSan on tests and stress |
| `make werror` | Warnings as errors |
| `make format-check` | Formatting |
| `make tidy` | Static analysis |
| `ctest --test-dir build -C Release` | Unit, stress, and benchmark smoke tests with CMake |

## CMake test names

- `openarena_unit`: unit and model tests
- `openarena_stress`: stress harness with its default seed and step count, when
  `OPENARENA_BUILD_STRESS=ON`
- `openarena_bench_smoke`: benchmark with one run, when benchmarks and tests are
  both enabled

## CI jobs

The workflow in `.github/workflows/ci.yml` runs:

- `build-and-test`: GCC and Clang on Ubuntu, Clang on `macos-15-intel`, and MSVC
  on Windows. Release builds with tests, stress, benchmarks, and warnings as
  errors
- `sanitizers`: Clang ASan and UBSan Debug build of the tests and stress harness
- `coverage`: GCC coverage build with exact-count `.gcno` discovery and a
  `.gcov` artifact
- `quality`: `make format-check`, `make tidy`, and `make werror`
- `fuzzing`: `make fuzz FUZZ_CC=clang FUZZ_TIME=60`
- `package-consumer`: install, then C and C++ consumers
- `linux-32-bit`: `-m32` build and tests

## Adding a check

Before relying on a new check, break the behavior it covers once and confirm
that the check fails. Then restore the file and confirm that the restored file
matches the original.
