# EzLang

EzLang is a stack-based scripting language with postfix syntax and a host-first runtime model.
It is designed to stay small and explicit like a Forth-style language while becoming easy to embed like Lua.

The language keeps execution simple:
- values live on the stack
- words are the main callable unit
- control flow is explicit
- host applications control natives, imports, runtime limits, and error handling

---

## Current Direction

EzLang is moving toward this embedding model:

1. Compile a source chunk
2. Create a runtime from the compiled chunk
3. Register host functions and inject globals
4. Initialize the runtime once
5. Call words many times with protected or throwing calls

That keeps the language postfix and word-oriented while making the host API feel much closer to Lua.

---

## Core Concepts

- Stack-based execution
- Postfix notation
- Explicit control flow
- User-defined words
- Structured runtime errors
- Host-controlled native functions
- Host-controlled module loading
- Reusable runtime state
- Optional interpreter and VM backends

## API Docs

For the host-facing C++ API reference, see [docs/API.md](/docs/API.md).
For task-oriented integration guidance, see [docs/EMBEDDING.md](/docs/EMBEDDING.md).
For runnable examples covering basic calls, in-memory modules, sandboxing, tables, and userdata, see [examples/README.md](/examples/README.md).

---

## Language Features

### Control Flow
- `if / else / endif`
- `while / do / end`, with the condition before or after `while`
- `break / continue / return`

### Values
- `int`
- `double`
- `string` (supports `\a`, `\n`, `\t`, `\r`, `\b`, `\f`, `\v`, `\0`, `\\`, and `\"` escapes)
- `nil`
- tables
- userdata

`true` and `false` are integer literals (`1` and `0`), not a separate boolean type.
Host code may also pass a `bool` value through the C++ API.

Tables are **reference values**. `dup`, `let`, `set`, `@name` and passing a table to a
word all copy the *reference*, not the table: every copy points at the same table, so
writing through one is visible through the others. Use `table-copy` when you want a
separate table (its entries are new, its values are still shared).

```ezlang
[ 1 2 ]
dup 0 9 table-set       ; writes through the shared table
dup 0 table-get print   ; 9
dup 1 table-get print   ; 2 — both stack items are the same table
drop
```

### Variables
- per-module environments, each chained to a shared host/root environment
- `value var name` declares a module-local global and stores `value` in it, so `0 var x` is the same as `0 ! x`
- explicit global load with `@name`
- explicit global store with `value ! name`
- frame-local `let name`: binds into the frame of the call that runs it, and
  nowhere else — never a global, never another call, and a second `let` of the
  same name is an error (use `set`)
- frame-local update with `set name`: changes a local the frame can see, block
  frames included, and never falls back to a global
- bare identifier local reads from the current frame when a local exists; a
  bare name that is not a local resolves as a word, and a global is always read
  with `@name`

### Words
- define words with `word <name> <arity> ... end`
- call words by name
- a word defined at the top level belongs to its module and is collected before
  the program runs, so a word may call one defined further down the file
- a word defined inside a call belongs to that call: the call's other words can
  use it, it shadows a module word of the same name while the call runs, and it
  is gone when the call returns
- host applications can call words directly through the runtime API

### Debugging
- `print`
- `trace`
- `--dump-tokens`

---

## Quick Language Tour

For a runnable tour of the whole language, see [examples/all.ez](/examples/all.ez).
It produces identical output on the interpreter and `--vm`.

```ezlang
10 var counter

word square 1
    dup *
end

word classify 1
    dup 0 < if
        "negative" print
        return
    endif

    dup 0 = if
        "zero" print
        return
    endif

    "positive" print
end

@counter print
5 square print
-2 classify
0 classify
7 classify
```

Local variables inside a word:

```ezlang
word bump 1
    let x
    x 1 + set x
    x
end

5 bump print
```

Loops (both forms work, and both print `0 1 2`):

```ezlang
0 var i
while @i 3 < do
    @i print
    @i 1 + ! i
end

0 var j
@j 3 < while
    @j print
    @j 1 + ! j
do
end
```

Notes:
- every word call runs in a frame of its own, so `let`/`set` bind into that call
  and nowhere else: a word called twice gets two different `x`, a callee cannot
  read its caller's locals, and a local is gone when the call returns
- a call pops the frame it pushed however it leaves, errors included, so a
  failing call never leaves the frame stack deeper than it found it
- each frame records its word and call site; `Interpreter::callFrames()` gives
  a host the stack to inspect, and `frameDepth()` is how a test proves a call
  cleaned up
- an `if`/`else` branch and a `while` body run in a block frame of their own: a
  `let` inside one is gone after the `endif`, a loop body starts each iteration
  with the same bindings, and `set` inside a body still reaches the word's own
  binding. A callee sees none of them
- globals remain explicit through `@name` and `! name`
- each `EzRuntime` gets its own host environment and separate module environments by default
- hosts can intentionally share the host/root environment across runtimes with `setGlobalEnvironment(...)`

---

## Tables, Arrays, and Structs

Internally, EzLang now uses one table-like runtime type.
Current surface syntax still exposes array-style and struct-style literals:

Array-style table:

```ezlang
[ 10 20 30 ]
dup array-len print
dup 1 array-get print
1 99 array-set
dup 1 array-get print
drop
```

Struct-style table:

```ezlang
{ "name" "EzLang" "year" 2026 }
dup "name" struct-get print
dup "year" . print
"version" 1 struct-set
dup "version" struct-get print
drop
```

Notes:
- array indexing is currently 0-based
- struct literals currently use alternating key/value items
- `array-get`, `array-set`, `struct-get`, `struct-set`, and `.` are thin table helpers

Built-in collection words:

| Word | Stack effect | Notes |
| --- | --- | --- |
| `array-len` | `( table -- int )` | counts integer-keyed entries |
| `array-get` | `( table index -- value )` | errors when out of range |
| `array-set` | `( table index value -- table )` | `table` first, then `index`, then `value`; index must already exist |
| `array-push` | `( table value -- table )` | `table` first, then `value`; appends at the next integer key |
| `array-pop` | `( table -- value )` | removes and returns the last element |
| `array-del` | `( table index -- table )` | idempotent |
| `table-len` | `( table -- int )` | counts all entries |
| `table-has` | `( table key -- bool )` | key may be `int` or `string` |
| `table-keys` | `( table -- array )` | keys sorted ints first, then strings |
| `table-values` | `( table -- array )` | values in the same order `table-keys` uses |
| `table-get` | `( table key -- value )` | key may be `int` or `string`; missing key yields `nil` |
| `table-set` | `( table key value -- table )` | key may be `int` or `string`; adds or replaces |
| `table-del` | `( table key -- table )` | idempotent |
| `table-copy` | `( table -- table )` | shallow copy: new entries, shared values |
| `table-merge` | `( table other -- table )` | copies `other`'s entries into `table`; `other` wins on a shared key |

Example:

```ezlang
[ 10 20 ]
dup 30 array-push drop   ; the array itself is left on top
dup array-len print      ; 3
dup array-pop print      ; 30
drop

{ "name" "EzLang" }
dup "name" table-has print   ; 1
dup table-keys array-len print drop

; table-get / table-set work on any key type, so one word serves arrays and structs
{ "name" "EzLang" "year" 2026 }
dup "year" table-get print      ; 2026
dup "version" 1 table-set
dup "version" table-get print   ; 1
drop

; merge and copy
{ "a" 1 }
{ "b" 2 }
table-merge table-len print     ; 2
```

An empty literal is a table too: `[ ]` gives an empty table you can push into,
and `{ }` gives an empty struct.

## Standard Library

The CLI registers `sys-read-line`, `sys-read-int`, `sys-read-float`, `sys-write`,
and `sys-write-line` from `std/StdIo.cpp`.

Pure script helpers live in `std/` and are loaded with an include:

```ezlang
#"std/std_math.ez"

0 5 - abs print
3 7 max print
2 10 pow print
```

`std/std_math.ez` currently provides `abs`, `min`, `max`, `clamp`, `sign`,
`square`, `cube`, `is-even`, `is-odd`, `pow`, `gcd`, `lcm`, and `factorial`.

---

## Embedding EzLang

The intended embedding flow is:

```cpp
EzEngine engine;
auto program = engine.compile(source, "plugin.ez");

auto runtime = engine.createRuntime(program, EzRuntimeLimits{
    .instructionBudget = 100000,
    .maxCallDepth = 256,
    .cancelRequested = {},
    .maxStackDepth = 1024,
    .maxTableEntries = 10000,
    .maxStringBytes = 1024 * 1024,
    .maxAllocationBudget = 100000
});

runtime.registerHostFunction(
    "host-add",
    2,
    [](const std::vector<StackValue>& args) {
        return std::vector<StackValue>{
            std::get<int>(args[0]) + std::get<int>(args[1])
        };
    }
);

runtime.setGlobal("score", 42);
runtime.pcallInitialize();

auto values = runtime.callWord("update", { StackValue{1}, StackValue{2} });
auto protectedCall = runtime.pcallWord("tick");
```

### Engine and CLI are separate libraries

The build produces two libraries, and the split is the point:

| Target | Contents | Link it when |
| --- | --- | --- |
| `ezlang_core` | tokenizer, interpreter, VM, loader, `EzEngine`, `EzRuntime`, `EzHostIo`, `EzError` | always — this is the embeddable engine |
| `ezlang_cli` | argument parsing, filesystem imports, stdio wiring, error rendering | only for the `ezlang` executable |

`ezlang_core` never parses `argv`, never opens a file, and never writes to
`std::cout` or reads `std::cin`. `src/main.cpp` is a two-line forwarder to
`ezcli::runMain`, so an embedder links `ezlang_core` alone and supplies the
policy itself.

Text I/O crosses the boundary through `EzHostIo`:

```cpp
EzHostIo io;
io.write = [](const std::string& text) { my_log.append(text); };

EzEngine engine(EzEngineConfig{.hostIo = io});
```

With no sink installed the engine is silent — PRINT pops its value and writes
nothing — which is what an untrusted plugin host wants. See
[`docs/EMBEDDING.md`](docs/EMBEDDING.md) for the full guide.

### Main Embedding Types

- `EzEngine`: compiles source into a reusable program chunk
- `EzRuntime`: owns one interpreter instance and keeps runtime state alive
- `EzHostIo`: the host's output/input sink; empty by default, so the engine writes nothing
- `EzEnvironment`: table-backed host and per-module environments, isolated per runtime by default
- `EzRuntimeLimits`: instruction budget, max call depth, stack depth, table entry count, string size, aggregate allocation budget, and cancellation hook
- `EzCallResult`: protected-call result with `ok`, `values`, and optional error

### Host Integration Features

- register low-level native words with `registerNativeWord(...)`
- register easier host callbacks with `registerHostFunction(...)`
- inject and read globals with `setGlobal(...)` and `getGlobal(...)`
- inspect or replace the runtime global environment with `globalEnvironment()` and `setGlobalEnvironment(...)`
- protect top-level startup with `pcallInitialize(...)`
- call script words repeatedly with `callWord(...)`
- catch script failures without exceptions escaping the host by using `pcallWord(...)`

### Resource Limits

`EzRuntimeLimits` bounds both CPU and memory growth:

- `instructionBudget` and `maxCallDepth` stop runaway execution and recursion
- `maxStackDepth` bounds the value stack
- `maxTableEntries` bounds any single array or table
- `maxStringBytes` bounds any single string
- `maxAllocationBudget` bounds aggregate runtime-created table entries and concatenated string bytes per call cycle
- `cancelRequested` lets the host stop execution cooperatively

The same limits apply on the one-shot VM path: `EzEngine::runVm(...)` accepts
`EzRuntimeLimits`, enforces them in its dispatch loop, and builds the
interpreter that runs its native words with the same limits. Exceeding a limit
produces a normal runtime error through `pcallInitialize(...)`,
`pcallWord(...)`, or `runVm(...)`, so runaway scripts reach a deterministic
failure instead of growing without bound.

### Global and Module Environments

Each `EzRuntime` owns a host/root environment and one environment per resolved module by default.
Each module environment chains to the host environment through `EzEnvironment::parent`.
That means two runtimes created from the same compiled program do not share globals unless the host chooses to share the host environment.

`globalEnvironment()` returns the host environment, and `setGlobalEnvironment(...)` replaces it before initialization. `setGlobal(...)`, `getGlobal(...)`, and `hasGlobal(...)` use the root module's visible lookup path. New names are created in the host environment, while existing root-visible module bindings are updated in their owning module. `moduleEnvironment(name)` provides direct access to a specific module's own bindings, and `moduleNames()` / `rootModuleName()` expose the resolved module set and default host call context.

Unqualified host calls always start from the root module. They do not inherit the module of the last token executed during initialization.

Typical default behavior:

```cpp
auto runtimeA = engine.createRuntime(program);
auto runtimeB = engine.createRuntime(program);

runtimeA.setGlobal("score", 10);
runtimeB.setGlobal("score", 99);
```

If a host wants shared state, it can explicitly install one environment into multiple runtimes before initialization:

```cpp
auto sharedEnv = std::make_shared<EzEnvironment>();

runtimeA.setGlobalEnvironment(sharedEnv);
runtimeB.setGlobalEnvironment(sharedEnv);
```

### Userdata

EzLang includes userdata support for passing opaque host-owned values through the runtime.
This is intended for things like engine objects, handles, sockets, files, or game entities.

Typed helpers record the C++ type alongside the host-visible type name, so host functions can
check the incoming value before casting it:

```cpp
struct Player { int health = 100; };

auto player = std::make_shared<Player>();
runtime.setGlobalUserData("player", player, "Player");

runtime.registerHostFunction("player-heal", 1, [](const std::vector<StackValue>& args) {
    auto target = getUserData<Player>(args[0], "Player");
    target->health += std::get<int>(args[1]);
    return std::vector<StackValue>{StackValue{target->health}};
});

auto result = runtime.pcallWord("heal-player", {
    makeUserDataValue(player, "Player"),
    StackValue{15}
});
```

`isUserData<T>(...)`, `getUserData<T>(...)`, `setGlobalUserData<T>(...)`, and
`getGlobalUserData<T>(...)` are available on `EzRuntime` and `Interpreter`. Raw
`std::shared_ptr<void>` userdata remains supported for existing hosts.

Detailed behavior is documented in [docs/API.md](docs/API.md).

---

## Errors

EzLang reports structured load, tokenize, parse, and runtime errors.
CLI output includes the message, module, line, column, and source snippet when available.

Example:

```text
[ERROR]: runtime error encountered!
Message      : Unknown word 'foo'
Module       : example.ez
Line         : 3
Column       : 5
    foo bar baz
        ^
```

Embedded hosts can catch `EzException` directly or use protected runtime calls like `pcallWord(...)`.

---

## Modules and Imports

Includes are resolved at compile time through an import resolver:

```ezlang
#"std/std_math.ez"
```

- `#"path"` includes another module (the CLI resolves paths relative to the including file)
- each resolved module body runs once, so diamond includes and repeated includes do not repeat top-level side effects
- recursive include chains are a load error
- every token keeps the module it came from, so runtime and parse diagnostics name the right file, line, column and snippet

Embedded hosts install their own resolver through `EzEngineConfig`:

```cpp
EzEngine engine(EzEngineConfig{
    .nativeRegistrars = {},
    .importResolver = [](const std::string& fromModule, const std::string& importPath) {
        return EzLoadedModule{
            .moduleName = importPath,
            .source = virtualFileSystem.at(importPath)
        };
    }
});
```

The module name a resolver returns is the deduplication key: returning the same name for the
same file is what makes include-once work. A resolver that throws becomes a load error, and
compiling an include with no resolver configured fails with a load error naming the directive.

The CLI's error output has a shape editor integrations depend on, and
`ezlang_cli` exports the renderer so it can be tested:

```cpp
void ezcli::printEzError(const EzError& error, std::ostream& out);
```

`tests/cli_format_tests.cpp` pins the header line, the field labels, the snippet
and the numbered trace frames.

There is no default resolver, so the engine itself never opens a file: source
text for the root module comes from the host (`compile(source, name)`), and every
import goes through the resolver. `ezlang` is just such a host — it reads files
and resolves paths relative to the importing file, in `EzCli.cpp`.

### Module Scope, Exports, and Selective Imports

Every module gets its own `EzEnvironment`, with the shared host environment as its parent. A word executes in the environment of the module that defined it, not the caller's module. Same-named words and globals therefore remain independent.

A plain `#"path"` include retains the original visibility behavior: all words and module globals in the included dependency chain are visible to the including module. Its own definitions take precedence over imported names, and host bindings take precedence over imports. Host-provided native words are visible in every module.

Add an `export` directive to make visibility explicit. Once present, only the listed words and globals can be imported:

```ezlang
export { square, version }

3 var version
word square 1
    dup *
end
```

Use a selective import to expose only chosen exported names:

```ezlang
import { square } from "std/std_math.ez"
5 square print
```

Names omitted by `export` or by a selective `import` produce normal unknown-word or undefined-global errors. Directives occupy one source line. A selective import exposes only that module's listed bindings; it does not re-export the dependency's own imports.

Multiple directives for the same module are additive: a later plain include exposes that module's full export set even if an earlier directive selected only a few names. If two different imported modules expose the same name, lookup fails with an ambiguity error instead of silently choosing one; use a selective import or a module-qualified call to disambiguate.

Hosts can inspect module state and call same-named words unambiguously:

```cpp
auto env = runtime.moduleEnvironment("std/std_math.ez");
auto value = runtime.callWordInModule("plugin.ez", "update", { StackValue{1} });
auto result = runtime.pcallWordInModule("plugin.ez", "tick");
```

---

## Building

### Requirements
- C++20 compiler
- CMake
- v1 support: Linux (CI) and Windows/MinGW (tested locally). Other platforms
  have not been tested; the engine itself has no platform-specific code.

### Build

```bash
cmake -S . -B build
cmake --build build --config Release
```

On Windows MinGW builds, the C++ runtime is linked statically and `libwinpthread-1.dll` is copied next to the executable. Use `-DEZLANG_STATIC=ON` to request a fully static link if your toolchain supports it; some bundled MinGW toolchains ship an incompatible static `libwinpthread.a`.

### Run

```bash
./ezlang example.ez
```

Token dump:

```bash
./ezlang --dump-tokens example.ez
```

VM path:

```bash
./ezlang --vm example.ez
```

Version:

```bash
./ezlang --version
```

### Tests

```bash
cmake -S . -B build -DEZLANG_BUILD_SMOKE_TESTS=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

The CTest suite covers three layers:

- `ezlang_embed_smoke` — the embedding surface end to end (modules, include-once, environments)
- `ezlang_runtime_tests` - `EzRuntime` itself: `pcallInitialize`, `pcallWord`, `pcallWordInModule`, root-module call context, defining-module state, additive imports, ambiguous-import errors, state hygiene after a failed call, and every runtime limit (instruction budget, call depth, stack depth, table entries, string bytes, allocation budget, host cancellation), including a runaway script that must be stopped promptly. The same limits are checked on the VM path, including call depth across nested calls, native table helpers, and a budget shared between VM literals and those helpers
- `ezlang_host_io_tests` — the host boundary: a runtime with no sink writes nothing, an installed `EzHostIo` receives PRINT and `sys-write*` output and feeds `sys-read-*`, and the CLI's `parseArgs`/`run` render usage and load errors with the right exit codes
- `ezlang_error_tests` — the error contract: load, tokenize, parse and runtime failures all arrive as one flat `EzError` (phase, message, module, line, column, snippet, trace), through the throwing entry points, `pcallRun` and `pcallWord` alike, including VM and host-function failures. Runtime errors also carry a word call trace, innermost first, with each caller's own position; the VM reports the token that produced the failing instruction, and a throwing host function is converted inside the call so the trace shows which script word was running
- `ezlang_embed_basic`, `ezlang_embed_modules`, `ezlang_embed_sandbox`, `ezlang_embed_values` — the runnable examples, which double as smoke tests

`ezlang_runtime_tests` prints one line per case and a `passed/total` summary, so a failure names the behaviour that broke. Language-level tests are `.ez` scripts in `tests/` compared against their `.out` files — `table_reference.ez` pins the reference semantics above, `table_helpers.ez` the collection words, and `empty_literals.ez` the empty `[ ]` / `{ }` literals.

---

## Design Goals

- small interpreter core
- explicit execution model
- host-controlled embedding surface
- predictable runtime behavior
- reusable runtimes instead of one-shot execution
- structured errors instead of process exits
- Lua-like embeddability without replacing EzLang syntax

---

## Roadmap

### Near Term
- more host integration patterns and embedding recipes
- more table helpers
- qualified module access and richer module tooling

### Mid Term
- closures: a word defined inside a call is lexical over *words*, not over the
  call's `let` bindings, and does not survive the call
- lexical locals in a finer grain than a block: `if`/`else` branches and loop
  bodies have their own scope, but a bare `{ ... }` group does not
- closures / upvalues
- VM parity with interpreter semantics
- bytecode caching for reusable chunks

### Longer Term
- richer standard library
- sandbox and capability controls
- self-hosting experiments
- optional optimizer / JIT work

---

## License

MIT License

---

## Contributing

EzLang is experimental and under active development.
Ideas, feedback, tests, and embedding use-cases are all helpful.
