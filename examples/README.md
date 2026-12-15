# Embedding examples

The C++ examples are standalone C++20 programs linking `ezlang_core`; they are built by default when `EZLANG_BUILD_EXAMPLES=ON`. The `.ez` files are standalone language examples runnable with the CLI.

| Example | Demonstrates |
| --- | --- |
| [`embed_basic.cpp`](embed_basic.cpp) | Compile once, register a host function, inject a global, initialize, and make repeated calls. |
| [`embed_modules.cpp`](embed_modules.cpp) | In-memory module resolution, include-once identity, exports/imports, module-qualified calls, and module-state inspection. |
| [`embed_sandbox.cpp`](embed_sandbox.cpp) | Protected startup/calls, structured errors, instruction budgets, cancellation hooks, and per-call budget resets. |
| [`embed_values.cpp`](embed_values.cpp) | Returning script tables to C++, passing typed userdata into script, and calling host functions with mixed values. |
| [`memory_record.ez`](memory_record.ez) | Store and update a fixed-layout game entity (`x`, `y`, `health`) in an arena. |
| [`memory_linked_list.ez`](memory_linked_list.ez) | Link arena-allocated nodes with pointers and traverse until `nil`. |
| [`memory_reuse.ez`](memory_reuse.ez) | Free an allocation, reuse its range, and keep old pointers invalid. |
| [`game_world.ez`](game_world.ez) | Simulate combat across linked entity records, update health through pointers, and free the world arena. |
| [`arena_stack.ez`](arena_stack.ez) | Implement a LIFO stack from linked arena nodes, then reuse freed allocations. |
| [`order_validation.ez`](order_validation.ez) | Validate an inventory request, catch a structured domain error, and continue processing. |
| [`entity_record.ez`](entity_record.ez) | Use named fields in arena-backed game entities through `std/std_record.ez`. |

Build and run from the repository root:

```bash
cmake -S . -B build -DEZLANG_BUILD_EXAMPLES=ON
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

For single-configuration generators, omit `--config Release` and `-C Release`.

The `.ez` language examples are standalone scripts, not CMake targets. Run one with
`build/ezlang examples/order_validation.ez`; add `--vm` before the path to run it
on the bytecode VM. The `.out` file beside each script shows expected output.

Executables use the `ezlang_` prefix, for example `ezlang_embed_basic` and `ezlang_embed_modules`. On multi-configuration generators they are in the configuration-specific build directory.

All examples return a nonzero exit code on unexpected failure. The sandbox example deliberately exercises script failures and a runaway loop; those failures are expected and are reported through `EzCallResult` without terminating the host.

See [`../docs/ADVANCED_GUIDE.md`](../docs/ADVANCED_GUIDE.md) for advanced language patterns, [`../docs/EMBEDDING.md`](../docs/EMBEDDING.md) for the integration guide, and [`../docs/API.md`](../docs/API.md) for the API reference.
