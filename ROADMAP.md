# EzLang Embeddable v1 Roadmap

## Summary
- Target a **C++-first embedded scripting engine for untrusted plugins**.
- Optimize for host control, predictable runtime behavior, and clean failure modes rather than language breadth.
- Keep the current interpreter as the semantic source of truth first; bring the VM to parity only after the embedding API and safety model are stable.

## Milestones
### M1. Engine Boundary and Error Model
- [x] Split the reusable engine from the CLI. `ezlang_core` holds the engine and never parses `argv`, opens a file, or touches `std::cout`/`std::cin`; `ezlang_cli` holds argument parsing (`EzCli.cpp`), filesystem imports, stdio wiring (`std/StdIo.cpp`, `std/StdIoHost.cpp`) and error rendering. `src/main.cpp` forwards to `ezcli::runMain`.
- [x] Text I/O crosses the boundary through `EzHostIo` (`write`, `readLine`, `isInteractive`). With no sink installed the engine is silent, so an embedded plugin cannot print over the host's console.
- [x] Replace all `std::exit` paths in parsing/loading/runtime with structured error returns or exceptions caught at the engine boundary.
- [x] Introduce a single host-facing error type with: phase, message, module, line, column, optional snippet, and word call trace.
- [x] Make source loading/import resolution host-provided by interface, with the current filesystem include loader retained only for the CLI. `ezlang_core` contains no file I/O and does not include `<filesystem>`: the root module's source comes from the host, every import goes to `EzImportResolver`, and path resolution (`ezcli::resolveImportPath`) plus reading (`loadSourceFile`) live in `EzCli.cpp`.

- [x] Structured error returns instead of exit paths. Nothing in the engine calls `std::exit`/`abort` or prints an error. Failures below the token cursor (stack, native words, table helpers) throw `EzRuntimeFailure`; the interpreter turns it into an `EzException` with module/line/column/snippet at its first boundary, and `validateBlocks` throws a positioned `Parse` error directly instead of the engine scraping the message. The VM and the bytecode compiler are wrapped too, so `runVm` has the same contract as the interpreter path. `tests/error_tests.cpp` pins every phase through both the throwing and protected entry points.

- [x] `EzError::trace`: runtime failures record the words that were running, innermost first, with each word's module, line and column. `CallScope` keeps the stack balanced through unwinding, and `ezcli` prints it as a `Trace:` block. Compile phases leave it empty.

- [x] The trace and the position reach the other two paths. The bytecode compiler records each instruction's token, so a VM failure names the line and column that produced it; and a host function that throws is converted inside the call, so the trace shows which script word was running when the host failed. A host that throws its own `EzException` keeps its phase, position and snippet untouched.

- [x] `EzRuntime::pcallRun()`: the whole program with the error as data, plus an `EzHostIo` overload that installs the sink first. All protected entry points now share one `protect(...)` helper, so a non-`std::exception` from a host word is caught and wrapped rather than escaping, and a top-level failure with no position of its own is reported at the last token the program ran.

Open in M1:
- A word's runtime error is reported at its call site, not at the failing token inside its body. The exact token is on the trace's innermost frame, and the error's own `line`/`column`/`snippet` are the same place, so a host reading either sees one position.
- ~~`Interpreter::printRuntimeErrorContext` still writes to `std::cerr` directly~~: the method was unused and has been deleted. The redefinition warning that also wrote to `std::cerr` is gone too; the engine is silent and the host renders `EzError` itself.

### M2. Proper Runtime Semantics
- [x] Real call frames for words in [`src/Interpreter.cpp`](src/Interpreter.cpp): each word call gets an isolated frame that records its word and call site, `if`/`while` bodies get a block frame chained to the call they run in, and `let`/`set` semantics are explicit — `let` binds into one frame and refuses a rebind, `set` changes a local it can see and never falls back to a global.
- [x] Variable lookup precedence for v1: the current call's locals (innermost block outward), then a word, then globals/imports by the module rules. Globals keep explicit syntax: `@name` reads, `value ! name` writes, so a local and a global of the same name never conflict.
- [x] Public "call word" entrypoint for hosts: `pcallWord` / `callWord` (and the module forms) work before and after `initialize()`, check arity, return every value left on the stack in order, pass tables by reference, and report a failure against the word's module with no borrowed line or column. Pinned by four runtime tests and documented in `docs/EMBEDDING.md`.
- [x] Lexical scope: `if`/`else` branches and loop bodies get their own block scope, and a `word` defined inside a call belongs to that call — visible to the call's other words, shadowing a module word while it runs, gone afterwards — instead of leaking into the module forever.
- Closures stay out of scope: a nested definition is lexical over *words*, not over the defining call's `let` bindings, and does not outlive the call.
- Keep current language surface mostly stable; do not add major new syntax until frame/local semantics are correct.

### M3. Embedding API v1
- [x] Delivered as `EzEngine`, `EzCompiledProgram`, `EzRuntime`, `EzError` / `EzRuntimeFailure` and `EzHostIo` (see `docs/API.md`). The sketch below used different names (`EzEngineConfig`, `EzCompiledScript`, `EzContext`, `EzResult<T>`); the capabilities are present under the shipped names.
- Add a host-facing API centered on four types:
    - `EzEngineConfig`: native registrations, import resolver, limits defaults, feature flags.
    - `EzCompiledScript`: compiled source/unit plus metadata.
    - `EzContext`: execution state, globals, stack, limits counters, host userdata.
    - `EzResult<T>` / `EzError`: uniform success/failure transport.
- Suggested C++ API shape:
    - `EzEngine engine(config);`
    - `auto script = engine.compile(source, moduleName);`
    - `auto ctx = engine.createContext();`
    - `ctx.setGlobal("name", value);`
    - `auto result = engine.run(script, ctx);`
    - `auto value = engine.call(ctx, "wordName", args);`
- Suggested native binding shape:
    - `using NativeFn = std::function<EzNativeResult(EzContext&, std::span<const EzValue>)>;`
    - Native functions receive explicit args, return explicit values/errors, and do not manipulate the raw VM stack directly.

### M4. Safety and Host Control
- [x] Add runtime limits required for untrusted scripts:
    - instruction budget
    - max call depth
    - max allocated memory / aggregate size
    - optional wall-clock cancellation hook
- [x] Make stdlib capabilities opt-in by module or binding group; no direct filesystem/process access from core language.
- [x] Move `sys-read-*` and `sys-write*` behind host-provided bindings so the host decides whether IO exists.
- [x] Ensure import resolution is fully host-controlled: no implicit disk access in embedded mode.

### M5. VM and Tooling
- [x] A parity test that can fail: `tests/parity_tests.cpp` (`ezlang_parity_tests`) runs every script under `tests/` on the interpreter and on the VM and compares what a host would see — the text written to the sink, or the failure's phase and message. Gaps used to be counted against an explicit list; that list is now empty, so the suite reports **63/63 scripts agree, 0 known gaps** and a disagreeing script fails outright.
- [x] Variables on the VM: `let`, `set`, `var`, `@name` and `value ! name` compile and run with the interpreter's rules — a call frame of its own, `let` refusing a rebind, `set` reaching only a local it can see, globals only through their explicit syntax. `var_initial_value.ez` moved to agreeing; the parity test also pins seven variable-mistake messages that both engines must refuse, so an agreeing count cannot hide a VM that accepts what the interpreter rejects.
- [x] Words on the VM: `word` defines, a bare name that names a word compiles to `CALL`, and `CALL`/`RET` push and pop a frame with a return address, an arity check and a call-depth limit. A body is compiled once, sits inline behind a `JUMP_FORWARD` that skips it, and ends with an explicit `RET` so a call can never fall out of its own body. Definitions are declared before the program runs, so a call may appear above the word it names. Five scripts moved to agreeing at once (`local_basic`, `local_scope_frames`, `local_shadows_global`, `global_runtime_lookup`, `global_word_reads_global`).
- [x] Control flow on the VM: `if`/`else`/`endif`, `while`/`do`/`end`, `break` and `continue`, plus the six comparisons and the stack shufflers (`dup`, `swap`, `drop`, `over`, `tuck`, `nip`). A condition is compiled in place and tested by `JUMP_IF_FALSE`; a loop's condition sits before its body and the body jumps back to it, so a loop's state is entirely in the instruction pointer. `break` jumps past the loop and `continue` to its condition, patched once the loop's end is known — the VM needs no loop state at all. Five more scripts agree: `if_basic`, `if_else_nested`, `negatives_compare`, `while_basic`, `while_break`.
- Found while pinning the messages: the interpreter accepted `continue` at the top level and silently did nothing, because its handler never raised the control signal that `execute()` refuses. Both engines now refuse it with the same words, and `break`'s message lost a stray `]`.
- [x] `return` on the VM: it compiles to the same `RET` that ends every body, so a return in the middle of a word needs nothing extra; at the top level it is refused with the interpreter's words. `return_classify.ez` agrees.
- [x] Native words on the VM: a bare name the host registered compiles to `NATIVE_CALL`, carrying its name in the constant table. The VM owns no natives — it hands the call to the interpreter that does, moving the stack across so a native's arguments and results land where both engines expect. `string_escapes.ez` agrees. This is also what tables need: every table helper is a native.
- [x] Tables on the VM: `[ ]` and `{ }` are a mark and a collection, as in the interpreter, so literals nest and a value already on the stack below the mark is left alone. `array-len`/`array-get`/`array-set`/`struct-get`/`struct-set` became opcodes rather than natives — the tokenizer gives them their own token types, so nothing can look them up in a host registry. Every table script agrees, and the accessors refuse in the interpreter's words. Five scripts closed: `collections`, `empty_literals`, `table_basic`, `table_helpers`, `table_reference`.
- [x] Blocks are frames on the VM, as they are in the interpreter: an `if` branch and a loop body each open one, so a `let` inside is gone when the block is left and fresh each time round a loop. `break`, `continue` and `return` drop the frames they jump out of. `block_scope.ez` agrees.
  - The frames are tracked by index, not assumed to be the top: the first version popped `m_frames.back()` on every leave, which took the program's own frame and lost the instruction pointer — seven scripts hung instead of failing. A trace of the instruction pointer found it.
- [x] Counted loops on both engines: `start limit for name <body> end` walks `start <= i < limit`, one step at a time, with an `int` start and limit. The interpreter binds a fresh copy of the variable in the body frame each iteration. The VM lowers the loop to existing blocks and jumps and adds one opcode, `FOR_SETUP`, which validates the two operands so it can refuse them in the interpreter's words. The counter and limit live in a hidden frame-local pair, the body gets a fresh frame per iteration, and `continue` jumps to the counter increment rather than the condition. `break` and `continue` now emit the `BLOCK_LEAVE`s for every frame opened since the loop began, which also fixes a frame leak when either appeared inside an `if` inside a `while`. Nine scripts agree: `for_basic`, `for_empty`, `for_continue`, `for_break`, `for_nested`, `for_scope`, `for_return`, `for_variable_copy`, `for_in_while`.
- [x] The last VM gaps: `%` checked its divisor before its types and silently dropped a non-int pair, so it could corrupt the stack without an error; it now refuses in the interpreter's words, with the type check first. `const` compiles to `GLOBAL_DEFINE_CONST`, is module-global like `var`, and `value ! name` refuses it with "Cannot assign to const". `trace` compiles to `TRACE` and renders through the same `Utils::traceText` as the interpreter, so the dump is byte-identical. Five scripts agree (`mod_basic`, `const_basic`, `const_in_word`, `trace_basic`, `trace_empty`) and both engines refuse the same modulo mistakes. Every token the tokenizer produces now compiles; the error contract test pins a context refusal instead (`return` outside a word).
- The parity test was measuring the wrong thing for includes: its script list was flat, so an included module like `left.ez` was never a candidate when the resolver had to find `common.ez`, and the shared leaf silently resolved to a missing file. `include_once.ez` looked like a VM gap when the test's own resolver was wrong. The list is recursive now, and the script count went 27 to 32 — five included modules that were never being checked. The interpreter and the VM now agree on `include_once.ez`, so the last include gap is gone.
- No known VM divergence: a nested `word` is bound per call on both engines (`lexical_words.ez`, `lexical_words_called_while_open.ez`, `lexical_words_across_modules.ez`), block frames start fresh on both (`block_scope.ez`), and a program that begins with an include keeps its own globals (`module_environments.ez`, `include_once.ez`).
- [x] Quoted blocks on both engines: `quote ... end` pushes an `EzBlockPtr`, `call` runs it on the shared stack in its defining module, `return` ends only the block, and stray `break`/`continue` inside a quote are refused even when it is never called. The VM compiles quotes to `PUSH_BLOCK`/`CALL_BLOCK` with a block table; quote evaluation spends an allocation unit and each block call takes a call-depth slot, with `array-map` in `std/std_array.ez` exercising the callback path (`quote_call.ez`).
- [x] Explicit exceptions on both engines: `try ... catch name ... end` catches a value sent by `throw`, binds the original value in the catch frame, and restores excess stack values to the try entry depth. Runtime faults, resource limits, cancellation and host failures remain uncatchable; parity covers nested handlers, throws across calls/quotes, and handler cleanup on loop control (`try_catch.ez`).
- [x] Managed arena memory on both engines: `EzArenaPtr` owns cells and `EzPointerPtr` is a weak, bounds-checked handle (`arena-new`, `alloc`, `ptr-add`, `load`, `store`, `free`, `arena-free`). Freed ranges can be reused with fresh allocation ids, stale handles never revive, arena cells are bounded, and only scalars/pointers can be stored to prevent ownership cycles (`memory.ez`). Named layouts and checked `record-new`/`record-get`/`record-set` helpers live in `std/std_record.ez` (`record_helpers.ez`, `entity_record.ez`).
- [x] Bounded JSON conversion on both engines: `json-parse` and `json-stringify` map between JSON-compatible EzLang values and text. Strict syntax, duplicate-key rejection, deterministic object ordering, cycle/type refusal, and size/table/allocation/depth limits are covered by parity and runtime tests (`json.ez`).
- [x] Bounded JSON conversion on both engines: `json-parse` maps JSON primitives, arrays, and objects to EzLang values; `json-stringify` deterministically serializes compatible values. Input/output strings, table entries, allocation units, nesting depth, duplicate keys, cycles, and unsupported value types are handled explicitly (`json.ez`).
- Keep interpreter execution as the reference implementation until tests prove VM parity.
- Expand only after the host API is stable:
    - compile once, run many
    - same errors and semantics as interpreter
    - same native-binding model
- Add bytecode caching only after parity and stable module identity are in place.

## Public APIs / Types to Add
- `EzValue`
    - wrap current runtime value variants and make it the host-visible value type.
- `EzError`
    - `phase`, `message`, `module`, `line`, `column`, `stackTrace`.
- `EzRuntimeLimits`
    - `instructionBudget`, `maxCallDepth`, `maxHeapObjects`, optional `deadline`/cancel callback.
- `EzImportResolver`
    - callback from module name/path to source text or structured load error.
- `EzNativeRegistry`
    - named host functions registered before compilation/execution.
- `EzContext`
    - per-run mutable state; globals, stack, counters, host userdata.
- `EzEngine`
    - owns compile/run/call operations and default configuration.

## Test Plan
- Parse/load/runtime errors never terminate the host process.
- Word calls create isolated frames and local variables do not leak across calls.
- Global injection from host works for read and write according to v1 rules.
- Import resolver can serve in-memory modules without touching the filesystem.
- Runtime limits stop infinite loops and runaway recursion deterministically.
- Native function failures return structured script-visible errors.
- Same script produces identical observable results in interpreter and VM modes before VM is considered production-ready.

## Assumptions
- v1 embedding target is **C++ only**; a C ABI is deferred until the C++ API settles.
- Priority is **untrusted plugin execution**, so safety and host control outrank syntax expansion.
- Interpreter remains the semantic reference first; VM-first execution is not required for v1.
- Large language features like classes, macros, package management, and JIT stay out of scope until the embedding contract is solid.
