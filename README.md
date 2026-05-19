# SFMM Heap Allocator

SFMM Heap Allocator is a C implementation of a dynamic memory allocator. It provides `sf_malloc`, `sf_free`, `sf_realloc`, heap fragmentation reporting, and peak utilization reporting using an assignment-provided simulated heap interface.

## Features

- 16-byte aligned payload allocation.
- Prologue and epilogue heap initialization.
- Boundary-tag headers and footers with obfuscated metadata.
- Segregated free lists for free block management.
- Quick lists for recently freed small blocks.
- Block splitting, coalescing, and heap growth by page.
- Reallocation support for larger, smaller, and zero-size requests.
- Internal fragmentation and peak utilization metrics.
- Criterion tests for allocator behavior and list state.

## Requirements

- GCC with C99 support
- Make
- Criterion test framework
- A Unix-like shell environment for the provided Makefile

## Build

```bash
make
```

This creates:

```text
bin/sfmm
bin/sfmm_tests
```

Build with debug flags and diagnostic output:

```bash
make debug
```

Clean generated files:

```bash
make clean
```

## Run

Run the sample executable:

```bash
bin/sfmm
```

Run the test suite:

```bash
bin/sfmm_tests
```

## Project Structure

```text
include/      Public assignment headers and debug macros
src/          Allocator implementation and sample main program
tests/        Criterion tests for allocator behavior
lib/          Provided support object file used by the allocator
bin/          Generated executables, ignored by Git
build/        Generated object and dependency files, ignored by Git
Makefile      Build, debug, and clean targets
```

## Git Notes

Generated binaries, build objects, dependency files, logs, editor state, and OS files are intentionally ignored. The provided `lib/sfutil.o` file is intentionally kept trackable because the Makefile links against it.