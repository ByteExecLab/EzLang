# Module environments: implementation notes

This design is implemented in the interpreter runtime. The VM still needs parity work.

## Current architecture

- `EzEnvironment` supports `parent` chaining for value bindings.
- The runtime owns one root global environment.
- `EzEngine::compile` resolves modules once and tags every token with its source module.
- `Interpreter` stores one `EzModuleRuntime` record per resolved module: name, source, environment, words, exports, and import links.
- `Interpreter::ModuleScope` makes module and environment switches exception-safe and restores the previous context on scope exit.
- The root module is the explicit default host call context. It is restored after initialization and at every host call boundary.

## Lookup rules

1. Frame-local bindings from `let`
2. The current module's own words and globals
3. The shared host environment through `EzEnvironment::parent`
4. Direct imports in deterministic form:
   - plain include: all exported names
   - selective import: only listed exported names
   - named imports do not re-export through further named imports
   - plain includes may expose names imported by the included module
5. Two different imported modules exposing the same name is a runtime ambiguity error

Multiple import directives for the same module pair are additive. A later plain include is not restricted by an earlier selective import.

## Required regressions

- Two modules can define the same word without overwriting each other.
- Globals declared by one module are not visible to unrelated modules.
- A module's own words and globals remain available inside its words, including when called by another module.
- Selected imports expose listed bindings while unlisted bindings fail normal name lookup.
- A trailing include does not change the root module used by later host calls.
- Duplicate import directives do not collapse into a restrictive filter.
- Ambiguous imported words and globals produce structured runtime errors.
- Existing diamond include, duplicate side-effect, diagnostics, runtime isolation, and shared-host-environment tests remain green.

## Status

Implemented in the interpreter with explicit one-line `export { ... }` and `import { ... } from "..."` directives. Host APIs include `moduleEnvironment(...)`, `moduleNames()`, `rootModuleName()`, and module-qualified word calls. The VM does not yet implement module-environment parity.
