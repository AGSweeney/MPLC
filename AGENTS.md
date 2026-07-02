# AGENTS.md

## Cursor Cloud specific instructions

MPLC is a host-compiled IEC 61131-3 toolchain plus a portable fixed-memory bytecode runtime, written in C (CMake, C99). See `README.md` and `docs/architecture.md` for the design.

### Services / products (Linux dev scope)

| Component | What it is | Build target | Run |
|-----------|-----------|--------------|-----|
| `mplc` | Host compiler CLI (ST/IL/LD/FBD/SFC → `.mplc`) | `build/compiler/mplc` | `mplc compile prog.st -o prog.mplc` / `mplc inspect prog.mplc` |
| `mplc_linux` | POSIX reference runtime that loads and executes a `.mplc` | `build/platforms/linux/mplc_linux` | `mplc_linux prog.mplc [cycles]` (silent; exit 0 = loaded + ran) |
| ctest suite | Compiler + runtime + MotionStack unit/e2e tests | (built with all) | `ctest --test-dir build` |

MPLC Studio (`tools/mplc-studio/`) is a Qt6 / Windows-MSVC desktop IDE and NetBurner MOD54415 firmware is a ColdFire/NNDK target — both are **out of scope on this headless Linux VM** (Studio is `MPLC_BUILD_STUDIO=OFF` by default).

### Configure / build (IMPORTANT — non-obvious flags required)

The repo is developed primarily on MSVC, so a plain `cmake -B build` fails on modern Linux Clang/GCC. Configure with these flags (no source changes needed):

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Debug \
  -DMPLC_NETBURNER_HOST_TEST=OFF \
  -DCMAKE_C_COMPILER=clang \
  -DCMAKE_C_FLAGS="-D_DEFAULT_SOURCE -fms-compatibility -Wno-error=implicit-function-declaration" \
  -DCMAKE_C_STANDARD_LIBRARIES="-lm"
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
```

Why each flag:
- `-D_DEFAULT_SOURCE` — `CMAKE_C_EXTENSIONS OFF` forces strict `-std=c99`, which hides POSIX `clock_gettime`/`usleep` used by `platforms/linux/hal_linux.c`.
- `-fms-compatibility` — `compiler/frontend/ld/ld_parser.c` calls `ld_branch_span` before its `static` definition; only MSVC-compat mode accepts this (hard error on both stock Clang and GCC otherwise).
- `-Wno-error=implicit-function-declaration` — several files rely on implicit declarations (e.g. `memset` without `<string.h>`), which Clang 16+ treats as errors.
- `-lm` — MotionStack (`sin`/`cos`/`sqrt`/`atan2`) needs libm explicitly linked on Linux.
- `MPLC_NETBURNER_HOST_TEST=OFF` — the NetBurner host smoke test links C++ hardware sources that don't build in the generic Linux config; it is not part of the Linux dev scope.

### Known pre-existing test failure (not an environment problem)

`ctest` reports 33/34 passing. `dips_to_leds_package` fails because `tests/runtime/test_dips_to_leds_package.c` reads a hardcoded absolute Windows path (`D:/MPLC/.../mod_dev70_dips_to_leds.mplc`) to an artifact that is not in the repo. This is a source defect independent of the environment.

### Lint

There is no dedicated linter/formatter config (no `.clang-format`/`.clang-tidy`). Compiler warnings from the build serve as the static-check signal.

### Quick end-to-end sanity check

```bash
./build/compiler/mplc compile tests/compiler/sample.st -o build/sample.mplc
./build/compiler/mplc inspect build/sample.mplc
./build/platforms/linux/mplc_linux build/sample.mplc 5   # exit 0 = success
```
