#include <iostream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#include "EzEngine.h"
#include "EzRuntime.h"

namespace {
    void require(const bool condition, const std::string& message) {
        if (!condition) {
            throw std::runtime_error(message);
        }
    }

    int requireInt(const StackValue& value, const std::string& context) {
        require(std::holds_alternative<int>(value), context + ": expected int");
        return std::get<int>(value);
    }

    EzTablePtr requireTable(const StackValue& value, const std::string& context) {
        require(std::holds_alternative<EzTablePtr>(value), context + ": expected table");

        const auto table = std::get<EzTablePtr>(value);
        require(static_cast<bool>(table), context + ": table was null");
        return table;
    }
}

int main() {
    try {
        EzEngine engine;

        const auto basicProgram = engine.compile(R"(
            word square 1
                dup *
            end

            word localIncrement 1
                let x
                x 1 + set x
                x
            end

            word readScore 0
                @score
            end

            word addTwo 2
                host-add
            end

            word makeData 0
                [ 10 20 30 ]
            end

            word boom 0
                missing-word
            end

            word innerNeedsLocal 0
                x
            end

            word outerWithLocal 0
                10 let x
                innerNeedsLocal
            end
        )", "embed_smoke_basic.ez");

        EzRuntime runtime = engine.createRuntime(basicProgram, EzRuntimeLimits{
            .instructionBudget = 1000,
            .maxCallDepth = 32,
            .cancelRequested = {}
        });

        runtime.registerHostFunction(
            "host-add",
            2,
            [](const std::vector<StackValue>& args) {
                return std::vector<StackValue>{
                    requireInt(args[0], "host-add arg0") + requireInt(args[1], "host-add arg1")
                };
            }
        );

        runtime.setGlobal("score", 42);

        require(!runtime.isInitialized(), "runtime should start uninitialized");
        require(!runtime.hasWord("square"), "hasWord should be false before initialize");
        require(runtime.hasGlobal("score"), "host-injected global should exist before initialize");
        require(requireInt(runtime.getGlobal("score"), "score before initialize") == 42,
                "unexpected score before initialize");

        const EzCallResult initResult = runtime.pcallInitialize();
        require(initResult.ok, "pcallInitialize should succeed");
        require(runtime.isInitialized(), "runtime should be initialized after pcallInitialize");

        require(runtime.hasWord("square"), "square should exist after initialize");

        const auto square = runtime.callWord("square", {StackValue{5}});
        require(square.size() == 1, "square should return one value");
        require(requireInt(square[0], "square result") == 25, "square returned wrong value");

        const auto localIncrement = runtime.callWord("localIncrement", {StackValue{5}});
        require(localIncrement.size() == 1, "localIncrement should return one value");
        require(requireInt(localIncrement[0], "localIncrement result") == 6,
                "localIncrement should update and read a local in the same frame");

        const auto score = runtime.callWord("readScore");
        require(score.size() == 1, "readScore should return one value");
        require(requireInt(score[0], "readScore result") == 42, "readScore returned wrong value");

        const auto sum = runtime.callWord("addTwo", {StackValue{7}, StackValue{8}});
        require(sum.size() == 1, "addTwo should return one value");
        require(requireInt(sum[0], "addTwo result") == 15, "addTwo returned wrong value");

        const auto tableValues = runtime.callWord("makeData");
        require(tableValues.size() == 1, "makeData should return one value");
        const auto table = requireTable(tableValues[0], "makeData result");
        require(table->arrayEntryCount() == 3, "makeData table should have 3 array entries");

        const auto failResult = runtime.pcallWord("boom");
        require(!failResult.ok, "boom should fail");
        require(failResult.error.has_value(), "boom should return an error");
        require(failResult.error->phase == EzErrorPhase::Runtime, "boom should return a runtime error");

        const auto localScopeResult = runtime.pcallWord("outerWithLocal");
        require(!localScopeResult.ok, "caller locals should not leak into nested word frames");
        require(localScopeResult.error.has_value(), "outerWithLocal should surface an error");
        require(localScopeResult.error->message.find("Unknown word 'x'") != std::string::npos,
                "nested word should not be able to resolve the caller local");

        const auto loopProgram = engine.compile(R"(
            word spin 0
                1 while 1 do
                end
            end
        )", "embed_smoke_loop.ez");

        EzRuntime limitedRuntime = engine.createRuntime(loopProgram, EzRuntimeLimits{
            .instructionBudget = 1000,
            .maxCallDepth = 32,
            .cancelRequested = {}
        });

        limitedRuntime.setRuntimeLimits(EzRuntimeLimits{
            .instructionBudget = 50,
            .maxCallDepth = 32,
            .cancelRequested = {}
        });

        const auto loopResult = limitedRuntime.pcallWord("spin");
        require(!loopResult.ok, "spin should fail under instruction budget");
        require(loopResult.error.has_value(), "spin should return an error");
        require(loopResult.error->message.find("Instruction budget exceeded") != std::string::npos,
                "spin should fail because of the instruction budget");

        const auto recurseProgram = engine.compile(R"(
            word recur 0
                recur
            end
        )", "embed_smoke_recur.ez");

        EzRuntime recursiveRuntime = engine.createRuntime(recurseProgram, EzRuntimeLimits{
            .instructionBudget = 1000,
            .maxCallDepth = 8,
            .cancelRequested = {}
        });

        const auto recurResult = recursiveRuntime.pcallWord("recur");
        require(!recurResult.ok, "recur should fail under max call depth");
        require(recurResult.error.has_value(), "recur should return an error");
        require(recurResult.error->message.find("Maximum call depth exceeded") != std::string::npos,
                "recur should fail because of max call depth");

        const auto stackLimitProgram = engine.compile(R"(
            word blowStack 0
                1
                while 1 do
                    dup
                end
            end
        )", "embed_smoke_stack_limit.ez");

        EzRuntime stackLimitRuntime = engine.createRuntime(stackLimitProgram, EzRuntimeLimits{
            .instructionBudget = 10000,
            .maxCallDepth = 32,
            .cancelRequested = {},
            .maxStackDepth = 16,
            .maxTableEntries = 128,
            .maxStringBytes = 1024,
            .maxAllocationBudget = 10000
        });

        const auto stackLimitResult = stackLimitRuntime.pcallWord("blowStack");
        require(!stackLimitResult.ok, "blowStack should fail under max stack depth");
        require(stackLimitResult.error.has_value(), "stack limit failure should include an error");
        require(stackLimitResult.error->message.find("Stack depth limit exceeded") != std::string::npos,
                "blowStack should fail because of max stack depth");

        const auto tableLimitProgram = engine.compile(R"(
            word blowTable 0
                [ ]
                while 1 do
                    1 array-push
                end
            end
        )", "embed_smoke_table_limit.ez");

        EzRuntime tableLimitRuntime = engine.createRuntime(tableLimitProgram, EzRuntimeLimits{
            .instructionBudget = 10000,
            .maxCallDepth = 32,
            .cancelRequested = {},
            .maxStackDepth = 64,
            .maxTableEntries = 4,
            .maxStringBytes = 1024,
            .maxAllocationBudget = 10000
        });

        const auto tableLimitResult = tableLimitRuntime.pcallWord("blowTable");
        require(!tableLimitResult.ok, "blowTable should fail under max table entries");
        require(tableLimitResult.error.has_value(), "table limit failure should include an error");
        require(tableLimitResult.error->message.find("table entry limit exceeded") != std::string::npos,
                "blowTable should fail because of max table entries");

        const auto literalLimitProgram = engine.compile(R"(
            word blowLiteral 0
                [ 1 2 3 4 5 ]
            end
        )", "embed_smoke_literal_limit.ez");

        EzRuntime literalLimitRuntime = engine.createRuntime(literalLimitProgram, EzRuntimeLimits{
            .instructionBudget = 1000,
            .maxCallDepth = 32,
            .cancelRequested = {},
            .maxStackDepth = 64,
            .maxTableEntries = 4,
            .maxStringBytes = 1024,
            .maxAllocationBudget = 10000
        });

        const auto literalLimitResult = literalLimitRuntime.pcallWord("blowLiteral");
        require(!literalLimitResult.ok, "blowLiteral should fail under max table entries");
        require(literalLimitResult.error.has_value(), "literal limit failure should include an error");
        require(literalLimitResult.error->message.find("table entry limit exceeded") != std::string::npos,
                "blowLiteral should fail because of max table entries");

        EzRuntime budgetLimitRuntime = engine.createRuntime(tableLimitProgram, EzRuntimeLimits{
            .instructionBudget = 10000,
            .maxCallDepth = 32,
            .cancelRequested = {},
            .maxStackDepth = 64,
            .maxTableEntries = 1000,
            .maxStringBytes = 1024,
            .maxAllocationBudget = 5
        });

        const auto budgetLimitResult = budgetLimitRuntime.pcallWord("blowTable");
        require(!budgetLimitResult.ok, "blowTable should fail under the allocation budget");
        require(budgetLimitResult.error.has_value(), "allocation budget failure should include an error");
        require(budgetLimitResult.error->message.find("allocation budget exceeded") != std::string::npos,
                "blowTable should fail because of the allocation budget");

        const auto stringLimitProgram = engine.compile(R"(
            word blowString 0
                "x"
                while 1 do
                    dup +
                end
            end
        )", "embed_smoke_string_limit.ez");

        EzRuntime stringLimitRuntime = engine.createRuntime(stringLimitProgram, EzRuntimeLimits{
            .instructionBudget = 10000,
            .maxCallDepth = 32,
            .cancelRequested = {},
            .maxStackDepth = 64,
            .maxTableEntries = 128,
            .maxStringBytes = 8,
            .maxAllocationBudget = 10000
        });

        const auto stringLimitResult = stringLimitRuntime.pcallWord("blowString");
        require(!stringLimitResult.ok, "blowString should fail under max string bytes");
        require(stringLimitResult.error.has_value(), "string limit failure should include an error");
        require(stringLimitResult.error->message.find("string size limit exceeded") != std::string::npos,
                "blowString should fail because of max string bytes");

        const auto budgetResetProgram = engine.compile(R"(
            word makeTwo 0
                [ ]
                1 array-push
                2 array-push
            end
        )", "embed_smoke_budget_reset.ez");

        EzRuntime budgetResetRuntime = engine.createRuntime(budgetResetProgram, EzRuntimeLimits{
            .instructionBudget = 1000,
            .maxCallDepth = 32,
            .cancelRequested = {},
            .maxStackDepth = 64,
            .maxTableEntries = 16,
            .maxStringBytes = 1024,
            .maxAllocationBudget = 2
        });

        require(budgetResetRuntime.pcallWord("makeTwo").ok,
                "first allocation-budget call should fit within the budget");
        require(budgetResetRuntime.pcallWord("makeTwo").ok,
                "allocation budget should reset between calls");

        const auto startupFailProgram = engine.compile(R"(
            missing-at-startup
        )", "embed_smoke_startup_fail.ez");

        EzRuntime startupFailRuntime = engine.createRuntime(startupFailProgram);
        const auto startupFailResult = startupFailRuntime.pcallInitialize();
        require(!startupFailResult.ok, "startup failure should be reported through pcallInitialize");
        require(startupFailResult.error.has_value(), "pcallInitialize failure should include an error");
        require(startupFailResult.error->message.find("Unknown word") != std::string::npos,
                "startup failure should preserve the underlying runtime message");
        require(!startupFailRuntime.isInitialized(), "failed initialization should not mark runtime initialized");

        EzRuntime isolatedRuntimeA = engine.createRuntime(basicProgram);
        EzRuntime isolatedRuntimeB = engine.createRuntime(basicProgram);
        isolatedRuntimeA.setGlobal("score", 10);
        isolatedRuntimeB.setGlobal("score", 99);

        const auto isolatedScoreA = isolatedRuntimeA.callWord("readScore");
        const auto isolatedScoreB = isolatedRuntimeB.callWord("readScore");
        require(requireInt(isolatedScoreA.at(0), "isolated runtime A score") == 10,
                "runtime A should keep its own global environment");
        require(requireInt(isolatedScoreB.at(0), "isolated runtime B score") == 99,
                "runtime B should keep its own global environment");

        const auto sharedEnv = std::make_shared<EzEnvironment>();

        EzRuntime sharedRuntimeA = engine.createRuntime(basicProgram);
        EzRuntime sharedRuntimeB = engine.createRuntime(basicProgram);
        sharedRuntimeA.setGlobalEnvironment(sharedEnv);
        sharedRuntimeB.setGlobalEnvironment(sharedEnv);
        sharedRuntimeA.setGlobal("score", 123);

        const auto sharedScoreB = sharedRuntimeB.callWord("readScore");
        require(requireInt(sharedScoreB.at(0), "shared runtime B score") == 123,
                "shared runtimes should observe the same global environment");

        // A root that includes the same file twice, and a root that includes
        // it directly as well, still resolves to one module body.
        const std::unordered_map<std::string, std::string> repeatSources = {
            {"twice.ez", R"(#"leaf.ez"
#"leaf.ez"
)"},
            {"leaf.ez", R"(0 var leaf-count
1 @leaf-count + ! leaf-count
word leaf-value 0
    7
end
)"}
        };

        const EzImportResolver repeatResolver =
            [&repeatSources](const std::string&, const std::string& importPath) {
                const auto it = repeatSources.find(importPath);
                if (it == repeatSources.end()) {
                    throw std::runtime_error("test resolver has no module named " + importPath);
                }

                return EzLoadedModule{.moduleName = importPath, .source = it->second};
            };

        EzEngine repeatEngine(EzEngineConfig{
            .nativeRegistrars = {},
            .importResolver = repeatResolver
        });

        const std::unordered_map<std::string, std::string> moduleSources = {
            {"left.ez", R"(#"common.ez"
word left-value 0
    10
end
)"},
            {"right.ez", R"(#"common.ez"
word right-value 0
    20
end
)"},
            {"common.ez", R"(0 var common-runs
1 @common-runs + ! common-runs
word common-value 0
    100
end
)"},
            {"broken.ez", "missing-from-module\n"},
            {"cycle-a.ez", R"(#"cycle-b.ez")"},
            {"cycle-b.ez", R"(#"cycle-a.ez")"}
        };

        const EzImportResolver moduleResolver =
            [&moduleSources](const std::string&, const std::string& importPath) {
                const auto it = moduleSources.find(importPath);
                if (it == moduleSources.end()) {
                    throw std::runtime_error("test resolver has no module named " + importPath);
                }

                return EzLoadedModule{
                    .moduleName = importPath,
                    .source = it->second
                };
            };

        EzEngine moduleEngine(EzEngineConfig{
            .nativeRegistrars = {},
            .importResolver = moduleResolver
        });

        const EzCompiledProgram diamondProgram = moduleEngine.compile(R"(
0 var shared
0 var include-count
#"left.ez"
#"right.ez"
word readShared 0
    @common-runs
end
word readCommon 0
    common-value
end
)", "module-root.ez");

        require(diamondProgram.modules.size() == 4,
                "diamond include should compile four unique modules");
        require(diamondProgram.tokens.front().module == "module-root.ez",
                "root tokens should retain their module name");

        EzRuntime diamondRuntime = moduleEngine.createRuntime(diamondProgram);
        const EzCallResult diamondInit = diamondRuntime.pcallInitialize();
        require(diamondInit.ok, "diamond include program should initialize: " +
                (diamondInit.error ? diamondInit.error->message + " at " + diamondInit.error->location.module + ":" + std::to_string(diamondInit.error->location.line) : "no error"));
        if (diamondInit.error) {
            std::cerr << "diamond init: " << diamondInit.error->message << " @"
                      << diamondInit.error->location.module << ":" << diamondInit.error->location.line << "\n";
        }
        const auto diamondRead = diamondRuntime.pcallWord("readShared");
        if (diamondRead.error) {
            std::cerr << "diamond read: " << diamondRead.error->message << " @"
                      << diamondRead.error->location.module << ":" << diamondRead.error->location.line << "\n";
            std::cerr << "diamond links:";
            for (const auto& link : diamondProgram.moduleImports) {
                std::cerr << " " << link.fromModule << "->" << link.toModule;
            }
            std::cerr << "\n";
        }
        require(requireInt(diamondRuntime.callWord("readShared").at(0), "include-once shared value") == 1,
                "a diamond include should execute the shared module body once");
        require(requireInt(diamondRuntime.callWord("readCommon").at(0), "shared module word") == 100,
                "words from a shared include should remain available");

        const EzCompiledProgram brokenProgram = moduleEngine.compile(R"(#"broken.ez")", "diag-root.ez");
        EzRuntime brokenRuntime = moduleEngine.createRuntime(brokenProgram);
        const EzCallResult brokenInit = brokenRuntime.pcallInitialize();
        require(!brokenInit.ok, "a failure in an included module should surface at initialize");
        require(brokenInit.error.has_value(), "included module failure should include an error");
        require(brokenInit.error->location.module == "broken.ez",
                "runtime diagnostics should report the included module");
        require(brokenInit.error->location.line == 1,
                "runtime diagnostics should report the included module line");
        require(brokenInit.error->snippet.find("missing-from-module") != std::string::npos,
                "runtime diagnostics should use the included module source");

        bool missingResolverFailed = false;
        try {
            EzEngine noResolverEngine;
            (void)noResolverEngine.compile(R"(#"missing.ez")", "missing-root.ez");
        } catch (const EzException& e) {
            missingResolverFailed =
                e.error().phase == EzErrorPhase::Load &&
                e.error().message.find("No import resolver configured") != std::string::npos;
        }
        require(missingResolverFailed,
                "compiling an include without an import resolver should fail with a load error");

        bool recursiveIncludeFailed = false;
        try {
            (void)moduleEngine.compile(R"(#"cycle-a.ez")", "cycle-root.ez");
        } catch (const EzException& e) {
            recursiveIncludeFailed =
                e.error().phase == EzErrorPhase::Load &&
                e.error().message.find("recursive include") != std::string::npos;
        }
        require(recursiveIncludeFailed,
                "recursive includes should fail with a load error");

        {
            // `var` stores its initial value, so `0 var x` and `0 ! x` agree.
            const EzCompiledProgram varProgram = engine.compile(R"(
0 var counter
7 var other
word readCounter 0
    @counter
end
word readOther 0
    @other
end
)", "embed_smoke_var_init.ez");

            EzRuntime varRuntime = engine.createRuntime(varProgram);
            require(varRuntime.pcallInitialize().ok, "var initial-value program should initialize");
            require(requireInt(varRuntime.getGlobal("counter"), "var initial value") == 0,
                    "`0 var counter` should bind 0 before any store");
            require(requireInt(varRuntime.getGlobal("other"), "var initial value 2") == 7,
                    "`7 var other` should bind 7 before any store");
            require(requireInt(varRuntime.callWord("readCounter").at(0), "var read") == 0,
                    "a word should read the declared initial value");
            require(requireInt(varRuntime.callWord("readOther").at(0), "var read 2") == 7,
                    "a word should read the declared initial value 2");

            varRuntime.rawInterpreter().setGlobal("counter", StackValue{3});
            require(requireInt(varRuntime.callWord("readCounter").at(0), "var read after set") == 3,
                    "a var declared with an initial value should stay assignable");
        }

        // --- include-once / module-aware loading regressions -----------------

        {
            // The shared module body is the only writer of include-count, so a
            // second execution would make it 2 instead of 1.
            const EzCompiledProgram includeOnceProgram = moduleEngine.compile(R"(
#"left.ez"
#"right.ez"
word readIncludeCount 0
    @common-runs
end
word readSharedFromModules 0
    @common-runs
end
)", "include-once-root.ez");

            EzRuntime includeOnceRuntime = moduleEngine.createRuntime(includeOnceProgram);
            const EzCallResult includeOnceInit = includeOnceRuntime.pcallInitialize();
            if (!includeOnceInit.ok && includeOnceInit.error.has_value()) {
                std::cerr << "include-once init failed: " << includeOnceInit.error->message
                          << " @" << includeOnceInit.error->location.module
                          << ":" << includeOnceInit.error->location.line << "\n"
                          << includeOnceInit.error->snippet << "\n";
            }
            require(includeOnceInit.ok,
                    "include-once program should initialize");
            require(requireInt(includeOnceRuntime.callWord("readIncludeCount").at(0), "include-once count") == 1,
                    "duplicate top-level side effects should run once per module");
            require(requireInt(includeOnceRuntime.callWord("readSharedFromModules").at(0), "include-once shared") == 1,
                    "a shared include should run its top-level side effects once");
            require(requireInt(includeOnceRuntime.callWord("readSharedFromModules").at(0), "include-once host count") == 1,
                    "a shared include should only bump common-runs once");
        }

        {
            const EzCompiledProgram repeatProgram = repeatEngine.compile(R"(
#"twice.ez"
#"leaf.ez"
word readLeafCount 0
    @leaf-count
end
)", "repeat-root.ez");

            require(repeatProgram.modules.size() == 3,
                    "repeated includes should compile three unique modules");

            EzRuntime repeatRuntime = repeatEngine.createRuntime(repeatProgram);
            require(repeatRuntime.pcallInitialize().ok, "repeated include program should initialize");
            require(requireInt(repeatRuntime.callWord("readLeafCount").at(0), "repeated include count") == 1,
                    "a leaf included twice directly and once nested should run once");
        }

        {
            const std::unordered_map<std::string, std::string> tokenSources = {
                {"token-child.ez", "word child-word 0\n    1\nend\n"}
            };

            const EzImportResolver tokenResolver =
                [&tokenSources](const std::string&, const std::string& importPath) {
                    const auto it = tokenSources.find(importPath);
                    if (it == tokenSources.end()) {
                        throw std::runtime_error("test resolver has no module named " + importPath);
                    }

                    return EzLoadedModule{.moduleName = importPath, .source = it->second};
                };

            EzEngine tokenEngine(EzEngineConfig{
                .nativeRegistrars = {},
                .importResolver = tokenResolver
            });

            const EzCompiledProgram tokenProgram = tokenEngine.compile(R"(#"token-child.ez"
word root-word 0
    2
end
)", "token-root.ez");

            std::unordered_map<std::string, size_t> tokenCounts;
            for (const auto& token : tokenProgram.tokens) {
                tokenCounts[token.module] += 1;
            }

            require(tokenCounts.contains("token-root.ez") && tokenCounts.contains("token-child.ez"),
                    "tokens from every module should keep their module name");
            require(tokenCounts["token-child.ez"] == 5,
                    "included module tokens should be tagged with the included module");
        }

        {
            const EzCompiledProgram brokenIncludeProgram = moduleEngine.compile(R"(
#"broken.ez"
)", "broken-root.ez");

            require(brokenIncludeProgram.tokens.size() == 1,
                    "an include directive should not leave stray tokens behind");
            require(brokenIncludeProgram.tokens.front().module == "broken.ez",
                    "included tokens should carry the included module name");
        }

        {
            const std::unordered_map<std::string, std::string> blockSources = {
                {"bad-block.ez", "word broken 0\n    1\n"}
            };

            const EzImportResolver blockResolver =
                [&blockSources](const std::string&, const std::string& importPath) {
                    const auto it = blockSources.find(importPath);
                    if (it == blockSources.end()) {
                        throw std::runtime_error("test resolver has no module named " + importPath);
                    }

                    return EzLoadedModule{.moduleName = importPath, .source = it->second};
                };

            EzEngine blockEngine(EzEngineConfig{
                .nativeRegistrars = {},
                .importResolver = blockResolver
            });

            bool blockErrorFailed = false;
            try {
                (void)blockEngine.compile(R"(#"bad-block.ez")", "block-root.ez");
            } catch (const EzException& e) {

                blockErrorFailed =
                    e.error().phase == EzErrorPhase::Parse &&
                    e.error().location.module == "bad-block.ez" &&
                    e.error().location.line == 1 &&
                    e.error().message.find("Unclosed word") != std::string::npos;
            }
            require(blockErrorFailed,
                    "a block error in an included module should report that module");
        }

        {
            // A missing resolver must not resolve anything, even transitively.
            const std::unordered_map<std::string, std::string> nestedSources = {
                {"outer.ez", R"(#"inner.ez")"},
                {"inner.ez", R"(#"absent.ez")"}
            };

            const EzImportResolver nestedResolver =
                [&nestedSources](const std::string&, const std::string& importPath) {
                    const auto it = nestedSources.find(importPath);
                    if (it == nestedSources.end()) {
                        throw std::runtime_error("test resolver has no module named " + importPath);
                    }

                    return EzLoadedModule{.moduleName = importPath, .source = it->second};
                };

            EzEngine nestedEngine(EzEngineConfig{
                .nativeRegistrars = {},
                .importResolver = nestedResolver
            });

            bool nestedResolverFailed = false;
            try {
                (void)nestedEngine.compile(R"(#"outer.ez")", "nested-root.ez");
            } catch (const EzException& e) {
                nestedResolverFailed = e.error().phase == EzErrorPhase::Load;
            }
            require(nestedResolverFailed, "an unresolvable transitive include should fail to load");
            (void)nestedSources;
        }

        {
            // Self-include is the smallest recursive include.
            const std::unordered_map<std::string, std::string> selfSources = {
                {"self.ez", R"(#"self.ez")"}
            };

            const EzImportResolver selfResolver =
                [&selfSources](const std::string&, const std::string& importPath) {
                    const auto it = selfSources.find(importPath);
                    if (it == selfSources.end()) {
                        throw std::runtime_error("test resolver has no module named " + importPath);
                    }

                    return EzLoadedModule{.moduleName = importPath, .source = it->second};
                };

            EzEngine selfEngine(EzEngineConfig{
                .nativeRegistrars = {},
                .importResolver = selfResolver
            });

            bool selfIncludeFailed = false;
            try {
                (void)selfEngine.compile(R"(#"self.ez")", "self-root.ez");
            } catch (const EzException& e) {
                selfIncludeFailed =
                    e.error().phase == EzErrorPhase::Load &&
                    e.error().message.find("recursive include") != std::string::npos;
            }
            require(selfIncludeFailed, "a module that includes itself should fail to load");
        }

        {
            const std::unordered_map<std::string, std::string> scopedSources = {
                {"left-scope.ez", R"(export { value, score }
11 var score
word value 0
    @score
end
)"},
                {"right-scope.ez", R"(export { value, score }
22 var score
word value 0
    @score
end
word hidden-word 0
    999
end
33 var hidden-global
)"}
            };
            const EzImportResolver scopedResolver = [&scopedSources](const std::string&, const std::string& path) {
                return EzLoadedModule{.moduleName = path, .source = scopedSources.at(path)};
            };
            EzEngine scopedEngine(EzEngineConfig{.nativeRegistrars = {}, .importResolver = scopedResolver});
            const auto scopedProgram = scopedEngine.compile(R"(import { value } from "left-scope.ez"
import { score } from "right-scope.ez"
word left-result 0
    value
end
word left-read 0
    value
end
word private-read 0
    hidden-word
end
word private-global-read 0
    @hidden-global
end
)", "scope-root.ez");
            EzRuntime scopedRuntime = scopedEngine.createRuntime(scopedProgram);
            require(scopedRuntime.pcallInitialize().ok, "same-named module words should initialize");
            require(requireInt(scopedRuntime.callWord("left-result").at(0), "same-named root word") == 11,
                    "a module's own word must win over an imported same-named word");
            require(requireInt(scopedRuntime.callWord("left-read").at(0), "same-named imported word") == 11,
                    "imports must preserve module identity instead of overwriting a word");
            require(requireInt(scopedRuntime.callWordInModule("left-scope.ez", "value").at(0), "explicit left word") == 11 &&
                    requireInt(scopedRuntime.callWordInModule("right-scope.ez", "value").at(0), "explicit right word") == 22,
                    "host calls must be able to select same-named words by module");
            const auto privateRead = scopedRuntime.pcallWord("private-read");
            require(!privateRead.ok && privateRead.error->message.find("Unknown word 'hidden-word'") != std::string::npos,
                    "an unexported word must not be visible through an import");
            const auto privateGlobalRead = scopedRuntime.pcallWord("private-global-read");
            require(!privateGlobalRead.ok && privateGlobalRead.error->message.find("Undefined variable 'hidden-global'") != std::string::npos,
                    "an unexported global must not be visible through an import");
            const auto leftEnv = scopedRuntime.rawInterpreter().moduleEnvironment("left-scope.ez");
            const auto rightEnv = scopedRuntime.rawInterpreter().moduleEnvironment("right-scope.ez");
            require(leftEnv && rightEnv && leftEnv != rightEnv && leftEnv->parent == rightEnv->parent,
                    "each module must have a separate environment chained to the shared host parent");
            require(requireInt(*leftEnv->table->entries.at(EzTableKey{"score"}), "left module score") == 11 &&
                    requireInt(*rightEnv->table->entries.at(EzTableKey{"score"}), "right module score") == 22,
                    "same-named globals must remain module-local");

            const auto selectiveProgram = scopedEngine.compile(R"(import { score } from "left-scope.ez"
word imported-score 0
    @score
end
word not-imported 0
    value
end
)", "selective-root.ez");
            EzRuntime selectiveRuntime = scopedEngine.createRuntime(selectiveProgram);
            require(selectiveRuntime.pcallInitialize().ok, "selective imports should initialize");
            require(requireInt(selectiveRuntime.callWord("imported-score").at(0), "selected global") == 11,
                    "an explicitly imported exported global should be visible");
            require(!selectiveRuntime.pcallWord("not-imported").ok,
                    "a name omitted from an explicit import must not be visible");
        }

        std::cout << "embed smoke ok\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "embed smoke failed: " << e.what() << '\n';
        return 1;
    }
}
