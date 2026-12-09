# Unreleased
- Signed arithmetic: `/` and `%` now emit `SDIV`/`SMOD` (PAW ints are signed; division rounds toward zero, matching the compile-time evaluator), and `>>` is an arithmetic shift (`SAR` for constant counts, `SHRR` + sign extension otherwise) instead of logical. Fixes wrong results for negative operands; see `tests/signed.paw`.
- Floating point: new `float` type (declarations, arrays, parameters, `-> float` returns), floating literals (`1.5`, `1e3`), `[float]`/`[int]` casts, `FADD`/`FSUB`/`FMUL`/`FDIV`/`FCMP` with automatic `I2F`/`F2I` conversions at mixed-type operations, assignments, declarations and returns, and `%f` printing in `pawv`. Float `%` has no opcode and truncates operands to int (`SMOD`, then back). All float emission is guarded by `NOSRY_NO_FLOAT`. See `tests/float.paw`.
- Register preservation: every function prologue now saves R1/R2/R13/R14 with `PUSHM` (after parameters are stored) and every return restores them with `POPM` before `RET`, so callers may hold values in those registers across calls.
- Memory operations: array zero-initialisation is a single `MEMSET`, whole-array assignment (`dst = src;`) copies with `MEMCPY` (min size when they differ), and array address calculation uses `LEA` for the base+offset step. See `tests/memops.paw`.
- Fixed the lexer never emitting the `ELSE` token, so `else` blocks were a syntax error.
- Integrated current NOSRY VM: `THROW` (OP_THROW) and the `SEC_EXCEPTIONS` exception table are now wired through PAW's `EMIT_*` instruction wrappers (`include/vm.h`), the bytecode writer (`src/dogma/walker.c` emits the section; empty until PAW gains try/catch syntax), and `pawv` (loads the section via `VM_import_stream`, reports it in `-d` disassembly, and distinguishes a clean HALT from faults such as an unhandled `THROW` via `VM_last_fault()`). Also exposed wrappers for NOSRY's other newer opcodes (frame-relative LDF/STF, CALL_REG/JMP_REG, PUSHM/POPM, SAR/SDIV/SMOD, LEA, MEMCPY/MEMSET, and the float ops). Pre-existing `.pawv` files without an exceptions section still load.
- Indirect control flow: function pointers (`funcptr f = add;`, reassignable, callable as `f(args)` via `CALL_REG`; a bare function name evaluates to its entry PC) and `switch` statements lowered to a RAM jump table dispatched with `JMP_REG` (bounds-checked, fall-through semantics, `break` exits, `continue` still targets the enclosing loop; sparse/negative case values fall back to a compare chain). See `tests/funcptr.paw` and `tests/switch.paw`.
- Frame pointers now use NOSRY's internal FP register instead of register R15: function locals/params are accessed with `LDF`/`STF` (word) and `STFB` for byte-packed char-array zeroing, array addresses are materialised with `GETFP`, and each callee installs its frame with `GETFP`/`ADDI`/`SETFP` in its prologue (frame size patched after compilation) while `CALL`/`RET` save and restore the caller's FP. Globals are addressed absolutely (base `RAM_SIZE-4`) rather than FP-relative, which also fixes `tests/test1.paw` and `tests/array.paw`: both previously read wrong slots inside functions (the old VM silently skipped the out-of-bounds LOAD); they now produce the correct values.

# v0.1.0  
- Refactored the SDL module and added compatibility with both SDL2 and SDL3.
- Fixed memory leaks in the SDL module.
- Added Debug and ASan build configurations.
- Improved the SDL module's renderer creation.

# v0.0.4  
- Added `while` loops.
- Added conditional control flow with `if` and `else`.
- Added `break` and `continue` statements.
- Added working array declarations, indexing, and size support.
- Increased VM stack and program memory capacities.
- Added bytecode generation and execution for arithmetic and expressions.
- Added bytecode disassembly support.
- Improved string-table ownership and cleanup, without which caused a segfault.

# v0.0.3  
- Added FFI support via Dyncall.
- Added `extern` and `lib` declarations for calling external library functions.
- Added FFI function signatures and argument/return type handling.
- Added type casting.
- Added shared-library module building and the SDL module.
- Improved printing of values returned by FFI calls.
- Added WASI/WASM support.

# v0.0.2  
- Added function decls, calls, parameters, and return values.
- Updated tests to use the newer function syntax.

# v0.0.1  
- Started the Paw compiler and lexer.
- Added the initial parser and AST via libnu.
- Added integer declarations, variables, assignments, and return statements.
- Added arithmetic expressions and basic printing.
- Added initial compiler and runtime tests.
- Added the Paw bytecode VM and the `pawv` executable.
