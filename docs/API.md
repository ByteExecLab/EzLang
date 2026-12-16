# EzLang API Reference

**Status:** current for v1.0.0 · [Docs index](README.md) · [Embedding guide](EMBEDDING.md) · [Examples](../examples/README.md)

This document describes the current host-facing C++ API for embedding EzLang.

For integration recipes, see the [embedding guide](EMBEDDING.md).
For runnable host programs, see the [example index](../examples/README.md).
For a stricter regression-style embedding check, see
[`tests/embed_smoke.cpp`](../tests/embed_smoke.cpp).

The intended flow is:

1. Create an `EzEngine`
2. Compile source into an `EzCompiledProgram`
3. Create an `EzRuntime`
4. Register host functions or low-level native words
5. Inject globals if needed
6. Initialize once
7. Call words repeatedly

Each `EzRuntime` gets its own host/root environment and one environment per
resolved module by default. Module environments chain to the host environment
through `EzEnvironment::parent`. If a host wants shared global state, it can
explicitly install the same host `EzEnvironment` into multiple runtimes before
initialization.

In the current API, prefer `EzRuntime` methods first. Use `rawInterpreter()`
only when you need lower-level access that has not been promoted yet.

## Contents

- [Core Types](#core-types)
  - [`EzCompiledProgram`](#ezcompiledprogram)
  - [`StackValue`](#stackvalue)
  - [`EzTable`](#eztable)
  - [`EzBlock`](#ezblock-ezblockptr)
  - [`EzArena` and `EzPointer`](#ezarena-ezpointer-and-managed-memory)
  - [`EzUserData`](#ezuserdata)
  - [`EzEnvironment`](#ezenvironment)
- [Errors](#errors)
  - [`EzError`](#ezerror)
  - [`EzException`](#ezexception)
  - [`EzRuntimeFailure`](#ezruntimefailure)
  - [`toEzException(...)`](#toezexception)
  - [`EzCallFrame` and `EzError::trace`](#ezcallframe-and-ezerrortrace)
  - [Error contract](#error-contract)
- [Engine API](#engine-api)
  - [`EzEngineConfig`](#ezengineconfig)
  - [`EzExecutionBackend`](#ezexecutionbackend)
  - [`EzEngine`](#ezengine)
  - [`EzHostIo`](#ezhostio)
- [Runtime API](#runtime-api)
  - [`EzRuntimeLimits`](#ezruntimelimits)
  - [`EzCallResult`](#ezcallresult)
  - [`EzRuntime`](#ezruntime)
- [Interpreter Host Hooks](#interpreter-host-hooks)
- [JSON Words](#json-words)
- [Loader API](#loader-api)
  - [Two execution paths](#two-execution-paths)
- [Example](#example)
- [Current gaps](#current-gaps)

---

## Core Types

### `EzCompiledProgram`

Declared in [EzEngine.h](../src/EzEngine.h).

```cpp
struct EzCompiledProgram {
    std::string moduleName;
    std::string source;
    std::vector<Token> tokens;
    std::vector<EzLoadedModule> modules;
    std::vector<EzModuleLink> moduleImports;
    std::vector<EzModuleExport> moduleExports;
};
```

This is the result of `EzEngine::compile(...)`.

- `moduleName`: the source name of the root module, used as a diagnostics fallback
- `source`: the root module source text
- `tokens`: the tokenized and block-validated program, in include order, with every included module body emitted once
- `modules`: every resolved module (root included), each with its name and source
- `moduleImports`: resolved dependency edges, including whether each edge is a plain include or a selective import
- `moduleExports`: explicit export lists for modules that declare them

Each token carries a `module` field, so a single flattened token stream still points every
token at the file it came from.

In the current implementation, this is a lightweight compiled chunk for both
engines: the interpreter consumes the token stream directly, and the VM compiles
it to bytecode on demand.

### `StackValue`

Declared in [Common.h](../src/Common.h).

```cpp
using StackValue = std::variant<
    std::monostate,
    int,
    double,
    std::string,
    bool,
    EzTablePtr,
    EzUserDataPtr,
    EzBlockPtr,
    EzArenaPtr,
    EzPointerPtr
>;
```

Current host-visible value kinds:

- `std::monostate`: EzLang `nil`
- `int`
- `double`
- `std::string`
- `bool`
- `EzTablePtr`: shared table value used for both arrays and structs
- `EzUserDataPtr`: opaque host-owned userdata
- `EzBlockPtr`: first-class quoted block (`quote ... end`), executed with `call`
- `EzArenaPtr`: managed heap created by `arena-new`
- `EzPointerPtr`: bounds- and lifetime-checked handle into an arena allocation

Notes:

- Arrays and structs are now one runtime type internally: `EzTable`
- Tables are shared through `std::shared_ptr`
- Userdata is also shared through `std::shared_ptr`
- Blocks are shared through `std::shared_ptr<EzBlock>`; copying a block value
  passes the handle, not a copy of its body
- Evaluating a `quote` charges one allocation unit, and `call` takes one
  `maxCallDepth` slot, on both engines
- Arenas and pointers are also shared handles. `arena-new` charges one unit and
  each cell from `alloc` charges one more; a pointer holds its arena weakly, so
  dropping the last arena handle makes its pointers dangle
- A table value is a **reference**: `dup`, `let`, `set`, `@name`, `table-get` and a
  word argument all copy the `shared_ptr`, so script and host see the same table.
  Writing through one copy is visible through the others. `table-copy` makes a new
  table whose entries are independent (its values are still shared); `table-merge`
  likewise copies the entries, not the values.
- A host holding an `EzTablePtr` from `getGlobal` or a call result keeps observing
  later script writes to that table; take a `table-copy` (or copy the map yourself)
  if you need a snapshot.

### `EzTable`

Declared in [Common.h](../src/Common.h).

```cpp
enum class EzTableKind : std::uint8_t { Generic, Array, Object };

struct EzTable {
    std::unordered_map<EzTableKey, std::shared_ptr<StackValue>, EzTableKeyHash> entries;
    EzTableKind kind = EzTableKind::Generic;

    EzTable() = default;
    explicit EzTable(std::vector<StackValue> src);

    [[nodiscard]] size_t arrayEntryCount() const;
};
```

Current language mapping:

- `[ ... ]` produces a table with integer keys `0..n-1` and `kind == Array`
- `{ "key" value ... }` produces a table with string keys and `kind == Object`
- JSON arrays/objects use the same key mapping; `kind` preserves empty `[]` versus `{}`

### `EzBlock` / `EzBlockPtr`

Declared in [EzBlock.h](../src/EzBlock.h).

```cpp
struct EzBlock {
    std::vector<Token> body;
    std::string moduleName;
    std::size_t line = 0, column = 0;
    int32_t codeIndex = -1;
};

using EzBlockPtr = std::shared_ptr<EzBlock>;
```

`quote ... end` creates a block value. `call` pops one from the stack and runs
its body on that same stack; printing a block shows `<block>` and `trace` names
its type `block`. A block executes in its defining module, so words and globals
resolve there, but it is not a closure: it cannot see the caller's locals, and
`return` ends only the block. `codeIndex` is the compiled VM block-table entry;
`-1` means an interpreter-created block.

### `EzArena`, `EzPointer`, and managed memory

Declared in [EzMemory.h](../src/EzMemory.h).

```cpp
struct EzAllocation {
    std::size_t id = 0;
    std::size_t start = 0;
    std::size_t length = 0;
    bool live = true;
};

struct EzArena {
    std::vector<StackValue> cells;
    std::vector<EzAllocation> allocations;
    std::size_t nextAllocationId = 1;
    bool live = true;
};

struct EzPointer {
    std::weak_ptr<EzArena> arena;
    std::size_t allocationId = 0;
    std::size_t index = 0;
};
```

These values are opaque to scripts: `print` shows `<arena>` or `<ptr>`, and
`trace` names the types `arena` and `ptr`. No numeric address is exposed.
`nil` is the null pointer; `?` therefore tests for null because it is false for
`nil` and true for a pointer handle. `is-pointer` and `is-arena` are the type
predicates (their names cannot end in `?`, which the tokenizer reserves).

| Word | Stack effect | Meaning |
| --- | --- | --- |
| `arena-new` | `( -- arena )` | Creates a heap; spends one allocation unit |
| `alloc` | `( arena size -- ptr )` | Appends `size` `nil` cells; spends `size` units |
| `ptr-add` | `( ptr offset -- ptr )` | Returns a handle to another cell in the same allocation |
| `store` | `( ptr value -- ptr )` | Writes a scalar or pointer through a live handle and leaves the pointer |
| `load` | `( ptr -- value )` | Reads through a live handle |
| `free` | `( ptr -- )` | Invalidates the whole allocation |
| `arena-free` | `( arena -- )` | Invalidates the heap and every pointer into it |

A pointer is valid only while its arena handle is alive, its allocation has not
been freed, and its index is inside that allocation. Using a stale handle raises
`[ERROR]: <word>: dangling pointer`; an offset outside the allocation raises
`[ERROR]: ptr-add: out of bounds`. Freed allocation ids are never reused, so a
later `alloc` cannot accidentally make an old pointer valid again. Freed ranges
can be reused, but the new allocation receives a fresh id. Arena cells accept
scalars and pointer handles, not tables or arena values, so script-created
container cycles cannot keep an arena alive after its owning handle is dropped.
`maxTableEntries` also caps each arena's backing cell capacity. Both engines run
the same native implementations and report the same messages.

### Named arena records

[`std/std_record.ez`](../std/std_record.ez) layers named fields over these checked
pointer operations. A layout is a table mapping field names to dense, unique
integer offsets beginning at zero; `record-new` allocates `table-len` cells.

| Word | Stack effect | Meaning |
| --- | --- | --- |
| `record-new` | `( arena layout -- ptr )` | Allocates one record from a named layout |
| `record-get` | `( ptr layout field -- value )` | Loads a named field |
| `record-set` | `( ptr layout field value -- ptr )` | Stores a named field |

A missing name produces an explicit structured `throw` with `kind`, `field`, and
`message` entries. Invalid offsets and stale pointers still fail through the
underlying `ptr-add`, `load`, and `store` checks. See the
[advanced guide](ADVANCED_GUIDE.md#use-named-layouts-instead-of-numeric-offsets) and
[`entity_record.ez`](../examples/entity_record.ez).

### `EzUserData`

Declared in [Common.h](../src/Common.h).

```cpp
struct EzUserData {
    std::shared_ptr<void> handle;
    std::string typeName;
    const std::type_info* type = nullptr;
};
```

Use userdata for opaque host-owned values like engine objects, handles, or file/socket wrappers.

`type` is optional metadata recorded by `makeUserData<T>(...)`. Legacy userdata created with
just `handle` and `typeName` keeps working; typed helpers use `type` for exact C++ type checks
and fall back to `typeName` for legacy values.

Typed helpers declared in [Common.h](../src/Common.h):

```cpp
template <typename T>
EzUserDataPtr makeUserData(std::shared_ptr<T> handle, std::string typeName = {});

template <typename T>
StackValue makeUserDataValue(std::shared_ptr<T> handle, std::string typeName = {});

template <typename T>
bool isUserData(const StackValue& value, const std::string& expectedType = {});

template <typename T>
std::shared_ptr<T> getUserData(const StackValue& value, const std::string& expectedType = {});
```

- `makeUserData` records `typeid(T)` and uses `typeid(T).name()` as the default `typeName`.
- `makeUserDataValue` is the same factory wrapped in a `StackValue` for call arguments or host returns.
- `isUserData` checks the recorded C++ type; with an explicit `expectedType`, the host-visible name must also match.
- `getUserData` throws a standard `runtime_error` when the value is not compatible.

Legacy userdata without recorded C++ type information is accepted only when an explicit
`expectedType` matches its `typeName`.

### `EzEnvironment`

Declared in [Common.h](../src/Common.h).

```cpp
struct EzEnvironment {
    EzTablePtr table = std::make_shared<EzTable>();
    std::unordered_set<std::string> constNames;
    EzEnvironmentPtr parent;
};
```

`EzEnvironment` is the runtime global-binding container.

Current behavior:

- each runtime has a host/root environment and one distinct environment per module
- each module environment's `parent` is the shared host environment
- `var` and `const` create bindings in the executing module's environment, storing the value on the stack as the initial value (`0 var x` is `0 ! x`)
- `@name` reads the current module's own bindings, its host parent, and visible imports
- host bindings shadow imported bindings with the same name
- `value ! name` updates an existing visible binding, respecting `const`
- ambiguous imports are rejected instead of resolved by source order
- `setGlobal(...)` creates host/root bindings and updates existing visible root-module bindings
- `moduleEnvironment(...)` accesses one module's own binding container
- words execute in their defining module's environment, not the caller's environment

---

## Errors

Declared in [src/EzError.h](../src/EzError.h).

### `EzErrorPhase`

```cpp
enum class EzErrorPhase {
    Load,
    Tokenize,
    Parse,
    Runtime
};
```

### `EzError`

The one host-facing error type. Everything a host needs to show a failure is a
plain member, so reading an error never means chasing a nested struct:

```cpp
struct EzError {
    EzErrorPhase phase = EzErrorPhase::Runtime;
    std::string message;
    std::string module;     // always named: the module it happened in
    size_t line = 0;        // 1-based; 0 when the failure has no position
    size_t column = 0;
    std::string snippet;    // the offending line with a caret under the column
    std::vector<EzCallFrame> trace;  // words running, innermost first

    [[nodiscard]] std::string position() const;  // "module:line:column"
    [[nodiscard]] bool hasPosition() const;      // line != 0
};
```

`module`, `line` and `column` are the module a failure happened in, not the
program's root module: an error raised inside an included file names that
file, and its snippet is cut from that file's source. `line` and `column` are
both 0 only when the failure genuinely has no position — a runtime limit hit
between instructions, a missing file, a word the host asked for that does not
exist — and even then `module` is filled in.

`position()` renders what a host would otherwise assemble by hand:

```cpp
auto result = runtime.pcallRun();
if (!result.ok) {
    std::cerr << result.error->message << " at " << result.error->position() << "\n";
    std::cerr << result.error->snippet;
}
```

### `EzException`

```cpp
class EzException : public std::runtime_error {
public:
    explicit EzException(EzError error);
    [[nodiscard]] const EzError& error() const;
};
```

Use `EzException` for throwing paths.
Use `EzRuntime::pcallRun(...)` to run a whole program, and `pcallWord(...)` for a
single word, when errors should come back as data instead of being thrown.

### `EzRuntimeFailure`

Declared in [src/EzError.h](../src/EzError.h).

```cpp
class EzRuntimeFailure : public std::runtime_error {
public:
    explicit EzRuntimeFailure(std::string message);
    [[nodiscard]] const std::string& message() const;
};
```

A runtime failure that has no source position yet. The stack, native-word
dispatch, table helpers and value helpers sit below the interpreter's token
cursor, so they cannot name a module or line; they throw this, and the
interpreter converts it to a full `EzException` at the first boundary that
does know where it is (`callWord`, `executeBlock`, `execute`).

Hosts never see one: by the time a failure crosses the engine boundary it is
an `EzException` (throwing paths) or an `EzError` (protected paths).

### `toEzException(...)`

```cpp
EzException toEzException(const std::exception& error,
                          const std::string& moduleName,
                          EzErrorPhase phase = EzErrorPhase::Runtime);
```

Promotes a plain exception to a structured one, returning an existing
`EzException` untouched. Used by the VM path and available to hosts that want
the same wrapping in their own boundary code.

### `EzCallFrame` and `EzError::trace`

```cpp
struct EzCallFrame {
    std::string word;
    std::string module;
    size_t line = 0;
    size_t column = 0;
};
```

A runtime failure records the words that were running, innermost first, so a
host can show the path that reached the failure instead of one line:

```
Trace        :
  1. inner  (trace.ez:5:10)
  2. middle (trace.ez:8:11)
  3. outer  (trace.ez:10:6)
```

Each entry's `line`/`column` is the caller's position, i.e. where that word
was called from. A host-initiated call (`pcallWord`) enters the trace with no
line, because no script token invoked it. Compile phases leave `trace` empty.

Every path fills it in. A host function that throws is converted inside the
call, so the trace shows the script words that were running when the host
failed. A host that throws its own `EzException` is passed through untouched,
keeping its phase, position and snippet.

A word's runtime error is reported at its call site: `module`, `line`,
`column` and `snippet` point at the caller, and the failing token inside the
body is the innermost trace frame. The innermost frame and the error's own
position are therefore the same place. For a VM run, the position is the token
that produced the failing instruction.

### `EzRuntime::pcallRun()`

```cpp
EzCallResult pcallRun();
EzCallResult pcallRun(EzHostIo hostIo);
```

Runs the program's top-level code and returns the result as data: the error
never escapes as an exception, not even one that is not an `EzException`.
The overload taking `EzHostIo` installs the host's sink first, which is the
one call an embedding host usually needs:

```cpp
const EzCallResult result = engine.createRuntime(program).pcallRun(hostIo);

if (!result.ok) {
    show(result.error->phase, result.error->message,
         result.error->position(), result.error->snippet, result.error->trace);
}
```

`pcallInitialize()` does the same for the top-level code alone;
`pcallRun()` is the "run this script" form and is what most hosts want.

### Error contract

Every failure the engine produces, in every phase, arrives as a structured
error. Nothing in the engine calls `std::exit`/`abort`, prints an error, or
throws a bare `std::runtime_error` across its boundary:

| Phase | Raised by | Position |
| --- | --- | --- |
| `Load` | `resolveModuleGraph`, a failing `EzImportResolver` | root module |
| `Tokenize` | `Tokenizer` | module, line, column, snippet |
| `Parse` | `Interpreter::validateBlocks` | module, line, column of the offending keyword |
| `Runtime` | the interpreter, the VM, host functions, runtime limits | module, line, column, snippet |

The CLI renders these fields; see `ezcli::run`.

---

## Engine API

Declared in [EzEngine.h](../src/EzEngine.h).

### Libraries

The build has two layers, and embedders link only the first:

| Target | Contents | Notes |
| --- | --- | --- |
| `ezlang_core` | tokenizer, interpreter, VM, loader, `EzEngine`, `EzRuntime`, `EzHostIo`, `EzError` | no `argv`, no filesystem, no `std::cout`/`std::cin` |
| `ezlang_cli` | `src/EzCli.cpp`, `std/StdIo.cpp`, `std/StdIoHost.cpp`, the platform stdin/stdout shim | for the `ezlang` executable only |

`src/main.cpp` forwards to `ezcli::runMain` and is the only file that has to know
about the CLI. Anything an embedder needs to override — source text, imports,
capabilities, output, input — is a parameter of the engine API below.

### The CLI's error format

`ezlang_cli` renders errors for a terminal, and that text is what editor
integrations parse to place diagnostics:

```cpp
void ezcli::printEzError(const EzError& error, std::ostream& out);
```

```
[ERROR]: runtime error encountered!
Message      : [ERROR]: array-get expects table under index
Module       : /src/main.ez
Line         : 5
Column       : 8
      inner
           ^
Trace        :
  1. inner  (/src/main.ez:5:8)
  2. outer  (/src/main.ez:7:6)
```

`Line` and `Column` are omitted when the error has no position (a load error
that could not open the file), so a parser must treat a missing field as "no
position" rather than as line 0. `tests/cli_format_tests.cpp` pins this shape;
changing it means changing the parsers that read it.

An embedder that wants errors as data should use `EzError` directly — this
format is for text output only.

### `EzEngineConfig`

```cpp
using EzNativeRegistrar = std::function<void(Interpreter&)>;

struct EzEngineConfig {
    std::vector<EzNativeRegistrar> nativeRegistrars;
    EzImportResolver importResolver;
    EzHostIo hostIo;
};
```

`nativeRegistrars` are applied to each runtime created by the engine.

`importResolver` supplies every module a program imports, at compile time. The
engine never opens a file, fetches a URL or interprets a path itself, so this is
where a host decides what a script can reach: disk, a bundle, memory, a
sandbox, a network. It is empty by default, and a program with imports then
fails with a `Load` error naming the import. See [Loader API](#loader-api) for
the signature and the include-once rules.

`hostIo` is the text I/O sink handed to every runtime this engine creates. It
is empty by default, which makes the engine silent: PRINT pops its value and
writes nothing, and no `sys-*` words are registered unless the host adds them.

Typical use:

```cpp
EzEngine engine(EzEngineConfig{
    .nativeRegistrars = { registerStdIo },
    .hostIo = stdio_host::makeHostIo()
});
```

### `EzExecutionBackend`

```cpp
enum class EzExecutionBackend {
    Interpreter,
    VM
};
```

Selects the execution engine used by an `EzRuntime`.

- `Interpreter` (default): reference implementation.
- `VM`: bytecode VM with the same `EzRuntime` lifecycle (`initialize`, `pcallRun`, `pcallWord/callWord`, globals/modules, repeated calls). The VM runs compiled bytecode while the runtime keeps host/native bindings and module/global state.

### `EzEngine`

```cpp
class EzEngine {
public:
    explicit EzEngine(EzEngineConfig config = {});

    [[nodiscard]] EzCompiledProgram compile(std::string source,
                                            std::string moduleName = "<memory>") const;
    [[nodiscard]] EzCompiledProgram compile(const EzLoadedModule& root) const;

    [[nodiscard]] EzRuntime createRuntime(const EzCompiledProgram& program) const;
    [[nodiscard]] EzRuntime createRuntime(const EzCompiledProgram& program,
                                          const EzRuntimeLimits& limits) const;
    [[nodiscard]] EzRuntime createRuntime(const EzCompiledProgram& program,
                                          const EzRuntimeLimits& limits,
                                          EzHostIo hostIo) const;
    [[nodiscard]] EzRuntime createRuntime(const EzCompiledProgram& program,
                                          EzExecutionBackend backend) const;
    [[nodiscard]] EzRuntime createRuntime(const EzCompiledProgram& program,
                                          const EzRuntimeLimits& limits,
                                          EzExecutionBackend backend) const;
    [[nodiscard]] EzRuntime createRuntime(const EzCompiledProgram& program,
                                          const EzRuntimeLimits& limits,
                                          EzHostIo hostIo,
                                          EzExecutionBackend backend) const;

    void runInterpreted(const EzCompiledProgram& program,
                        const EzInterpreterSetup& extraSetup = {}) const;
    void runInterpreted(const EzCompiledProgram& program, EzHostIo hostIo,
                        const EzInterpreterSetup& extraSetup = {}) const;

    void runVm(const EzCompiledProgram& program) const;
    void runVm(const EzCompiledProgram& program, EzHostIo hostIo) const;
    void runVm(const EzCompiledProgram& program, const EzRuntimeLimits& limits) const;
    void runVm(const EzCompiledProgram& program, const EzRuntimeLimits& limits,
               EzHostIo hostIo) const;
};
```

#### `compile(...)`

Compiles a source string into an `EzCompiledProgram`.

Behavior:

- resolves the module graph, including host-provided imports
- tokenizes each module and preserves token module names for diagnostics
- validates block structure
- returns a reusable program that can initialize multiple independent runtimes

The `EzLoadedModule` overload compiles a root module with explicit source and module name.

Throws:

- `EzException` with `Load`, `Tokenize`, or `Parse` phase as appropriate
- load errors for missing/failing resolvers, empty module names, and recursive includes

#### `createRuntime(...)`

Creates a reusable runtime from a compiled program.

Use this for embedded scenarios.

#### `runInterpreted(...)`

Convenience path for one-shot interpreted execution.

Behavior:

- creates a runtime
- applies engine-level registrars
- applies optional `extraSetup`
- initializes the runtime once

#### `runVm(...)`

Compiles the token stream to bytecode and runs it through a VM-backed `EzRuntime`.

This is a convenience one-shot path. For repeated calls and host-controlled lifecycle, create a runtime with `EzExecutionBackend::VM`. The
`EzRuntimeLimits` overload applies the same limits the interpreter honours:
the instruction budget and cancel hook are checked on every dispatch, call
depth counts word calls and quoted-block calls (not block frames), and the
value stack, table entries, string bytes, JSON nesting depth and aggregate allocation budget are
all bounded. Evaluating a `quote` spends one allocation unit just as it does on
the interpreter. Native words run
against a runtime created with the same limits, and share its allocation
budget, so a script cannot spend the budget twice by mixing VM literals with
table helpers.

### `EzHostIo`

Declared in [EzHostIo.h](../src/EzHostIo.h).

```cpp
struct EzHostIo {
    std::function<void(const std::string&)> write;
    std::function<std::optional<std::string>()> readLine;
    std::function<bool()> isInteractive;

    [[nodiscard]] bool hasWrite() const;
    [[nodiscard]] bool hasReadLine() const;
    void tryWrite(const std::string& text) const;
    [[nodiscard]] std::optional<std::string> tryReadLine() const;
    [[nodiscard]] bool interactive() const;
};
```

Every callback is optional. `write` receives text with no newline appended
(PRINT writes the value, then `"\n"` as a second call). `readLine` returns one
line without its terminator, or `std::nullopt` at end of input. `isInteractive`
lets a console host tell the runtime whether input is a person; the CLI uses it
to decide about the `sys-read-*` words.

The default-constructed `EzHostIo` is silent and reports no input, so an
embedded runtime produces no output unless its host installs a sink.

`stdio_host::makeHostIo(interactive)` in `std/StdIoHost.h` (shipped in
`ezlang_cli`) returns the stdio-backed sink the `ezlang` executable uses.

---

## Runtime API

Declared in [EzRuntime.h](../src/EzRuntime.h); the limits struct is declared in
[EzRuntimeLimits.h](../src/EzRuntimeLimits.h).

### `EzRuntimeLimits`

```cpp
struct EzRuntimeLimits {
    size_t instructionBudget = std::numeric_limits<size_t>::max();
    size_t maxCallDepth = 256;
    std::function<bool()> cancelRequested;
    size_t maxStackDepth = 1024;
    size_t maxTableEntries = 10000;
    size_t maxStringBytes = 1024 * 1024;
    size_t maxAllocationBudget = 100000;
    size_t maxJsonDepth = 128;
};
```

Fields:

- `instructionBudget`: maximum executed tokens/instructions per initialize/call cycle
- `maxCallDepth`: maximum nested user-word and quoted-block call depth
- `cancelRequested`: optional host callback; return `true` to cancel execution
- `maxStackDepth`: maximum number of values on the interpreter stack
- `maxTableEntries`: maximum entries in any single array/table and total cells in one arena
- `maxStringBytes`: maximum length of any single string value
- `maxAllocationBudget`: aggregate runtime-created units per initialize/call cycle; table entries, concatenated string bytes, quoted blocks, arenas, arena cells, parsed JSON entries/string bytes, and serialized JSON bytes cost units
- `maxJsonDepth`: maximum nested array/object depth accepted by `json-parse` and `json-stringify`

Limits are applied before every `initialize()`, `callWord()`,
`callWordInModule()` and their protected forms, and to each one-shot
`EzEngine::runVm()` call. The allocation budget resets for each call cycle,
while container and string limits apply to individual values. `quote` and
`call` are checked by both engines: a quote spends an allocation unit when it is
evaluated, and every block call consumes a call-depth slot.
When a limit is exceeded, the protected call returns a runtime `EzError` instead
of growing without bound; `runVm()` throws the same structured `EzException`.

### `EzCallResult`

```cpp
struct EzCallResult {
    bool ok = false;
    std::vector<StackValue> values;
    std::optional<EzError> error;
};
```

When `ok` is `true`, `values` contains the returned stack outputs.
When `ok` is `false`, `error` contains failure details.

### `EzRuntime`

```cpp
class EzRuntime {
public:
    EzRuntime(const EzCompiledProgram& program,
              std::vector<EzNativeRegistrar> registrars = {},
              EzRuntimeLimits limits = {},
              EzHostIo hostIo = {});

    void initialize();
    EzCallResult pcallRun();
    EzCallResult pcallRun(EzHostIo hostIo);
    EzCallResult pcallInitialize();
    [[nodiscard]] bool isInitialized() const;

    std::vector<StackValue> callWord(const std::string& name,
                                     const std::vector<StackValue>& args = {});
    EzCallResult pcallWord(const std::string& name,
                           const std::vector<StackValue>& args = {});

    void registerNativeWord(const std::string& name,
                            int arity,
                            std::function<ControlSignal(Interpreter&)> fn);
    void registerHostFunction(const std::string& name, int arity, EzHostFunction fn);
    void pushUserData(std::shared_ptr<void> handle, std::string typeName);
    [[nodiscard]] bool checkStack(size_t n) const;

    template <typename T>
    void pushUserData(std::shared_ptr<T> handle, std::string typeName = {});
    template <typename T>
    bool isUserData(const StackValue& value, const std::string& expectedType = {}) const;
    template <typename T>
    std::shared_ptr<T> getUserData(const StackValue& value,
                                   const std::string& expectedType = {}) const;
    template <typename T>
    void setGlobalUserData(const std::string& name,
                           std::shared_ptr<T> handle,
                           std::string typeName = {},
                           bool isConst = false);
    template <typename T>
    std::shared_ptr<T> getGlobalUserData(const std::string& name,
                                         const std::string& expectedType = {}) const;

    void setRuntimeLimits(EzRuntimeLimits limits);
    void setHostIo(EzHostIo hostIo);
    [[nodiscard]] const EzHostIo& hostIo() const;

    [[nodiscard]] bool hasWord(const std::string& name) const;
    [[nodiscard]] bool hasGlobal(const std::string& name) const;
    [[nodiscard]] StackValue getGlobal(const std::string& name) const;
    void setGlobal(const std::string& name, const StackValue& value, bool isConst = false);
    [[nodiscard]] EzEnvironmentPtr globalEnvironment() const;
    [[nodiscard]] EzEnvironmentPtr moduleEnvironment(const std::string& moduleName) const;
    [[nodiscard]] std::vector<std::string> moduleNames() const;
    [[nodiscard]] std::string rootModuleName() const;
    [[nodiscard]] bool hasWordInModule(const std::string& moduleName, const std::string& name) const;
    std::vector<StackValue> callWordInModule(const std::string& moduleName, const std::string& name,
                                             const std::vector<StackValue>& args = {});
    EzCallResult pcallWordInModule(const std::string& moduleName, const std::string& name,
                                   const std::vector<StackValue>& args = {});
    void setGlobalEnvironment(EzEnvironmentPtr env);

    Interpreter& rawInterpreter();
    const Interpreter& rawInterpreter() const;
};
```

#### `initialize()`

Runs top-level script code once.

Use it to:

- define words
- run top-level variable declarations
- execute startup code

Calling `initialize()` more than once is a no-op.

#### `pcallInitialize()`

Protected version of `initialize()`.

Behavior:

- runs top-level startup once
- catches `EzException`
- returns `EzCallResult` with no values on success
- leaves `isInitialized()` false if startup fails

Use this when a host wants to treat top-level chunk startup like a protected Lua-style call.

#### `isInitialized()`

Returns whether top-level execution has already run.

#### `callWord(...)`

Calls a word by name and returns the values the word leaves on the stack above the call base.

Behavior:

- auto-initializes the runtime if needed
- resolves the word from the root module's visible words
- pushes provided args onto the stack
- executes the word
- returns outputs as `std::vector<StackValue>`
- restores stack balance on failure

Use `callWordInModule(...)` when the host needs an exact module-qualified target.

Throws:

- `EzException`
- other runtime exceptions wrapped as runtime `EzError`

#### `pcallWord(...)`

Protected call version of `callWord(...)`.

Behavior:

- catches `EzException`
- returns `EzCallResult`
- never throws on normal script failure

This is the Lua-like embedding path to prefer in hosts.

What the host can rely on:

- `ok == true` means the call finished and `values` holds exactly what the word left on the stack, in order
- `ok == false` means `values` is empty and `error` carries `phase == EzErrorPhase::Runtime`, a message, and the module/line/column plus snippet of the failing token
- an unknown word, an unknown module, a wrong argument count, a host function that throws, and every limit breach all come back this way instead of as an exception
- state is restored after a failure: the call's leftover stack values and collection marks are dropped, and the call depth is unwound, so the next `pcallWord` starts clean
- each call gets a fresh instruction and allocation budget, so a script that was stopped by a limit does not poison the runtime

#### `registerNativeWord(...)`

Registers a low-level native callback directly on the runtime.

Use this when you want direct stack/interpreter access.

#### `registerHostFunction(...)`

Registers a higher-level host callback directly on the runtime.

This is the preferred host-function registration path for most embeddings.

#### `pushUserData(...)`

Pushes userdata directly onto the underlying interpreter stack.

The raw `std::shared_ptr<void>` overload remains the low-level path for stack-oriented host
integrations. The templated overload wraps `std::shared_ptr<T>` with `makeUserData<T>(...)`,
so typed extraction works without manual `EzUserData` construction.

```cpp
runtime.pushUserData(player, "Player");
```

#### `isUserData<T>(...)` and `getUserData<T>(...)`

Runtime wrappers around the typed helpers in `Common.h`. Prefer these over reaching into
`rawInterpreter()` when reading userdata from call arguments, globals, or returned values.

Every check happens before the cast: wrong C++ types, wrong names, null handles, and non-userdata
values throw or return `false` as appropriate.

#### `setGlobalUserData<T>(...)` and `getGlobalUserData<T>(...)`

Convenience wrappers for typed userdata globals. They write and read `StackValue` globals through
the existing environment rules, so const and parent-environment behavior is unchanged.

```cpp
runtime.setGlobalUserData("player", player, "Player");
auto samePlayer = runtime.getGlobalUserData<Player>("player", "Player");
```

#### `setHostIo(...)` and `hostIo()`

Installs or reads the runtime's text I/O sink.

```cpp
void setHostIo(EzHostIo hostIo);
[[nodiscard]] const EzHostIo& hostIo() const;
```

Call it before `initialize()` so top-level PRINT output reaches the host. The
sink is copied into the interpreter, so a later change on the `EzHostIo` object
you passed is not seen; call `setHostIo` again instead.

```cpp
EzRuntime runtime = engine.createRuntime(program);
runtime.setHostIo(EzHostIo{.write = [](const std::string& text) { log.append(text); }});
```

#### `setRuntimeLimits(...)`

Replaces the runtime limits after construction and applies them immediately.

This lets the host tighten or relax limits for future `initialize()`, `pcallInitialize()`,
`callWord()`, or `pcallWord()` calls.

#### `hasWord(...)`

Returns whether the root module can resolve a word.

Current behavior:

- returns `false` before initialization
- returns root-visible word presence after initialization
- host calls always use the root module, not whatever module happened to execute last

#### `hasGlobal(...)`

Checks whether the root module can see a global.

Lookup follows the same path as script `@name` reads from the root module: host bindings, the root module's own bindings, then visible imports. Script-declared module globals can be inspected directly through `moduleEnvironment(...)`.

#### `getGlobal(...)`

Reads a host or root-visible module global value.

Throws if the global does not exist or if two imports expose the same name ambiguously.

#### `setGlobal(...)`

Creates or updates a global.

Behavior:

- uses the same root-visible lookup path as `getGlobal(...)`
- creates the global in the host environment if no visible binding exists
- updates the owning module environment when the name is already visible there
- throws if the existing global is const
- `isConst` only affects first creation

Module-private bindings require `moduleEnvironment(...)`.

#### `globalEnvironment()`

Returns the runtime's host/root environment object, not a module-private environment.

This is mainly useful when a host wants to inspect or intentionally share one environment across runtimes.

#### `setGlobalEnvironment(...)`

Replaces the runtime's host/root environment and reparents all module environments to it.

Behavior:

- throws if `env` is null
- throws if the runtime has already been initialized
- allows intentional global sharing across runtimes when the same `EzEnvironmentPtr` is reused
- initializes `env->table` if needed

#### `moduleEnvironment(...)`

Returns the named module's own environment, or `nullptr` if that module was not resolved. Its `parent` is the shared host environment. This is useful for inspecting private module state without making it visible to script imports.

#### `moduleNames()` and `rootModuleName()`

`moduleNames()` returns every resolved module name known to the runtime.

`rootModuleName()` returns the module that `callWord(...)`, `hasWord(...)`, `getGlobal(...)`, and `hasGlobal(...)` use as their default lookup context. The root module is an explicit runtime context; it is never inferred from the last token that happened to execute.

#### `hasWordInModule(...)`

Checks a word in one exact module. Native words are host-global, so they report as present in every module. Like `hasWord(...)`, returns `false` before initialization.

#### `callWordInModule(...)` / `pcallWordInModule(...)`

Calls a word by exact defining module and name. This disambiguates same-named words in different modules and exposes private module words to the trusted host; it does not change what script-side imports can see. The protected form returns an `EzCallResult`.

#### `rawInterpreter()`

Advanced escape hatch for direct access to the underlying interpreter.

Use this when you need APIs that are not yet surfaced directly on `EzRuntime`.

Examples:

- advanced stack inspection/manipulation
- template helpers like `getUserData<T>(...)`
- experimental interpreter-specific APIs

Prefer the higher-level runtime API where possible.

---

## Interpreter Host Hooks

Declared in [Interpreter.h](../src/Interpreter.h).

These methods are most useful through `runtime.rawInterpreter()`.

### Native Registration

```cpp
void registerNativeWord(const std::string& name,
                        int arity,
                        std::function<ControlSignal(Interpreter&)> fn);

void registerHostFunction(const std::string& name,
                          int arity,
                          EzHostFunction fn);
```

#### `registerNativeWord(...)`

Low-level native registration API.

Use this when you want direct stack/interpreter control.

The native callback receives `Interpreter&` and can manipulate the stack directly.

#### `registerHostFunction(...)`

Higher-level wrapper for host functions.

```cpp
using EzHostFunction =
    std::function<std::vector<StackValue>(const std::vector<StackValue>&)>;
```

Behavior:

- pops `arity` args from the stack
- presents them in left-to-right call order
- calls the host function
- pushes returned values back onto the stack

This is the easiest host-function API to start with.

### Runtime Limits

```cpp
void setRuntimeLimits(size_t instructionBudget,
                      size_t maxCallDepth,
                      std::function<bool()> cancelRequested = {},
                      size_t maxStackDepth = std::numeric_limits<size_t>::max(),
                      size_t maxTableEntries = std::numeric_limits<size_t>::max(),
                      size_t maxStringBytes = std::numeric_limits<size_t>::max(),
                      size_t maxAllocationBudget = std::numeric_limits<size_t>::max());

void resetRuntimeCounters();
```

`setRuntimeLimits(...)` updates the live interpreter limits.

`resetRuntimeCounters()` resets per-execution counters such as instruction count, call depth, and the allocation budget.

`EzRuntime` already applies and resets these for normal `initialize()`, `callWord()`, and `pcallWord()` usage.

### Word and Global Access

```cpp
bool hasWord(const std::string& name) const;
std::vector<StackValue> callWord(const std::string& name,
                                 const std::vector<StackValue>& args = {});

bool hasGlobal(const std::string& name) const;
StackValue getGlobal(const std::string& name) const;
void setGlobal(const std::string& name, const StackValue& value, bool isConst = false);
```

These are the underlying interpreter methods used by `EzRuntime`.

Interpreter globals are environment-backed rather than memory-slot-backed.
Most hosts should prefer using the `EzRuntime` wrappers unless they need lower-level control.

### Userdata Helpers

```cpp
void pushUserData(std::shared_ptr<void> handle, std::string typeName);

template <typename T>
void pushUserData(std::shared_ptr<T> handle, std::string typeName = {});

template <typename T>
bool isUserData(const StackValue& value, const std::string& expectedType = {}) const;

template <typename T>
std::shared_ptr<T> getUserData(const StackValue& value,
                               const std::string& expectedType = {}) const;
```

#### `pushUserData(...)`

Pushes userdata directly onto the stack. The typed overload records the C++ type through
`makeUserData<T>(...)`.

#### `checkStack(size_t n)`

Ensures the runtime stack has room for at least `n` extra values. Returns `false` when
the push would exceed the configured `maxStackDepth`; never shrinks the stack. This is
the EzLang equivalent of Lua's `lua_checkstack`.

#### `isUserData<T>(...)`

Returns whether a `StackValue` holds compatible, non-null userdata without throwing.

#### `getUserData<T>(...)`

Type-checks userdata and returns a cast `std::shared_ptr<T>`.

- With no `expectedType`, the recorded C++ type must be `T`.
- With an `expectedType`, the host-visible `typeName` must match and the recorded C++ type,
  when present, must also be `T`.
- Legacy userdata without recorded C++ type information is checked by `typeName` only.

Throws if:

- the value is not userdata
- the handle is null
- the recorded C++ type or type name does not match

### Collection Words

`Interpreter` registers these table words in `registerCollectionWords()`; they are
available to every runtime without host setup.

| Word | Stack effect | Notes |
| --- | --- | --- |
| `array-push` | `( table value -- table )` | appends at the next integer key |
| `array-map` | `( table block -- table )` | calls `block` for each element and returns a new table; EzLang word in `std/std_array.ez` |
| `array-pop` | `( table -- value )` | errors on an empty array |
| `array-del` | `( table index -- table )` | idempotent |
| `table-len` | `( table -- int )` | counts all entries |
| `table-has` | `( table key -- bool )` | key may be `int` or `string` |
| `table-keys` | `( table -- array )` | ints ascending, then strings |
| `table-values` | `( table -- array )` | values in `table-keys` order |
| `table-get` | `( table key -- value )` | missing key yields `nil` |
| `table-set` | `( table key value -- table )` | adds or replaces; either key type |
| `table-del` | `( table key -- table )` | idempotent |
| `table-copy` | `( table -- table )` | shallow: new entries, shared values |
| `table-merge` | `( table other -- table )` | `other` wins on a shared key |

They are ordinary native words, so they run inside the host's runtime limits:
`table-set`, `table-merge`, `table-copy` and `table-values` charge the allocation
budget for the entries they add, and `table-set`, `table-copy`, `table-values` and
`table-merge` are bounded by `maxTableEntries`. Replacing an existing key allocates
nothing.

`array-map` is an EzLang word, not a native: include `std/std_array.ez` to load
it. It calls the supplied block once per element in index order, passing the
element on the shared stack and collecting what the block leaves there. The
callback runs under the normal call-depth and allocation checks, so a recursive
or quote-heavy callback cannot escape the host's limits.

### Type Words

The core registers these predicates in every runtime:

| Word | Stack effect | Description |
| --- | --- | --- |
| `is-nil` | `( value -- bool )` | `true` for `nil` |
| `is-bool` | `( value -- bool )` | `true` for booleans |
| `is-int` | `( value -- bool )` | `true` for integers |
| `is-float` | `( value -- bool )` | `true` for floats |
| `is-number` | `( value -- bool )` | `true` for int or float |
| `is-string` | `( value -- bool )` | `true` for strings |
| `is-table` | `( value -- bool )` | `true` for any table (array, object, or generic) |
| `is-array` | `( value -- bool )` | `true` for array-kind tables |
| `is-object` | `( value -- bool )` | `true` for object-kind tables |
| `is-block` | `( value -- bool )` | `true` for quoted blocks |
| `is-userdata` | `( value -- bool )` | `true` for userdata handles |
| `is-arena` | `( value -- bool )` | `true` for arena handles |
| `is-pointer` | `( value -- bool )` | `true` for pointer handles |

`is-array` and `is-object` inspect table kind metadata (including JSON-parsed empty arrays/objects). `is-table` matches all table kinds.

### String Words

The core registers these bounded string words in every runtime. They are **byte-oriented** (not UTF-8 codepoint-aware) and use **0-based** byte offsets. `string-slice` may split a UTF-8 sequence; JSON words still reject invalid UTF-8.

| Word | Stack effect | Description |
| --- | --- | --- |
| `string-len` | `( string -- int )` | Byte length |
| `string-slice` | `( string start count -- string )` | Byte slice; negative `start` counts from end; `count == -1` means to end |
| `string-find` | `( haystack needle -- int )` | First byte index, or `-1` if not found; empty needle returns `0` |
| `string-contains` | `( haystack needle -- bool )` | `true` when `needle` occurs |
| `string-starts-with` | `( string prefix -- bool )` | Byte prefix test |
| `string-ends-with` | `( string suffix -- bool )` | Byte suffix test |
| `string-split` | `( string separator -- array )` | Non-overlapping split; empty separator is an error; keeps empty fields |
| `string-join` | `( array separator -- string )` | Joins a dense array of strings |
| `string-replace` | `( string needle replacement -- string )` | Replaces all non-overlapping matches; empty needle is an error |
| `string-trim` | `( string -- string )` | Trims ASCII whitespace (`space`, `\t`, `\n`, `\r`, `\f`, `\v`) |

String results are checked against `maxStringBytes` and charged against the allocation budget. `string-split` also checks `maxTableEntries` and charges one allocation unit per returned part.

### Conversion Words

| Word | Stack effect | Description |
| --- | --- | --- |
| `to-string` | `( value -- string )` | Converts `nil`/bool/int/float/string; other types are errors |
| `to-int` | `( value -- int )` | Converts int/bool, integral in-range floats, or strict decimal integer strings |
| `to-float` | `( value -- double )` | Converts float/int/bool or strict finite number strings |

Conversions are strict: invalid strings, non-integral/out-of-range floats for `to-int`, unsupported types, and non-finite numbers are runtime errors.

### JSON Words

The core registers these words in every runtime; no module include or filesystem
access is required.

| Word | Stack effect | Description |
| --- | --- | --- |
| `json-parse` | `( string -- value )` | Parses one complete JSON document |
| `json-stringify` | `( value -- string )` | Serializes a JSON-compatible value deterministically |

Mapping:

- JSON `null` becomes EzLang `nil`; JSON booleans remain `bool` values.
- JSON numbers become `int` when they fit, otherwise `double` if representable.
- JSON arrays become integer-keyed `EzTable`s; objects become string-keyed tables.
- Parsed empty arrays and objects retain their kind, so they stringify as `[]` and
  `{}` respectively. A generic empty table defaults to `[]`.
- Object keys serialize in sorted order. Arrays must have dense integer keys from
  zero; mixed or sparse-key tables are rejected.
- Duplicate JSON object keys, invalid UTF-8/escapes, cyclic tables, unsupported
  EzLang values (blocks, userdata, arenas, pointers), and non-finite numbers are
  refused as runtime errors.

JSON work shares the runtime's resource limits. Input/output and decoded strings
respect `maxStringBytes`; parsed containers respect `maxTableEntries`; each parsed
table entry and decoded string byte, and each serialized output byte, spends the
allocation budget. `maxJsonDepth` bounds nested arrays and objects (default 128).
The VM calls the same native implementation, so its limits and errors match the
interpreter. Invalid JSON is a runtime failure, not a script-level `throw` value.

**Example:** [`tests/json.ez`](../tests/json.ez) ·
[Advanced guide](ADVANCED_GUIDE.md#json-boundaries)

---

## Loader API

Declared in [src/Loader.h](../src/Loader.h).

```cpp
struct EzLoadedModule {
    std::string moduleName;
    std::string source;
};

using EzImportResolver =
    std::function<EzLoadedModule(const std::string& fromModule,
                                 const std::string& importPath)>;

struct EzModuleImport {
    size_t line = 0;
    size_t moduleIndex = 0;
    std::string importPath;
    bool importAll = false;
    std::vector<std::string> importedNames;
};

struct EzModuleLink {
    std::string fromModule;
    std::string importPath;
    std::string toModule;
    bool importAll = false;
    std::vector<std::string> importedNames;
};

struct EzModuleNode {
    std::string moduleName;
    std::string source;
    std::vector<EzModuleImport> imports;
    size_t exportLine = 0;
    std::vector<std::string> exports;
};

struct EzModuleExport {
    std::string moduleName;
    std::vector<std::string> names;
};

struct EzModuleGraph {
    std::vector<EzModuleNode> modules;
    size_t rootIndex = 0;
};

EzModuleGraph resolveModuleGraph(const EzLoadedModule& root, const EzImportResolver& resolver);

std::string expandIncludes(const EzLoadedModule& root, const EzImportResolver& resolver);
```

Nothing in this layer touches the filesystem: it works on source text the
resolver returns.

**The host supplies every module, the root included.** The engine has no file
access of its own: `EzEngine::compile(source, name)` takes source text the host
already has, and every `#"path"` or `import { ... } from "path"` inside it goes
to the `importResolver` on `EzEngineConfig`. There is no default resolver, so a
program with imports compiled by an engine without one fails with a `Load`
error naming the import — nothing is ever read from the current directory
behind the host's back.

```cpp
EzEngineConfig config;

// Serve modules from whatever the host has: a bundle, memory, a sandbox.
config.importResolver = [&files](const std::string& fromModule,
                                 const std::string& importPath) -> EzLoadedModule {
    if (!files.allows(fromModule, importPath)) {
        throw std::runtime_error("module '" + importPath + "' is not available here");
    }
    return EzLoadedModule{.moduleName = importPath, .source = files.read(importPath)};
};

EzEngine engine(config);
EzRuntime runtime = engine.createRuntime(engine.compile(source, "script.ez"));
```

The bundled command-line front end is itself such a host, and it owns every
filesystem decision: `ezcli::resolveImportPath` turns an import path into an
absolute path against the importing file's directory, and `loadSourceFile`
reads it. Both live in `EzCli.cpp`, which is the only place in the project that
decides what a path means — `ezlang_core` does not include `<filesystem>` at
all, so an embedder that serves modules from memory, a bundle or a sandbox
links no filesystem code it does not use.

Rules:

- `moduleName` is the deduplication key. A module whose name was already visited is not
  loaded or executed again, so diamond includes and duplicate includes run their top-level
  code once
- a module that is re-entered while it is still loading is a load error (recursive include)
- a directive compiled with no resolver configured is a load error
- a resolver that throws surfaces as a load error at compile time
- `resolveModuleGraph` returns the whole graph, so hosts can inspect the module set;
  `EzEngine::compile(...)` uses it to build `EzCompiledProgram`

Visibility rules:

- every module has a separate `EzEnvironment` chained to the shared host/root environment
- lookup starts with local frame bindings, then the current module's own bindings, then the host environment, then visible imports

Host-initiated calls (`pcallWord`, `callWord`, and their module forms):

- callable before and after `initialize()`
- arguments are pushed left to right and every value left on the stack comes
  back, in order: a surplus argument returns ahead of the word's own result
- tables cross by reference in both directions
- a failure reports the word's module with `line`/`column` 0 and no snippet,
  never the last token the program ran; the trace names the word entered
- a failed call leaves the value stack and the frame stack where they were

Call frames:

- every word call runs in a frame of its own; `let`/`set` bind into the frame
  of the call that ran them, so a word called twice gets two different `x`, a
  callee cannot read its caller's locals, and nothing survives the call
- the frame stack is pushed when a call is entered and popped however it
  leaves, including through an error, so a failed call cannot leave it deeper
- the top level is frame 0 and belongs to no word; `Interpreter::frameDepth()`
  counts it, so a call leaves the depth exactly where it found it
- each frame records its word and its call site (`module`, `line`, `column`);
  `Interpreter::callFrames()` hands the stack to a host for a debugger, a test
  or a stack view, as a copy

`let` and `set`:

- `let name` takes the value on top of the stack and binds it into the frame of
  the call that runs it. It never writes a global, never reaches another call's
  frame, and never rebinds a name that frame already holds — a second `let` of
  the same name is a runtime error that names `set`
- `set name` changes an existing local the current frame can see, block frames
  included, and fails with "local not defined" when there is none. It never
  falls back to a global: that is spelled `value ! name`
- both need a value on the stack and say so when there is none

### Two execution paths

`EzEngine::runInterpreted` is the semantic reference. `EzEngine::runVm`
compiles the same tokens to bytecode and runs them as a **one-shot** execution
path; reusable runtimes are the interpreter path. Both engines agree on every
script in the test suite — **64/64 scripts, 471/471 checks, 0 known gaps** — and
`ezlang_parity_tests` fails when they diverge.

The VM runs literals, arithmetic (including int-only `%`), `print`, the variable
forms (`let`, `set`, `var`, `const`, `@name`, `value ! name`), word definitions
and calls, `if`/`else`/`endif`, `while`/`do`/`end`, `start limit for name ...
end`, `break`, `continue`, `return`, the six comparisons, the stack shufflers,
table literals and accessors, block frames, quoted blocks and `call`,
`try`/`catch`/`throw` for explicit script throws, the `array-map` stdlib word,
the `trace` debug word, JSON conversion words, and the host's native words.
It follows the interpreter's rules for all of them:
a frame per call, `let` refusing a rebind, `set` reaching only a local it can
see, globals only through their explicit syntax, a `const` refusing assignment,
arity checked at the call site, and a call-depth limit.

Quoted blocks execute in their defining module's word and global environment,
with their own locals; `call` respects `maxCallDepth` and evaluating a `quote`
respects the allocation budget on both engines.

`try ... catch name ... end` catches only explicit values sent by `throw`. The
catch binding receives the original `StackValue`; runtime errors and resource
limits remain uncatchable. A caught throw discards values above the stack depth
at `try` entry, but does not restore values the body consumed.

`trace` writes its dump through `EzHostIo`, and both engines render it with the
same formatter, so the text is byte-identical. Every token the tokenizer
produces is now understood by the compiler; what remains are the context checks,
such as `return` outside a word.

`tests/parity_tests.cpp` runs every script in `tests/` on both engines and
compares the observable result, so any disagreement fails the suite.

Word scope:

- a `word` at the top level belongs to its module and is visible everywhere in
  that module and to everything it imports into
- a `word` inside a call belongs to **that call**. It is visible to the body of
  the call and to the other words that call defines, it shadows a module word of
  the same name while the call runs, and it is gone when the call returns —
  including when the call fails
- a nested definition is not hoisted: a word defined later in the same body is
  not callable earlier in that body
- words are looked up local-call scopes innermost first, then the module's own
  words, then visible imports, with the ambiguity rule above
- a word is *not* lexical over variables: a nested definition does not capture
  the call's `let` bindings. Calling it later reads the caller's own frame,
  which is why a captured name is "unknown" rather than stale
- top-level definitions are collected before the program runs, so a word may
  call one defined further down the file; redefining a top-level word replaces
  it, and the last definition wins silently

Variable lookup precedence, highest first:

1. the current call's own locals, innermost block frame outward
2. the word being called — a bare name that is not a local resolves as a word
3. a visible module global (declared with `var`), then host bindings, then
   imported names, by the module visibility rules above

A global is never read by bare name: `@name` reads it and `value ! name` writes
it. So a local and a global of the same name never fight — the local wins inside
the call that declared it, and `@name` still reaches the global.

Block scope:

- an `if`/`else` branch, a `while` body and a `for` body each run in a frame of
  their own (`FrameKind::Block`), entered where the block is written and left on
  every way out: `break`, `continue`, `return` and an error
- a `let` inside a block is gone after the `endif`, and a loop body starts
  every iteration with the bindings it started the first one with
- a block frame chains to the frame it runs inside, so a body still sees the
  enclosing call's locals and `set` inside a loop reaches the word's own
  binding
- a word frame does not chain: a callee still cannot see any local of its
  caller, block frames included
- plain `#"path"` includes preserve everything-visible behavior, including transitive dependencies
- `export { name, ... }` restricts script-visible words and globals to the listed names
- `import { name, ... } from "path"` exposes only the selected exported names and does not re-export transitive dependencies
- a module's own definitions take precedence over imports; a word always executes in its defining module
- multiple import directives for the same module are additive: any plain include makes all exported names visible
- if two different imported modules expose the same name, lookup fails with an ambiguity error instead of silently choosing one
- native words remain host-global and available to every module
- directives occupy one line

Current CLI behavior:

- loads the root module from disk
- resolves includes from disk, relative to the including file
- compiles the module graph directly, keeping module names on tokens for diagnostics

Embedded hosts can replace that with in-memory or application-specific resolution:

```cpp
EzEngine engine(EzEngineConfig{
    .nativeRegistrars = {},
    .importResolver = [](const std::string&, const std::string& importPath) {
        return EzLoadedModule{.moduleName = importPath, .source = files.at(importPath)};
    }
});
```

---

## Example

```cpp
EzEngine engine;

auto program = engine.compile(R\"(
    word square 1
        dup *
    end

    word readScore 0
        @score
    end
)\", "plugin.ez");

EzRuntime runtime = engine.createRuntime(program, EzRuntimeLimits{
    .instructionBudget = 100000,
    .maxCallDepth = 64,
    .cancelRequested = {}
});

runtime.registerHostFunction(
    "host-add",
    2,
    [](const std::vector<StackValue>& args) {
        return std::vector<StackValue>{std::get<int>(args[0]) + std::get<int>(args[1])};
    }
);

runtime.setGlobal("score", 42);
runtime.pcallInitialize();

auto square = runtime.callWord("square", { StackValue{5} });
auto score = runtime.pcallWord("readScore");
```

To intentionally share globals:

```cpp
auto sharedEnv = std::make_shared<EzEnvironment>();

EzRuntime runtimeA = engine.createRuntime(program);
EzRuntime runtimeB = engine.createRuntime(program);

runtimeA.setGlobalEnvironment(sharedEnv);
runtimeB.setGlobalEnvironment(sharedEnv);
```

---

## Current gaps

These APIs are usable now, but still evolving.

Areas likely to expand next:

- qualified module access and richer module tooling
- per-module execution budgets (limits are currently per runtime, not per module)
- a reusable VM runtime alongside the interpreter path (the VM is one-shot)
- bytecode caching for reusable compiled programs

For the full milestone plan, see [`ROADMAP.md`](../ROADMAP.md). For the
historical v1 verification, see [`V1_READINESS.md`](V1_READINESS.md).
