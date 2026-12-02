# Module environments: implementation notes

This design is being implemented against the current interpreter runtime.

## Current architecture

- `EzEnvironment` already supports `parent` chaining for value bindings.
- The runtime owns one root global environment.
- `EzEngine::compile` already resolves modules once and tags every token with its source module.
- Before this change, word definitions were stored in one interpreter-wide dictionary and globals were read from that single root environment.

## Implementation direction

1. Give each resolved module an `EzEnvironment` whose parent is the shared host/root environment.
2. Store the defining module with every user word. Calls execute in that module's environment rather than the caller's.
3. Retain include edges as module imports. Visibility begins with existing include-once behavior (visible to the including module and its dependents).
4. Restrict imported names with `import { name, ... } from "module"` directives. Ordinary includes remain compatible; explicit imports expose only the listed words and globals.
5. Keep native words host-global and available to every module.
6. Keep host APIs operating on the root environment, with module-environment inspection available for diagnostics and controlled integration.

## Required regressions

- Two modules can define the same word without overwriting each other.
- Globals declared by one module are not visible to unrelated modules.
- A module's own words and globals remain available inside its words, including when called by another module.
- Selected imports expose listed bindings while unlisted bindings fail normal name lookup.
- Existing diamond include, duplicate side-effect, diagnostics, runtime isolation, and shared-host-environment tests remain green.

## Status

Implemented in the interpreter with explicit one-line `export { ... }` and `import { ... } from "..."` directives. Host APIs include `moduleEnvironment(...)` and module-qualified word calls. Existing smoke tests and the file-based module/diamond tests pass. The VM does not yet implement module-environment parity.
