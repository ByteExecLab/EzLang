# Module environments

How EzLang keeps module state separate while still letting modules compose.

**Status:** implemented on both engines · [Docs index](README.md) ·
[API reference](API.md)

---

## At a glance

| Concept | Rule |
| --- | --- |
| Environment | Each module has its own `EzEnvironment` |
| Parent | Every module environment chains to the shared host/root environment |
| Identity | The resolver's module name is the deduplication and environment key |
| Isolation | Unrelated modules cannot see each other's globals |
| Visibility | Plain includes expose a module's full export set; `export` and selective imports narrow it |
| Ambiguity | Two imports exposing one name is an error, never source-order luck |
| Host calls | Unqualified host calls always start from the root module |

---

## Architecture

- `EzEnvironment` supports `parent` chaining for value bindings.
- The runtime owns one root global environment.
- `EzEngine::compile` resolves modules once and tags every token with its source
  module.
- The interpreter stores one module record per resolved module: name, source,
  environment, words, exports, and import links.
- `Interpreter::ModuleScope` makes module and environment switches
  exception-safe and restores the previous context on scope exit.
- The VM carries the same module table and export information in its compiled
  program; its base frame is the root module, not module 0.
- The root module is the explicit default host call context. It is restored
  after initialization and at every host call boundary.

Relevant code:

- [`src/Interpreter.cpp`](../src/Interpreter.cpp) — module records, lookup,
  `ModuleScope`
- [`src/vm.cpp`](../src/vm.cpp) — module table, word resolution, base frame
- [`src/Loader.cpp`](../src/Loader.cpp) — module graph and directives
- [`src/EzEngine.h`](../src/EzEngine.h) — compiled module metadata

---

## Lookup rules

1. Frame-local bindings from `let`
2. The current module's own words and globals
3. The shared host environment through `EzEnvironment::parent`
4. Direct imports, in deterministic form:
   - plain include: all exported names
   - selective import: only the listed exported names
   - named imports do not re-export through further named imports
   - plain includes may expose names imported by the included module
5. Two different imported modules exposing the same name is a runtime ambiguity
   error

Multiple import directives for the same module pair are additive. A later plain
include is not restricted by an earlier selective import.

A word always runs in the environment of the module that defined it, not the
caller's. That is what lets two modules define the same word or global without
overwriting each other.

---

## Required regressions

These are the behaviours the test suite protects:

- Two modules can define the same word without overwriting each other.
- Globals declared by one module are not visible to unrelated modules.
- A module's own words and globals remain available inside its words, including
  when called by another module.
- Selected imports expose listed bindings while unlisted bindings fail normal
  name lookup.
- A trailing include does not change the root module used by later host calls.
- Duplicate import directives do not collapse into a restrictive filter.
- Ambiguous imported words and globals produce structured runtime errors.
- Diamond includes run their top-level code once.
- Diagnostics keep the right module, line, column, and snippet.
- Runtime isolation and shared-host-environment tests remain green.

See [`tests/parity_tests.cpp`](../tests/parity_tests.cpp) and the module scripts
under [`tests/`](../tests) for the executable form.

---

## Status

Implemented on both engines with one-line `export { ... }` and
`import { ... } from "..."` directives. Host APIs include
`moduleEnvironment(...)`, `moduleNames()`, `rootModuleName()`, and
module-qualified word calls.

The parity suite reports **64/64 scripts agree, 471/471 checks, 0 known gaps**,
including module environments, include-once, nested words, block frames, and
quoted blocks.

A `quote ... end` block remembers the module that defined it. Calling it from
another module resolves its words and globals in the defining module, while its
locals remain private to that call; this is not a closure over the caller's
frame.

The VM remains a one-shot execution path; the interpreter remains the reference
implementation.
