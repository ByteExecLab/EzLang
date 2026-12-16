# EzLang

[![CI](https://github.com/ByteExecLab/EzLang/actions/workflows/cmake-single-platform.yml/badge.svg)](https://github.com/ByteExecLab/EzLang/actions/workflows/cmake-single-platform.yml)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![Version](https://img.shields.io/badge/version-1.0.0-blue)](CHANGELOG.md)

**A small, embeddable, stack-based scripting language with postfix syntax.**

EzLang stays as explicit as a Forth-style language while being as easy to embed
as Lua. Values live on the stack, words are the unit of execution, control flow
is written out, and the host keeps control of natives, imports, limits, and
errors.

```ezlang
word square 1
    dup *
end

5 square print          ; 25

word greet 1
    "Hello, " swap + print
end

"world" greet           ; "Hello, world"
```

| Property | Value |
| --- | --- |
| **Model** | Stack-based, postfix, word-oriented |
| **Engines** | Reference interpreter + bytecode VM |
| **Hosting** | C++ first: compile once, create runtimes, call words |
| **Safety** | Instructions, call depth, stack, tables, strings, allocation, cancellation |
| **Imports** | Host-controlled resolver; no file I/O in the core engine |
| **License** | MIT |

---

## Contents

- [Why EzLang](#why-ezlang)
- [Quick start](#quick-start)
- [Language guide](#language-guide)
  - [Stack and postfix](#stack-and-postfix)
  - [Values](#values)
  - [Variables and scope](#variables-and-scope)
  - [Words](#words)
  - [Control flow](#control-flow)
  - [Recovering from expected failures](#recovering-from-expected-failures)
  - [Tables, arrays, and structs](#tables-arrays-and-structs)
  - [Modules and imports](#modules-and-imports)
  - [Errors](#errors)
  - [Debugging](#debugging)
  - [Standard library](#standard-library)
- [Documentation](#documentation)
- [Embedding EzLang](#embedding-ezlang)
  - [Engine and CLI](#engine-and-cli)
  - [A minimal host](#a-minimal-host)
  - [Core types](#core-types)
  - [Host integration](#host-integration)
  - [Resource limits](#resource-limits)
  - [Global and module environments](#global-and-module-environments)
  - [Userdata](#userdata)
- [Examples](#examples)
- [Testing](#testing)
- [Design goals](#design-goals)
- [Roadmap](#roadmap)
- [License](#license)
- [Contributing](#contributing)

---

## Why EzLang

- **Small and predictable.** A stack, words, blocks, and explicit control flow.
- **Embeddable by design.** `ezlang_core` never parses `argv`, opens a file, or
  writes to the host's console.
- **Safe for untrusted scripts.** Every runtime limit is enforced by both engines.
- **Reusable runtimes.** Compile a chunk once, then create and call runtimes as
  often as the host needs.
- **Structured failures.** Load, tokenize, parse, and runtime errors arrive as
  one `EzError` with position, snippet, and a word call trace.
- **Two engines, one semantics.** The interpreter is the reference; the bytecode
  VM agrees with it on every script in the test suite.

---

## Quick start

### Requirements

- C++20 compiler
- CMake 3.31+

v1 is built and tested in CI on Linux and locally on Windows/MinGW. The engine
itself has no platform-specific code; other platforms have not been tested.

### Build

```bash
cmake -S . -B build
cmake --build build --config Release
```

On Windows MinGW builds the C++ runtime is linked statically and
`libwinpthread-1.dll` is copied next to the executable. Use
`-DEZLANG_STATIC=ON` to request a fully static link if your toolchain supports
it; some bundled MinGW toolchains ship an incompatible static `libwinpthread.a`.

### Run

```bash
./ezlang example.ez
```

| Flag | Purpose |
| --- | --- |
| `--vm` | Run the bytecode VM instead of the interpreter |
| `--dump-tokens` | Print the token stream |
| `--version` | Print the version |
| `--help` | Print usage |

For a runnable tour of the whole language, see
[`examples/all.ez`](examples/all.ez). It produces identical output on the
interpreter and `--vm`. Tests and the parity suite are covered in
[Testing](#testing).

---

## Documentation

| Document | Contents |
| --- | --- |
| [`docs/README.md`](docs/README.md) | Documentation index and reading paths |
| [`docs/API.md`](docs/API.md) | Host API reference: every public type and call |
| [`docs/EMBEDDING.md`](docs/EMBEDDING.md) | Embedding guide, limits, modules, and userdata |
| [`docs/ADVANCED_GUIDE.md`](docs/ADVANCED_GUIDE.md) | Advanced patterns: callbacks, arena records, linked structures, lifetimes, and limits |
| [`ROADMAP.md`](ROADMAP.md) | Milestones, design decisions, and future work |
| [`CHANGELOG.md`](CHANGELOG.md) | Release history |

---

## Language guide

### Stack and postfix

Arguments come before the word that consumes them. Everything is explicit:

```ezlang
1 2 + print             ; 3
10 3 - print            ; 7
2 8 * print             ; 16
10 3 % print            ; 1

1 2 dup print           ; 2  (the top is copied)
swap print              ; 1
print                   ; 2
```

### Values

| Type | Literals | Notes |
| --- | --- | --- |
| `int` | `42`, `-7`, `true`, `false` | `true` and `false` are `1` and `0` |
| `double` | `3.14`, `-0.5` | |
| `string` | `"hello"` | Supports `\a`, `\n`, `\t`, `\r`, `\b`, `\f`, `\v`, `\0`, `\\`, `\"` |
| `nil` | `nil`, `none` | |
| tables | `[ ... ]`, `{ ... }` | Arrays and structs share one runtime type |
| block | `quote ... end` | First-class code block (`EzBlockPtr` in C++); run it with `call` |
| arena | `arena-new` | Managed heap handle (`EzArenaPtr` in C++); allocate cells with `alloc` |
| ptr | `alloc`, `ptr-add` | Bounds- and lifetime-checked handle (`EzPointerPtr` in C++); `nil` is null |
| userdata | host only | Opaque C++ values passed by the host |

Host code may also pass a real `bool` value through the C++ API.

`print` renders strings in quotes (`"hello"`); use `sys-write-line` when you want
raw text. Comments in the examples show the value produced rather than the exact
byte stream.

**Tables, blocks, arenas, and pointers are reference values.** `dup`, `let`,
`set`, `@name`, and passing a value to a word copy the *handle*, not the object.
Every copy of a table points at the same data, so a write through one is visible
through the others; use `table-copy` when you want independent entries. A block
is a shared handle to its compiled body and defining module, not a closure over
the caller's locals. Copies of a pointer refer to the same cell, and copies of
an arena refer to the same heap.

```ezlang
[ 1 2 ]
dup 0 9 table-set       ; writes through the shared table
dup 0 table-get print   ; 9
dup 1 table-get print   ; 2 - both stack items are the same table
drop
```

### Variables and scope

| Form | Meaning |
| --- | --- |
| `value var name` | Declare a module-local global and store `value` (`0 var x` = `0 ! x`) |
| `@name` | Read a global explicitly |
| `value ! name` | Write a global explicitly |
| `let name` | Bind a frame-local in the current call; rebinding is an error |
| `set name` | Update a local visible from the current frame; never falls back to a global |
| `name` | Read a local if one exists, otherwise resolve as a word |

- Every module has its own environment, chained to a shared host/root
  environment.
- A bare name is looked up as a local first. Globals are always explicit:
  `@name` reads and `value ! name` writes.
- A word call runs in its own frame. A local exists only for that call, and a
  callee cannot read its caller's locals.
- An `if`/`else` branch, a `while` body and a `for` body run in a block frame. A
  `let` inside one is gone when the block ends, and each loop iteration starts
  fresh.

### Words

```ezlang
word square 1
    dup *
end

5 square print          ; 25
```

- `word <name> <arity> ... end` defines a word.
- A top-level word belongs to its module and is collected before the program
  runs, so it may call a word defined further down the file.
- A word defined inside a call belongs to that call. The call's other words can
  use it, it shadows a module word of the same name while the call runs, and it
  disappears when the call returns.
- A call pops its frame however it leaves, errors included.
- Hosts can call words directly through the runtime API.

### Control flow

| Form | Example |
| --- | --- |
| `if` / `else` / `endif` | `dup 0 < if "negative" print endif` |
| `while` / `do` / `end` | `while @i 3 < do @i print @i 1 + ! i end` |
| Condition-first loop | `@i 3 < while @i print @i 1 + ! i do end` |
| Counted loop | `0 10 for i i print end` |
| `break` / `continue` | Exit a loop or jump to its next iteration |
| `return` | Leave the current word or quoted block early |
| `try` / `catch` / `end` | Catch an explicit value thrown with `throw` |
| `throw` | Throw the top stack value to the nearest enclosing `catch` |
| `quote` / `end` | `quote 2 * end` pushes a block value |
| `call` | `3 quote 2 * end call print` runs a block (prints `6`) |

Both loop spellings are valid and print the same sequence:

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

A counted loop takes a start and an exclusive limit, both `int`, and a loop
variable that exists only inside the body. The variable is a fresh copy each
iteration, so changing it does not change the counter:

```ezlang
0 10 for i
    i print
end
```

`quote ... end` creates a block value; `call` pops it and runs its body on the
same stack. A block has its own locals and word scope but no closure over the
caller's locals, and `return` ends only the block:

```ezlang
quote 2 * end let twice
3 twice call print      ; 6
```

### Recovering from expected failures

Use `throw` for failures your script expects callers to handle. It pops any
value from the stack; the nearest `catch name` binds that exact value, unchanged:

```ezlang
try
    { "kind" "validation" "message" "health must be positive" } throw
catch problem
    problem "message" table-get print
end
```

A normal `try` body skips `catch`. A caught throw discards values pushed above
the stack depth at the start of `try`; values already consumed are not restored.
The catch binding is local to the catch body. Built-in runtime failures and
sandbox limits are not catchable—see the [advanced guide](docs/ADVANCED_GUIDE.md#recover-with-trycatchthrow)
for the exact boundary and examples.

### Managed memory

EzLang also has a small managed heap. An `arena` owns cells; an `alloc` returns
a `ptr` handle into that arena. Pointers are not numbers: they cannot be forged
from an integer, they stay inside the allocation that created them, and using
one after `free` or `arena-free` is refused instead of reading recycled memory.
Freed ranges can be reused, but old pointers never become valid again. Arena
cells hold scalar values and pointers (not owning tables or arenas), avoiding
script-created ownership cycles.

| Word | Stack effect | Notes |
| --- | --- | --- |
| `arena-new` | `( -- arena )` | Creates a heap; spends one allocation unit |
| `alloc` | `( arena size -- ptr )` | `size` cells, initialised to `nil`; spends `size` units |
| `ptr-add` | `( ptr offset -- ptr )` | Returns another handle in the same allocation; refuses out-of-bounds offsets |
| `store` | `( ptr value -- ptr )` | Writes a scalar or pointer cell and leaves the pointer for chaining |
| `load` | `( ptr -- value )` | Reads a cell through a live pointer |
| `free` | `( ptr -- )` | Invalidates that allocation; every handle into it becomes stale |
| `arena-free` | `( arena -- )` | Invalidates the heap and every pointer into it |
| `is-pointer` / `is-arena` | `( value -- bool )` | Type predicates; `nil` is the null pointer, so `?` tests for it |

```ezlang
arena-new let a
a 3 alloc let p
p 10 store drop
p 1 ptr-add 20 store drop

p load print              ; 10
p 1 ptr-add load print    ; 20
p is-pointer print        ; 1
```

Predicate names do not end in `?` because `?` is the tokenizer's own
zero-check token. Keep the arena reachable while its pointers are used: when
the last arena handle goes away, its pointers dangle.

For named record fields instead of numeric offsets, include
`std/std_record.ez` and use `record-new`, `record-get`, and `record-set`. See
the [advanced guide](docs/ADVANCED_GUIDE.md#use-named-layouts-instead-of-numeric-offsets)
and [`entity_record.ez`](examples/entity_record.ez).

### Tables, arrays, and structs

EzLang exposes array-style and struct-style literals over one internal table
type.

```ezlang
[ 10 20 30 ]
dup array-len print      ; 3
dup 1 array-get print    ; 20
1 99 array-set
dup 1 array-get print    ; 99
drop
```

```ezlang
{ "name" "EzLang" "year" 2026 }
dup "name" struct-get print    ; "EzLang"
dup "year" . print             ; 2026
"version" 1 struct-set
dup "version" struct-get print ; 1
drop
```

Notes:

- Array indexing is 0-based.
- Struct literals alternate key/value items.
- `array-get`, `array-set`, `struct-get`, `struct-set`, and `.` are thin table
  helpers.
- `[ ]` is an empty table you can push into; `{ }` is an empty struct.

#### Collection words

| Word | Stack effect | Notes |
| --- | --- | --- |
| `array-len` | `( table -- int )` | Counts integer-keyed entries |
| `array-get` | `( table index -- value )` | Errors when out of range |
| `array-set` | `( table index value -- table )` | `table` first, then `index`, then `value`; index must already exist |
| `array-push` | `( table value -- table )` | `table` first, then `value`; appends at the next integer key |
| `array-map` | `( table block -- table )` | Calls `block` for each element, in index order, and returns a new table; from `std/std_array.ez` |
| `array-pop` | `( table -- value )` | Removes and returns the last element |
| `array-del` | `( table index -- table )` | Idempotent |
| `table-len` | `( table -- int )` | Counts all entries |
| `table-has` | `( table key -- bool )` | Key may be `int` or `string`; yields `1` or `0` |
| `table-keys` | `( table -- array )` | Keys sorted: ints first, then strings |
| `table-values` | `( table -- array )` | Values in the same order `table-keys` uses |
| `table-get` | `( table key -- value )` | Key may be `int` or `string`; missing key yields `nil` |
| `table-set` | `( table key value -- table )` | Key may be `int` or `string`; adds or replaces |
| `table-del` | `( table key -- table )` | Idempotent |
| `table-copy` | `( table -- table )` | Shallow copy: new entries, shared values |
| `table-merge` | `( table other -- table )` | Copies `other`'s entries into `table`; `other` wins on a shared key |

```ezlang
[ 10 20 ]
dup 30 array-push drop   ; the array itself is left on top
dup array-len print      ; 3
dup array-pop print      ; 30
drop

{ "name" "EzLang" }
dup "name" table-has print     ; 1
dup table-keys array-len print ; 1
drop

; table-get / table-set work on any key type, so one word serves arrays and structs
{ "name" "EzLang" "year" 2026 }
dup "year" table-get print     ; 2026
dup "version" 1 table-set
dup "version" table-get print  ; 1
drop

; callback mapping: the quote receives each element and leaves its replacement
#"std/std_array.ez"
[ 1 2 3 ] quote 2 * end array-map
dup 0 array-get print           ; 2
dup 1 array-get print           ; 4
dup 2 array-get print           ; 6
array-len print                 ; 3

; merge and copy
{ "a" 1 }
{ "b" 2 }
table-merge table-len print    ; 2
```

### Modules and imports

Includes are resolved at compile time through the host's import resolver:

```ezlang
#"std/std_math.ez"
```

- `#"path"` includes another module; the CLI resolves paths relative to the
  including file.
- Each resolved module body runs once, so diamond and repeated includes do not
  repeat top-level side effects.
- Recursive include chains are a load error.
- Every token keeps its source module, so diagnostics name the right file, line,
  column, and snippet.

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

The module name returned by a resolver is the deduplication key: returning the
same name for the same file is what makes include-once work. A resolver that
throws becomes a load error, and an include with no resolver configured fails
with a load error naming the directive.

There is no default resolver. The engine never opens a file: the root source
comes from the host (`compile(source, name)`), and every import goes through the
resolver. The `ezlang` executable is just such a host.

#### Exports and selective imports

Every module gets its own environment, with the shared host environment as its
parent. A word runs in the environment of the module that defined it, not the
caller's, so same-named words and globals stay independent.

A plain `#"path"` include keeps the original visibility behavior: all words and
module globals in the dependency chain are visible. The including module's own
definitions take precedence over imported names, and host bindings take
precedence over imports. Native words are visible in every module.

Add an `export` directive to make visibility explicit. Once present, only the
listed words and globals can be imported:

```ezlang
export { square, version }

3 var version
word square 1
    dup *
end
```

A selective import exposes only the chosen exported names:

```ezlang
import { square } from "std/std_math.ez"
5 square print
```

- Names omitted by `export` or by a selective `import` produce normal
  unknown-word or undefined-global errors.
- Directives occupy one source line.
- A selective import exposes only that module's listed bindings; it does not
  re-export the dependency's own imports.
- Directives for the same module are additive: a later plain include exposes the
  full export set even if an earlier directive selected only a few names.
- If two imported modules expose the same name, lookup fails with an ambiguity
  error instead of choosing silently. Disambiguate with a selective import or a
  module-qualified call.

Hosts can inspect module state and call same-named words unambiguously:

```cpp
auto env = runtime.moduleEnvironment("std/std_math.ez");
auto value = runtime.callWordInModule("plugin.ez", "update", { StackValue{1} });
auto result = runtime.pcallWordInModule("plugin.ez", "tick");
```

### Errors

EzLang reports structured load, tokenize, parse, and runtime errors. CLI output
includes the message, module, line, column, and a source snippet when available.

```text
[ERROR]: runtime error encountered!
Message      : Unknown word 'foo'
Module       : example.ez
Line         : 3
Column       : 5
    foo bar baz
        ^
```

Embedded hosts can catch `EzException` directly or use protected runtime calls
such as `pcallWord(...)`. Runtime failures also carry a word call trace,
innermost first, with each frame's module and position.

The CLI's rendering is a stable shape that editor integrations parse.
`ezlang_cli` exports it as
`ezcli::printEzError(const EzError&, std::ostream&)`, and
`tests/cli_format_tests.cpp` pins the header line, field labels, snippet, and
trace frames.

### Debugging

| Tool | Does |
| --- | --- |
| `print` | Writes the top value through the host sink |
| `trace` | Prints the current value stack with each entry's type and value |
| `--dump-tokens` | Prints the token stream before execution |

```ezlang
1 2 3 trace
```

`trace` is a normal word, so an embedded host sees its output through
`EzHostIo` and can drop it by leaving the sink empty.

### Standard library

The CLI registers `sys-read-line`, `sys-read-int`, `sys-read-float`,
`sys-write`, and `sys-write-line` from `std/StdIo.cpp`. The core engine registers
no I/O words at all.

Pure script helpers live in `std/` and are loaded with an include:

```ezlang
#"std/std_math.ez"

0 5 - abs print         ; 5
3 7 max print           ; 7
2 10 pow print          ; 1024
```

`std/std_math.ez` provides `abs`, `min`, `max`, `clamp`, `sign`, `square`,
`cube`, `is-even`, `is-odd`, `pow`, `gcd`, `lcm`, and `factorial`.

The core also provides type predicates, bounded string/conversion words, and JSON conversion:

```ezlang
1 is-int print          ; true
[ 1 2 ] is-array print  ; true
{ "k" 1 } is-object print

"hello world" 6 5 string-slice print      ; "world"
"a,b,c" "," string-split 1 array-get print ; "b"
[ "a" "b" ] "-" string-join print          ; "a-b"
"  hi  " string-trim print                 ; "hi"
"42" to-int 1 + print                      ; 43

"{\"name\":\"EzLang\",\"items\":[1,2,3]}" json-parse let data
data "name" table-get print
data json-stringify sys-write-line ; raw JSON text (CLI host)
```

String words are byte-oriented (0-based offsets). Conversion words are strict (`to-int`/`to-float` reject invalid strings and unsupported types).

JSON arrays become integer-keyed tables; JSON objects become string-keyed tables.
`nil`, booleans, numbers, and strings map to their corresponding JSON values.
JSON parsing/serialization obey string, table-entry, allocation, and configurable
nesting-depth limits. See the [JSON section in the API reference](docs/API.md#json-words).

---

## Embedding EzLang

The intended flow is: compile once, create a runtime, register host
capabilities, initialize, then call words.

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
    .maxAllocationBudget = 100000,
    .maxJsonDepth = 128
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

For the full host guide, see [`docs/EMBEDDING.md`](docs/EMBEDDING.md) and the
C++ reference in [`docs/API.md`](docs/API.md).

### Engine and CLI

The build produces two libraries, and the split is the point:

| Target | Contents | Link it when |
| --- | --- | --- |
| `ezlang_core` | Tokenizer, interpreter, VM, loader, `EzEngine`, `EzRuntime`, `EzHostIo`, `EzError` | Always: this is the embeddable engine |
| `ezlang_cli` | Argument parsing, filesystem imports, stdio wiring, error rendering | Only for the `ezlang` executable |

`ezlang_core` never parses `argv`, never opens a file, and never writes to
`std::cout`/`std::cerr` or reads `std::cin`. `src/main.cpp` is a two-line
forwarder to `ezcli::runMain`, so an embedder links `ezlang_core` alone and
supplies the policy itself.

Text I/O crosses the boundary through `EzHostIo`:

```cpp
EzHostIo io;
io.write = [](const std::string& text) { my_log.append(text); };

EzEngine engine(EzEngineConfig{.hostIo = io});
```

With no sink installed the engine is silent: `PRINT` pops its value and writes
nothing. That is what an untrusted-plugin host wants by default.

### A minimal host

```cpp
#include "EzEngine.h"
#include "EzRuntime.h"

EzEngine engine;
auto program = engine.compile(R"(
    word greet 1
        "Hello, " swap + print
    end
)", "plugin.ez");

auto runtime = engine.createRuntime(program);
runtime.setHostIo(io);          // before initialize()
runtime.pcallInitialize();
runtime.callWord("greet", { StackValue{"world"}});
```

### Core types

| Type | Role |
| --- | --- |
| `EzEngine` | Compiles source into a reusable program chunk |
| `EzRuntime` | Owns one interpreter instance and keeps runtime state alive |
| `EzHostIo` | Host output/input sink; empty by default, so the engine writes nothing |
| `EzEnvironment` | Table-backed host and per-module environments, isolated per runtime by default |
| `EzBlock` / `EzBlockPtr` | A quoted block: compiled body plus the module that defined it |
| `EzArena` / `EzArenaPtr` | A managed heap of pointer-addressable cells |
| `EzPointer` / `EzPointerPtr` | A checked handle into one arena allocation |
| `EzRuntimeLimits` | Instruction, call-depth, stack, table, string, JSON-depth, allocation, and cancellation limits |
| `EzCallResult` | Protected-call result with `ok`, `values`, and an optional error |

### Host integration

- Register low-level native words with `registerNativeWord(...)`.
- Register easier host callbacks with `registerHostFunction(...)`.
- Inject and read globals with `setGlobal(...)` and `getGlobal(...)`.
- Inspect or replace the runtime global environment with `globalEnvironment()`
  and `setGlobalEnvironment(...)`.
- Protect startup with `pcallInitialize(...)`.
- Call script words repeatedly with `callWord(...)`.
- Catch failures without exceptions escaping the host with `pcallWord(...)`.

### Resource limits

`EzRuntimeLimits` bounds both CPU and memory growth:

| Limit | Stops |
| --- | --- |
| `instructionBudget` | Runaway execution |
| `maxCallDepth` | Runaway recursion, including `call` on quoted blocks |
| `maxStackDepth` | Value-stack growth |
| `maxTableEntries` | Any single array/table and each arena's total allocated cells |
| `maxStringBytes` | Any single string |
| `maxAllocationBudget` | Aggregate runtime-created table entries, concatenated string bytes, quoted blocks, arenas, and arena cells per call cycle |
| `maxJsonDepth` | Nested arrays/objects accepted by JSON parsing and serialization |
| `cancelRequested` | Cooperative host cancellation |

The same limits apply on the one-shot VM path: `EzEngine::runVm(...)` accepts
`EzRuntimeLimits`, enforces them in its dispatch loop, and builds the
interpreter that runs its native words with the same limits. Exceeding a limit
produces a normal runtime error through `pcallInitialize(...)`,
`pcallWord(...)`, or `runVm(...)`, so runaway scripts reach a deterministic
failure instead of growing without bound. A `quote` charges one allocation unit
when it is evaluated, and each `call` takes one `maxCallDepth` slot in both
engines; a block's body instructions are charged normally. `arena-new` charges
one unit and each cell from `alloc` charges one more. JSON parsing charges each
object/array entry and decoded string bytes; serialization charges output bytes.
Both operations enforce `maxStringBytes`, `maxTableEntries`,
`maxAllocationBudget`, and `maxJsonDepth`.

### Global and module environments

Each `EzRuntime` owns a host/root environment and one environment per resolved
module by default. Each module environment chains to the host environment
through `EzEnvironment::parent`. Two runtimes created from the same compiled
program do not share globals unless the host chooses to share the host
environment.

- `globalEnvironment()` returns the host environment.
- `setGlobalEnvironment(...)` replaces it before initialization.
- `setGlobal(...)`, `getGlobal(...)`, and `hasGlobal(...)` use the root module's
  visible lookup path.
- New names are created in the host environment; existing root-visible module
  bindings are updated in their owning module.
- `moduleEnvironment(name)` gives direct access to a module's own bindings.
- `moduleNames()` and `rootModuleName()` expose the resolved module set and the
  default host call context.

Unqualified host calls always start from the root module. They do not inherit
the module of the last token executed during initialization.

```cpp
auto runtimeA = engine.createRuntime(program);
auto runtimeB = engine.createRuntime(program);

runtimeA.setGlobal("score", 10);
runtimeB.setGlobal("score", 99);
```

To share state, install one environment into multiple runtimes before
initialization:

```cpp
auto sharedEnv = std::make_shared<EzEnvironment>();

runtimeA.setGlobalEnvironment(sharedEnv);
runtimeB.setGlobalEnvironment(sharedEnv);
```

### Userdata

Userdata passes opaque host-owned values through the runtime: engine objects,
handles, sockets, files, or game entities. Typed helpers record the C++ type
alongside the host-visible type name, so host functions can check a value before
casting it.

```cpp
struct Player { int health = 100; };

auto player = std::make_shared<Player>();
runtime.setGlobalUserData("player", player, "Player");

runtime.registerHostFunction("heal-player", 2,
    [](const std::vector<StackValue>& args) {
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

---

## Examples

The [`examples/`](examples/) directory contains runnable hosts and a language
tour:

| Example | Shows |
| --- | --- |
| [`all.ez`](examples/all.ez) | The whole language end to end; identical output on both engines |
| [`embed_basic.cpp`](examples/embed_basic.cpp) | Compile, create a runtime, register a host function, call a word |
| [`embed_modules.cpp`](examples/embed_modules.cpp) | In-memory modules and an import resolver |
| [`embed_sandbox.cpp`](examples/embed_sandbox.cpp) | Runtime limits and cancellation |
| [`embed_values.cpp`](examples/embed_values.cpp) | Tables, userdata, and value handling |

See [`examples/README.md`](examples/README.md) for build and run instructions.

---

## Testing

```bash
cmake -S . -B build -DEZLANG_BUILD_SMOKE_TESTS=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

| Test | Covers |
| --- | --- |
| `ezlang_embed_smoke` | The embedding surface end to end: modules, include-once, environments |
| `ezlang_runtime_tests` | `EzRuntime`: protected calls, root-module context, defining-module state, imports, state hygiene, and every runtime limit on both engines |
| `ezlang_host_io_tests` | The host boundary: silence without a sink, `EzHostIo` output and input, CLI parsing and exit codes |
| `ezlang_error_tests` | The error contract: every phase as one `EzError`, through throwing and protected entry points, including VM and host-function failures |
| `ezlang_parity_tests` | Every script in `tests/` on both engines; currently **65/65 agree, 0 known gaps** |
| `ezlang_embed_*` | The runnable examples, which double as smoke tests |

Language-level tests are `.ez` scripts in `tests/` compared against their `.out`
files. The parity suite runs the same scripts on the interpreter and the VM and
fails on any observable difference.

---

## Design goals

- Small interpreter core
- Explicit execution model
- Host-controlled embedding surface
- Predictable runtime behavior
- Reusable runtimes instead of one-shot execution
- Structured errors instead of process exits
- Lua-like embeddability without replacing EzLang syntax

---

## Roadmap

### Near term

- More host integration patterns and embedding recipes
- More table helpers
- Qualified module access and richer module tooling

### Mid term

- True closures and upvalues: a nested word is currently lexical over *words*
  but not over the call's `let` bindings, and it does not outlive the call
- Finer-grained lexical locals (a bare `{ ... }` group currently has no scope)
- Bytecode caching for reusable chunks

### Longer term

- Richer standard library
- Sandbox and capability controls
- Self-hosting experiments
- Optional optimizer / JIT work

The full milestone plan is in [`ROADMAP.md`](ROADMAP.md).

---

## License

MIT License. See [`LICENSE`](LICENSE).

---

## Contributing

EzLang is experimental and under active development. Ideas, feedback, tests, and
embedding use-cases are all helpful.
