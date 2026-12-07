# EzLang v1 readiness

What stands between the current tree and a v1 release, checked against the code
rather than against the roadmap's checkboxes. Every item below was reproduced on
`devel` at `25d4b62`; the command that shows it is next to it.

Status: **not releasable.** B1, B2 and B3 are closed. B4 remains: `examples/all.ez`
runs end to end on both engines now, but its boolean output still differs.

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

Fixed. `ezlang_parity_tests`: **37/37 scripts agree, 0 recorded gaps**, and the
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

### B4. `examples/all.ez` prints booleans differently on the VM

`STRUCT_ACCESS` (`.`) is supported on the VM now, so the repo's own tour runs
end to end on both engines. One output difference remains:

```ez
true print
false print
```

| engine | result |
| --- | --- |
| interpreter | `1` / `0` |
| VM | `true` / `false` |

The tokenizer marks the literal as `BOOL_LITERAL`, but `Token`'s three-argument
constructor takes an `int`, so the interpreter stores `1`/`0`; the compiler
reads the token type and gives the VM a real boolean. `Utils::toDisplayString`
knows how to print a boolean, so the interpreter is the odd one.

Done when:

- `true print` and `false print` agree on both engines;
- `tests/` pins the boolean literals, so the two representations cannot drift
  apart again.

---

## Should fix before v1

- **`printRuntimeErrorContext` writes to `std::cerr`** (`Interpreter.cpp`). The
  engine boundary is meant to be silent; a host cannot redirect this. Already
  listed as open in the roadmap's M1.
- **No loop in the README.** The syntax list says `while / do / end` and nothing
  more, which is how B1 stayed invisible. Add one worked loop, in the form that
  works, to `README.md` and to `examples/`.
- **`std/StdIo.cpp` is in `ezlang_cli`, not `ezlang_core`** — correct for M4's
  "capabilities opt-in", but nowhere stated. One line in `docs/EMBEDDING.md`
  saying the core registers no I/O words at all.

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
- Boolean, `nil`, `?`, `and`, `or`, `not` literals on the VM (commit `25d4b62`).
- Runtime limits: `instructionBudget`, `maxCallDepth`, `maxStackDepth`,
  `maxTableEntries`, `maxStringBytes`, `maxAllocationBudget` and the cancel hook
  are enforced by both the interpreter and the VM; `tests/runtime_tests.cpp`
  covers each limit on each engine.
- `ctest` 10/10 in both build directories; parity 37/37 scripts, 131/131 checks.

---

## Suggested order

1. **B4** — the interpreter stores `true`/`false` as `1`/`0` while the VM stores
   booleans; fix the tokenizer and pin both literals in `tests/`.
2. The "should fix" list, which is mostly documentation.
