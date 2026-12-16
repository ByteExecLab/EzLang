# Changelog

## v1.0.0

The first release of the embeddable EzLang engine.

### Language

- Postfix, stack-based execution with user-defined words, `while`, `for`,
  `if`/`else`, `break`, `continue` and `return`.
- Frame-local `let`/`set`, per-module global environments (`var`, `@name`,
  `! name`), tables, userdata and imported modules.
- A `word` defined inside a call is lexical to that call: it shadows a module
  word while the call runs and is gone when the call returns.
- `true` and `false` are the integers `1` and `0`, including in arithmetic.
- First-class quoted blocks: `quote ... end` creates a block value and `call`
  executes it; `array-map` maps an array with a block callback.
- Managed arenas and checked pointers: `arena-new`, `alloc`, `ptr-add`, `load`,
  `store`, `free` and `arena-free`; stale and out-of-bounds handles are refused.
- Explicit exceptions: `throw` sends any stack value to the nearest `catch`; runtime
  faults and sandbox/resource failures remain uncatchable.
- Named arena record helpers in `std/std_record.ez`: `record-new`, `record-get`,
  and `record-set` map field names to checked pointer offsets.
- JSON words `json-parse`/`json-stringify` map JSON values to tables, with nesting,
  string, container, and allocation limits shared by the interpreter and VM.
- Bounded core string and conversion words: `string-len/slice/find/contains/starts-with/ends-with/split/join/replace/trim` and `to-string/to-int/to-float` (byte-oriented, strict conversions, runtime limits enforced).
- VM-backed `EzRuntime` path (`EzExecutionBackend::VM`) with the same runtime lifecycle/API as the interpreter backend (initialize, repeated word calls, globals/modules, limits).
- EzRuntime::checkStack(n) / Stack::checkStack(n) for Lua-style host stack-capacity checks.
- Core type predicates: is-nil/is-bool/is-int/is-float/is-number/is-string/is-table/is-array/is-object/is-block/is-userdata/is-arena/is-pointer.
- Boolean literals (	rue/alse) are now real bool values (consistent with JSON booleans); numeric comparisons/arithmetic still accept bools as 0/1.

### Embedding

- `ezlang_core` holds the engine and never reads `argv`, opens a file, or writes
  to `std::cout`/`std::cerr`; the CLI (`ezlang_cli`) owns all host policy.
- `EzEngine`, `EzCompiledProgram`, `EzRuntime`, `EzError` and `EzHostIo` form the
  host boundary, with protected `pcallRun`/`pcallWord` entry points.
- Runtime limits for untrusted scripts: instruction budget, call depth, stack
  depth, table entries, string bytes, allocation budget and a cancellation hook,
  enforced by both engines. Quoted-block calls take a call-depth slot and quote
  evaluation spends an allocation unit.
- Host-controlled imports, native registration, stdio and userdata.

### VM

- The bytecode VM agrees with the interpreter on every script the test suite
  runs: **64/64 scripts, 0 recorded gaps**.
- Runtime limits are enforced on the VM as well as the interpreter, including
  quoted-block calls and quote allocation.
- Nested words, module environments, blocks-as-frames, tables, natives, quoted
  blocks, `call`, `array-map` and control flow all match the interpreter.

### Tooling

- `ctest` suite: 10/10 tests, including a parity test that fails when the two
  engines disagree.
- `ezlang --version` reports the release version.
- `examples/all.ez` runs end to end and produces identical output on the
  interpreter and `--vm`.

### Fixes since the pre-release tree

- Fixed the condition-first `while` form, which mis-collected its body.
- Made the VM honour runtime resource limits.
- Bound nested words per call on the VM and restored root-module globals.
- Made boolean literals integers on the VM, matching the interpreter.
- Added `start limit for name ... end`, a half-open counted loop with an `int`
  start and limit, on both engines.
- Fixed `break`/`continue` inside an `if` inside a `while` dropping the wrong
  number of block frames.
- Fixed the VM's `%` silently dropping non-int operands; it now refuses them,
  and a zero divisor, with the interpreter's messages.
- Added `const` on the VM as a module-global binding that `value ! name` refuses,
  and `trace` with byte-identical output on both engines.
- Removed the last engine-side writes to `std::cerr`.
