# Embedding guide

EzLang's host boundary is `EzEngine` + `EzRuntime`: compile a reusable `EzCompiledProgram`, create a runtime, register capabilities, initialize once, and call words as needed. The interpreter is the reference embedding backend; the VM is a separate one-shot execution path and does not yet have full module-environment parity.

## 1. Minimal host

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
    // Inspect init.error: phase, message, module/line/column, snippet.
}

auto result = runtime.pcallWord("add-score", {StackValue{5}});
```

A program can be compiled once and used to construct multiple independent runtimes. Registration and host-global injection must happen before initialization so top-level code can use them.

For the complete version with host functions and error handling, see [`embed_basic.cpp`](../examples/embed_basic.cpp).

## 2. Host functions and values

Prefer `registerHostFunction(name, arity, callback)` for ordinary native functions. Arguments arrive left-to-right as `std::vector<StackValue>`; returned values are pushed in vector order.

```cpp
runtime.registerHostFunction("host-add", 2, [](const auto& args) {
    return std::vector<StackValue>{
        StackValue{std::get<int>(args[0]) + std::get<int>(args[1])}
    };
});
```

Validate value types before using `std::get`. For userdata, prefer the typed helpers over manual casts. Exceptions from a host callback are converted to script runtime errors at the runtime boundary.

`StackValue` supports `nil`, integers, doubles, strings, booleans, tables, and userdata. Tables are shared pointers: retaining or passing one shares its mutations. Create typed userdata with `makeUserDataValue<T>(handle, typeName)` and read it with `getUserData<T>(value, typeName)`, which checks both the recorded C++ type and the host-visible name before returning a typed `shared_ptr<T>`. `isUserData<T>(...)` is the non-throwing check for the same conditions.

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

## 3. Error handling

- `compile(...)`, `initialize()`, `callWord(...)`, and `callWordInModule(...)` use throwing APIs; catch `EzException` for structured script failures.
- `pcallInitialize()`, `pcallWord(...)`, and `pcallWordInModule(...)` return `EzCallResult` and are preferable at an untrusted-plugin boundary.
- On failure, inspect `result.error->phase`, `message`, `location`, and `snippet`.
- A failed initialization does not mark the runtime initialized.

The host still owns policy: report the error, disable the plugin, retry with different input, or stop using that runtime.

See [`embed_sandbox.cpp`](../examples/embed_sandbox.cpp).

## 4. Sandboxing and cancellation

`EzRuntimeLimits` controls instruction count, nested word depth, stack depth, individual table size, individual string size, and aggregate allocation per call cycle.

```cpp
EzRuntime runtime = engine.createRuntime(program, EzRuntimeLimits{
    .instructionBudget = 100000,
    .maxCallDepth = 64,
    .cancelRequested = [&stop] { return stop.load(); },
    .maxStackDepth = 1024,
    .maxTableEntries = 10000,
    .maxStringBytes = 1024 * 1024,
    .maxAllocationBudget = 100000
});
```

Instruction and allocation counters reset before each initialize/call cycle. Cancellation is cooperative: the callback is polled between instructions, so the host can connect it to an atomic stop flag or another application cancellation mechanism.

Resource limits do not automatically restrict host functions. Expose only the natives and userdata operations the script should be allowed to use. EzLang's embedded resolver performs no implicit disk access; filesystem resolution is installed explicitly by the CLI.

## 5. Environments and sharing

Each runtime has a host/root `EzEnvironment` and one environment per module, with each module environment's `parent` pointing at the host environment.

- `setGlobal(...)` creates a host binding when no root-visible binding exists and updates an existing visible binding in its owning environment.
- `getGlobal(...)`, `setGlobal(...)`, and `hasGlobal(...)` use the root module's visible lookup path.
- `globalEnvironment()` returns the host environment.
- `setGlobalEnvironment(...)` replaces the host environment before initialization and reparents module environments to it.
- `moduleEnvironment(name)` inspects one module's own bindings, including private bindings.
- `moduleNames()` lists resolved modules, and `rootModuleName()` reports the default call context.

Unqualified host calls (`callWord(...)`, `pcallWord(...)`) always start from the root module. Finishing initialization never leaves the runtime pointed at the module that happened to contain the last token.

Two runtimes are isolated by default. To intentionally share host state, create one `shared_ptr<EzEnvironment>` and install it into both runtimes **before** initialization. Module-private bindings are not shared by that operation.

## 6. Modules without filesystem access

Supply an `EzImportResolver` to map `(fromModule, importPath)` to source and a stable module name:

```cpp
EzEngine engine(EzEngineConfig{
    .nativeRegistrars = {},
    .importResolver = [&files](const std::string&, const std::string& path) {
        return EzLoadedModule{.moduleName = path, .source = files.at(path)};
    }
});
```

The returned `moduleName` is the deduplication and environment identity. A module body executes once per runtime even in a diamond graph. Missing resolvers, resolver failures, empty names, and recursive includes are load errors.

Plain includes keep everything-visible behavior. `export { ... }` limits a module's public bindings; `import { ... } from "..."` selects only particular names. Multiple directives for the same module are additive, so a plain include after a selective import exposes the full export set.

A module's own names win over imports, and host bindings win over imported bindings. If two different imported modules expose the same name, lookup fails with a runtime ambiguity error instead of silently picking one; use a selective import or a module-qualified call to disambiguate.

Script export rules do not prevent the trusted host from inspecting `moduleEnvironment(...)` or making a module-qualified call.

```cpp
auto result = runtime.pcallWordInModule("counter.ez", "reads");
```

See [`embed_modules.cpp`](../examples/embed_modules.cpp).

## 7. Build and test the examples

```bash
cmake -S . -B build -DEZLANG_BUILD_EXAMPLES=ON
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

Examples are built as `ezlang_embed_basic`, `ezlang_embed_modules`, `ezlang_embed_sandbox`, and `ezlang_embed_values`. When smoke tests are enabled, the examples are also registered with CTest, so mistakes in the documentation's runnable programs fail the suite.

For declarations and detailed method behavior, see the [API reference](API.md).
