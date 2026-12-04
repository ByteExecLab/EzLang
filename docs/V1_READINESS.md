# EzLang v1 readiness

What stands between the current tree and a v1 release, checked against the code
rather than against the roadmap's checkboxes. Every item below was reproduced on
`devel` at `25d4b62`; the command that shows it is next to it.

Status: **not releasable.** Four blockers, of which one is a language bug a user
hits in the first ten minutes and one is a safety gap in the embedding promise.

---

## Blockers

### B1. The `cond while … do` form is broken on both engines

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

### B2. The VM honours no resource limits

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

### B3. Two recorded parity gaps, one of them a regression

`ezlang_parity_tests`: **30/32 scripts agree, 2 recorded gaps.**

- `lexical_words.ez` — a `word` defined inside a call is lexical in the
  interpreter and module-wide on the VM. The VM fails outright with
  `compileToBytecode: word 'maker' has a broken body entry`.
- `module_environments.ez` — interpreter `11 / 22`, VM `11 / 11`. Commit
  `c0c15d5` states this script passes on both engines, so it has regressed since.
  The gap list records it as `behaviour`, which is why the suite stays green.

A recorded gap is honest only while it is still what it says it is. A gap that
has regressed to a different failure is a stale entry, and it hides a real
break.

Done when:

- `module_environments.ez` is either fixed or its gap entry says what it now
  does;
- `lexical_words.ez` is fixed (needs per-call word tables in the bytecode) or
  explicitly deferred with a reason.

### B4. `examples/all.ez` — the repo's own tour — cannot run on the VM

`STRUCT_ACCESS` (`.`) is the last token the bytecode compiler refuses:

```ez
{ "name" "EzLang" "year" 2026 } dup "year" . print
```

| engine | result |
| --- | --- |
| interpreter | prints `2026` |
| VM | `compileToBytecode: unsupported token STRUCT_ACCESS` |

So the one program that demonstrates the language end to end only works on one
engine. Either the VM gets the opcode, or v1 declares the interpreter the
supported engine and says so in `README.md` and `docs/EMBEDDING.md`.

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
- **The parity test's gap list needs a staleness check** beyond "a listed gap
  that starts passing fails": B3's regression shows a gap can change its failure
  and stay green. Record the expected failure text with the gap.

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
- Interpreter limits: `instructionBudget`, `maxCallDepth`, `maxAllocationBudget`,
  cancel hook (`Interpreter.cpp:2474`).
- `ctest` 10/10 in both build directories; parity 131/131 checks.

---

## Suggested order

1. **B1** — with a debugger, not with print-and-rebuild. One breakpoint on
   `collectUntil` at `m_pos == 9` settles the mechanism in a single pass. Then
   pin both loop forms in `tests/`.
2. **B3** — restore `module_environments.ez`, and make the gap list record the
   expected failure so a regression cannot hide.
3. **B2** — thread `EzRuntimeLimits` into `runVm`; this is a small, well-defined
   change with an obvious test.
4. **B4** — decide: opcode or documented divergence. Do not leave it undecided
   in a v1.
5. The "should fix" list, which is mostly documentation.
