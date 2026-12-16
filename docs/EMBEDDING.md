# Embedding guide

**Status:** current for v1.0.0 · [Docs index](README.md) · [Advanced guide](ADVANCED_GUIDE.md) · [API reference](API.md) · [Examples](../examples/README.md)

EzLang's host boundary is `EzEngine` + `EzRuntime`: compile a reusable
`EzCompiledProgram`, create a runtime, register capabilities, initialize once,
and call words as needed. The interpreter is the reference embedding backend;
the VM is a one-shot execution path that currently agrees with it on all
**64/64 scripts and 471/471 parity checks**, with no known gaps. Coverage includes
quoted blocks, `array-map`, managed arenas, and checked pointers as well as the
core language.

## Contents

1. [What to link](#1-what-to-link)
2. [Host I/O: the engine is silent by default](#2-host-io-the-engine-is-silent-by-default)
3. [Minimal host](#3-minimal-host)
4. [Host functions and values](#4-host-functions-and-values)
5. [Error handling](#5-error-handling)
6. [Sandboxing and cancellation](#6-sandboxing-and-cancellation)
7. [Environments and sharing](#7-environments-and-sharing)
8. [Call frames](#8-call-frames)
9. [Modules without filesystem access](#9-modules-without-filesystem-access)
10. [Build and test the examples](#10-build-and-test-the-examples)

---

## 1. What to link

The build produces two libraries, and the split is the point:

| Target | Contains | Link it when |
| --- | --- | --- |
| `ezlang_core` | the tokenizer, interpreter, VM, loader, `EzEngine`, `EzRuntime`, `EzHostIo` | always — this is the embeddable engine |
| `ezlang_cli` | `src/EzCli.cpp`, `std/StdIo.cpp`, `std/StdIoHost.cpp`, the platform stdin/stdout shim | only for the `ezlang` command-line executable |

`ezlang_core` never parses `argv`, never opens a file, and never writes to `std::cout` or reads `std::cin`. Every one of those is host policy that the embedder supplies:

- **source text** — `engine.compile(source, moduleName)`, or an `EzImportResolver` for imports;
- **capabilities** — `EzNativeRegistrar`s, for example your own I/O words;
- **text I/O** — an `EzHostIo` sink (see section 2).

The `ezlang` binary is `src/main.cpp` (a two-line forwarder) plus `ezlang_cli`. Nothing in the engine depends on the CLI, so an embedder can link `ezlang_core` alone. The core registers no I/O words at all: `PRINT` and `TRACE` go through the sink, and `sys-read-*` / `sys-write*` are registered by `registerStdIo` from `std/StdIo.cpp` in `ezlang_cli`.

---

## 2. Host I/O: the engine is silent by default

PRINT, TRACE and the `sys-write*` / `sys-read-*` words go through `EzHostIo`:

```cpp
struct EzHostIo {
    std::function<void(const std::string&)> write;              // output, no newline added
    std::function<std::optional<std::string>()> readLine;       // one line, nullopt at EOF
    std::function<bool()> isInteractive;                        // for the CLI's policy
};
```

A runtime built with no sink writes nothing and reads nothing — PRINT still pops its value, it just has nowhere to put it. That default is deliberate: an embedded plugin must not be able to print over the host's console.

Install a sink either on the engine config (every runtime it creates) or on the runtime itself:

```cpp
EzHostIo io;
io.write = [](const std::string& text) { my_log.append(text); };

EzEngine engine(EzEngineConfig{.hostIo = io});
auto runtime = engine.createRuntime(program);
```

```cpp
EzRuntime runtime = engine.createRuntime(program);
runtime.setHostIo(io);   // before initialize()
```

`sys-read-line`, `sys-read-int` and `sys-read-float` are only registered by `registerStdIo` (from `std/StdIo.h`, which lives in `ezlang_cli`); they call the sink's `readLine` and push `nil` at end of input. A host that wants input without the CLI registers its own words against its own source.

---

## 3. Minimal host

Include `EzEngine.h` and `EzRuntime.h`, then link `ezlang_core`.

```cpp
EzEngine engine;
auto program = engine.compile(R"(
word add-score 1
    @score +
end
)", "game.ez");

EzRuntime runtime = engine.createRuntime(program);
runtime.setGlobal("score", 10);

auto init = runtime.pcallInitialize();
if (!init.ok) {
    // Inspect init.error: phase, message, module/line/column, snippet, trace.
}

auto result = runtime.pcallWord("add-score", {StackValue{5}});
```

`pcallWord` is the public way to call a word by name. It works before
`initialize()` as well as after it, and every form has a throwing twin:

| | protected (error as data) | throwing |
|---|---|---|
| the word in the root module | `pcallWord(name, args)` | `callWord(name, args)` |
| a word in a named module | `pcallWordInModule(module, name, args)` | `callWordInModule(...)` |
| the whole program | `pcallRun()` | `initialize()` |

What a host can rely on:

- **arguments go on the stack left to right, results come back in order.** A
  word's arity is checked, and too few arguments is a structured error naming
  the arity, not a crash
- **surplus values come back.** A word with arity 1 called with two arguments
  runs, and the result holds the leftover value first and the word's own result
  last — nothing is silently trimmed. Leave the stack empty before a call if you
  want exactly the word's results
- **values cross by reference.** A table you build with `std::make_shared<EzTable>`
  and pass in is the table the script sees, so a `table-set` in the script is
  visible on your side, and the table the script returns is your own pointer
- **a failure names the word and module, and no line.** A host call has no
  source position, so it must not borrow the last token the script ran: `line`
  and `column` are 0 and the snippet is empty, while the trace holds the word
  you entered. A failure inside a word you called from script code still points
  at that script's call site
- **the runtime is reusable.** After a failed call the stack and the frame stack
  are where they were, and the next call behaves as if the failure never
  happened

`pcallRun()` is the shorter form when the host just wants to run the program:
`engine.createRuntime(program).pcallRun(hostIo)` installs the sink, runs the
top-level code, and returns the error as data instead of throwing.

A program can be compiled once and used to construct multiple independent runtimes. Registration and host-global injection must happen before initialization so top-level code can use them.

For the complete version with host functions and error handling, see [`embed_basic.cpp`](../examples/embed_basic.cpp).

---

## 4. Host functions and values

Prefer `registerHostFunction(name, arity, callback)` for ordinary native functions. Arguments arrive left-to-right as `std::vector<StackValue>`; returned values are pushed in vector order.

```cpp
runtime.registerHostFunction("host-add", 2, [](const auto& args) {
    return std::vector<StackValue>{
        StackValue{std::get<int>(args[0]) + std::get<int>(args[1])}
    };
});
```

Validate value types before using `std::get`. For userdata, prefer the typed helpers over manual casts. Exceptions from a host callback are converted to script runtime errors at the runtime boundary.

`StackValue` supports `nil`, numbers, strings, booleans, tables, quoted blocks, arenas, pointers, and userdata. These values cross the host boundary as shared handles where applicable; retaining a table or arena keeps observing the same object. Arena pointers are weak, checked handles, so retain the arena for as long as a pointer may be used. Create typed userdata with `makeUserDataValue<T>(handle, typeName)` and read it with `getUserData<T>(value, typeName)`, which checks both the recorded C++ type and the host-visible name before returning a typed `shared_ptr<T>`. `isUserData<T>(...)` is the non-throwing check for the same conditions.

```cpp
struct Player { int health = 100; };

auto player = std::make_shared<Player>();

runtime.setGlobalUserData("player", player, "Player");
runtime.registerHostFunction("player-heal", 2, [](const std::vector<StackValue>& args) {
    auto target = getUserData<Player>(args[0], "Player");
    target->health += std::get<int>(args[1]);
    return std::vector<StackValue>{StackValue{target->health}};
});
```

Raw userdata with only `shared_ptr<void>` plus a type name is still supported; typed extraction from legacy values requires the explicit type name.

See [`embed_values.cpp`](../examples/embed_values.cpp).

Use `registerNativeWord(...)` only when direct `Interpreter`/stack access is necessary. Native words are host capabilities available to every script module.

---

## 5. Error handling

- `compile(...)`, `initialize()`, `callWord(...)`, and `callWordInModule(...)` use throwing APIs; catch `EzException` for structured script failures.
- `pcallInitialize()`, `pcallWord(...)`, and `pcallWordInModule(...)` return `EzCallResult` and are preferable at an untrusted-plugin boundary.
- On failure, inspect `result.error->phase`, `message`, `module`, `line`, `column`, `snippet` and `trace` — one flat `EzError` (`error->position()` renders `module:line:column`).
- A failed initialization does not mark the runtime initialized.

The host still owns policy: report the error, disable the plugin, retry with different input, or stop using that runtime.

See [`embed_sandbox.cpp`](../examples/embed_sandbox.cpp).

---

## 6. Sandboxing and cancellation

`EzRuntimeLimits` controls instruction count, nested word/block depth, stack depth, individual table size, arena cell capacity, individual string size, aggregate allocation per call cycle, and JSON nesting depth. See the [advanced guide](ADVANCED_GUIDE.md#6-understand-lifetime-and-limits) for memory lifetimes and [JSON boundaries](ADVANCED_GUIDE.md#json-boundaries).

```cpp
EzRuntime runtime = engine.createRuntime(program, EzRuntimeLimits{
    .instructionBudget = 100000,
    .maxCallDepth = 64,
    .cancelRequested = [&stop] { return stop.load(); },
    .maxStackDepth = 1024,
    .maxTableEntries = 10000,
    .maxStringBytes = 1024 * 1024,
    .maxAllocationBudget = 100000,
    .maxJsonDepth = 128
});
```

Instruction and allocation counters reset before each initialize/call cycle. Cancellation is cooperative: the callback is polled between instructions, so the host can connect it to an atomic stop flag or another application cancellation mechanism.

Resource limits do not automatically restrict host functions. Expose only the natives and userdata operations the script should be allowed to use. EzLang's embedded resolver performs no implicit disk access, and `ezlang_core` includes no `<filesystem>` at all; filesystem resolution is installed explicitly by the CLI.

---

## 7. Environments and sharing

Each runtime has a host/root `EzEnvironment` and one environment per module, with each module environment's `parent` pointing at the host environment.

- `setGlobal(...)` creates a host binding when no root-visible binding exists and updates an existing visible binding in its owning environment.
- `getGlobal(...)`, `setGlobal(...)`, and `hasGlobal(...)` use the root module's visible lookup path.
- `globalEnvironment()` returns the host environment.
- `setGlobalEnvironment(...)` replaces the host environment before initialization and reparents module environments to it.
- `moduleEnvironment(name)` inspects one module's own bindings, including private bindings.
- `moduleNames()` lists resolved modules, and `rootModuleName()` reports the default call context.

Unqualified host calls (`callWord(...)`, `pcallWord(...)`) always start from the root module. Finishing initialization never leaves the runtime pointed at the module that happened to contain the last token.

Two runtimes are isolated by default. To intentionally share host state, create one `shared_ptr<EzEnvironment>` and install it into both runtimes **before** initialization. Module-private bindings are not shared by that operation.

---

## 8. Call frames

Every word call runs in a frame of its own. Locals bound by `let`/`set` belong
to the call that ran them, so calling a word twice gives two separate `x`, a
callee cannot read its caller's locals, and a local is gone when the call
returns. A failing call unwinds its frames too: `pcallWord` never leaves the
stack deeper than it found it.

`let` binds into one frame and a second `let` of the same name is an error;
`set` changes a local the frame can see and never falls back to a global, which
is spelled `! name`. A global is always read with `@name`, so a local and a
global of the same name cannot conflict.

A `word` defined while a call runs belongs to that call, not to the module: the
call's other words can use it, it shadows a module word of the same name while
the call runs, and it is gone when the call returns. `hasWord` and `pcallWord`
on the host therefore see only the module's own words and its imports — a
nested definition never becomes reachable from outside.

An `if`/`else` branch, a `while` body and a `for` body get a frame of their own
too (`FrameKind::Block`), which is what makes a block's `let` block-scoped
without making a loop body forget the call it runs in: a body sees the enclosing
call's locals and can `set` them, but its own bindings are gone after the
`endif` and fresh on every iteration.

A host can read the stack while a script runs, from a native word:

```cpp
void registerStackView(Interpreter& interpreter) {
    interpreter.registerNativeWord("show-stack", 0, [](Interpreter& self) {
        for (const Frame& frame : self.callFrames()) {
            // frame.word is empty for the top level
            std::cout << (frame.word.empty() ? "<top>" : frame.word)
                      << "  " << frame.module << ":" << frame.line
                      << ":" << frame.column << "\n";
        }
        return ControlSignal::None;
    });
}
```

`callFrames()` returns a copy, outermost first, so a host can inspect a running
program without being able to modify it. `frameDepth()` counts frames including
the top level, which makes it the check for "did this call clean up after
itself".

---

## 9. Modules without filesystem access

The engine has no file access of its own. `engine.compile(source, "script.ez")`
takes source text you already have, and every `#"path"` or `import { ... } from
"path"` inside it is answered by the `EzImportResolver` you supply — map
`(fromModule, importPath)` to source and a stable module name:

```cpp
EzEngine engine(EzEngineConfig{
    .nativeRegistrars = {},
    .importResolver = [&files](const std::string&, const std::string& path) {
        return EzLoadedModule{.moduleName = path, .source = files.at(path)};
    }
});
```

The returned `moduleName` is the deduplication and environment identity. A module body executes once per runtime even in a diamond graph. Missing resolvers, resolver failures, empty names, and recursive includes are load errors. There is no default resolver: an engine built without one compiles a program with no imports fine, and fails a program that has one with a load error naming the import.

A resolver can refuse as well as fetch — this is the place to keep a sandboxed
script away from modules it should not reach, and to serve source from a bundle,
memory or the network instead of disk.

Plain includes keep everything-visible behavior. `export { ... }` limits a module's public bindings; `import { ... } from "..."` selects only particular names. Multiple directives for the same module are additive, so a plain include after a selective import exposes the full export set.

A module's own names win over imports, and host bindings win over imported bindings. If two different imported modules expose the same name, lookup fails with a runtime ambiguity error instead of silently picking one; use a selective import or a module-qualified call to disambiguate.

Script export rules do not prevent the trusted host from inspecting `moduleEnvironment(...)` or making a module-qualified call.

```cpp
auto result = runtime.pcallWordInModule("counter.ez", "reads");
```

See [`embed_modules.cpp`](../examples/embed_modules.cpp).

---

## 10. Build and test the examples

```bash
cmake -S . -B build -DEZLANG_BUILD_EXAMPLES=ON
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

Examples are built as `ezlang_embed_basic`, `ezlang_embed_modules`, `ezlang_embed_sandbox`, and `ezlang_embed_values`. When smoke tests are enabled, the examples are also registered with CTest, so mistakes in the documentation's runnable programs fail the suite.

For declarations and detailed method behavior, see the
[API reference](API.md). For the documentation index, see
[`docs/README.md`](README.md).
