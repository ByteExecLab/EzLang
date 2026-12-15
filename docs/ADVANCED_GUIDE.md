# Advanced EzLang Guide

**Build real structures from stack values.** This guide moves beyond literals and
single-word examples into callbacks, arena-backed records, linked data, explicit
lifetimes, and host-controlled limits.

[Docs index](README.md) · [Language overview](../README.md) ·
[API reference](API.md) · [Embedding guide](EMBEDDING.md) ·
[Runnable examples](../examples/README.md)

> **The short version**
> EzLang gives you ordinary shared tables for flexible data and managed arenas
> for fixed-layout, mutable records. Arena pointers are checked handles—not raw
> addresses—and quoted blocks let words accept code as a value.

## Contents

1. [Choose the right representation](#1-choose-the-right-representation)
   - [JSON boundaries](#json-boundaries)
2. [Use blocks as callbacks](#2-use-blocks-as-callbacks)
   - [Recover with try/catch/throw](#recover-with-trycatchthrow)
3. [Build an arena-backed record](#3-build-an-arena-backed-record)
4. [Link and traverse records](#4-link-and-traverse-records)
5. [Reuse allocations in a stack](#5-reuse-allocations-in-a-stack)
6. [Understand lifetime and limits](#6-understand-lifetime-and-limits)
7. [Run and adapt the examples](#7-run-and-adapt-the-examples)

---

## 1. Choose the right representation

EzLang has two useful ways to organize data. Pick the one that makes the
lifetime and shape of your data clearest.

| Use | Best fit | Why |
| --- | --- | --- |
| Configuration, messages, irregular records | Tables | Keys are readable and the shape can vary |
| A fixed-layout game entity or node | Arena allocation | Fields have stable offsets; updates go through checked pointers |
| A transformation applied to each value | Quoted block | The callback is a normal EzLang value that can be stored or passed |
| Host objects, devices, or services | Userdata/native functions | The host retains control of capabilities and object ownership |

A useful mental model for an arena record is:

```text
arena (owner)
  ├─ allocation #1: [ id | x | y | health | next ]  <- pointer
  └─ allocation #2: [ id | x | y | health | next ]  <- pointer
```

Each allocation has its own bounds and lifetime. `ptr-add` moves within one
allocation; it cannot wander into the next record.

### JSON boundaries

The core `json-parse` and `json-stringify` words turn JSON into ordinary EzLang
values and back—no filesystem access or module include is required:

```ezlang
"{\"user\":\"Ada\",\"enabled\":true,\"scores\":[8,13]}" json-parse let packet
packet "user" table-get print
packet "scores" table-get 1 array-get print
packet "enabled" table-get print
packet json-stringify sys-write-line
```

Objects become string-keyed tables; arrays become dense integer-keyed tables.
JSON `null`, booleans, numbers, and strings map to `nil`, `bool`, numeric, and
string values. Object keys serialize deterministically in sorted order. Empty
JSON objects and arrays retain their distinct table kinds.

The conversion is deliberately strict: duplicate object keys, mixed/sparse table
keys, cycles, unsupported values, invalid UTF-8, and non-finite numbers are
rejected. Parsed entries and strings, serialized output, input size, container
size, and nesting depth all use the runtime's limits. Malformed JSON is a runtime
error; `try/catch` catches only explicit `throw` values, so use the host's
protected `pcall*` API when a host needs to handle parse failures.

**Try it:** [`json.ez`](../tests/json.ez) · [API details](API.md#json-words)

---

## 2. Use blocks as callbacks

`quote ... end` creates a block value. `call` runs it on the current stack. This
makes small functions easy to pass to library words without introducing a
separate callback syntax.

From the repository root, `std/std_array.ez` provides `array-map`:

```ezlang
#"std/std_array.ez"

[ 1 2 3 ] quote 2 * end array-map
; stack now contains a new table: [2, 4, 6]
```

The block receives one item and leaves its mapped result on the stack. For
example, `quote 2 * end` replaces each input value with twice that value.
`array-map` returns a new table and leaves the input table unchanged.

Blocks have their own locals and word scope, but are **not closures** over the
caller's locals. They remember their defining module for word/global lookup.
Each evaluated quote spends one allocation unit, and each `call` consumes one
call-depth slot.

### Recover with try/catch/throw

Use explicit throws for expected, script-defined failures. `throw` consumes the
top stack value, and `catch name` binds that exact value without converting or
wrapping it:

```ezlang
try
    { "kind" "validation" "message" "health must be positive" } throw
catch problem
    problem "message" table-get print
end
```

A table makes a useful structured payload; a number, string, `nil`, block, or
other `StackValue` works too. The nearest enclosing `catch` receives the throw,
even when it crosses a word or a quoted-block call. If no handler exists, the
runtime reports `[ERROR]: Uncaught throw: <value>`.

The protected body and catch body each have their own local scope. On a caught
throw, values pushed above the stack depth at `try` entry are discarded. Values
the protected body already consumed are **not** restored. Normal completion skips
the catch branch.

> **Safety boundary:** `catch` handles only explicit `throw` values. Runtime
> errors—type mismatches, unknown words, invalid pointers, and stack underflow—as
> well as allocation/table/string limits, instruction/call-depth limits,
> cancellation, and host-native failures remain uncatchable. A catch therefore
> cannot turn a sandbox refusal into successful execution.

**Try it:** [`order_validation.ez`](../examples/order_validation.ez) ·
[`try_catch.ez`](../tests/try_catch.ez) · [Block example](../tests/quote_call.ez) ·
[Collection words](API.md#collection-words)

---

## 3. Build an arena-backed record

A small game entity can use a fixed layout such as:

```text
cell 0: entity id
cell 1: x position
cell 2: y position
cell 3: health
cell 4: pointer to the next entity (or nil)
```

Allocate the record once, then use offsets as field accessors:

```ezlang
arena-new let world
world 5 alloc let player

player 0 ptr-add 1 store drop    ; id
player 1 ptr-add 4 store drop    ; x
player 2 ptr-add 7 store drop    ; y
player 3 ptr-add 100 store drop  ; health
player 4 ptr-add nil store drop  ; no next entity

player 3 ptr-add load print      ; 100
player 3 ptr-add 85 store drop   ; update health
player 3 ptr-add load print      ; 85

player free
world arena-free
```

The stack effect of `store` is `( ptr value -- ptr )`, so the example drops the
returned pointer after each write. `load` replaces the pointer with the value
it reads.

### Factor field access into words

Once the layout is stable, put repeated operations behind words. This word
subtracts damage from the health field at offset `3`:

```ezlang
word damage 2
    ; inputs: entity-pointer damage-amount
    over 3 ptr-add load
    swap -
    swap 3 ptr-add
    swap store drop
end

player 15 damage
```

The word's arity is two because the pointer and damage amount are its inputs.
Keeping offsets in one place—or documenting the layout next to the record
allocation—helps avoid accidentally treating one field as another.

### Use named layouts instead of numeric offsets

`std/std_record.ez` adds a thin named-field layer over the same checked pointer
operations. A layout is a table from field names to **dense, unique offsets**:

```ezlang
#"std/std_record.ez"
{ "id" 0 "x" 1 "y" 2 "health" 3 } let entity-layout
arena-new let world
world entity-layout record-new let player

player entity-layout "health" 100 record-set drop
player entity-layout "health" record-get print ; 100
```

| Word | Stack effect | Purpose |
| --- | --- | --- |
| `record-new` | `( arena layout -- ptr )` | Allocates one cell per field in the layout |
| `record-get` | `( ptr layout field -- value )` | Reads the named field |
| `record-set` | `( ptr layout field value -- ptr )` | Writes the named field and returns the pointer |

A missing field throws a structured record-field value that a script can catch.
The helper still uses `ptr-add`, `load`, and `store`, so stale pointers and
invalid offsets retain the arena's existing safety checks. The complete game
entity walkthrough is [`entity_record.ez`](../examples/entity_record.ez).

**Try it:** [`memory_record.ez`](../examples/memory_record.ez) ·
[`game_world.ez`](../examples/game_world.ez)

---

## 4. Link and traverse records

Pointer cells let one arena allocation refer to another. Store `nil` in the
last node's next field to mark the end of a chain:

```text
first                    second                   third
[id | ... | next]  ───▶  [id | ... | next]  ───▶  [id | ... | nil]
```

A traversal can keep its current pointer in a local and follow the next field
until it reaches `nil`:

```ezlang
word print-world 1
    let current
    current ? not while
        current load print                 ; print id at offset 0
        current 3 ptr-add load print       ; print health at offset 3
        current 4 ptr-add load set current ; follow next pointer
    do
    end
end
```

Here `?` is the zero-check operator: it yields true for `nil`; `not` turns that
into a loop condition meaning “a node exists.” The linked entity layout and a
combat update are shown in [`game_world.ez`](../examples/game_world.ez).

> **Tip:** Store only pointers to allocations in the same live arena when that
> is your intended ownership model. Keep the arena handle available for as long
> as any pointer will be used.

---

## 5. Reuse allocations in a stack

A stack is a natural pointer-based structure: each node stores a value and a
pointer to the previous node. `push` allocates and links a node; `pop` reads it,
returns the previous pointer, and frees the node.

```text
head ──▶ [30 | next] ──▶ [20 | next] ──▶ [10 | nil]
```

The complete [`arena_stack.ez`](../examples/arena_stack.ez) example implements
`push-node` and `pop-node`, prints values in LIFO order (`30`, `20`, `10`), then
pushes another value. The freed two-cell allocations are reused, but the old
pointer handles remain invalid.

This pattern is useful for short-lived nodes, event records, or small object
pools. If the record fields are flexible or need readable names, a table may be
a better fit.

---

## 6. Understand lifetime and limits

### Pointer rules

| Operation | Stack effect | Contract |
| --- | --- | --- |
| `arena-new` | `( -- arena )` | Creates an arena; costs one allocation unit |
| `alloc` | `( arena size -- ptr )` | Allocates positive-size, `nil`-initialized cells |
| `ptr-add` | `( ptr offset -- ptr )` | Produces a handle only if the target stays inside that allocation |
| `load` | `( ptr -- value )` | Reads through a live pointer |
| `store` | `( ptr value -- ptr )` | Writes a scalar or pointer value |
| `free` | `( ptr -- )` | Invalidates the whole allocation containing the pointer |
| `arena-free` | `( arena -- )` | Invalidates all allocations and releases arena storage |

- `nil` is the null value. It is falsey and is not a dereferenceable pointer.
- Pointers are checked handles. Scripts cannot create one from an integer or
  access a host address.
- `ptr-add` cannot move before or beyond the allocation, including to a
  one-past-the-end position.
- Freeing an allocation invalidates every pointer into it. If the arena reuses
  that range, it assigns a new allocation id; stale pointers do not revive.
- Arena cells accept scalar values and pointer handles, not tables or arena
  handles. This avoids common script-created cycles that would retain memory.

Typical refusals are explicit and identify the operation:

```text
[ERROR]: load: dangling pointer
[ERROR]: ptr-add: out of bounds
[ERROR]: alloc: size must be positive
```

### Bound both execution and memory

The host controls how much work a script can perform. For example:

```cpp
EzRuntimeLimits limits{
    .instructionBudget = 100000,
    .maxCallDepth = 64,
    .maxStackDepth = 1024,
    .maxTableEntries = 4096,
    .maxStringBytes = 1024 * 1024,
    .maxAllocationBudget = 10000
};

EzRuntime runtime = engine.createRuntime(program, limits);
EzCallResult result = runtime.pcallRun();
```

`maxTableEntries` also caps the backing cell capacity of each arena. The
allocation budget charges arena creation and requested cells, and resets for
each protected runtime call cycle. Both interpreter and VM enforce these limits.
For exact field definitions, see [`EzRuntimeLimits`](API.md#ezruntimelimits).

---

## 7. Run and adapt the examples

From the repository root, run any example with the CLI. Add `--vm` to use the
bytecode VM:

```bash
build/ezlang examples/game_world.ez
build/ezlang --vm examples/game_world.ez

build/ezlang examples/arena_stack.ez
build/ezlang --vm examples/arena_stack.ez
```

On Windows, use the path to your built `ezlang.exe`, for example:

```powershell
.\cmake-build-release-mingw-w\ezlang.exe examples\game_world.ez
.\cmake-build-release-mingw-w\ezlang.exe --vm examples\arena_stack.ez
```

Each script has an adjacent `.out` file with expected output. The underlying
memory operations, lifetime failures, and interpreter/VM parity are covered by
the automated test suite.

### Where to go next

- [API reference](API.md) — value types, runtime limits, collection words
- [Module environments](MODULE_ENVIRONMENTS.md) — imports, globals, and module lookup
- [Embedding guide](EMBEDDING.md) — C++ hosts, capabilities, and protected calls
- [All runnable examples](../examples/README.md)
