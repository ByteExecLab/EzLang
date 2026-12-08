# EzLang v1 readiness

**Status:** historical record of the v1.0.0 release · [Docs index](README.md) ·
[API reference](API.md) · [Changelog](../CHANGELOG.md)

This page is the verification record for v1.0.0. It documents the blockers that
existed before the release and the checks that closed them; it is not a current
roadmap. For what ships today, start at the [documentation index](README.md).

What stood between the tree at `25d4b62` and a v1 release, checked against the
code rather than against the roadmap's checkboxes. Every blocker below was
reproduced on `devel`; each fix is recorded next to it, and the release todo is
checked off at the end.

Result: **v1.0.0.** B1-B4 are closed and every item in the release todo below is
done.

---

## Blockers

### ~~B1. The `cond while … do` form is broken on both engines~~

A loop whose condition is written *before* `while` mis-collects its tokens: the
collector stops on the first token of the body, so the body is treated as the
condition and the real body is never collected.

```ez
0 var i
@i 3 < while @i print @i 1 + ! i do end
```

| engine | result |
| --- | --- |
| interpreter | prints `0`, then `[ERROR]: WHILE condition stack underflow` |
| VM | prints `0`, `1`, then `[VM]: WHILE condition stack underflow` |

The while-first form is correct on both engines:

```ez
0 var i
while @i 3 < do @i print @i 1 + ! i end
```

Why it is a blocker and not a wart:

- It is the form a reader writes first, and it is the form the README's
  `while / do / end` line invites.
- **The test suite cannot see it.** Every loop in `tests/` is written
  while-first (`tests/while_basic.ez` starts `5 while dup 0 > do`), so the suite
  is green while a documented form is broken.

Evidence gathered so far (`src/Interpreter.cpp`, `executeWhile`):

- `collectUntil(TokenType::DO)` returns 2 tokens where the condition is 1 and
  the `DO` is at `m_pos = 9`; it exits its loop with `m_pos = 9`, i.e. on the
  token it should have consumed.
- `collectBlockUntilEnd()` is then handed the body starting at the `END`, so
  `bodyTokens` is empty.
- The "stack underflow" message is a symptom, not the bug: the condition that
  runs is `@i print`, which consumes the comparison.

Ruled out by tracing: a second `collectUntil`-like loop, `m_tokens`/`m_stack`
aliasing, the token handler clearing the stack, `consume()` double-advancing,
a nested `executeWhile`.

Not yet ruled out: a token-type comparison that holds on the loop guard and
fails on entry to the body. `gdb` is not on `PATH` in this environment, so the
one breakpoint that would settle it could not be run.

Done when:

- both forms produce identical output on both engines;
- `tests/` holds at least one script per form, so the suite fails if either
  breaks again.

### ~~B2. The VM honours no resource limits~~

`EzEngine::runVm` builds its runtime with a default-constructed
`EzRuntimeLimits{}`, and `src/vm.cpp` contains no reference to
`instructionBudget`, `cancelRequested` or `maxAllocationBudget`:

```
grep -n "instructionBudget\|cancelRequested" src/vm.cpp   # no output
```

`EzEngine.h` offers only `runVm(program)` and `runVm(program, hostIo)` — there is
no limits overload to pass them through. The only limit the VM enforces is its
own `kMaxCallDepth`.

This is the core promise of M4 ("runtime limits required for untrusted
scripts"): a plugin running on the VM path cannot be stopped. The interpreter
enforces `instructionBudget` and the cancel hook at `Interpreter.cpp:2474`.

Done when:

- `runVm` takes `EzRuntimeLimits` (defaulted, so existing callers are unchanged);
- the VM checks the instruction budget and the cancel hook on every dispatch;
- a test runs an infinite loop on the VM with a small budget and asserts it
  stops with a structured error, not a hang.

### ~~B3. Two recorded parity gaps, one of them a regression~~

Fixed. `ezlang_parity_tests`: **38/38 scripts agree, 0 recorded gaps**, and the
gap list is gone, so a script that disagrees fails the suite.

- `lexical_words.ez` — the VM now binds a `word` defined inside a call in that
  call's own word table. The definition shadows the module's word only while the
  call runs, is visible to the calls it makes from the same module, and is gone
  when the call returns. `tests/lexical_words_called_while_open.ez` pins the
  first half; `tests/lexical_words_across_modules.ez` pins that a word another
  module is running does not see it.
- `module_environments.ez` — the VM's base frame now carries the root module
  instead of module 0, so a program that starts with an include keeps its own
  globals. The script agrees on both engines again.

A recorded gap is honest only while it is still what it says it is. The gap list
was hiding a regression, so it is gone rather than kept as debt.

### ~~B4. `examples/all.ez` prints booleans differently on the VM~~

Fixed. `true` and `false` are the integers `1` and `0` throughout the language:
the tokenizer stores the value as an int, the interpreter pushes it unchanged,
and the VM now emits the same int literal instead of converting it to a boolean.
`examples/all.ez` produces identical output on both engines, and
`tests/boolean_literals.ez` pins the values in printing and arithmetic.

The old mismatch:

```ez
true print
false print
```

| engine | before | after |
| --- | --- | --- |
| interpreter | `1` / `0` | `1` / `0` |
| VM | `true` / `false` | `1` / `0` |

---

## Before v1: ordered todo

Ordered so the tree stays releasable after each step. Items 1-6 are code and
docs; 7-8 are verification and the release itself.

### 1. Make the engine genuinely silent

- [x] Delete `Interpreter::printRuntimeErrorContext`. It is declared and defined
  but has no caller, and it writes to `std::cerr` (`Interpreter.cpp:3078`).
  `buildRuntimeErrorContext` is the host-usable part; the print half is not in
  `docs/API.md`.
- [x] Remove the redefinition warning at `Interpreter.cpp:1465`, or route it
  through a host-supplied warning sink. "Last definition wins" is the documented
  rule, so a silent overwrite is defensible; an embedded plugin must not write
  to the host's stderr either way.
- [x] Drop `<iostream>` from `Interpreter.cpp` once both are gone; those two
  lines are its only `std::cerr` users.

Done when `grep -n "std::cerr" src/` is empty and both the tests and the CLI
still pass.

### 2. README: show a loop and state the boolean rule

- [x] Add one worked loop to the language tour. Both forms work today and print
  `0 1 2` on both engines:
  - while-first: `while @i 3 < do … end`
  - condition-first: `@i 3 < while … do end`
  B1 stayed invisible because the README listed `while / do / end` with no
  example.
- [x] Correct the values list: `true` and `false` are the integers `1` and `0`
  (B4), not a separate literal type. Keep `bool` only if host-injected boolean
  values are still described elsewhere.
- [x] Point at `examples/all.ez` as the end-to-end tour; it now produces the
  same output on both engines.

### 3. Embedding doc accuracy

- [x] `docs/EMBEDDING.md:3` still says the VM "does not yet have full
  module-environment parity". That is stale since B3; parity is now 38/38 with
  an empty gap list.
- [x] State explicitly that `ezlang_core` registers no I/O words at all and that
  `sys-read-*`/`sys-write*` come from `std/StdIo.cpp` in `ezlang_cli`. The table
  at the top implies it; say it in one sentence.

### 4. Roadmap truth pass

- [x] M1 still lists the `std::cerr` item as open; close it with step 1.
- [x] M5 still records `30/32 scripts agree, 2 recorded gaps` and a
  `lexical_words` divergence. Replace with 38/38 and no gaps.
- [x] Tick M3 and M4 where the code already satisfies them, or note what is
  actually missing. Both sections are still unchecked despite the API, limits
  and capability split being in place.

### 5. Version and release notes

- [x] Add a version to `CMakeLists.txt` (`project(ezlang VERSION 1.0.0)`).
- [x] Add `--version` to the CLI; today it answers `Unknown option: --version`.
- [x] Write release notes (a `CHANGELOG.md` or the GitHub release body) covering
  the four closed blockers and the parity/limit work.

### 6. Repository hygiene

- [x] Remove the empty scratch directories `_debug-b1/` and `artifacts/`, or add
  them to `.gitignore` if they are still useful locally.
- [x] Confirm `git status` is clean apart from intended release files.

### 7. Final verification

- [x] Clean configure and build, then `ctest` 10/10 in both build directories.
- [x] `ezlang_parity_tests`: 38/38 scripts agree, 131/131 checks.
- [x] `examples/all.ez` and `tests/boolean_literals.ez` produce identical output
  on the interpreter and `--vm`.
- [x] v1 support boundary: CI runs on Ubuntu and the Windows/MinGW build is
  tested locally; `README.md` states this under Requirements.

### 8. Release

- [x] Merged `devel` into `main` (`main` was 42 commits behind).
- [x] Tagged `v1.0.0` on the release commit and pushed the tag.
- [x] Release notes are in `CHANGELOG.md`; that file is the body to paste into
  the GitHub release for the tag.
- [x] CI is green on `main`, and the tag points at the merged release commit.

---

## Already in place (checked, not assumed)

- Engine/CLI split: `ezlang_core` contains no `<filesystem>`, no `argv`, no
  `std::cout`; imports go through `EzImportResolver`.
- Structured errors: `EzError` with phase, message, module, line, column,
  snippet and word trace; both engines wrapped, `tests/error_tests.cpp` pins
  every phase.
- `EzRuntime::pcallRun` / `pcallWord` / `pcallWordInModule` — failures as data.
- Frames, `let`/`set`/`var`/`@name`/`!` semantics, module environments, `return`,
  native words, tables, blocks-as-frames, all on both engines.
- Boolean (`1`/`0`), `nil`, `?`, `and`, `or`, `not` literals on the VM (commit
  `25d4b62`).
- Runtime limits: `instructionBudget`, `maxCallDepth`, `maxStackDepth`,
  `maxTableEntries`, `maxStringBytes`, `maxAllocationBudget` and the cancel hook
  are enforced by both the interpreter and the VM; `tests/runtime_tests.cpp`
  covers each limit on each engine.
- `ctest` 10/10 in both build directories; parity 38/38 scripts, 131/131 checks.
- Both `while` forms print `0 1 2` on both engines.
- `examples/all.ez` produces identical output on both engines.
