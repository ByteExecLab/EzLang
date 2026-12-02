# Embedding examples

Each example is a standalone C++20 program linking `ezlang_core`. They are built by default when `EZLANG_BUILD_EXAMPLES=ON`.

| Example | Demonstrates |
| --- | --- |
| [`embed_basic.cpp`](embed_basic.cpp) | Compile once, register a host function, inject a global, initialize, and make repeated calls. |
| [`embed_modules.cpp`](embed_modules.cpp) | In-memory module resolution, include-once identity, exports/imports, module-qualified calls, and module-state inspection. |
| [`embed_sandbox.cpp`](embed_sandbox.cpp) | Protected startup/calls, structured errors, instruction budgets, cancellation hooks, and per-call budget resets. |
| [`embed_values.cpp`](embed_values.cpp) | Returning script tables to C++, passing typed userdata into script, and calling host functions with mixed values. |

Build and run from the repository root:

```bash
cmake -S . -B build -DEZLANG_BUILD_EXAMPLES=ON
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

For single-configuration generators, omit `--config Release` and `-C Release`.

Executables use the `ezlang_` prefix, for example `ezlang_embed_basic` and `ezlang_embed_modules`. On multi-configuration generators they are in the configuration-specific build directory.

All examples return a nonzero exit code on unexpected failure. The sandbox example deliberately exercises script failures and a runaway loop; those failures are expected and are reported through `EzCallResult` without terminating the host.

See [`../docs/EMBEDDING.md`](../docs/EMBEDDING.md) for the integration guide and [`../docs/API.md`](../docs/API.md) for the API reference.
