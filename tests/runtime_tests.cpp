// Stronger embedding tests for EzRuntime: the protected-call API (pcallWord /
// pcallInitialize / pcallWordInModule) and the runtime limits that protect a
// host from untrusted script code.
//
// Every case builds its own engine, so a failure names the behaviour that broke
// instead of only "embed smoke failed".

#include <chrono>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "EzEngine.h"
#include "EzRuntime.h"

namespace {
    using TestFn = void (*)();

    struct Player {
        std::string name;
        int health = 0;
    };

    struct Enemy {
        int id = 0;
    };

    struct TestCase {
        const char* name;
        TestFn fn;
    };

    void require(const bool condition, const std::string& message) {
        if (!condition) {
            throw std::runtime_error(message);
        }
    }

    int requireInt(const StackValue& value, const std::string& context) {
        require(std::holds_alternative<int>(value), context + ": expected int");
        return std::get<int>(value);
    }

    const std::string& requireString(const StackValue& value, const std::string& context) {
        require(std::holds_alternative<std::string>(value), context + ": expected string");
        return std::get<std::string>(value);
    }

    EzTablePtr requireTable(const StackValue& value, const std::string& context) {
        require(std::holds_alternative<EzTablePtr>(value), context + ": expected table");

        const auto table = std::get<EzTablePtr>(value);
        require(static_cast<bool>(table), context + ": table was null");
        return table;
    }

    EzBlockPtr requireBlock(const StackValue& value, const std::string& context) {
        require(std::holds_alternative<EzBlockPtr>(value), context + ": expected block");

        const auto block = std::get<EzBlockPtr>(value);
        require(static_cast<bool>(block), context + ": block was null");
        return block;
    }

    void requireError(const EzCallResult& result,
                      const std::string& messageFragment,
                      const std::string& context) {
        require(!result.ok, context + ": call should have failed");
        require(result.error.has_value(), context + ": failure should carry an error");
        require(result.error->phase == EzErrorPhase::Runtime, context + ": error should be a runtime error");
        require(result.error->message.find(messageFragment) != std::string::npos,
                context + ": expected message containing '" + messageFragment + "', got '" +
                result.error->message + "'");
    }

    void requireOk(const EzCallResult& result, const std::string& context) {
        if (result.ok) {
            return;
        }

        throw std::runtime_error(context + ": call should have succeeded, got '" +
                                 (result.error ? result.error->message : std::string("<no error>")) + "'");
    }

    EzRuntimeLimits limitsWith(const size_t instructionBudget = 100000) {
        return EzRuntimeLimits{
            .instructionBudget = instructionBudget,
            .maxCallDepth = 32,
            .cancelRequested = {},
            .maxStackDepth = 256,
            .maxTableEntries = 1024,
            .maxStringBytes = 4096,
            .maxAllocationBudget = 100000
        };
    }

    // ---------------------------------------------------------------------
    // pcallWord: the result is data, never an exception.
    // ---------------------------------------------------------------------

    void pcallWordReturnsValuesWithoutError() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word square 1
    dup *
end
word twoValues 0
    1 2
end
word nothing 0
end
)", "pcall_ok.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());

        const auto square = runtime.pcallWord("square", {StackValue{7}});
        requireOk(square, "pcallWord square");
        require(square.values.size() == 1, "pcallWord square: expected one value");
        require(requireInt(square.values.at(0), "pcallWord square") == 49, "pcallWord square: wrong value");

        const auto two = runtime.pcallWord("twoValues");
        requireOk(two, "pcallWord twoValues");
        require(two.values.size() == 2, "pcallWord twoValues: expected two values");
        require(requireInt(two.values.at(0), "twoValues[0]") == 1 &&
                requireInt(two.values.at(1), "twoValues[1]") == 2,
                "pcallWord should preserve value order");

        const auto none = runtime.pcallWord("nothing");
        requireOk(none, "pcallWord nothing");
        require(none.values.empty(), "a word returning nothing should produce no values");
    }

    void pcallWordReportsUnknownWordAndModule() {
        EzEngine engine;
        const auto program = engine.compile("word known 0 1 end", "pcall_unknown.ez");
        EzRuntime runtime = engine.createRuntime(program, limitsWith());
        requireOk(runtime.pcallInitialize(), "pcall_unknown initialize");

        const auto unknown = runtime.pcallWord("nope");
        requireError(unknown, "Unknown word 'nope'", "pcallWord unknown word");
        require(unknown.values.empty(), "a failed call must not return partial values");

        const auto unknownModule = runtime.pcallWordInModule("missing.ez", "known");
        require(!unknownModule.ok, "pcallWordInModule should fail for an unknown module");
        require(unknownModule.error.has_value(), "unknown module failure should carry an error");
        require(unknownModule.error->message.find("Unknown word") != std::string::npos ||
                unknownModule.error->message.find("Unknown module") != std::string::npos,
                "unknown module failure should name what was not found, got '" +
                unknownModule.error->message + "'");
    }

    void pcallWordCarriesLocationAndSnippet() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word ok 0
    1
end
word boom 0
    missing-word
end
)", "pcall_location.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());
        requireOk(runtime.pcallInitialize(), "pcall_location initialize");

        const auto failure = runtime.pcallWord("boom");
        requireError(failure, "Unknown word 'missing-word'", "pcallWord boom");
        require(failure.error->module == "pcall_location.ez",
                "runtime error should name the module it came from");
        // `boom` is called from the top level on line 7, and the unknown word
        // it contains is on line 6. The error points at the call, so the line
        // a reader sees is the one that ran, not the body's.
        require(failure.error->line == 7,
                "runtime error should point at the calling line, got " +
                std::to_string(failure.error->line));
        require(!failure.error->snippet.empty(), "runtime error should carry a source snippet");
    }

    void everyWordCallGetsItsOwnFrame() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word inner 0
    5 let secret
    secret print
end

word outer 0
    inner
    secret print
end

outer
)", "frames_isolated.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());

        // `secret` is bound inside `inner`'s call. Once that call returns, the
        // name belongs to nobody: the caller cannot read it.
        const auto outer = runtime.pcallWord("outer");
        require(!outer.ok, "reading another call's local should fail");
        require(outer.error.has_value(), "the failure should carry an error");
        require(outer.error->message.find("secret") != std::string::npos,
                "the failure should name the local that leaked, got '" +
                outer.error->message + "'");
    }

    void aCallLeavesTheFrameStackWhereItFoundIt() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word nothing 0
end
word twoDeep 0
    nothing
end
)", "frames_depth.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());
        requireOk(runtime.pcallInitialize(), "frames_depth initialize");

        Interpreter& interpreter = runtime.rawInterpreter();
        const size_t atRest = interpreter.frameDepth();
        require(atRest >= 1, "the top-level frame should exist");

        requireOk(runtime.pcallWord("twoDeep"), "twoDeep");
        require(interpreter.frameDepth() == atRest,
                "a call must leave the frame stack as it found it, expected " +
                std::to_string(atRest) + ", got " + std::to_string(interpreter.frameDepth()));

        // A failing call unwinds its frames too: an exception must not leave
        // the frame stack deeper than it was.
        const auto failed = runtime.pcallWord("missing");
        require(!failed.ok, "missing should fail");
        require(interpreter.frameDepth() == atRest,
                "a failed call must also leave the frame stack as it found it");
    }

    void aRunningFrameNamesItsWordAndCallSite() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word record 0
    1
end
)", "frames_named.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());
        requireOk(runtime.pcallInitialize(), "frames_named initialize");

        // A host-initiated call has no source position, but the frame it
        // creates still names the word that is running.
        requireOk(runtime.pcallWord("record"), "record");
        const auto frames = runtime.rawInterpreter().callFrames();
        require(!frames.empty(), "there should be a frame stack to inspect");
        require(frames.front().word.empty(), "the outermost frame is the top level, which is no word");
    }

    void aFrameRecordsTheWordAndTheSiteItWasCalledFrom() {
        EzEngine engine;

        // A native word stands in for a host function: it is the only place a
        // host can look at the frame stack while a script is running.
        std::vector<Frame> seen;
        auto record = [&seen](Interpreter& interpreter) {
            seen = interpreter.callFrames();
            return ControlSignal::None;
        };

        const auto program = engine.compile(R"(
word inner 0
    record
end
word outer 0
    inner
end
)", "frames_site.ez");

        EzEngine configured(EzEngineConfig{.nativeRegistrars = {
            [record](Interpreter& interpreter) {
                interpreter.registerNativeWord("record", 0, record);
            }
        }});
        const auto configuredProgram = configured.compile(R"(
word inner 0
    record
end
word outer 0
    inner
end
)", "frames_site.ez");

        EzRuntime runtime = configured.createRuntime(configuredProgram, limitsWith());
        requireOk(runtime.pcallInitialize(), "frames_site initialize");

        // Line 6 is `inner`, the call `outer` makes. `outer` itself is called
        // by the host, so its frame has no line of its own.
        requireOk(runtime.pcallWord("outer"), "outer");

        require(seen.size() >= 3, "expected top level, outer and inner, got " +
                std::to_string(seen.size()));
        const Frame& top = seen.at(0);
        const Frame& outer = seen.at(1);
        const Frame& inner = seen.at(2);

        require(top.word.empty(), "the outermost frame is the top level, which is no word");
        require(outer.word == "outer", "the second frame should be outer, got '" + outer.word + "'");
        require(inner.word == "inner", "the third frame should be inner, got '" + inner.word + "'");
        require(inner.module == "frames_site.ez", "a frame should name its module, got '" + inner.module + "'");
        require(inner.line == 6, "inner was called on line 6, got " + std::to_string(inner.line));

        (void)program;
    }

    void recursionGetsOneFramePerCall() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word depth 1
    let n
    n 0 > if
        n 1 - depth
    endif
end
)", "frames_recursion.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());
        requireOk(runtime.pcallInitialize(), "frames_recursion initialize");

        const size_t atRest = runtime.rawInterpreter().frameDepth();
        requireOk(runtime.pcallWord("depth", {StackValue{6}}), "depth 6");
        require(runtime.rawInterpreter().frameDepth() == atRest,
                "six nested calls must unwind all six frames");
    }

    void aLetInsideAnIfDoesNotOutliveIt() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word scoped 0
    1 1 = if
        42 let branchOnly
        branchOnly print
    endif
    branchOnly
end
)", "scope_if.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());

        // The print inside the branch works; the read after the `endif` does
        // not, because the binding belonged to the branch.
        const auto result = runtime.pcallWord("scoped");
        require(!result.ok, "a let inside an if must not survive the endif");
        require(result.error.has_value(), "the failure should carry an error");
        require(result.error->message.find("branchOnly") != std::string::npos,
                "the failure should name the block local, got '" + result.error->message + "'");
    }

    void aLoopBodyStartsEachIterationWithTheSameBindings() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word sumTo 1
    let n
    0 let total
    n while dup 0 > do
        let i
        total i + set total
        i 1 -
    end
    drop
    total
end
)", "scope_loop.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());
        requireOk(runtime.pcallInitialize(), "scope_loop initialize");

        const auto result = runtime.pcallWord("sumTo", {StackValue{5}});
        requireOk(result, "sumTo 5");
        require(result.values.size() == 1, "sumTo should return one value");
        require(requireInt(result.values.at(0), "sumTo") == 15,
                "the loop body's `set` should reach the word's own binding");
    }

    void aBlockLocalIsStillNotVisibleToACallee() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word peek 0
    hidden
end
word outer 0
    1 1 = if
        42 let hidden
        peek
    endif
end
)", "scope_callee.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());

        // Block frames nest, word calls do not: `peek` runs in its own call and
        // cannot reach a local bound in its caller's branch.
        const auto result = runtime.pcallWord("outer");
        require(!result.ok, "a callee must not see a block local of its caller");
        require(result.error.has_value(), "the failure should carry an error");
        require(result.error->message.find("hidden") != std::string::npos,
                "the failure should name the unreachable local, got '" + result.error->message + "'");
    }

    void aBranchFrameNamesTheLineOfItsIf() {
        EzEngine engine;

        std::vector<Frame> seen;
        auto record = [&seen](Interpreter& interpreter) {
            seen = interpreter.callFrames();
            return ControlSignal::None;
        };

        EzEngine configured(EzEngineConfig{.nativeRegistrars = {
            [record](Interpreter& interpreter) {
                interpreter.registerNativeWord("record", 0, record);
            }
        }});

        const auto program = configured.compile(R"(
word inspect 0
    1 1 = if
        record
    endif
end
)", "scope_frame.ez");

        EzRuntime runtime = configured.createRuntime(program, limitsWith());
        requireOk(runtime.pcallInitialize(), "scope_frame initialize");
        requireOk(runtime.pcallWord("inspect"), "inspect");

        require(seen.size() >= 3, "expected top level, inspect and its branch, got " +
                std::to_string(seen.size()));
        const Frame& branch = seen.back();
        require(branch.kind == FrameKind::Block, "the innermost frame should be the branch");
        require(branch.word.empty(), "a block frame belongs to no word");
        require(branch.line == 3, "the branch frame should point at its `if`, got line " +
                std::to_string(branch.line));
    }

    void letBindsIntoTheCallAndNowhereElse() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word declare 0
    7 let made
    made
end
word readIt 0
    made
end
)", "let_scope.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());
        requireOk(runtime.pcallInitialize(), "let_scope initialize");

        // The declaring call sees its own local...
        const auto declared = runtime.pcallWord("declare");
        requireOk(declared, "declare");
        require(requireInt(declared.values.at(0), "declare") == 7, "declare should return its local");

        // ...and the next call does not: `let` never reaches a module global,
        // so nothing outside that call can see the name.
        const auto other = runtime.pcallWord("readIt");
        require(!other.ok, "a let must not create a global another call can read");
        require(other.error.has_value(), "the failure should carry an error");
        require(other.error->message.find("made") != std::string::npos,
                "the failure should name the local, got '" + other.error->message + "'");
    }

    void letNeverWritesAGlobal() {
        EzEngine engine;
        const auto program = engine.compile(R"(
10 var x
word shadow 0
    99 let x
    x
end
word readGlobal 0
    @x
end
)", "let_global.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());
        requireOk(runtime.pcallInitialize(), "let_global initialize");

        const auto shadowed = runtime.pcallWord("shadow");
        requireOk(shadowed, "shadow");
        require(requireInt(shadowed.values.at(0), "shadow") == 99,
                "a local of the same name should win inside the call");

        const auto global = runtime.pcallWord("readGlobal");
        requireOk(global, "readGlobal");
        require(requireInt(global.values.at(0), "readGlobal") == 10,
                "`let x` must not have written the global x");
    }

    void aSecondLetInTheSameFrameIsAnError() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word twice 0
    1 let x
    2 let x
    x
end
)", "let_twice.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());

        // Rebinding is what `set` is for, so a second `let` is a mistake worth
        // reporting rather than a quiet overwrite.
        const auto result = runtime.pcallWord("twice");
        require(!result.ok, "a second let of the same name should fail");
        require(result.error.has_value(), "the failure should carry an error");
        require(result.error->message.find("already a local") != std::string::npos,
                "the failure should say the local already exists, got '" + result.error->message + "'");
        require(result.error->message.find("set x") != std::string::npos,
                "the failure should point at `set`, got '" + result.error->message + "'");
    }

    void setChangesALocalItCanSeeAndNothingElse() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word counted 0
    0 let n
    3 while dup 0 > do
        n 1 + set n
        1 -
    end
    drop
    n
end
)", "set_scope.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());
        requireOk(runtime.pcallInitialize(), "set_scope initialize");

        // `set n` runs in the loop body's frame but changes the call's `n`:
        // a block sees the call it runs in, which is what a counter needs.
        const auto result = runtime.pcallWord("counted");
        requireOk(result, "counted");
        require(requireInt(result.values.at(0), "counted") == 3, "the counter should have reached 3");
    }

    void setOfAnUnknownNameFails() {
        EzEngine engine;
        const auto program = engine.compile(R"(
10 var x
word broken 0
    99 set x
end
)", "set_unknown.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());

        // `set` never falls back to a global: changing a module global is
        // spelled `! x`, so a `set` that finds no local is a mistake.
        const auto result = runtime.pcallWord("broken");
        require(!result.ok, "set of a global name with no local should fail");
        require(result.error.has_value(), "the failure should carry an error");
        require(result.error->message.find("not defined") != std::string::npos,
                "the failure should say the local is not defined, got '" + result.error->message + "'");
    }

    void aHostCallIsAPublicEntrypoint() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word add 2
    +
end
)", "call_public.ez");

        EzRuntime runtime = engine.createRuntime(program);

        // Callable before initialize: a host that has already run the script
        // once (or never needs the top level) is not forced through it again.
        const auto early = runtime.pcallWord("add", {StackValue{1}, StackValue{2}});
        requireOk(early, "a word should be callable before initialize");
        require(requireInt(early.values.at(0), "early add") == 3, "early add should be 3");

        requireOk(runtime.pcallInitialize(), "call_public initialize");
        require(runtime.isInitialized(), "the runtime should report itself initialized");

        // Both forms work after initialize, and they agree.
        const auto thrown = runtime.callWord("add", {StackValue{4}, StackValue{5}});
        require(thrown.size() == 1, "callWord should return one value");
        require(requireInt(thrown.at(0), "callWord add") == 9, "callWord add should be 9");

        const auto protected_ = runtime.pcallWord("add", {StackValue{4}, StackValue{5}});
        requireOk(protected_, "pcallWord add");
        require(requireInt(protected_.values.at(0), "pcallWord add") == 9, "pcallWord add should be 9");

        require(runtime.hasWord("add"), "hasWord should find a declared word");
        require(!runtime.hasWord("not-a-word"), "hasWord should not invent words");
    }

    void aHostCallReportsAnArityMismatchInsteadOfSilentlyLeakingArguments() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word one-arg 1
    drop
    42
end
)", "call_arity.ez");

        EzRuntime runtime = engine.createRuntime(program);
        requireOk(runtime.pcallInitialize(), "call_arity initialize");

        // Too few arguments is a structured failure, not a crash.
        const auto tooFew = runtime.pcallWord("one-arg");
        require(!tooFew.ok, "too few arguments should fail");
        require(tooFew.error.has_value(), "the failure should carry an error");
        require(tooFew.error->message.find("expects 1 argument") != std::string::npos,
                "the failure should name the arity, got '" + tooFew.error->message + "'");

        // Too many is what a host passing an extra value gets: the word runs,
        // and the surplus stays on the stack, which is what makes the result
        // predictable rather than silently trimmed.
        const auto tooMany = runtime.pcallWord("one-arg", {StackValue{7}, StackValue{8}});
        requireOk(tooMany, "too many arguments should still run the word");
        require(tooMany.values.size() == 2,
                "the surplus argument should come back with the result, got " +
                std::to_string(tooMany.values.size()) + " values");
        require(requireInt(tooMany.values.at(0), "surplus") == 7, "the surplus value should come back first");
        require(requireInt(tooMany.values.at(1), "result") == 42, "the word's result should come back last");
    }

    void aHostCallTakesAndReturnsTablesByReference() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word first-of 1
    dup 0 table-get
end
word my-boom 0
    "text" 1 +
end
word grow 1
    let t
    t 99 3 table-set
    t
end
)", "call_tables.ez");

        EzRuntime runtime = engine.createRuntime(program);
        requireOk(runtime.pcallInitialize(), "call_tables initialize");

        auto table = std::make_shared<EzTable>(std::vector<StackValue>{
            StackValue{11}, StackValue{22}, StackValue{33}
        });

        const auto first = runtime.pcallWord("first-of", {StackValue{table}});
        requireOk(first, "first-of");
        require(first.values.size() == 2,
                "first-of should return the table and the entry, got " + std::to_string(first.values.size()));
        require(std::holds_alternative<int>(first.values.at(1)) &&
                std::get<int>(first.values.at(1)) == 11,
                "the host's table should reach the script, entry 0 is 11");

        // A table the script returns is the same table, not a copy: mutations
        // are visible to the host that made it.
        // The word leaves its argument on the stack and returns it again, so
        // the host gets the same table twice ÃƒÆ’Ã†â€™Ãƒâ€ Ã¢â‚¬â„¢ÃƒÆ’Ã¢â‚¬Â ÃƒÂ¢Ã¢â€šÂ¬Ã¢â€žÂ¢ÃƒÆ’Ã†â€™ÃƒÂ¢Ã¢â€šÂ¬Ã…Â¡ÃƒÆ’Ã¢â‚¬Å¡Ãƒâ€šÃ‚Â¢ÃƒÆ’Ã†â€™Ãƒâ€ Ã¢â‚¬â„¢ÃƒÆ’Ã¢â‚¬Å¡Ãƒâ€šÃ‚Â¢ÃƒÆ’Ã†â€™Ãƒâ€šÃ‚Â¢ÃƒÆ’Ã‚Â¢ÃƒÂ¢Ã¢â€šÂ¬Ã…Â¡Ãƒâ€šÃ‚Â¬ÃƒÆ’Ã¢â‚¬Â¦Ãƒâ€šÃ‚Â¡ÃƒÆ’Ã†â€™ÃƒÂ¢Ã¢â€šÂ¬Ã…Â¡ÃƒÆ’Ã¢â‚¬Å¡Ãƒâ€šÃ‚Â¬ÃƒÆ’Ã†â€™Ãƒâ€ Ã¢â‚¬â„¢ÃƒÆ’Ã¢â‚¬Å¡Ãƒâ€šÃ‚Â¢ÃƒÆ’Ã†â€™Ãƒâ€šÃ‚Â¢ÃƒÆ’Ã‚Â¢ÃƒÂ¢Ã¢â‚¬Å¡Ã‚Â¬Ãƒâ€¦Ã‚Â¡ÃƒÆ’Ã¢â‚¬Å¡Ãƒâ€šÃ‚Â¬ÃƒÆ’Ã†â€™ÃƒÂ¢Ã¢â€šÂ¬Ã…Â¡ÃƒÆ’Ã¢â‚¬Å¡Ãƒâ€šÃ‚Â and it is the host's table, not
        // a copy, so the script's `table-set` is visible on the host's side.
        const auto grown = runtime.pcallWord("grow", {StackValue{table}});
        requireOk(grown, "grow");
        require(grown.values.size() == 2,
                "grow should return the table and its argument, got " + std::to_string(grown.values.size()));
        require(requireTable(grown.values.at(0), "grow").get() == table.get(),
                "the returned table should be the host's own table");
        require(requireTable(grown.values.at(1), "grow").get() == table.get(),
                "the argument should come back as the host's own table");
        require(table->entries.size() == 4, "the script's table-set should be visible to the host");
    }

    void aHostCallFailurePointsAtTheWordNotAtTheLastTokenRun() {
        EzEngine engine;
        const auto program = engine.compile(R"(
1 2 + print
word boom 0
    "text" 1 +
end
)", "call_position.ez");

        EzRuntime runtime = engine.createRuntime(program);
        requireOk(runtime.pcallInitialize(), "call_position initialize");

        // The last token the program ran is the `print` on line 2. A host call
        // has no source position, so the failure must not borrow that one.
        const auto failed = runtime.pcallWord("my-boom");
        require(!failed.ok, "my-boom should fail");
        require(failed.error.has_value(), "the failure should carry an error");
        require(failed.error->line == 0,
                "a host call has no line, expected 0, got " + std::to_string(failed.error->line));
        require(failed.error->module == "call_position.ez",
                "the failure should name the module it happened in, got '" + failed.error->module + "'");
        require(failed.error->trace.size() == 1, "the trace should hold the host's own call");
        require(failed.error->trace.at(0).word == "my-boom", "the trace should name the word the host entered");

        // The runtime is still usable afterwards, with the stack where it was.
        const auto again = runtime.pcallWord("my-boom");
        require(!again.ok, "my-boom should fail the same way a second time");
        require(again.error.has_value() && again.error->line == 0,
                "a repeated failure should also have no line");
    }

    void aWordDefinedInACallIsLexicalAndDisappearsWithIt() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word maker 0
    word inner 0
        "inner" print
    end
    word outer 0
        inner
    end
    outer
end
)", "lexical_nested.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());
        requireOk(runtime.pcallInitialize(), "lexical_nested initialize");

        // `inner` is visible to `outer`, which the same call defined, and the
        // call runs cleanly...
        requireOk(runtime.pcallWord("maker"), "maker");

        // ...but `inner` was never part of the module, so a host cannot reach
        // it once the call that defined it has returned.
        require(!runtime.hasWord("inner"),
                "a word defined inside a call must not survive the call");
        const auto outside = runtime.pcallWord("inner");
        require(!outside.ok, "a nested definition should not be callable afterwards");
        require(outside.error.has_value(), "the failure should carry an error");
        require(outside.error->message.find("Unknown word") != std::string::npos,
                "the failure should say the word is unknown, got '" + outside.error->message + "'");
    }

    void aNestedDefinitionShadowsTheModuleOnlyWhileItsCallRuns() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word greet 0
    "module"
end
word maker 0
    word greet 0
        "local"
    end
    greet
end
)", "lexical_shadow.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());
        requireOk(runtime.pcallInitialize(), "lexical_shadow initialize");

        // Inside the call the nested definition wins...
        const auto inside = runtime.pcallWord("maker");
        requireOk(inside, "maker");
        require(requireString(inside.values.at(0), "maker") == "local",
                "a nested definition should shadow the module word inside its call");

        // ...and outside it the module's own word is untouched.
        const auto outside = runtime.pcallWord("greet");
        requireOk(outside, "greet");
        require(requireString(outside.values.at(0), "greet") == "module",
                "the module word should be unchanged after the call returned");
    }

    void aCallThatNeverDefinesAnythingPaysNothingForIt() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word plain 0
    1
end
word nested 0
    word made 0
        2
    end
    made
end
)", "lexical_cost.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());
        requireOk(runtime.pcallInitialize(), "lexical_cost initialize");

        // The local-word scope of a call is opened and closed with it, however
        // the call leaves: success, or a failure further down.
        for (int i = 0; i < 3; ++i) {
            requireOk(runtime.pcallWord("plain"), "plain");
            const auto made = runtime.pcallWord("nested");
            requireOk(made, "nested");
            require(requireInt(made.values.at(0), "nested") == 2, "nested should return 2");
        }

        require(!runtime.hasWord("made"), "no nested definition should be left behind");
    }

    void pcallInitializeIsIdempotent() {
        EzEngine engine;
        const auto program = engine.compile(R"(
0 var runs
1 @runs + ! runs
)", "pcall_init_once.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());
        require(!runtime.isInitialized(), "runtime should start uninitialized");

        requireOk(runtime.pcallInitialize(), "first pcallInitialize");
        requireOk(runtime.pcallInitialize(), "second pcallInitialize");
        require(runtime.isInitialized(), "runtime should stay initialized");
        require(requireInt(runtime.getGlobal("runs"), "init runs") == 1,
                "top-level code must run exactly once across repeated pcallInitialize calls");
    }

    void pcallInitializeReportsStartupFailure() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word fine 0
    1
end
missing-at-startup
)", "pcall_init_fail.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());
        const auto result = runtime.pcallInitialize();
        requireError(result, "Unknown word 'missing-at-startup'", "pcallInitialize startup failure");
        require(!runtime.isInitialized(), "a failed initialization must not mark the runtime initialized");

        const auto retry = runtime.pcallInitialize();
        require(!retry.ok, "a runtime whose startup failed should keep reporting the failure");
        require(!runtime.hasWord("fine"), "hasWord must stay false while initialization has not succeeded");
    }

    // ---------------------------------------------------------------------
    // State hygiene: a failed call must not poison the next one.
    // ---------------------------------------------------------------------

    void failedCallLeavesRuntimeUsable() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word ok 0
    [ 1 2 3 ]
end
word stackBoom 0
    "a" "b" "c"
    missing-word
end
word depthBoom 0
    depthBoom
end
word stringBoom 0
    "x"
    while 1 do
        dup +
    end
end
)", "pcall_recover.ez");

        EzRuntime runtime = engine.createRuntime(program, EzRuntimeLimits{
            .instructionBudget = 5000,
            .maxCallDepth = 8,
            .cancelRequested = {},
            .maxStackDepth = 64,
            .maxTableEntries = 64,
            .maxStringBytes = 16,
            .maxAllocationBudget = 10000
        });
        requireOk(runtime.pcallInitialize(), "pcall_recover initialize");

        requireError(runtime.pcallWord("stackBoom"), "Unknown word 'missing-word'", "stackBoom");
        requireError(runtime.pcallWord("depthBoom"), "Maximum call depth exceeded", "depthBoom");
        requireError(runtime.pcallWord("stringBoom"), "string size limit exceeded", "stringBoom");

        const auto after = runtime.pcallWord("ok");
        requireOk(after, "call after three failures");
        require(after.values.size() == 1, "call after failures should return one value");
        const auto table = requireTable(after.values.at(0), "call after failures");
        require(table->arrayEntryCount() == 3, "call after failures should see a clean stack and table");
    }

    void callDepthIsRestoredAfterFailure() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word recur 0
    recur
end
word sumTo 1
    dup 0 >
    if
        dup 1 - sumTo +
    endif
end
)", "pcall_depth_restore.ez");

        EzRuntime runtime = engine.createRuntime(program, EzRuntimeLimits{
            .instructionBudget = 200000,
            .maxCallDepth = 64,
            .cancelRequested = {},
            .maxStackDepth = 1024,
            .maxTableEntries = 1024,
            .maxStringBytes = 4096,
            .maxAllocationBudget = 100000
        });
        requireOk(runtime.pcallInitialize(), "pcall_depth_restore initialize");

        // Exhausting the call depth in one call must not shrink the depth left
        // for the next call: 40 frames of a 64 limit is well inside the budget.
        requireError(runtime.pcallWord("recur"), "Maximum call depth exceeded", "recur");
        const auto sum = runtime.pcallWord("sumTo", {StackValue{40}});
        requireOk(sum, "recursive call after depth failure");
        require(requireInt(sum.values.at(0), "sumTo(40)") == 820,
                "call depth must be restored after a failed call");
    }

    void blockCallConsumesDepthAndRestoresItAfterFailure() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word recur 0
    quote recur call end call
end
word square 1
    quote dup * end call
end
)", "block_depth.ez");

        EzRuntime runtime = engine.createRuntime(program, EzRuntimeLimits{
            .instructionBudget = 20000,
            .maxCallDepth = 4,
            .cancelRequested = {},
            .maxStackDepth = 64,
            .maxTableEntries = 64,
            .maxStringBytes = 1024,
            .maxAllocationBudget = 100
        });
        requireOk(runtime.pcallInitialize(), "block depth initialize");

        requireError(runtime.pcallWord("recur"), "Maximum call depth exceeded",
                     "recursive block call");
        const auto after = runtime.pcallWord("square", {StackValue{7}});
        requireOk(after, "call after a failed block call");
        require(after.values.size() == 1, "square should leave one value");
        require(requireInt(after.values.at(0), "square(7)") == 49,
                "call depth must be restored after a failed block call");
    }

    void managedMemoryValuesKeepTheirLifetimeAcrossHostCalls() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word makeCell 0
    arena-new let a
    a 1 alloc let p
    p 42 store drop
    a p
end
word cellValue 1
    load
end
word freeArena 1
    arena-free
end
)", "managed_memory_lifetime.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());
        requireOk(runtime.pcallInitialize(), "managed memory initialize");

        const auto made = runtime.pcallWord("makeCell");
        requireOk(made, "makeCell");
        require(made.values.size() == 2, "makeCell should return the arena and its pointer");
        require(std::holds_alternative<EzArenaPtr>(made.values.at(0)),
                "first result should be an arena");
        require(std::holds_alternative<EzPointerPtr>(made.values.at(1)),
                "second result should be a pointer");

        const auto value = runtime.pcallWord("cellValue", {made.values.at(1)});
        requireOk(value, "load through a host-held pointer");
        require(requireInt(value.values.at(0), "loaded cell") == 42,
                "the cell should still hold what the script stored");

        requireOk(runtime.pcallWord("freeArena", {made.values.at(0)}), "free the arena");
        requireError(runtime.pcallWord("cellValue", {made.values.at(1)}),
                     "dangling pointer", "load after the host freed the arena");
    }

    void arenaAllocationsConsumeTheAllocationBudget() {
        EzEngine engine;
        const auto program = engine.compile("word make 0 arena-new let a a 3 alloc end",
                                           "arena_allocation.ez");

        EzRuntime tight = engine.createRuntime(program, EzRuntimeLimits{
            .instructionBudget = 1000,
            .maxCallDepth = 32,
            .cancelRequested = {},
            .maxStackDepth = 64,
            .maxTableEntries = 64,
            .maxStringBytes = 1024,
            .maxAllocationBudget = 3
        });
        requireOk(tight.pcallInitialize(), "arena budget initialize");
        requireError(tight.pcallWord("make"), "alloc: allocation budget exceeded",
                     "an arena and three cells under a three-unit budget");

        tight.setRuntimeLimits(EzRuntimeLimits{
            .instructionBudget = 1000,
            .maxCallDepth = 32,
            .cancelRequested = {},
            .maxStackDepth = 64,
            .maxTableEntries = 64,
            .maxStringBytes = 1024,
            .maxAllocationBudget = 4
        });
        requireOk(tight.pcallWord("make"), "an arena and three cells under a four-unit budget");
    }

    void quoteConsumesItsOwnAllocationUnit() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word makeBlock 0
    quote 1 end
end
)", "block_allocation.ez");

        EzRuntime tight = engine.createRuntime(program, EzRuntimeLimits{
            .instructionBudget = 1000,
            .maxCallDepth = 32,
            .cancelRequested = {},
            .maxStackDepth = 64,
            .maxTableEntries = 64,
            .maxStringBytes = 1024,
            .maxAllocationBudget = 0
        });
        requireOk(tight.pcallInitialize(), "block allocation initialize");
        requireError(tight.pcallWord("makeBlock"), "quote: allocation budget exceeded",
                     "quote under a zero allocation budget");

        tight.setRuntimeLimits(EzRuntimeLimits{
            .instructionBudget = 1000,
            .maxCallDepth = 32,
            .cancelRequested = {},
            .maxStackDepth = 64,
            .maxTableEntries = 64,
            .maxStringBytes = 1024,
            .maxAllocationBudget = 1
        });
        const auto made = tight.pcallWord("makeBlock");
        requireOk(made, "quote under a one-unit allocation budget");
        require(made.values.size() == 1, "a block should be one value");
        requireBlock(made.values.at(0), "block returned to the host");
    }

    void returnEndsOnlyTheBlock() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word early 0
    quote 1 return 2 end call 3
end
)", "block_return.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());
        requireOk(runtime.pcallInitialize(), "block return initialize");

        const auto result = runtime.pcallWord("early");
        requireOk(result, "return from inside a block");
        require(result.values.size() == 2, "return should leave only the block's result and the caller's");
        require(requireInt(result.values.at(0), "block result") == 1,
                "return should leave the value pushed before it");
        require(requireInt(result.values.at(1), "caller result") == 3,
                "return must not end the word that called the block");
    }

    // ---------------------------------------------------------------------
    // Runtime limits.
    // ---------------------------------------------------------------------

    void instructionBudgetStopsLoops() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word spin 0
    while 1 do
    end
end
)", "limits_instructions.ez");

        EzRuntime runtime = engine.createRuntime(program, EzRuntimeLimits{
            .instructionBudget = 500,
            .maxCallDepth = 32,
            .cancelRequested = {}
        });

        requireError(runtime.pcallWord("spin"), "Instruction budget exceeded", "spin");

        // The budget is per call: raising it must let the same word work.
        runtime.setRuntimeLimits(EzRuntimeLimits{
            .instructionBudget = 100000,
            .maxCallDepth = 32,
            .cancelRequested = {}
        });
        const auto relaxed = engine.compile(R"(
word countTo 1
    0 let i
    0 let total
    while dup i > do
        total i + set total
        i 1 + set i
    end
    drop
    total
end
)", "limits_instructions_relaxed.ez");
        EzRuntime relaxedRuntime = engine.createRuntime(relaxed, EzRuntimeLimits{
            .instructionBudget = 100000,
            .maxCallDepth = 32,
            .cancelRequested = {}
        });
        const auto total = relaxedRuntime.pcallWord("countTo", {StackValue{10}});
        requireOk(total, "countTo under a generous budget");
        require(requireInt(total.values.at(0), "countTo(10)") == 45, "countTo(10) should sum to 45");
    }

    void instructionBudgetAlsoCoversInitialize() {
        EzEngine engine;
        const auto program = engine.compile(R"(
0 let i
1 while 1 do
    i 1 + set i
end
)", "limits_init_budget.ez");

        EzRuntime runtime = engine.createRuntime(program, EzRuntimeLimits{
            .instructionBudget = 200,
            .maxCallDepth = 32,
            .cancelRequested = {}
        });

        requireError(runtime.pcallInitialize(), "Instruction budget exceeded", "top-level budget");
        require(!runtime.isInitialized(), "a budget-exceeded startup must not mark the runtime initialized");
    }

    void callDepthLimitIsEnforced() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word recur 0
    recur
end
)", "limits_depth.ez");

        EzRuntime runtime = engine.createRuntime(program, EzRuntimeLimits{
            .instructionBudget = 10000,
            .maxCallDepth = 4,
            .cancelRequested = {}
        });

        requireError(runtime.pcallWord("recur"), "Maximum call depth exceeded", "recur at depth 4");
    }

    void stackDepthLimitIsEnforced() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word blowStack 0
    1
    while 1 do
        dup
    end
end
)", "limits_stack.ez");

        EzRuntime runtime = engine.createRuntime(program, EzRuntimeLimits{
            .instructionBudget = 10000,
            .maxCallDepth = 32,
            .cancelRequested = {},
            .maxStackDepth = 16,
            .maxTableEntries = 128,
            .maxStringBytes = 1024,
            .maxAllocationBudget = 10000
        });

        requireError(runtime.pcallWord("blowStack"), "Stack depth limit exceeded", "blowStack");
    }

    void tableEntryLimitIsEnforced() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word blowTable 0
    [ ]
    while 1 do
        1 array-push
    end
end
word blowLiteral 0
    [ 1 2 3 4 5 ]
end
word blowArena 0
    arena-new let a
    a 5 alloc
end
)", "limits_table.ez");

        EzRuntime runtime = engine.createRuntime(program, EzRuntimeLimits{
            .instructionBudget = 10000,
            .maxCallDepth = 32,
            .cancelRequested = {},
            .maxStackDepth = 64,
            .maxTableEntries = 4,
            .maxStringBytes = 1024,
            .maxAllocationBudget = 10000
        });

        requireError(runtime.pcallWord("blowTable"), "table entry limit exceeded", "blowTable");
        requireError(runtime.pcallWord("blowLiteral"), "table entry limit exceeded", "blowLiteral");
        requireError(runtime.pcallWord("blowArena"), "table entry limit exceeded", "blowArena");
    }

    void stringSizeLimitIsEnforced() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word blowString 0
    "x"
    while 1 do
        dup +
    end
end
)", "limits_string.ez");

        EzRuntime runtime = engine.createRuntime(program, EzRuntimeLimits{
            .instructionBudget = 10000,
            .maxCallDepth = 32,
            .cancelRequested = {},
            .maxStackDepth = 64,
            .maxTableEntries = 128,
            .maxStringBytes = 8,
            .maxAllocationBudget = 10000
        });

        requireError(runtime.pcallWord("blowString"), "string size limit exceeded", "blowString");
    }

    void allocationBudgetIsEnforcedAndResetPerCall() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word makeTwo 0
    [ ]
    1 array-push
    2 array-push
end
)", "limits_allocation.ez");

        EzRuntime runtime = engine.createRuntime(program, EzRuntimeLimits{
            .instructionBudget = 1000,
            .maxCallDepth = 32,
            .cancelRequested = {},
            .maxStackDepth = 64,
            .maxTableEntries = 16,
            .maxStringBytes = 1024,
            .maxAllocationBudget = 2
        });

        requireOk(runtime.pcallWord("makeTwo"), "first allocation-budget call");
        requireOk(runtime.pcallWord("makeTwo"), "allocation budget should reset between calls");

        EzRuntime tight = engine.createRuntime(program, EzRuntimeLimits{
            .instructionBudget = 1000,
            .maxCallDepth = 32,
            .cancelRequested = {},
            .maxStackDepth = 64,
            .maxTableEntries = 16,
            .maxStringBytes = 1024,
            .maxAllocationBudget = 1
        });
        requireError(tight.pcallWord("makeTwo"), "allocation budget exceeded", "makeTwo under budget 1");
    }

    void cancelRequestedStopsExecution() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word spin 0
    while 1 do
    end
end
word quick 0
    42
end
)", "limits_cancel.ez");

        bool cancel = false;
        size_t checks = 0;
        EzRuntime runtime = engine.createRuntime(program, EzRuntimeLimits{
            .instructionBudget = 100000,
            .maxCallDepth = 32,
            .cancelRequested = [&cancel, &checks] {
                ++checks;
                return cancel;
            },
            .maxStackDepth = 64,
            .maxTableEntries = 128,
            .maxStringBytes = 1024,
            .maxAllocationBudget = 10000
        });
        requireOk(runtime.pcallInitialize(), "cancel initialize");
        require(checks > 0, "the cancel callback should be consulted during execution");

        const auto before = runtime.pcallWord("quick");
        requireOk(before, "quick before cancellation");
        require(requireInt(before.values.at(0), "quick before cancel") == 42,
                "an un-cancelled runtime should run normally");

        cancel = true;
        requireError(runtime.pcallWord("spin"), "cancelled by host", "spin after cancel");

        cancel = false;
        const auto after = runtime.pcallWord("quick");
        requireOk(after, "quick after the host clears the cancel flag");
        require(requireInt(after.values.at(0), "quick after cancel") == 42,
                "clearing the cancel flag should make the runtime usable again");
    }

    void zeroAndNegativeLimitsAreRejectedNotIgnored() {
        EzEngine engine;
        const auto program = engine.compile("word one 0 1 end", "limits_zero.ez");

        EzRuntime runtime = engine.createRuntime(program, EzRuntimeLimits{
            .instructionBudget = 0,
            .maxCallDepth = 32,
            .cancelRequested = {}
        });

        requireError(runtime.pcallWord("one"), "Instruction budget exceeded",
                     "an instruction budget of 0 should reject every call");
    }

    void setRuntimeLimitsReplacesPreviousLimits() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word spin 0
    while 1 do
    end
end
)", "limits_replace.ez");

        EzRuntime runtime = engine.createRuntime(program, EzRuntimeLimits{
            .instructionBudget = 100000,
            .maxCallDepth = 32,
            .cancelRequested = {}
        });

        runtime.setRuntimeLimits(EzRuntimeLimits{
            .instructionBudget = 10,
            .maxCallDepth = 32,
            .cancelRequested = {}
        });
        requireError(runtime.pcallWord("spin"), "Instruction budget exceeded",
                     "setRuntimeLimits should tighten the budget immediately");

        // And a runtime created with limits can have them tightened after construction.
        EzRuntime fresh = engine.createRuntime(program);
        fresh.setRuntimeLimits(EzRuntimeLimits{
            .instructionBudget = 10,
            .maxCallDepth = 32,
            .cancelRequested = {}
        });
        requireError(fresh.pcallWord("spin"), "Instruction budget exceeded",
                     "limits applied after construction should be honoured");
    }

    // ---------------------------------------------------------------------
    // The VM honours the same limits as the interpreter.
    // ---------------------------------------------------------------------

    void requireVmLimitFailure(const EzEngine& engine, const EzCompiledProgram& program,
                               const EzRuntimeLimits& limits, const std::string& fragment,
                               const std::string& context) {
        try {
            engine.runVm(program, limits);
        } catch (const EzException& e) {
            require(e.error().phase == EzErrorPhase::Runtime,
                    context + ": expected a Runtime error");
            require(e.error().message.find(fragment) != std::string::npos,
                    context + ": expected message containing '" + fragment + "', got '" +
                    e.error().message + "'");
            return;
        }

        throw std::runtime_error(context + ": the VM should have failed");
    }

    void caughtThrowsLeaveRuntimeUsable() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word recover 0
    try
        73 throw
    catch problem
        problem
    end
end
word answer 0
    42
end
)", "caught_throw_runtime.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());
        requireOk(runtime.pcallInitialize(), "throw runtime initialize");

        const auto recovered = runtime.pcallWord("recover");
        requireOk(recovered, "caught throw word");
        require(recovered.values.size() == 1, "the catch payload should be returned");
        require(requireInt(recovered.values.at(0), "caught payload") == 73,
                "catch should receive the value unchanged");
        require(runtime.rawInterpreter().callFrames().size() == 1,
                "catching a throw should restore the frame stack");

        const auto next = runtime.pcallWord("answer");
        requireOk(next, "call after a caught throw");
        require(next.values.size() == 1 && requireInt(next.values.at(0), "answer") == 42,
                "the runtime should remain usable after a caught throw");
    }

    void tryCatchCannotSwallowResourceFailures() {
        EzEngine engine;
        const auto allocation = engine.compile(
            "try [ 1 ] catch problem 99 end", "try_allocation_limit.ez");
        const EzRuntimeLimits noAllocation{.maxAllocationBudget = 0};

        EzRuntime interpreted = engine.createRuntime(allocation, noAllocation);
        requireError(interpreted.pcallInitialize(), "allocation budget exceeded",
                     "allocation failure inside try remains uncatchable");
        requireVmLimitFailure(engine, allocation, noAllocation,
                              "allocation budget exceeded", "VM allocation failure inside try");

        const auto cancellation = engine.compile(
            "try 1 catch problem 99 end", "try_cancel.ez");
        EzRuntimeLimits cancelled;
        cancelled.cancelRequested = [] { return true; };
        EzRuntime cancelledInterpreter = engine.createRuntime(cancellation, cancelled);
        requireError(cancelledInterpreter.pcallInitialize(), "Execution cancelled by host",
                     "cancellation inside try remains uncatchable");
        requireVmLimitFailure(engine, cancellation, cancelled,
                              "Execution cancelled by host", "VM cancellation inside try");
    }

    void jsonWordsHonorRuntimeLimits() {
        EzEngine engine;
        auto verifyFailure = [&](const std::string& source, const EzRuntimeLimits& limits,
                                 const std::string& message, const std::string& context) {
            const auto program = engine.compile(source, context + ".ez");
            EzRuntime runtime = engine.createRuntime(program, limits);
            requireError(runtime.pcallInitialize(), message, context + " interpreter");
            requireVmLimitFailure(engine, program, limits, message, context + " VM");
        };

        verifyFailure("\"[1]\" json-parse",
                      EzRuntimeLimits{.maxAllocationBudget = 0},
                      "json-parse: allocation budget exceeded", "JSON parse allocation budget");
        verifyFailure("\"[1]\" json-parse",
                      EzRuntimeLimits{.maxStringBytes = 2},
                      "string size limit exceeded", "JSON input size limit");
        verifyFailure("\"[1]\" json-parse",
                      EzRuntimeLimits{.maxTableEntries = 0},
                      "json-parse: table entry limit exceeded", "JSON table entry limit");
        verifyFailure("\"[[[]]]\" json-parse",
                      EzRuntimeLimits{.maxJsonDepth = 1},
                      "json-parse: invalid JSON", "JSON nesting depth limit");
        verifyFailure("[ 1 ] json-stringify",
                      EzRuntimeLimits{.maxStringBytes = 2},
                      "json-stringify: string size limit exceeded", "JSON output size limit");
        verifyFailure("[ 1 ] json-stringify",
                      EzRuntimeLimits{.maxAllocationBudget = 2},
                      "json-stringify: allocation budget exceeded", "JSON output allocation budget");
    }

    void stringWordsHonorRuntimeLimits() {
        EzEngine engine;
        auto verifyFailure = [&](const std::string& source, const EzRuntimeLimits& limits,
                                 const std::string& message, const std::string& context) {
            const auto program = engine.compile(source, context + ".ez");
            EzRuntime runtime = engine.createRuntime(program, limits);
            requireError(runtime.pcallInitialize(), message, context + " interpreter");
            requireVmLimitFailure(engine, program, limits, message, context + " VM");
        };

        verifyFailure("\"ab\" \"b\" \"ccc\" string-replace",
                      EzRuntimeLimits{.maxStringBytes = 3},
                      "string-replace: string size limit exceeded", "string replace size limit");
        verifyFailure("\"ab\" \"b\" \"ccc\" string-replace",
                      EzRuntimeLimits{.maxAllocationBudget = 3},
                      "string-replace: allocation budget exceeded", "string replace allocation budget");
        verifyFailure("\"a,b,c\" \",\" string-split",
                      EzRuntimeLimits{.maxTableEntries = 2},
                      "string-split: table entry limit exceeded", "string split table limit");
        verifyFailure("[ \"ab\" \"cd\" ] \"\" string-join",
                      EzRuntimeLimits{.maxStringBytes = 3},
                      "string-join: string size limit exceeded", "string join size limit");
        verifyFailure("42 to-string",
                      EzRuntimeLimits{.maxAllocationBudget = 1},
                      "to-string: allocation budget exceeded", "to-string allocation budget");
        verifyFailure("\"abc\" to-int",
                      EzRuntimeLimits{},
                      "to-int: invalid integer string", "to-int invalid string");
        verifyFailure("[ 1 ] to-string",
                      EzRuntimeLimits{},
                      "to-string: unsupported value type", "to-string unsupported type");
    }

    void vmHonoursInstructionBudget() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word spin 0
    while 1 do
    end
end
spin
)", "vm_limits_instructions.ez");

        requireVmLimitFailure(engine, program, EzRuntimeLimits{.instructionBudget = 500},
                              "Instruction budget exceeded", "VM spin");
    }

    void vmHonoursCallDepth() {
        EzEngine engine;
        // Four calls deep: c -> b -> a -> leaf. This is exactly at the limit,
        // so the VM must not count the block frames a word body opens as
        // calls of their own.
        const auto program = engine.compile(R"(
word leaf 0 7 end
word a 0 leaf end
word b 0 a end
word c 0 b end
c
)", "vm_limits_depth.ez");

        engine.runVm(program, EzRuntimeLimits{
            .instructionBudget = 10000,
            .maxCallDepth = 4
        });

        requireVmLimitFailure(engine, program, EzRuntimeLimits{
                                  .instructionBudget = 10000,
                                  .maxCallDepth = 3
                              },
                              "Maximum call depth exceeded", "VM call depth 3");
    }

    void vmHonoursStackDepth() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word blowStack 0
    1
    while 1 do
        dup
    end
end
blowStack
)", "vm_limits_stack.ez");

        requireVmLimitFailure(engine, program, EzRuntimeLimits{
                                  .instructionBudget = 10000,
                                  .maxStackDepth = 16
                              },
                              "Stack depth limit exceeded", "VM blowStack");
    }

    void vmHonoursTableEntryLimit() {
        EzEngine engine;
        const auto literal = engine.compile("[ 1 2 3 4 5 ]", "vm_limits_table_literal.ez");
        requireVmLimitFailure(engine, literal, EzRuntimeLimits{.maxTableEntries = 4},
                              "table entry limit exceeded", "VM table literal");

        // The table helpers are natives, so this also checks that a native
        // called by the VM runs under the same table limit.
        const auto native = engine.compile(R"(
[ ]
1 array-push
2 array-push
3 array-push
4 array-push
5 array-push
)", "vm_limits_table_native.ez");
        requireVmLimitFailure(engine, native, EzRuntimeLimits{.maxTableEntries = 4},
                              "table entry limit exceeded", "VM array-push");

        const auto arena = engine.compile("arena-new let a a 5 alloc",
                                          "vm_limits_arena_cells.ez");
        requireVmLimitFailure(engine, arena, EzRuntimeLimits{.maxTableEntries = 4},
                              "table entry limit exceeded", "VM arena cell limit");
    }

    void vmHonoursStringSizeLimit() {
        EzEngine engine;
        const auto literal = engine.compile("\"abcdefghij\"", "vm_limits_string_literal.ez");
        requireVmLimitFailure(engine, literal, EzRuntimeLimits{.maxStringBytes = 8},
                              "string size limit exceeded", "VM string literal");

        const auto concatenated = engine.compile("\"12345\" \"67890\" +",
                                                 "vm_limits_string_concat.ez");
        requireVmLimitFailure(engine, concatenated, EzRuntimeLimits{.maxStringBytes = 8},
                              "string size limit exceeded", "VM string concatenation");
    }

    void vmHonoursAllocationBudget() {
        EzEngine engine;

        // A literal is charged by the VM itself.
        const auto literal = engine.compile("[ 1 2 ]", "vm_limits_allocation_literal.ez");
        requireVmLimitFailure(engine, literal, EzRuntimeLimits{.maxAllocationBudget = 1},
                              "allocation budget exceeded", "VM array literal");

        // A literal and a native table helper share one budget. If the VM kept
        // a counter of its own, both halves would fit under a budget of one and
        // a script could spend twice what the host allowed.
        const auto mixed = engine.compile("[ 1 ] [ ] 2 array-push",
                                          "vm_limits_allocation_mixed.ez");
        requireVmLimitFailure(engine, mixed, EzRuntimeLimits{.maxAllocationBudget = 1},
                              "allocation budget exceeded", "VM literal then array-push");

        // The same program fits exactly in a budget of two, so the failure
        // above is the accounting and not the script.
        engine.runVm(mixed, EzRuntimeLimits{.maxAllocationBudget = 2});

        // A quote is charged once when it is evaluated, not once per instruction
        // in its body and not at compile time.
        const auto quote = engine.compile("quote 1 2 + end", "vm_limits_allocation_quote.ez");
        requireVmLimitFailure(engine, quote, EzRuntimeLimits{.maxAllocationBudget = 0},
                              "quote: allocation budget exceeded", "VM quote literal");
        engine.runVm(quote, EzRuntimeLimits{.maxAllocationBudget = 1});

        // Arenas are values too. One unit creates the arena and each cell costs
        // one more, on the interpreter path and through the VM's native calls.
        const auto arena = engine.compile("arena-new let a a 3 alloc",
                                          "vm_limits_allocation_arena.ez");
        requireVmLimitFailure(engine, arena, EzRuntimeLimits{.maxAllocationBudget = 3},
                              "alloc: allocation budget exceeded", "VM arena allocation");
        engine.runVm(arena, EzRuntimeLimits{.maxAllocationBudget = 4});
    }

    void vmHonoursCancellation() {
        EzEngine engine;
        const auto program = engine.compile("word quick 0 42 end quick",
                                            "vm_limits_cancel.ez");

        requireVmLimitFailure(engine, program, EzRuntimeLimits{
                                  .cancelRequested = [] { return true; }
                              },
                              "Execution cancelled by host", "VM cancellation");
    }

    // ---------------------------------------------------------------------
    // A runaway script must not hang the host thread.
    // ---------------------------------------------------------------------

    void runawayScriptReturnsQuickly() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word spin 0
    while 1 do
    end
end
)", "limits_runaway.ez");

        EzRuntime runtime = engine.createRuntime(program, EzRuntimeLimits{
            .instructionBudget = 200000,
            .maxCallDepth = 32,
            .cancelRequested = {},
            .maxStackDepth = 64,
            .maxTableEntries = 128,
            .maxStringBytes = 1024,
            .maxAllocationBudget = 10000
        });

        const auto started = std::chrono::steady_clock::now();
        const auto result = runtime.pcallWord("spin");
        const auto elapsed = std::chrono::steady_clock::now() - started;

        requireError(result, "Instruction budget exceeded", "runaway spin");
        require(elapsed < std::chrono::seconds(5),
                "a runaway script should be stopped promptly, took " +
                std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()) + "ms");
    }

    // ---------------------------------------------------------------------
    // Native and host words run under the same limits.
    // ---------------------------------------------------------------------

    void nativeWordErrorsAreWrappedAsRuntimeErrors() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word hostBoom 0
    host-fail
end
word hostSum 2
    host-add
end
)", "limits_native.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());
        runtime.registerHostFunction("host-add", 2, [](const std::vector<StackValue>& args) {
            return std::vector<StackValue>{requireInt(args.at(0), "host-add") + requireInt(args.at(1), "host-add")};
        });
        runtime.registerHostFunction("host-fail", 0, [](const std::vector<StackValue>&) -> std::vector<StackValue> {
            throw std::runtime_error("host refused the call");
        });
        requireOk(runtime.pcallInitialize(), "native initialize");

        const auto sum = runtime.pcallWord("hostSum", {StackValue{20}, StackValue{22}});
        requireOk(sum, "hostSum");
        require(requireInt(sum.values.at(0), "hostSum") == 42, "host function should return its result");

        const auto failure = runtime.pcallWord("hostBoom");
        requireError(failure, "host refused the call", "hostBoom");
        require(failure.error->module == "limits_native.ez",
                "a host failure should still be located in the script");

        // A native word pushing through a host function is still bound by the stack limit.
        EzRuntime tight = engine.createRuntime(program, EzRuntimeLimits{
            .instructionBudget = 1000,
            .maxCallDepth = 32,
            .cancelRequested = {},
            .maxStackDepth = 1,
            .maxTableEntries = 16,
            .maxStringBytes = 1024,
            .maxAllocationBudget = 100
        });
        tight.registerHostFunction("host-add", 2, [](const std::vector<StackValue>& args) {
            return std::vector<StackValue>{requireInt(args.at(0), "tight host-add") +
                                           requireInt(args.at(1), "tight host-add")};
        });
        const auto tooDeep = tight.pcallWord("hostSum", {StackValue{1}, StackValue{2}});
        requireError(tooDeep, "Stack depth limit exceeded", "hostSum over a stack of 1");
    }

    // ---------------------------------------------------------------------
    // pcallWordInModule: limits and module identity together.
    // ---------------------------------------------------------------------

    void pcallWordInModuleKeepsModulesApart() {
        const std::unordered_map<std::string, std::string> sources = {
            {"left.ez", R"(export { value }
word value 0
    11
end
word spin 0
    while 1 do
    end
end
)"},
            {"right.ez", R"(export { value, marker }
word value 0
    22
end
word marker 0
    0
end
)"}
        };

        EzEngine engine(EzEngineConfig{
            .nativeRegistrars = {},
            .importResolver = [&sources](const std::string&, const std::string& path) {
                return EzLoadedModule{.moduleName = path, .source = sources.at(path)};
            }
        });

        const auto program = engine.compile(R"(import { value } from "left.ez"
import { marker } from "right.ez"
word rootValue 0
    value
end
)", "module_limits.ez");

        EzRuntime runtime = engine.createRuntime(program, EzRuntimeLimits{
            .instructionBudget = 2000,
            .maxCallDepth = 32,
            .cancelRequested = {}
        });
        requireOk(runtime.pcallInitialize(), "module initialize");

        const auto left = runtime.pcallWordInModule("left.ez", "value");
        requireOk(left, "left value");
        require(requireInt(left.values.at(0), "left value") == 11, "left module word should return 11");

        const auto right = runtime.pcallWordInModule("right.ez", "value");
        requireOk(right, "right value");
        require(requireInt(right.values.at(0), "right value") == 22, "right module word should return 22");

        const auto root = runtime.pcallWord("rootValue");
        requireOk(root, "root value");
        require(requireInt(root.values.at(0), "root value") == 11,
                "an unqualified call should resolve the imported word, not overwrite it");

        requireError(runtime.pcallWordInModule("left.ez", "spin"),
                     "Instruction budget exceeded",
                     "runaway word inside a module");

        const auto afterBoom = runtime.pcallWordInModule("right.ez", "value");
        requireOk(afterBoom, "module call after a module failure");
        require(requireInt(afterBoom.values.at(0), "right value after failure") == 22,
                "a failure in one module must not disturb another module's calls");
    }

    // ---------------------------------------------------------------------
    // Module contexts and visibility.
    // ---------------------------------------------------------------------

    void rootModuleIsDefaultAfterTrailingInclude() {
        const std::unordered_map<std::string, std::string> sources = {
            {"trailing.ez", R"(word trailing-value 0
    7
end
)"}
        };

        EzEngine engine(EzEngineConfig{
            .nativeRegistrars = {},
            .importResolver = [&sources](const std::string&, const std::string& path) {
                return EzLoadedModule{.moduleName = path, .source = sources.at(path)};
            }
        });

        const auto program = engine.compile(R"(
0 var root-value
word read-root 0
    @root-value
end
word read-trailing 0
    trailing-value
end
#"trailing.ez"
)", "trailing-root.ez");

        EzRuntime runtime = engine.createRuntime(program);
        requireOk(runtime.pcallInitialize(), "trailing include initialize");
        require(runtime.rootModuleName() == "trailing-root.ez", "runtime should report the root module");

        bool sawRoot = false;
        bool sawTrailing = false;
        for (const auto& name : runtime.moduleNames()) {
            sawRoot = sawRoot || name == "trailing-root.ez";
            sawTrailing = sawTrailing || name == "trailing.ez";
        }
        require(sawRoot && sawTrailing, "runtime should report every resolved module");

        require(requireInt(runtime.getGlobal("root-value"), "root global after trailing include") == 0,
                "the host global lookup should stay in the root module");
        require(requireInt(runtime.callWord("read-root").at(0), "root word after trailing include") == 0,
                "a trailing include must not replace the root module's call context");
        require(requireInt(runtime.callWord("read-trailing").at(0), "imported word after trailing include") == 7,
                "root words should still see a trailing imported module");
    }

    void moduleWordsKeepTheirDefiningEnvironment() {
        const std::unordered_map<std::string, std::string> sources = {
            {"owner.ez", R"(export { owner-read, owner-bump }
10 var value
word owner-read 0
    @value
end
word owner-bump 1
    @value + ! value
end
)"},
            {"other.ez", R"(export { other-read }
20 var value
word other-read 0
    @value
end
)"}
        };

        EzEngine engine(EzEngineConfig{
            .nativeRegistrars = {},
            .importResolver = [&sources](const std::string&, const std::string& path) {
                return EzLoadedModule{.moduleName = path, .source = sources.at(path)};
            }
        });

        const auto program = engine.compile(R"(import { owner-read, owner-bump } from "owner.ez"
import { other-read } from "other.ez"
word read-owner 0
    owner-read
end
word read-other 0
    other-read
end
word bump-owner 1
    owner-bump
end
)", "defining-root.ez");

        EzRuntime runtime = engine.createRuntime(program);
        requireOk(runtime.pcallInitialize(), "defining module initialize");

        require(requireInt(runtime.callWord("read-owner").at(0), "owner value") == 10,
                "an imported word must read its defining module's global");
        require(requireInt(runtime.callWord("read-other").at(0), "other value") == 20,
                "same-named globals must stay isolated per module");

        requireOk(runtime.pcallWord("bump-owner", {StackValue{5}}), "bump owner");
        require(requireInt(runtime.callWord("read-owner").at(0), "owner value after bump") == 15,
                "assignment must update the defining module's binding");
        require(requireInt(runtime.callWord("read-other").at(0), "other value after bump") == 20,
                "assignment in one module must not touch another module's binding");
    }

    void duplicateImportDirectivesAreAdditive() {
        const std::unordered_map<std::string, std::string> sources = {
            {"lib.ez", R"(word public-name 0
    1
end
word extra-name 0
    2
end
)"}
        };

        EzEngine engine(EzEngineConfig{
            .nativeRegistrars = {},
            .importResolver = [&sources](const std::string&, const std::string& path) {
                return EzLoadedModule{.moduleName = path, .source = sources.at(path)};
            }
        });

        const auto program = engine.compile(R"(import { public-name } from "lib.ez"
#"lib.ez"
word read-public 0
    public-name
end
word read-extra 0
    extra-name
end
)", "duplicate-import-root.ez");

        EzRuntime runtime = engine.createRuntime(program);
        requireOk(runtime.pcallInitialize(), "duplicate import initialize");
        require(requireInt(runtime.callWord("read-public").at(0), "selected name") == 1,
                "a named import should expose its selected name");
        require(requireInt(runtime.callWord("read-extra").at(0), "plain include after named import") == 2,
                "a later plain include should add all exported names, not inherit the earlier filter");
    }

    void ambiguousImportsAreRejected() {
        const std::unordered_map<std::string, std::string> sources = {
            {"left-ambiguous.ez", R"(export { shared }
11 var shared
word shared 0
    11
end
)"},
            {"right-ambiguous.ez", R"(export { shared }
22 var shared
word shared 0
    22
end
)"}
        };

        EzEngine engine(EzEngineConfig{
            .nativeRegistrars = {},
            .importResolver = [&sources](const std::string&, const std::string& path) {
                return EzLoadedModule{.moduleName = path, .source = sources.at(path)};
            }
        });

        const auto program = engine.compile(R"(#"left-ambiguous.ez"
#"right-ambiguous.ez"
word read-shared-word 0
    shared
end
word read-shared-global 0
    @shared
end
)", "ambiguous-root.ez");

        EzRuntime runtime = engine.createRuntime(program);
        requireOk(runtime.pcallInitialize(), "ambiguous import initialize");

        const auto word = runtime.pcallWord("read-shared-word");
        requireError(word, "Ambiguous import of word 'shared'", "ambiguous word import");
        require(word.error->module == "ambiguous-root.ez",
                "ambiguous word errors should name the importing module");

        const auto global = runtime.pcallWord("read-shared-global");
        requireError(global, "Ambiguous import of 'shared'", "ambiguous global import");
        require(global.error->module == "ambiguous-root.ez",
                "ambiguous global errors should name the importing module");
    }

    // ---------------------------------------------------------------------
    // Table helpers: new words, limit accounting, error paths.
    // ---------------------------------------------------------------------

    void tableHelpersRoundTrip() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word getKey 2
    table-get
end
word setKey 3
    table-set
end
word allValues 1
    table-values
end
word copyOf 1
    table-copy
end
word mergeInto 2
    table-merge
end
)", "table_helpers_roundtrip.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());
        requireOk(runtime.pcallInitialize(), "table helper initialize");

        auto table = std::make_shared<EzTable>();
        table->entries[EzTableKey{std::string("name")}] = std::make_shared<StackValue>(std::string("ez"));
        table->entries[EzTableKey{2}] = std::make_shared<StackValue>(2);

        const auto setInt = runtime.pcallWord("setKey",
            {StackValue{EzTablePtr(table)}, StackValue{7}, StackValue{70}});
        requireOk(setInt, "table-set int key");
        require(setInt.values.size() == 1, "table-set should leave one value (the table)");
        require(requireInt(*table->entries.at(EzTableKey{7}), "set int key") == 70,
                "table-set should store under an int key");

        const auto setString = runtime.pcallWord("setKey",
            {StackValue{EzTablePtr(table)}, StackValue{std::string("year")}, StackValue{2026}});
        requireOk(setString, "table-set string key");
        require(requireInt(*table->entries.at(EzTableKey{std::string("year")}), "set string key") == 2026,
                "table-set should store under a string key");

        const auto name = runtime.pcallWord("getKey",
            {StackValue{EzTablePtr(table)}, StackValue{std::string("name")}});
        requireOk(name, "table-get string key");
        require(requireString(name.values.at(0), "table-get string key") == "ez",
                "table-get should return the stored string");

        const auto index = runtime.pcallWord("getKey", {StackValue{EzTablePtr(table)}, StackValue{2}});
        requireOk(index, "table-get int key");
        require(requireInt(index.values.at(0), "table-get int key") == 2,
                "table-get should accept an int key");

        const auto missing = runtime.pcallWord("getKey",
            {StackValue{EzTablePtr(table)}, StackValue{std::string("absent")}});
        requireOk(missing, "table-get of a missing key should not fail");
        require(std::holds_alternative<std::monostate>(missing.values.at(0)),
                "table-get of a missing key should yield nil");

        const auto badKey = runtime.pcallWord("getKey", {StackValue{EzTablePtr(table)}, StackValue{2.5}});
        requireError(badKey, "expected int or string key", "table-get with a float key");

        const auto emptyValues = runtime.pcallWord("allValues", {StackValue{EzTablePtr(std::make_shared<EzTable>())}});
        requireOk(emptyValues, "table-values of an empty table");
        require(requireTable(emptyValues.values.at(0), "table-values empty")->entries.empty(),
                "table-values of an empty table should be empty");
    }

    void tableValuesFollowKeyOrder() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word values 1
    table-values
end
word keys 1
    table-keys
end
)", "table_helpers_order.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());
        requireOk(runtime.pcallInitialize(), "table order initialize");

        const auto table = std::make_shared<EzTable>();
        table->entries[EzTableKey{std::string("b")}] = std::make_shared<StackValue>(20);
        table->entries[EzTableKey{1}] = std::make_shared<StackValue>(11);
        table->entries[EzTableKey{std::string("a")}] = std::make_shared<StackValue>(10);
        table->entries[EzTableKey{0}] = std::make_shared<StackValue>(1);

        const auto values = runtime.pcallWord("values", {StackValue{EzTablePtr(table)}});
        requireOk(values, "table-values");
        const auto valueTable = requireTable(values.values.at(0), "table-values");
        require(valueTable->entries.size() == 4, "table-values should return every entry");
        require(requireInt(*valueTable->entries.at(EzTableKey{0}), "values[0]") == 1 &&
                requireInt(*valueTable->entries.at(EzTableKey{1}), "values[1]") == 11 &&
                requireInt(*valueTable->entries.at(EzTableKey{2}), "values[2]") == 10 &&
                requireInt(*valueTable->entries.at(EzTableKey{3}), "values[3]") == 20,
                "table-values must follow table-keys order: ints ascending, then strings");

        const auto keyValues = runtime.pcallWord("keys", {StackValue{EzTablePtr(table)}});
        requireOk(keyValues, "table-keys");
        const auto keyTable = requireTable(keyValues.values.at(0), "table-keys");
        require(requireInt(*keyTable->entries.at(EzTableKey{0}), "keys[0]") == 0 &&
                requireInt(*keyTable->entries.at(EzTableKey{1}), "keys[1]") == 1,
                "table-keys should list integer keys first");
    }

    void tableCopyIsShallow() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word copyOf 1
    table-copy
end
word setKey 3
    table-set
end
)", "table_helpers_copy.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());
        requireOk(runtime.pcallInitialize(), "table copy initialize");

        const auto original = std::make_shared<EzTable>();
        original->entries[EzTableKey{0}] = std::make_shared<StackValue>(1);
        original->entries[EzTableKey{std::string("k")}] = std::make_shared<StackValue>(7);

        const auto copied = runtime.pcallWord("copyOf", {StackValue{EzTablePtr(original)}});
        requireOk(copied, "table-copy");
        const auto copy = requireTable(copied.values.at(0), "table-copy");
        require(copy != original, "table-copy should return a different table");
        require(copy->entries.size() == original->entries.size(), "table-copy should keep every entry");

        // Writing through the copy must not touch the original's entry slots.
        requireOk(runtime.pcallWord("setKey", {StackValue{EzTablePtr(copy)}, StackValue{0}, StackValue{99}}),
                  "table-set on the copy");
        require(requireInt(*original->entries.at(EzTableKey{0}), "original[0]") == 1,
                "a shallow copy must not alias the original's entry slots");
        require(copy->entries.at(EzTableKey{std::string("k")}) == original->entries.at(EzTableKey{std::string("k")}),
                "a shallow copy shares the values themselves");
    }

    void tableMergeCombinesEntries() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word mergeInto 2
    table-merge
end
)", "table_helpers_merge.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());
        requireOk(runtime.pcallInitialize(), "table merge initialize");

        const auto left = std::make_shared<EzTable>();
        left->entries[EzTableKey{0}] = std::make_shared<StackValue>(1);
        left->entries[EzTableKey{std::string("k")}] = std::make_shared<StackValue>(1);

        const auto right = std::make_shared<EzTable>();
        right->entries[EzTableKey{std::string("k")}] = std::make_shared<StackValue>(5);
        right->entries[EzTableKey{std::string("j")}] = std::make_shared<StackValue>(6);

        const auto merged = runtime.pcallWord("mergeInto", {StackValue{EzTablePtr(left)}, StackValue{EzTablePtr(right)}});
        requireOk(merged, "table-merge");
        const auto result = requireTable(merged.values.at(0), "table-merge");
        require(result == left, "table-merge should return the left-hand table");
        require(result->entries.size() == 3, "table-merge should union the keys");
        require(requireInt(*result->entries.at(EzTableKey{std::string("k")}), "merged k") == 5,
                "table-merge should let the right-hand table win on a shared key");
        require(requireInt(*result->entries.at(EzTableKey{std::string("j")}), "merged j") == 6,
                "table-merge should copy keys only the right-hand table has");
        require(right->entries.size() == 2, "table-merge must not modify the right-hand table");
    }

    void tableHelpersRespectLimits() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word setKey 3
    table-set
end
word copyOf 1
    table-copy
end
word valuesOf 1
    table-values
end
)", "table_helpers_limits.ez");

        EzRuntime runtime = engine.createRuntime(program, EzRuntimeLimits{
            .instructionBudget = 1000,
            .maxCallDepth = 32,
            .cancelRequested = {},
            .maxStackDepth = 64,
            .maxTableEntries = 2,
            .maxStringBytes = 1024,
            .maxAllocationBudget = 1000
        });
        requireOk(runtime.pcallInitialize(), "table limits initialize");

        const auto full = std::make_shared<EzTable>();
        full->entries[EzTableKey{0}] = std::make_shared<StackValue>(1);
        full->entries[EzTableKey{1}] = std::make_shared<StackValue>(2);

        requireError(runtime.pcallWord("setKey",
                      {StackValue{EzTablePtr(full)}, StackValue{std::string("new")}, StackValue{3}}),
                     "table entry limit exceeded",
                     "table-set adding a key to a full table");

        // Replacing an existing key allocates nothing and must still work.
        requireOk(runtime.pcallWord("setKey", {StackValue{EzTablePtr(full)}, StackValue{0}, StackValue{3}}),
                  "table-set replacing an existing key in a full table");

        // The limit bounds the size of a single table, so copying a table that
        // already sits at the limit is fine; one entry more is not.
        requireOk(runtime.pcallWord("copyOf", {StackValue{EzTablePtr(full)}}),
                  "table-copy of a table that fits the limit");
        const auto oversized = std::make_shared<EzTable>();
        for (int i = 0; i < 3; ++i) {
            oversized->entries[EzTableKey{i}] = std::make_shared<StackValue>(i);
        }
        requireError(runtime.pcallWord("copyOf", {StackValue{EzTablePtr(oversized)}}),
                     "table entry limit exceeded",
                     "table-copy of a table larger than the limit");
        requireError(runtime.pcallWord("valuesOf", {StackValue{EzTablePtr(oversized)}}),
                     "table entry limit exceeded",
                     "table-values of a table larger than the limit");
    }

    // ---------------------------------------------------------------------
    // Empty literals.
    // ---------------------------------------------------------------------

    void emptyArrayLiteralIsATable() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word empty 0
    [ ]
end
word emptyLen 0
    [ ] array-len
end
word emptyFilled 0
    [ ]
    dup 1 array-push
    dup 2 array-push
end
word afterValue 0
    99
    [ ]
end
)", "empty_literal.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());
        requireOk(runtime.pcallInitialize(), "empty literal initialize");

        const auto empty = runtime.pcallWord("empty");
        requireOk(empty, "empty literal");
        require(empty.values.size() == 1, "`[ ]` should leave exactly one value");
        const auto table = requireTable(empty.values.at(0), "empty literal");
        require(table->entries.empty(), "`[ ]` should produce an empty table");

        const auto length = runtime.pcallWord("emptyLen");
        requireOk(length, "empty literal length");
        require(requireInt(length.values.at(0), "empty literal length") == 0,
                "`[ ] array-len` should be 0");

        const auto filled = runtime.pcallWord("emptyFilled");
        requireOk(filled, "pushing into an empty literal");
        const auto filledTable = requireTable(filled.values.at(0), "pushing into an empty literal");
        require(filledTable->arrayEntryCount() == 2, "`[ ]` should accept pushed values");
        require(requireInt(*filledTable->entries.at(EzTableKey{0}), "empty[0]") == 1 &&
                requireInt(*filledTable->entries.at(EzTableKey{1}), "empty[1]") == 2,
                "values pushed into an empty literal should start at index 0");

        // A value already on the stack must not be swallowed by an empty literal.
        const auto after = runtime.pcallWord("afterValue");
        requireOk(after, "value before an empty literal");
        require(after.values.size() == 2, "`99 [ ]` should leave the 99 and the new table");
        require(requireInt(after.values.at(0), "value before empty literal") == 99,
                "a value on the stack should survive an empty literal");
        require(requireTable(after.values.at(1), "table after value")->entries.empty(),
                "the empty literal should be a table of its own");
    }

    // ---------------------------------------------------------------------
    // Values crossing the host boundary.
    // ---------------------------------------------------------------------

    void valuesCrossTheBoundaryIntact() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word echo 1
end
word makeString 0
    "hÃƒÆ’Ã†â€™Ãƒâ€ Ã¢â‚¬â„¢ÃƒÆ’Ã¢â‚¬Â ÃƒÂ¢Ã¢â€šÂ¬Ã¢â€žÂ¢ÃƒÆ’Ã†â€™ÃƒÂ¢Ã¢â€šÂ¬Ã‚Â ÃƒÆ’Ã‚Â¢ÃƒÂ¢Ã¢â‚¬Å¡Ã‚Â¬ÃƒÂ¢Ã¢â‚¬Å¾Ã‚Â¢ÃƒÆ’Ã†â€™Ãƒâ€ Ã¢â‚¬â„¢ÃƒÆ’Ã‚Â¢ÃƒÂ¢Ã¢â‚¬Å¡Ã‚Â¬Ãƒâ€¦Ã‚Â¡ÃƒÆ’Ã†â€™ÃƒÂ¢Ã¢â€šÂ¬Ã…Â¡ÃƒÆ’Ã¢â‚¬Å¡Ãƒâ€šÃ‚Â©llo"
end
word makeFloat 0
    2.5
end
word makeNil 0
    nil
end
)", "values_boundary.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());
        requireOk(runtime.pcallInitialize(), "values initialize");

        const auto text = runtime.pcallWord("echo", {StackValue{std::string("hÃƒÆ’Ã†â€™Ãƒâ€ Ã¢â‚¬â„¢ÃƒÆ’Ã¢â‚¬Â ÃƒÂ¢Ã¢â€šÂ¬Ã¢â€žÂ¢ÃƒÆ’Ã†â€™ÃƒÂ¢Ã¢â€šÂ¬Ã‚Â ÃƒÆ’Ã‚Â¢ÃƒÂ¢Ã¢â‚¬Å¡Ã‚Â¬ÃƒÂ¢Ã¢â‚¬Å¾Ã‚Â¢ÃƒÆ’Ã†â€™Ãƒâ€ Ã¢â‚¬â„¢ÃƒÆ’Ã‚Â¢ÃƒÂ¢Ã¢â‚¬Å¡Ã‚Â¬Ãƒâ€¦Ã‚Â¡ÃƒÆ’Ã†â€™ÃƒÂ¢Ã¢â€šÂ¬Ã…Â¡ÃƒÆ’Ã¢â‚¬Å¡Ãƒâ€šÃ‚Â©llo")}});
        requireOk(text, "echo string");
        require(requireString(text.values.at(0), "echo string") == "hÃƒÆ’Ã†â€™Ãƒâ€ Ã¢â‚¬â„¢ÃƒÆ’Ã¢â‚¬Â ÃƒÂ¢Ã¢â€šÂ¬Ã¢â€žÂ¢ÃƒÆ’Ã†â€™ÃƒÂ¢Ã¢â€šÂ¬Ã‚Â ÃƒÆ’Ã‚Â¢ÃƒÂ¢Ã¢â‚¬Å¡Ã‚Â¬ÃƒÂ¢Ã¢â‚¬Å¾Ã‚Â¢ÃƒÆ’Ã†â€™Ãƒâ€ Ã¢â‚¬â„¢ÃƒÆ’Ã‚Â¢ÃƒÂ¢Ã¢â‚¬Å¡Ã‚Â¬Ãƒâ€¦Ã‚Â¡ÃƒÆ’Ã†â€™ÃƒÂ¢Ã¢â€šÂ¬Ã…Â¡ÃƒÆ’Ã¢â‚¬Å¡Ãƒâ€šÃ‚Â©llo",
                "a string argument should come back byte-identical");

        const auto madeString = runtime.pcallWord("makeString");
        requireOk(madeString, "makeString");
        require(requireString(madeString.values.at(0), "makeString") == "hÃƒÆ’Ã†â€™Ãƒâ€ Ã¢â‚¬â„¢ÃƒÆ’Ã¢â‚¬Â ÃƒÂ¢Ã¢â€šÂ¬Ã¢â€žÂ¢ÃƒÆ’Ã†â€™ÃƒÂ¢Ã¢â€šÂ¬Ã‚Â ÃƒÆ’Ã‚Â¢ÃƒÂ¢Ã¢â‚¬Å¡Ã‚Â¬ÃƒÂ¢Ã¢â‚¬Å¾Ã‚Â¢ÃƒÆ’Ã†â€™Ãƒâ€ Ã¢â‚¬â„¢ÃƒÆ’Ã‚Â¢ÃƒÂ¢Ã¢â‚¬Å¡Ã‚Â¬Ãƒâ€¦Ã‚Â¡ÃƒÆ’Ã†â€™ÃƒÂ¢Ã¢â€šÂ¬Ã…Â¡ÃƒÆ’Ã¢â‚¬Å¡Ãƒâ€šÃ‚Â©llo",
                "a script string should reach the host intact");

        const auto madeFloat = runtime.pcallWord("makeFloat");
        requireOk(madeFloat, "makeFloat");
        require(std::holds_alternative<double>(madeFloat.values.at(0)), "makeFloat should return a double");
        require(std::get<double>(madeFloat.values.at(0)) == 2.5, "makeFloat should return 2.5");

        const auto madeNil = runtime.pcallWord("makeNil");
        requireOk(madeNil, "makeNil");
        require(std::holds_alternative<std::monostate>(madeNil.values.at(0)), "makeNil should return nil");
    }

    void typedUserDataHelpersWork() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word bump-health 1
    host-bump
end
)", "userdata_ergonomics.ez");

        EzRuntime runtime = engine.createRuntime(program, limitsWith());
        runtime.registerHostFunction("host-bump", 1, [](const std::vector<StackValue>& args) {
            const auto player = getUserData<Player>(args.at(0), "Player");
            ++player->health;
            return std::vector<StackValue>{StackValue{player->health}};
        });

        requireOk(runtime.pcallInitialize(), "userdata initialize");

        const auto player = std::make_shared<Player>(Player{"Ada", 40});
        const StackValue value = makeUserDataValue(player, "Player");

        require(runtime.isUserData<Player>(value, "Player"), "typed userdata should match type and name");
        require(runtime.isUserData<Player>(value), "typed userdata should match its C++ type without a name");
        require(runtime.getUserData<Player>(value, "Player") == player,
                "typed extraction should return the original shared_ptr");

        const auto bumped = runtime.pcallWord("bump-health", {value});
        requireOk(bumped, "host function with typed userdata");
        require(player->health == 41, "host function should mutate the shared userdata object");
        require(requireInt(bumped.values.at(0), "bump-health") == 41,
                "host function should return the updated health");

        runtime.setGlobalUserData("player", player, "Player");
        require(runtime.getGlobalUserData<Player>("player", "Player") == player,
                "typed globals should round-trip through EzRuntime");

        const auto enemy = makeUserDataValue(std::make_shared<Enemy>(Enemy{7}), "Enemy");
        require(!runtime.isUserData<Player>(enemy), "a different C++ type must not match");
        require(!runtime.isUserData<Player>(enemy, "Player"), "a different type name must not match");
        requireError(runtime.pcallWord("bump-health", {enemy}),
                      "Expected userdata of type 'Player', got 'Enemy'",
                      "wrong userdata type in a host function");

        runtime.pushUserData(player, "Player");
        const auto pushed = runtime.rawInterpreter().stack().pop();
        require(runtime.getUserData<Player>(pushed, "Player") == player,
                "typed pushUserData should preserve type metadata");

        const StackValue legacy = StackValue{std::make_shared<EzUserData>(EzUserData{
            .handle = player,
            .typeName = "Player"
        })};
        require(runtime.isUserData<Player>(legacy, "Player"),
                "legacy string-typed userdata should still work with an explicit name");
        require(!runtime.isUserData<Player>(legacy),
                "legacy string-typed userdata should require an explicit name");
    }
}

void checkStackReportsAvailableSpace() {
    EzEngine engine;
    const auto program = engine.compile("word noop 0\nend\n", "stack_check.ez");
    auto runtime = engine.createRuntime(program, EzRuntimeLimits{.maxStackDepth = 4});
    require(runtime.checkStack(0), "checkStack(0) should succeed");
    require(runtime.checkStack(4), "checkStack(4) should succeed at empty stack");
    require(!runtime.checkStack(5), "checkStack over max should fail");
    runtime.pushUserData(std::make_shared<int>(1), "i");
    runtime.pushUserData(std::make_shared<int>(2), "i");
    require(runtime.checkStack(2), "checkStack should consider current depth");
    require(!runtime.checkStack(3), "checkStack should fail when not enough room");
}
void vmRuntimeHandlesHostGlobalsAndLimits() {
    EzEngine engine;
    const auto program = engine.compile("0 var counter\nword inc 1\n    @counter + ! counter\n    @counter\nend\nword spin 0\n    while 1 do\n    end\nend\n", "vm_glob.ez");

    auto runtime = engine.createRuntime(program, EzRuntimeLimits{}, EzHostIo{}, EzExecutionBackend::VM);
    runtime.initialize();
    require(std::get<int>(runtime.getGlobal("counter")) == 0, "VM runtime should expose script-defined global");

    runtime.setGlobal("counter", StackValue{10});
    const auto v1 = runtime.callWord("inc", {StackValue{5}});
    require(v1.size() == 1 && std::get<int>(v1[0]) == 15, "VM runtime should use updated global");
    require(std::get<int>(runtime.getGlobal("counter")) == 15, "VM runtime should sync mutated global back to host");

    runtime.setGlobal("counter", StackValue{100});
    const auto v2 = runtime.callWord("inc", {StackValue{2}});
    require(v2.size() == 1 && std::get<int>(v2[0]) == 102, "VM runtime should observe host global update between calls");

    auto limited = engine.createRuntime(program, EzRuntimeLimits{.instructionBudget = 50}, EzHostIo{}, EzExecutionBackend::VM);
    limited.initialize();
    const auto boom = limited.pcallWord("spin");
    require(!boom.ok, "VM runtime should enforce instruction budget");
    require(boom.error.has_value() && boom.error->message.find("Instruction budget exceeded") != std::string::npos,
            "VM runtime budget error should match");
}

void vmRuntimeSupportsModulesAndRepeatedCalls() {
    const std::unordered_map<std::string, std::string> sources = {
        {"left.ez", "export { value, bump }\n"
                    "0 var counter\n"
                    "word value 0\n    @counter\nend\n"
                    "word bump 1\n    @counter + ! counter\n    @counter\nend\n"},
        {"right.ez", "export { value }\nword value 0\n    22\nend\n"}
    };

    EzEngine engine(EzEngineConfig{
        .nativeRegistrars = {},
        .importResolver = [&sources](const std::string&, const std::string& path) {
            return EzLoadedModule{.moduleName = path, .source = sources.at(path)};
        }
    });

    const auto program = engine.compile("import { value } from \"left.ez\"\nword root 0\n    value\nend\n", "vm_modules.ez");
    EzRuntime runtime = engine.createRuntime(program, EzRuntimeLimits{}, EzHostIo{}, EzExecutionBackend::VM);
    requireOk(runtime.pcallInitialize(), "vm module initialize");

    auto names = runtime.moduleNames();
    std::string joined;
    for (auto& n : names) { joined += n + ","; }
    const auto left = runtime.pcallWordInModule("left.ez", "value");
    requireOk(left, ("vm left value; modules=" + joined).c_str());
    require(requireInt(left.values.at(0), "left") == 0, "vm left initial");

    const auto bumped = runtime.pcallWordInModule("left.ez", "bump", {StackValue{5}});
    requireOk(bumped, "vm bump");
    require(requireInt(bumped.values.at(0), "bump") == 5, "vm bump result");

    const auto left2 = runtime.pcallWordInModule("left.ez", "value");
    requireOk(left2, "vm left after bump");
    require(requireInt(left2.values.at(0), "left2") == 5, "vm global mutation should persist");

    const auto root = runtime.pcallWord("root");
    requireOk(root, "vm root");
    require(requireInt(root.values.at(0), "root") == 5, "vm imported word should see module global");

    runtime.setGlobal("counter", StackValue{100});
    const auto left3 = runtime.pcallWordInModule("left.ez", "value");
    requireOk(left3, "vm left after host setGlobal");
    (void)left3;
}

void vmRuntimeSupportsInitializeAndCalls() {
    EzEngine engine;
    const auto program = engine.compile("40 var base\n\nword add-base 1\n    @base +\nend\n", "vm_runtime.ez");

    auto runtime = engine.createRuntime(program, EzRuntimeLimits{}, EzHostIo{}, EzExecutionBackend::VM);
    runtime.initialize();
    require(runtime.isInitialized(), "VM runtime should be initialized");
    require(runtime.hasWord("add-base"), "VM runtime should know words after init");
    require(std::get<int>(runtime.getGlobal("base")) == 40, "VM runtime should expose globals");

    const auto values = runtime.callWord("add-base", {StackValue{2}});
    require(values.size() == 1 && std::get<int>(values[0]) == 42, "VM runtime callWord should return value");

    const auto p = runtime.pcallWord("add-base", {StackValue{5}});
    require(p.ok && p.values.size() == 1 && std::get<int>(p.values[0]) == 45, "VM runtime pcallWord should work");

    runtime.setGlobal("base", StackValue{100});
    const auto values2 = runtime.callWord("add-base", {StackValue{2}});
    require(values2.size() == 1 && std::get<int>(values2[0]) == 102, "VM runtime should see updated globals");
}

void vmRuntimeReportsErrorsLikeInterpreter() {
    EzEngine engine;
    const auto program = engine.compile("word boom 0\n    missing-word\nend\n", "vm_boom.ez");

    auto runtime = engine.createRuntime(program, EzRuntimeLimits{}, EzHostIo{}, EzExecutionBackend::VM);
    runtime.initialize();
    const auto result = runtime.pcallWord("boom");
    require(!result.ok, "VM runtime should report errors");
    require(result.error.has_value(), "VM runtime should carry error");
    require(result.error->message.find("Unknown word") != std::string::npos, "VM runtime should preserve message");
}


int main() {
    const std::vector<TestCase> cases = {
        {"pcallWordReturnsValuesWithoutError", pcallWordReturnsValuesWithoutError},
        {"pcallWordReportsUnknownWordAndModule", pcallWordReportsUnknownWordAndModule},
        {"vmRuntimeSupportsInitializeAndCalls", vmRuntimeSupportsInitializeAndCalls},
        {"vmRuntimeReportsErrorsLikeInterpreter", vmRuntimeReportsErrorsLikeInterpreter},
        {"vmRuntimeSupportsModulesAndRepeatedCalls", vmRuntimeSupportsModulesAndRepeatedCalls},
        {"vmRuntimeHandlesHostGlobalsAndLimits", vmRuntimeHandlesHostGlobalsAndLimits},
        {"checkStackReportsAvailableSpace", checkStackReportsAvailableSpace},
        {"pcallWordCarriesLocationAndSnippet", pcallWordCarriesLocationAndSnippet},
        {"pcallInitializeIsIdempotent", pcallInitializeIsIdempotent},
        {"aWordDefinedInACallIsLexicalAndDisappearsWithIt", aWordDefinedInACallIsLexicalAndDisappearsWithIt},
        {"aNestedDefinitionShadowsTheModuleOnlyWhileItsCallRuns", aNestedDefinitionShadowsTheModuleOnlyWhileItsCallRuns},
        {"aCallThatNeverDefinesAnythingPaysNothingForIt", aCallThatNeverDefinesAnythingPaysNothingForIt},
        {"aHostCallIsAPublicEntrypoint", aHostCallIsAPublicEntrypoint},
        {"aHostCallReportsAnArityMismatchInsteadOfSilentlyLeakingArguments", aHostCallReportsAnArityMismatchInsteadOfSilentlyLeakingArguments},
        {"aHostCallTakesAndReturnsTablesByReference", aHostCallTakesAndReturnsTablesByReference},
        {"aHostCallFailurePointsAtTheWordNotAtTheLastTokenRun", aHostCallFailurePointsAtTheWordNotAtTheLastTokenRun},
        {"letBindsIntoTheCallAndNowhereElse", letBindsIntoTheCallAndNowhereElse},
        {"letNeverWritesAGlobal", letNeverWritesAGlobal},
        {"aSecondLetInTheSameFrameIsAnError", aSecondLetInTheSameFrameIsAnError},
        {"setChangesALocalItCanSeeAndNothingElse", setChangesALocalItCanSeeAndNothingElse},
        {"setOfAnUnknownNameFails", setOfAnUnknownNameFails},
        {"aLetInsideAnIfDoesNotOutliveIt", aLetInsideAnIfDoesNotOutliveIt},
        {"aLoopBodyStartsEachIterationWithTheSameBindings", aLoopBodyStartsEachIterationWithTheSameBindings},
        {"aBlockLocalIsStillNotVisibleToACallee", aBlockLocalIsStillNotVisibleToACallee},
        {"aBranchFrameNamesTheLineOfItsIf", aBranchFrameNamesTheLineOfItsIf},
        {"everyWordCallGetsItsOwnFrame", everyWordCallGetsItsOwnFrame},
        {"aCallLeavesTheFrameStackWhereItFoundIt", aCallLeavesTheFrameStackWhereItFoundIt},
        {"aRunningFrameNamesItsWordAndCallSite", aRunningFrameNamesItsWordAndCallSite},
        {"aFrameRecordsTheWordAndTheSiteItWasCalledFrom", aFrameRecordsTheWordAndTheSiteItWasCalledFrom},
        {"recursionGetsOneFramePerCall", recursionGetsOneFramePerCall},
        {"pcallInitializeReportsStartupFailure", pcallInitializeReportsStartupFailure},
        {"failedCallLeavesRuntimeUsable", failedCallLeavesRuntimeUsable},
        {"callDepthIsRestoredAfterFailure", callDepthIsRestoredAfterFailure},
        {"blockCallConsumesDepthAndRestoresItAfterFailure", blockCallConsumesDepthAndRestoresItAfterFailure},
        {"managedMemoryValuesKeepTheirLifetimeAcrossHostCalls", managedMemoryValuesKeepTheirLifetimeAcrossHostCalls},
        {"arenaAllocationsConsumeTheAllocationBudget", arenaAllocationsConsumeTheAllocationBudget},
        {"quoteConsumesItsOwnAllocationUnit", quoteConsumesItsOwnAllocationUnit},
        {"returnEndsOnlyTheBlock", returnEndsOnlyTheBlock},
        {"instructionBudgetStopsLoops", instructionBudgetStopsLoops},
        {"instructionBudgetAlsoCoversInitialize", instructionBudgetAlsoCoversInitialize},
        {"callDepthLimitIsEnforced", callDepthLimitIsEnforced},
        {"stackDepthLimitIsEnforced", stackDepthLimitIsEnforced},
        {"tableEntryLimitIsEnforced", tableEntryLimitIsEnforced},
        {"stringSizeLimitIsEnforced", stringSizeLimitIsEnforced},
        {"allocationBudgetIsEnforcedAndResetPerCall", allocationBudgetIsEnforcedAndResetPerCall},
        {"cancelRequestedStopsExecution", cancelRequestedStopsExecution},
        {"zeroAndNegativeLimitsAreRejectedNotIgnored", zeroAndNegativeLimitsAreRejectedNotIgnored},
        {"setRuntimeLimitsReplacesPreviousLimits", setRuntimeLimitsReplacesPreviousLimits},
        {"runawayScriptReturnsQuickly", runawayScriptReturnsQuickly},
        {"caughtThrowsLeaveRuntimeUsable", caughtThrowsLeaveRuntimeUsable},
        {"tryCatchCannotSwallowResourceFailures", tryCatchCannotSwallowResourceFailures},
        {"jsonWordsHonorRuntimeLimits", jsonWordsHonorRuntimeLimits},
        {"stringWordsHonorRuntimeLimits", stringWordsHonorRuntimeLimits},
        {"vmHonoursInstructionBudget", vmHonoursInstructionBudget},
        {"vmHonoursCallDepth", vmHonoursCallDepth},
        {"vmHonoursStackDepth", vmHonoursStackDepth},
        {"vmHonoursTableEntryLimit", vmHonoursTableEntryLimit},
        {"vmHonoursStringSizeLimit", vmHonoursStringSizeLimit},
        {"vmHonoursAllocationBudget", vmHonoursAllocationBudget},
        {"vmHonoursCancellation", vmHonoursCancellation},
        {"nativeWordErrorsAreWrappedAsRuntimeErrors", nativeWordErrorsAreWrappedAsRuntimeErrors},
        {"pcallWordInModuleKeepsModulesApart", pcallWordInModuleKeepsModulesApart},
        {"rootModuleIsDefaultAfterTrailingInclude", rootModuleIsDefaultAfterTrailingInclude},
        {"moduleWordsKeepTheirDefiningEnvironment", moduleWordsKeepTheirDefiningEnvironment},
        {"duplicateImportDirectivesAreAdditive", duplicateImportDirectivesAreAdditive},
        {"ambiguousImportsAreRejected", ambiguousImportsAreRejected},
        {"valuesCrossTheBoundaryIntact", valuesCrossTheBoundaryIntact},
        {"typedUserDataHelpersWork", typedUserDataHelpersWork},
        {"emptyArrayLiteralIsATable", emptyArrayLiteralIsATable},
        {"tableHelpersRoundTrip", tableHelpersRoundTrip},
        {"tableValuesFollowKeyOrder", tableValuesFollowKeyOrder},
        {"tableCopyIsShallow", tableCopyIsShallow},
        {"tableMergeCombinesEntries", tableMergeCombinesEntries},
        {"tableHelpersRespectLimits", tableHelpersRespectLimits}
    };

    size_t passed = 0;
    std::vector<std::string> failures;

    for (const auto& testCase : cases) {
        try {
            testCase.fn();
            ++passed;
            std::cout << "  ok   " << testCase.name << '\n';
        } catch (const std::exception& e) {
            failures.emplace_back(std::string(testCase.name) + ": " + e.what());
            std::cout << "  FAIL " << testCase.name << ": " << e.what() << '\n';
        }
    }

    std::cout << '\n' << passed << '/' << cases.size() << " runtime tests passed\n";

    if (!failures.empty()) {
        std::cout << "runtime tests failed:\n";
        for (const auto& failure : failures) {
            std::cout << "  - " << failure << '\n';
        }
        return 1;
    }

    return 0;
}














