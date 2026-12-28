# MPLC Architecture

MPLC is a portable IEC 61131-3 runtime written in C. A host-side compiler lowers ST, IL, LD, FBD, and SFC sources (via PLCopen XML or native text) into a common IR, then emits portable `.mplc` bytecode executed by a lightweight VM on MCUs and Linux.

## IEC 61131-3 language coverage

**Structured Text** implements the language: all elementary types (BOOL, SINT..LINT, USINT..ULINT, BYTE..LWORD, REAL/LREAL, TIME/DATE/TOD/DT, STRING, CHAR), derived types (enumerations, subranges, aliases, multi-dimensional arrays, structures), all literal forms, IEC operator precedence with `**`, the full statement set (IF/ELSIF, CASE with subranges, FOR/BY, WHILE, REPEAT, EXIT, CONTINUE, RETURN), user FUNCTION and FUNCTION_BLOCK POUs (formal and non-formal invocation, `=>` outputs, EN/ENO on call statements, VAR_IN_OUT copy-in/out), the standard function library (`*_TO_*` conversions, TRUNC, ABS/SQRT/LN/LOG/EXP/trig/ATAN2/EXPT, MIN/MAX/LIMIT/SEL/MUX, SHL/SHR/ROL/ROR, LEN/LEFT/RIGHT/MID/CONCAT/INSERT/DELETE/REPLACE/FIND, date/time arithmetic), the standard FBs, all VAR block kinds, CONSTANT folding, RETAIN persistence, and `%I`/`%Q`/`%M` direct addressing. Frontend: lexer `compiler/frontend/st/st_lexer.c`, parser `compiler/frontend/st/st_parser.c`.

**Ladder Diagram** supports NO/NC contacts, P/N transition-sensing contacts and coils (lowered to hidden R_TRIG/F_TRIG instances), normal/negated/set/reset coils, jumps to labelled rungs, conditional RETURN, EN/ENO block gating, nested input OR branches, output branches, and the standard FB set. Unknown block types and undeclared variables are hard compile errors.

**Memory model:** every variable lives in the single data segment. FUNCTION locals are statically allocated (recursion is rejected, per the standard); FUNCTION_BLOCK instances are data-segment blocks addressed instance-relative inside the FB body (`CALL_FB` sets the instance base register). Variable initializers run in a hidden `__INIT` POU executed once at load; RETAIN ranges are restored after init and saved each cycle through the HAL retain area.

**Not yet implemented:** WSTRING/WCHAR, CONFIGURATION/RESOURCE/TASK source declarations (the linker emits one cyclic task bound to the first PROGRAM), REF_TO, OOP extensions, namespaces, and full PLCopen TC6 LD interchange geometry.

## Layers

1. **Compiler frontends** — language parsers produce typed IR (`compiler/common/ir.h`).
2. **Semantic analyzer** — symbol tables, type checks (`compiler/semantic/`).
3. **Codegen** — IR → stack bytecode (`compiler/codegen/`).
4. **Linker** — `.mplc` package builder (`compiler/linker/`).
5. **Runtime VM** — opcode interpreter (`runtime/core/vm.c`).
6. **Scheduler** — cyclic task execution (`runtime/core/scheduler.c`).
7. **I/O mapping** — `%I/%Q/%M` indices bound via HAL (`runtime/io/`).
8. **Standard library** — native IEC FBs (`runtime/stdlib/`).
9. **HAL** — platform contract (`hal/include/mplc_hal.h`).
10. **Motion** — PLCopen-inspired MC FBs (`runtime/motion/`), motion engine, and Motion HAL (`hal/include/mplc_motion_hal.h`). See [motion-hal.md](motion-hal.md).

ST text supports `//` line comments, `(* block *)` comments, and `#` line comments (useful for file headers).

## Package format

Binary `.mplc` files use little-endian layout defined in `schema/mplc_abi.h`:

- Header + section table
- CODE, DATA, SYMTAB (POU descriptors), IOMAP, TASKS, optional SFC/FBINST

On big-endian targets (NetBurner MOD54415), the loader applies endian helpers from `schema/mplc_endian.h`.

## Package validation and execution limits

`mplc_loader_parse` rejects images whose sections, POU code ranges, I/O data offsets or RETAIN ranges fall outside the package, using overflow-safe arithmetic on 32-bit targets. `mplc_runtime_load_package` also rejects packages needing more data or FB arena than the host allocated. Both checks happen before the running program is replaced, so a rejected reload leaves it running. If a later step fails (for example an initializer fault), no program is loaded.

While executing, the VM checks operands, jumps, calls and native FB instances against their bounds. A faulted cycle does not write outputs.

`mplc_runtime_config_t` has two optional instruction budgets, both 0 (unlimited) by default:

- `init_instruction_budget`: all initializer POUs of one load.
- `scan_instruction_budget`: all tasks of one cycle.

Nested FUNCTION and FUNCTION_BLOCK calls count against the same budget. Exhaustion is reported by `mplc_runtime_last_vm_result` as `MPLC_VM_ERR_BUDGET`. Budgets count instructions rather than time, so the same program and inputs always stop at the same instruction. They do not replace a hardware or host watchdog.

Measured cost of validation and bounds checks, compared with revision `e5fda33`:

| Measurement | Before | After |
|---|---|---|
| MOD54415 runtime code, `m68k-elf-gcc` 8.1 `-mcpu=54418 -O2` | 39,262 bytes | 40,908 bytes (+1,646) |
| MOD54415 static RAM | 2,142 bytes | 2,142 bytes |
| `st_iec_suite` scan, x86-64 GCC 13 `-O2` | 4.6 us | 5.4 us (about +15 to 20%) |

The checks run whether or not a budget is set. Scan time has not been measured on embedded hardware; measure it there before adopting this runtime on a target with a tight cycle.

## Ports

| Port | Path | Purpose |
|------|------|---------|
| Generic | `platforms/generic/` | Unit tests, simulation |
| Linux | `platforms/linux/` | POSIX reference runtime |
| Bare-metal | `platforms/baremetal/` | MCU template (RP2040-oriented stub) |
| NetBurner MOD54415 | `platforms/netburner/mod54415/` | NNDK 3.x / uC/OS-II (ColdFire) |

NetBurner firmware pulls `runtime/core/*.c` from the repo via the `nb_project` makefile `VPATH`—the on-target VM is the same sources as desktop builds, not a fork.

## Build

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build
```

Optional Qt IDE (requires Qt 6.8+):

```bash
cmake -B build_studio -DMPLC_BUILD_COMPILER=ON -DMPLC_BUILD_STUDIO=ON -DCMAKE_PREFIX_PATH=/path/to/Qt/6.8.3/msvc2022_64
cmake --build build_studio --config Release --target mplc_studio
```

Or use `tools/mplc-studio/scripts/build-mplc-studio.ps1` on Windows.

## Host tooling

### Command-line compiler

```bash
build/mplc compile program.st -o program.mplc
build/mplc inspect program.mplc
build/mplc_linux program.mplc 100   # Linux only
```

### MPLC Studio

Qt6 desktop app at `tools/mplc-studio/`:

- Embeds the same `compiler/` sources as `mplc.exe` (via `mplc_compiler` static library)
- Structured Text editor with syntax highlighting and instruction toolbox
- Ladder Diagram editor (**early development** — Qt Graphics View) with PLCopen XML persistence, variable table, and LD compiler integration

![MPLC Studio — Ladder Diagram](MPLC_Studio_Ladder.png)

Ladder support is **in early development**: the Studio editor (`tools/mplc-studio/app/src/ladder/`) and `compiler/frontend/ld/` can compile typical rungs, but branch nesting, layout edge cases, and language coverage are still being hardened. ST remains the recommended path for production use.

Ladder sources use a column-grid model and scene graph: elements snap to rung rows; input branches are OR regions (fork/join columns, optional nesting); output branches fork parallel coil legs. XML round-trips through `LadderPlcopenSerializer`; `ld_parser.c` in `compiler/frontend/ld/` lowers rungs to IR for codegen. ST export (`LadderStExporter`) is available for review but compile goes directly from ladder XML when you **Compile** a `.xml` project.

- Writes `<source>.mplc` next to the source file on compile
- HTTP upload/reboot to NetBurner firmware (`mplc_upload.html`, `mplc_reboot.html`)
- UDP device discovery, serial monitor (Qt SerialPort)

Windows installer: `tools/mplc-studio/scripts/build-mplc-studio-installer.ps1` (Inno Setup 6).

See [tools/mplc-studio/README.md](../tools/mplc-studio/README.md).

### NetBurner helpers

- `platforms/netburner/tools/mplc_to_carray.py` — embed a `.mplc` as `g_embedded_mplc[]` in C for firmware fallback

## Deployment models

| Model | Updates | When |
|-------|---------|------|
| HTTP upload | `.mplc` only | Normal ST program changes |
| Firmware reflash | Runtime + embedded fallback | VM/ABI changes, HAL, HTTP stack |
| Embed in firmware | Rebuild `embedded_mplc.c` + reflash | Default program baked into image |
