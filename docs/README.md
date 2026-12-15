# EzLang documentation

Everything you need to embed, extend, and understand EzLang.

The reusable engine is **`ezlang_core`**. The `ezlang` executable is one host
built on top of it; the same API is available to any C++ application that links
the core.

[Project README](../README.md) ·
[Examples](../examples/README.md) ·
[Roadmap](../ROADMAP.md) ·
[Changelog](../CHANGELOG.md)

---

## Start here

| If you want to… | Read |
| --- | --- |
| Embed EzLang in a C++ application | [Embedding guide](EMBEDDING.md) |
| Parse/serialize JSON and use arena records, callbacks, and explicit exceptions | [Advanced guide](ADVANCED_GUIDE.md) |
| Look up a type or method | [API reference](API.md) |
| Understand module isolation and imports | [Module environments](MODULE_ENVIRONMENTS.md) |
| See how v1.0.0 was verified | [v1 readiness record](V1_READINESS.md) |
| Run a complete host | [Examples](../examples/README.md) |

---

## Reading paths

### I want to embed the engine

1. [Embedding guide: what to link](EMBEDDING.md#1-what-to-link)
2. [A minimal host](EMBEDDING.md#3-minimal-host)
3. [Host functions and values](EMBEDDING.md#4-host-functions-and-values)
4. [Error handling](EMBEDDING.md#5-error-handling)
5. [Sandboxing and cancellation](EMBEDDING.md#6-sandboxing-and-cancellation)
6. [API reference](API.md)

### I want to understand the runtime

1. [Advanced guide: representation and lifetime](ADVANCED_GUIDE.md#1-choose-the-right-representation)
2. [API: core types](API.md#core-types)
3. [API: runtime API](API.md#runtime-api)
4. [Module environments](MODULE_ENVIRONMENTS.md)
5. [Loader API](API.md#loader-api)

### I want to see working code

- [`embed_basic.cpp`](../examples/embed_basic.cpp) — compile, initialize, call
- [`embed_modules.cpp`](../examples/embed_modules.cpp) — in-memory modules
- [`embed_sandbox.cpp`](../examples/embed_sandbox.cpp) — limits and cancellation
- [`embed_values.cpp`](../examples/embed_values.cpp) — tables and userdata
- [`all.ez`](../examples/all.ez) — the language tour
- [`try_catch.ez`](../tests/try_catch.ez) — recover from explicit throws
- [`order_validation.ez`](../examples/order_validation.ez) — catch an inventory validation error
- [`entity_record.ez`](../examples/entity_record.ez) — use named arena fields
- [`game_world.ez`](../examples/game_world.ez) — linked entities and pointer-based updates
- [`arena_stack.ez`](../examples/arena_stack.ez) — a reusable arena-backed stack

---

## Reference map

| Document | Status | Covers |
| --- | --- | --- |
| [Advanced guide](ADVANCED_GUIDE.md) | Current | Arena-backed data, pointer lifetimes, blocks, callbacks, and limits |
| [API reference](API.md) | Current for v1.0.0 | Host-facing C++ types, engine, runtime, loader, block/quote and memory values |
| [Embedding guide](EMBEDDING.md) | Current for v1.0.0 | Recipes, host I/O, limits, modules, call frames |
| [Module environments](MODULE_ENVIRONMENTS.md) | Current for v1.0.0 | Per-module state, lookup, imports and exports |
| [v1 readiness](V1_READINESS.md) | Historical | The blockers and checklist that produced v1.0.0 |

---

## At a glance

| Property | Value |
| --- | --- |
| Language model | Stack-based, postfix, word-oriented |
| Reference engine | Interpreter |
| Second engine | Bytecode VM |
| Interpreter/VM parity | 63/63 scripts, 471/471 checks, 0 known gaps |
| Host boundary | `EzEngine` → `EzCompiledProgram` → `EzRuntime` |
| Core I/O | None; the host installs `EzHostIo` and native words |
| Runtime limits | Instructions, call depth, stack, tables, strings, arena cells, JSON depth, allocation, cancellation |
| License | MIT |

---

## See also

- [Project README](../README.md) — language overview, quick start, examples
- [Roadmap](../ROADMAP.md) — milestones and future work
- [Changelog](../CHANGELOG.md) — release history
