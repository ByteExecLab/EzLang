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
        require(failure.error->location.module == "pcall_location.ez",
                "runtime error should name the module it came from");
        require(failure.error->location.line == 6,
                "runtime error should point at the failing line, got " +
                std::to_string(failure.error->location.line));
        require(!failure.error->snippet.empty(), "runtime error should carry a source snippet");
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
        require(failure.error->location.module == "limits_native.ez",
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
            {"right.ez", R"(export { value }
word value 0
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

        const auto program = engine.compile(R"(#"left.ez"
#"right.ez"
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
    // Values crossing the host boundary.
    // ---------------------------------------------------------------------

    void valuesCrossTheBoundaryIntact() {
        EzEngine engine;
        const auto program = engine.compile(R"(
word echo 1
end
word makeString 0
    "héllo"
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

        const auto text = runtime.pcallWord("echo", {StackValue{std::string("héllo")}});
        requireOk(text, "echo string");
        require(requireString(text.values.at(0), "echo string") == "héllo",
                "a string argument should come back byte-identical");

        const auto madeString = runtime.pcallWord("makeString");
        requireOk(madeString, "makeString");
        require(requireString(madeString.values.at(0), "makeString") == "héllo",
                "a script string should reach the host intact");

        const auto madeFloat = runtime.pcallWord("makeFloat");
        requireOk(madeFloat, "makeFloat");
        require(std::holds_alternative<double>(madeFloat.values.at(0)), "makeFloat should return a double");
        require(std::get<double>(madeFloat.values.at(0)) == 2.5, "makeFloat should return 2.5");

        const auto madeNil = runtime.pcallWord("makeNil");
        requireOk(madeNil, "makeNil");
        require(std::holds_alternative<std::monostate>(madeNil.values.at(0)), "makeNil should return nil");
    }
}

int main() {
    const std::vector<TestCase> cases = {
        {"pcallWordReturnsValuesWithoutError", pcallWordReturnsValuesWithoutError},
        {"pcallWordReportsUnknownWordAndModule", pcallWordReportsUnknownWordAndModule},
        {"pcallWordCarriesLocationAndSnippet", pcallWordCarriesLocationAndSnippet},
        {"pcallInitializeIsIdempotent", pcallInitializeIsIdempotent},
        {"pcallInitializeReportsStartupFailure", pcallInitializeReportsStartupFailure},
        {"failedCallLeavesRuntimeUsable", failedCallLeavesRuntimeUsable},
        {"callDepthIsRestoredAfterFailure", callDepthIsRestoredAfterFailure},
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
        {"nativeWordErrorsAreWrappedAsRuntimeErrors", nativeWordErrorsAreWrappedAsRuntimeErrors},
        {"pcallWordInModuleKeepsModulesApart", pcallWordInModuleKeepsModulesApart},
        {"valuesCrossTheBoundaryIntact", valuesCrossTheBoundaryIntact}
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
