# Benchmarks

`bench/bench_openarena.c` measures arena and pool allocation against an
equivalent `malloc`/`free` cycle. It is a regression and design check on one
machine, not a general comparison of allocators.

## Running

With Make:

```sh
make bench
make bench BENCH_RUNS=10
```

With CMake:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DOPENARENA_BUILD_BENCHMARKS=ON
cmake --build build --config Release
./build/openarena_bench 5
```

The run count is a positional argument from 1 through 100, with a default of 5.
The runner prints the compiler, whether optimization was enabled, the run count,
the cycle count per run, and one row per scenario. The CTest smoke test
`openarena_bench_smoke` runs the benchmark with one run. CI uses it on every
build-matrix platform.

For GCC and Clang, optimization is reported as `enabled` when `__OPTIMIZE__` is
defined and `disabled` otherwise. MSVC reports `not reported`.

## Methodology

- Each scenario runs `CYCLES = 200` cycles per timed run.
- The timed region covers the allocation loop, the frees, and one byte write per
  allocation. The write keeps the work observable. Each result also carries a
  checksum that is printed, so the work cannot be removed as dead code.
- Setup (arena and pool creation, pointer array allocation) is outside the timed
  region. Arena and pool destruction is also outside it.
- The reported time is the median over the requested runs. Operations are the
  number of allocations in one run.
- `ns_per_op` is the median time divided by the operation count. Arena scenarios
  count only allocations, and their reset is included in the timed region but
  does no per-object work. The `malloc` scenarios count one `malloc` and one
  `free` per operation. Pool scenarios count one `oa_pool_alloc` and one
  `oa_pool_free` per operation.
- The `malloc` equivalents do the same number of objects of the same size in the
  same order, and free them in reverse order. They do not reproduce the arena's
  alignment, since `malloc` returns memory with its own alignment.

## Scenarios

| Scenario | Work per cycle | Operations per run |
| --- | --- | ---: |
| `arena_burst_24_align8` | 4,096 arena allocations of 24 bytes at alignment 8, then reset | 819,200 |
| `malloc_burst_24` | 4,096 `malloc(24)` then `free` in reverse | 819,200 |
| `arena_burst_200_align64` | 2,048 arena allocations of 200 bytes at alignment 64, then reset | 409,600 |
| `malloc_burst_200` | 2,048 `malloc(200)` then `free` in reverse | 409,600 |
| `pool_32_align16` | 1,024 pool allocations of 32-byte blocks at alignment 16, then free all | 204,800 |
| `malloc_pool_32` | 1,024 `malloc(32)` then `free` in reverse | 204,800 |
| `pool_200_align256` | 1,024 pool allocations of 200-byte blocks at alignment 256, then free all | 204,800 |
| `malloc_pool_200` | 1,024 `malloc(200)` then `free` in reverse | 204,800 |

The arena is created with a 1 MiB capacity. Both pool scenarios use a 1,024-block
pool.

## Environment

- Date: 2026-12-28
- Machine: Intel Core Ultra 7 256V, 8 logical CPUs, x86_64
- OS: Linux 6.18.48-gentoo-llvm
- Compiler: GCC 15.3.0 (Gentoo Hardened 15.3.0 p8)
- Build: `make bench BENCH_RUNS=5`, which compiles with `-std=c11 -Wall -Wextra
  -Wpedantic -O2 -g`
- CPU frequency scaling was active and the system was not pinned, so absolute
  times will vary between sessions

## Recorded results

Output of one `make bench BENCH_RUNS=5` run on the environment above:

| Benchmark | Median ms | Operations | ns/op | Checksum |
| --- | ---: | ---: | ---: | ---: |
| `arena_burst_24_align8` | 2.103 | 819,200 | 2.57 | 104,546,304 |
| `malloc_burst_24` | 29.922 | 819,200 | 36.53 | 104,448,000 |
| `arena_burst_200_align64` | 1.943 | 409,600 | 4.74 | 52,748,232 |
| `malloc_burst_200` | 62.384 | 409,600 | 152.30 | 52,224,000 |
| `pool_32_align16` | 1.295 | 204,800 | 6.32 | 26,113,024 |
| `malloc_pool_32` | 10.939 | 204,800 | 53.41 | 26,112,000 |
| `pool_200_align256` | 1.807 | 204,800 | 8.83 | 26,113,024 |
| `malloc_pool_200` | 32.041 | 204,800 | 156.45 | 26,112,000 |

Ratios computed from the `ns/op` column of this run:

- 24-byte burst: arena 2.57 ns/op against `malloc` 36.53 ns/op, about 14 times
  faster
- 200-byte burst at alignment 64: arena 4.74 ns/op against `malloc` 152.30
  ns/op, about 32 times faster
- 32-byte pool at alignment 16: pool 6.32 ns/op against `malloc` 53.41 ns/op,
  about 8 times faster
- 200-byte pool at alignment 256: pool 8.83 ns/op against `malloc` 156.45 ns/op,
  about 18 times faster

The arena ratios overstate the gap in one way. The arena performs no per-object
free, so its cycle does less work than the `malloc` cycle it is compared with.
That is the design, and it is why the comparison is labeled as an equivalent
cycle rather than identical work.

A single-run measurement on the same machine (`./bench_openarena 1`, the same
workload as the CTest smoke test) reported different absolute values: for example 4.94 ns/op for the
24-byte arena burst and 64.42 ns/op for `malloc`. The ordering of arena against
`malloc` and of pool against `malloc` was the same in both runs. Compare
results only from the same session.

## Reproducing

```sh
make bench BENCH_RUNS=5
```

Record the compiler version, optimization status, CPU model, and run count
beside any result you quote.
