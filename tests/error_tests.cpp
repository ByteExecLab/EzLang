// Tests for the structured error contract at the engine boundary.
//
// Every failure the engine can produce must arrive as an EzError with a
// phase, a message and a location — never as an anonymous std::runtime_error,
// never as a printed message, and never as a process exit. These cases pin
// that for each phase and for each entry point (throwing and protected).

#include <iostream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#include "EzEngine.h"
#include "EzError.h"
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

    const char* phaseName(const EzErrorPhase phase) {
        switch (phase) {
            case EzErrorPhase::Load:     return "Load";
            case EzErrorPhase::Tokenize: return "Tokenize";
            case EzErrorPhase::Parse:    return "Parse";
            case EzErrorPhase::Runtime:  return "Runtime";
        }
        return "<unknown>";
    }

    /**
     * Compiles source and returns the error it threw.
     *
     * Fails the test if compilation succeeded, or if the failure arrived as
     * anything other than an EzException.
     */
    EzError requireCompileError(const std::string& source, const std::string& moduleName) {
        try {
            EzEngine{}.compile(source, moduleName);
        } catch (const EzException& e) {
            return e.error();
        } catch (const std::exception& e) {
            throw std::runtime_error("compile threw a bare std::exception instead of EzException: " +
                                     std::string(e.what()));
        }

        throw std::runtime_error("compile should have failed for module '" + moduleName + "'");
    }

    void requireLocation(const EzError& error, const std::string& module, const size_t line,
                         const std::string& context) {
        require(error.module == module,
                context + ": expected module '" + module + "', got '" + error.module + "'");
        require(error.line == line,
                context + ": expected line " + std::to_string(line) + ", got " +
                std::to_string(error.line));
    }

    // ---------------------------------------------------------------------
    // Compile-time phases.
    // ---------------------------------------------------------------------

    void loadErrorsAreStructured() {
        // A root module whose resolver has nothing to offer: the engine must
        // report a Load error, not throw a bare runtime_error.
        EzEngine engine(EzEngineConfig{
            .importResolver = [](const std::string&, const std::string& path) -> EzLoadedModule {
                throw std::runtime_error("no such module: " + path);
            }
        });

        bool threw = false;
        try {
            engine.compile("# \"missing.ez\"\n1 print\n", "root.ez");
        } catch (const EzException& e) {
            threw = true;
            require(e.error().phase == EzErrorPhase::Load,
                    std::string("expected a Load error, got ") + phaseName(e.error().phase));
            require(e.error().module == "root.ez",
                    "a load error should name the root module, got '" + e.error().module + "'");
        }

        require(threw, "a failing resolver should throw EzException");
    }

    void theHostSuppliesEveryModuleTheProgramNeeds() {
        // The engine never opens anything: the root module's text comes from
        // the host, and the resolver answers the import. Nothing on disk is
        // consulted, so a program whose imports exist only in memory runs.
        const std::unordered_map<std::string, std::string> modules = {
            {"lib.ez", R"(
word greeting 0
    "hello"
end
)"}
        };

        std::string requestedFrom;
        std::string requestedPath;

        EzEngine engine(EzEngineConfig{
            .importResolver = [&](const std::string& fromModule, const std::string& importPath) {
                requestedFrom = fromModule;
                requestedPath = importPath;

                const auto it = modules.find(importPath);
                if (it == modules.end()) {
                    throw std::runtime_error("no such module: " + importPath);
                }
                return EzLoadedModule{.moduleName = importPath, .source = it->second};
            }
        });

        EzRuntime runtime = engine.createRuntime(engine.compile(R"(#"lib.ez"
greeting print
)", "script.ez"));

        const auto result = runtime.pcallRun();
        require(result.ok, "a program whose imports the host serves should run");
        require(requestedFrom == "script.ez",
                "the resolver should be told which module is importing, got '" + requestedFrom + "'");
        require(requestedPath == "lib.ez",
                "the resolver should be given the path as written, got '" + requestedPath + "'");
    }

    void theHostCanRefuseAModule() {
        // Refusing is how a sandbox keeps a script away from modules it should
        // not reach, and the refusal arrives as a Load error at the directive.
        EzEngine engine(EzEngineConfig{
            .importResolver = [](const std::string&, const std::string& importPath) -> EzLoadedModule {
                throw std::runtime_error("module '" + importPath + "' is not available here");
            }
        });

        const EzError error = [&] {
            try {
                engine.compile("#\"secret.ez\"\n1 print\n", "sandboxed.ez");
            } catch (const EzException& e) {
                return e.error();
            }
            throw std::runtime_error("a refused import should fail compilation");
        }();

        require(error.phase == EzErrorPhase::Load,
                std::string("a refused import should be a Load error, got ") + phaseName(error.phase));
        require(error.module == "sandboxed.ez",
                "the error should name the module that asked, got '" + error.module + "'");
        require(error.line == 1, "the error should point at the directive line");
        require(error.message.find("not available here") != std::string::npos,
                "the host's own reason should reach the error, got '" + error.message + "'");
    }

    void aProgramWithoutImportsNeedsNoResolver() {
        // An engine with no resolver is the default, and a program that imports
        // nothing must still compile: the host is not obliged to provide one.
        const EzCompiledProgram program = EzEngine{}.compile("1 print\n", "no_imports.ez");

        require(program.moduleName == "no_imports.ez", "the program should keep its module name");
        require(!program.tokens.empty(), "the program should have been tokenized");
        require(program.modules.size() == 1, "there should be only the root module");
    }

    void theRootModuleNameIsWhatTheResolverSees() {
        // A host that keys its store by bundle name, not by path, works the
        // same way: the name it compiles under is the one imports arrive with.
        std::string seenFrom;
        EzEngine engine(EzEngineConfig{
            .importResolver = [&seenFrom](const std::string& fromModule, const std::string&) {
                seenFrom = fromModule;
                return EzLoadedModule{.moduleName = "bundle:lib", .source = "1 print\n"};
            }
        });

        (void)engine.compile(R"(#"lib")", "bundle:app");
        require(seenFrom == "bundle:app",
                "the resolver should see the host's own module name, got '" + seenFrom + "'");
    }

    void tokenizeErrorsCarryLineAndColumn() {
        const EzError error = requireCompileError("\"unterminated\n", "lex.ez");

        require(error.phase == EzErrorPhase::Tokenize,
                std::string("expected Tokenize, got ") + phaseName(error.phase));
        requireLocation(error, "lex.ez", 1, "unterminated string");
        require(error.column != 0, "a tokenize error should carry a column");
        require(!error.snippet.empty(), "a tokenize error should carry a source snippet");
    }

    void unclosedBlocksAreParseErrorsWithLocation() {
        const EzError error = requireCompileError("if 1\nprint\n", "blocks.ez");

        require(error.phase == EzErrorPhase::Parse,
                std::string("expected Parse, got ") + phaseName(error.phase));
        requireLocation(error, "blocks.ez", 1, "unclosed if");
        require(error.column == 3, "the unclosed block should point at its keyword");
        require(error.message.find("Unclosed if") != std::string::npos,
                "the message should say which block is unclosed, got '" + error.message + "'");
    }

    void strayBlockKeywordsAreParseErrorsWithLocation() {
        const EzError error = requireCompileError("1 print\nendif\n", "stray.ez");

        require(error.phase == EzErrorPhase::Parse,
                std::string("expected Parse, got ") + phaseName(error.phase));
        requireLocation(error, "stray.ez", 2, "stray endif");
        require(error.column == 6, "the stray endif should point at the keyword");
    }

    void tryCatchStructureIsValidatedAtCompileTime() {
        const EzError missingCatch = requireCompileError("try 1 end\n", "try_missing_catch.ez");
        require(missingCatch.phase == EzErrorPhase::Parse,
                "a try without catch should be a parse error");
        require(missingCatch.message.find("requires a 'catch'") != std::string::npos,
                "missing catch should be named in the error");

        const EzError missingName = requireCompileError("try 1 catch end\n", "try_missing_name.ez");
        require(missingName.phase == EzErrorPhase::Parse,
                "a catch without a binding should be a parse error");
        require(missingName.message.find("name after 'catch'") != std::string::npos,
                "the missing catch binding should be named in the error");

        const EzError strayCatch = requireCompileError("catch problem\n", "try_stray_catch.ez");
        require(strayCatch.phase == EzErrorPhase::Parse,
                "a catch without a try should be a parse error");
    }

    void blockErrorsNameTheModuleThatContainsThem() {
        EzEngine engine(EzEngineConfig{
            .importResolver = [](const std::string&, const std::string& path) -> EzLoadedModule {
                return EzLoadedModule{.moduleName = path, .source = "if 1\nprint\n"};
            }
        });

        try {
            engine.compile("# \"broken.ez\"\n1 print\n", "main.ez");
        } catch (const EzException& e) {
            require(e.error().phase == EzErrorPhase::Parse,
                    std::string("expected Parse, got ") + phaseName(e.error().phase));
            requireLocation(e.error(), "broken.ez", 1, "block error inside an import");
            return;
        }

        throw std::runtime_error("the broken import should have failed to compile");
    }

    // ---------------------------------------------------------------------
    // Runtime phase: protected calls return the error as data.
    // ---------------------------------------------------------------------

    void runtimeErrorsAreStructuredData() {
        EzEngine engine;
        const auto program = engine.compile("dup", "runtime.ez");
        EzRuntime runtime = engine.createRuntime(program);

        const auto result = runtime.pcallInitialize();
        require(!result.ok, "a stack underflow should fail initialization");
        require(result.error.has_value(), "a failed call should carry an EzError");

        const EzError& error = *result.error;
        require(error.phase == EzErrorPhase::Runtime,
                std::string("expected Runtime, got ") + phaseName(error.phase));
        require(error.module == "runtime.ez",
                "a runtime error should name the module, got '" + error.module + "'");
        require(error.message.find("Stack::dup") != std::string::npos,
                "the message should name the failing operation, got '" + error.message + "'");
    }

    void unknownWordsAreStructuredRuntimeErrors() {
        EzEngine engine;
        EzRuntime runtime = engine.createRuntime(engine.compile("1 print", "words.ez"));
        require(runtime.pcallInitialize().ok, "the program should initialize");

        const auto result = runtime.pcallWord("no-such-word");
        require(!result.ok, "calling an unknown word should fail");
        require(result.error->phase == EzErrorPhase::Runtime,
                std::string("expected Runtime, got ") + phaseName(result.error->phase));
        require(result.error->message.find("no-such-word") != std::string::npos,
                "the message should name the word, got '" + result.error->message + "'");
    }

    void hostFunctionFailuresBecomeStructuredErrors() {
        EzEngine engine;
        EzRuntime runtime = engine.createRuntime(engine.compile("1 print", "host.ez"));
        runtime.registerHostFunction("host-explode", 0, [](const std::vector<StackValue>&) -> std::vector<StackValue> {
            throw std::runtime_error("host said no");
        });

        require(runtime.pcallInitialize().ok, "the program should initialize");

        const auto result = runtime.pcallWord("host-explode");
        require(!result.ok, "a throwing host function should fail the call");
        require(result.error->phase == EzErrorPhase::Runtime,
                std::string("expected Runtime, got ") + phaseName(result.error->phase));
        require(result.error->message.find("host said no") != std::string::npos,
                "the host's message should survive, got '" + result.error->message + "'");
    }

    void limitFailuresAreStructuredRuntimeErrors() {
        EzEngine engine;
        EzRuntime runtime = engine.createRuntime(engine.compile("while 1 do\nend", "loop.ez"),
                                                 EzRuntimeLimits{.instructionBudget = 50});

        const auto result = runtime.pcallInitialize();
        require(!result.ok, "an instruction budget should stop the loop");
        require(result.error->phase == EzErrorPhase::Runtime,
                std::string("expected Runtime, got ") + phaseName(result.error->phase));
    }

    // ---------------------------------------------------------------------
    // pcallRun: the whole program, error as data.
    // ---------------------------------------------------------------------

    void pcallRunReportsTopLevelFailuresAsData() {
        EzEngine engine;
        EzRuntime runtime = engine.createRuntime(engine.compile(R"(
1 print
dup
)", "run_fail.ez"));

        const auto result = runtime.pcallRun();
        require(!result.ok, "a top-level stack underflow should fail the run");
        require(result.error.has_value(), "a failed run should carry an EzError");
        require(result.error->phase == EzErrorPhase::Runtime,
                std::string("expected Runtime, got ") + phaseName(result.error->phase));
        require(result.error->module == "run_fail.ez",
                "the error should name the module, got '" + result.error->module + "'");
        // The raw string starts with a newline, so `dup` is the third line of
        // source: line 3, not 4.
        require(result.error->line == 3,
                "the error should be on line 3, got " + std::to_string(result.error->line));
        require(runtime.isInitialized() == false,
                "a failed run should leave the runtime uninitialized");
    }

    void pcallRunSucceedsOnACleanProgram() {
        EzEngine engine;

        std::string written;
        EzHostIo sink;
        sink.write = [&written](const std::string& text) {
            written += text;
            return true;
        };

        EzRuntime runtime = engine.createRuntime(engine.compile("1 2 + print", "run_ok.ez"));
        const auto result = runtime.pcallRun(std::move(sink));

        require(result.ok, "a clean program should run");
        require(!result.error.has_value(), "a clean run should carry no error");
        require(written == "3\n", "the host sink should receive the output, got '" + written + "'");
        require(runtime.isInitialized(), "a successful run should leave the runtime initialized");
    }

    void pcallRunNeverThrowsOnAPlainException() {
        EzEngine engine;
        EzRuntime runtime = engine.createRuntime(engine.compile("1 print\nexplode-plain", "run_plain.ez"));

        // A native word that throws something the engine never wraps: the
        // protected run must still return it as data, naming the runtime call.
        runtime.registerNativeWord("explode-plain", 0, [](Interpreter&) -> ControlSignal {
            throw 42; // not a std::exception at all
        });

        const auto result = runtime.pcallRun();
        require(!result.ok, "the throwing native word should fail the run");
        require(result.error.has_value(), "the failure should be returned as an EzError");
    }

    void pcallRunAndPcallInitializeAgree() {
        EzEngine engine;
        const auto program = engine.compile("dup", "run_agree.ez");

        const auto viaInitialize = engine.createRuntime(program).pcallInitialize();
        const auto viaRun = engine.createRuntime(program).pcallRun();

        require(!viaInitialize.ok && !viaRun.ok, "both entry points should fail");
        require(viaInitialize.error->message == viaRun.error->message,
                "both entry points should report the same message");
        require(viaInitialize.error->line == viaRun.error->line,
                "both entry points should report the same line");
        require(viaInitialize.error->trace.size() == viaRun.error->trace.size(),
                "both entry points should report the same trace");
    }

    // ---------------------------------------------------------------------
    // The word call trace.
    // ---------------------------------------------------------------------

    /**
     * Runs `source` through the protected entry point and returns the error.
     */
    EzError requireRuntimeError(const std::string& source, const std::string& moduleName) {
        EzEngine engine;
        EzRuntime runtime = engine.createRuntime(engine.compile(source, moduleName));
        const auto result = runtime.pcallInitialize();

        require(!result.ok, "the program should have failed: " + moduleName);
        require(result.error.has_value(), "a failed call should carry an EzError");
        return *result.error;
    }

    /**
     * Runs a program that fails inside a word, so the error carries a trace.
     *
     * A failure at the top level has no call to record: the trace describes
     * the words that were running, and none were. A word called from the top
     * level is the smallest program with a real one.
     */
    EzError requireRuntimeErrorInsideAWord(const std::string& moduleName) {
        return requireRuntimeError(R"(
word explode 0
    dup
end
explode
)", moduleName);
    }

    void runtimeErrorsCarryTheWordCallTrace() {
        const EzError error = requireRuntimeError(R"(
word inner 0
    dup
end
word middle 0
    inner
end
word outer 0
    middle
end
outer
)", "trace.ez");

        require(error.trace.size() == 3,
                "three nested words should leave three trace entries, got " + std::to_string(error.trace.size()));

        // Innermost first: the failing word, then its callers.
        require(error.trace.at(0).word == "inner", "the innermost frame should be 'inner', got '" + error.trace.at(0).word + "'");
        require(error.trace.at(1).word == "middle", "the second frame should be 'middle', got '" + error.trace.at(1).word + "'");
        require(error.trace.at(2).word == "outer", "the outermost frame should be 'outer', got '" + error.trace.at(2).word + "'");

        // A call site points at the caller's line, not the callee's body.
        require(error.trace.at(0).line == 6,
                "the call to 'inner' should be recorded at line 6, got " + std::to_string(error.trace.at(0).line));
        require(error.trace.at(1).line == 9,
                "the call to 'middle' should be recorded at line 9, got " + std::to_string(error.trace.at(1).line));
        require(error.trace.at(2).line == 11,
                "the call to 'outer' should be recorded at line 11, got " + std::to_string(error.trace.at(2).line));
        require(error.trace.at(2).module == "trace.ez", "trace entries should name their module");
    }

    void nativeWordFailuresCarryTheTraceToo() {
        const EzError error = requireRuntimeError(R"(
word helper 0
    array-get
end
word go 0
    helper
end
go
)", "native_trace.ez");

        require(error.trace.size() == 2,
                "two nested words should leave two trace entries, got " + std::to_string(error.trace.size()));
        require(error.trace.at(0).word == "helper",
                "a failing native word inside a user word should show that word, got '" + error.trace.at(0).word + "'");
        require(error.trace.at(1).word == "go", "the caller should follow, got '" + error.trace.at(1).word + "'");
    }

    void aSuccessfulCallLeavesNoTrace() {
        EzEngine engine;
        EzRuntime runtime = engine.createRuntime(engine.compile(R"(
word ok 0
    1
end
ok
)", "clean.ez"));

        require(runtime.pcallInitialize().ok, "the program should succeed");

        // A later failure must not inherit the successful call's frames.
        const auto failed = runtime.pcallWord("no-such-word");
        require(!failed.ok, "calling an unknown word should fail");
        require(failed.error->trace.size() == 1,
                "only the host-initiated call should be on the trace, got " +
                std::to_string(failed.error->trace.size()));
        require(failed.error->trace.at(0).word == "no-such-word",
                "the trace should name the host-initiated word, got '" + failed.error->trace.at(0).word + "'");
    }

    void compileErrorsHaveNoTrace() {
        const EzError error = requireCompileError("if 1\nprint\n", "no_trace.ez");

        require(error.phase == EzErrorPhase::Parse, "expected a Parse error");
        require(error.trace.empty(), "a compile error should not carry a word call trace");
    }

    // ---------------------------------------------------------------------
    // One flat error type: phase, message, module, line, column, snippet,
    // trace. A host reads these directly, never through a nested location.
    // ---------------------------------------------------------------------

    void everyPhaseFillsTheSameFlatFields() {
        const EzError loadError = requireCompileError("# \"missing.ez\"\n", "flat_load.ez");
        require(loadError.phase == EzErrorPhase::Load, "expected a Load error");
        require(!loadError.module.empty(), "a load error should name its module");

        const EzError tokenizeError = requireCompileError("\"unterminated\n", "flat_tokenize.ez");
        require(tokenizeError.phase == EzErrorPhase::Tokenize, "expected a Tokenize error");
        require(tokenizeError.module == "flat_tokenize.ez", "a tokenize error should name its module");
        require(tokenizeError.line != 0, "a tokenize error should have a line");
        require(!tokenizeError.snippet.empty(), "a tokenize error should carry a snippet");

        const EzError parseError = requireCompileError("if 1\nprint\n", "flat_parse.ez");
        require(parseError.phase == EzErrorPhase::Parse, "expected a Parse error");
        require(parseError.module == "flat_parse.ez", "a parse error should name its module");
        require(parseError.line != 0, "a parse error should have a line");

        const EzError runtimeError = requireRuntimeErrorInsideAWord("flat_runtime.ez");
        require(runtimeError.phase == EzErrorPhase::Runtime, "expected a Runtime error");
        require(runtimeError.module == "flat_runtime.ez", "a runtime error should name its module");
        require(runtimeError.line != 0, "a runtime error should have a line");
        require(!runtimeError.snippet.empty(), "a runtime error should carry a snippet");
        require(!runtimeError.trace.empty(), "a runtime error should carry a trace");
    }

    void positionRendersModuleLineColumn() {
        const EzError error = requireRuntimeError("dup", "position.ez");

        require(error.hasPosition(), "a runtime error should know where it happened");
        require(error.position().rfind("position.ez:", 0) == 0,
                "position() should start with the module, got '" + error.position() + "'");
        require(error.position().find(":" + std::to_string(error.line)) != std::string::npos,
                "position() should include the line, got '" + error.position() + "'");
    }

    void aPositionlessErrorStillNamesItsModule() {
        // A rejected host call has no source position, but it must still say
        // which module it was rejected in.
        EzEngine engine;
        EzRuntime runtime = engine.createRuntime(engine.compile("1 print\n", "no_position.ez"));

        const auto result = runtime.pcallWord("no-such-word");
        require(!result.ok, "an unknown word should fail the call");
        require(result.error->module == "no_position.ez",
                "a positionless error should still name its module, got '" + result.error->module + "'");
        require(!result.error->hasPosition(), "a rejected host call has no source position");
        require(result.error->position() == "no_position.ez",
                "position() should be the bare module, got '" + result.error->position() + "'");
    }

    void aRuntimeErrorInAnIncludedModuleNamesThatModule() {
        // The module a failure is reported in, and the source its snippet is
        // cut from, are the included module's, not the root's.
        const std::unordered_map<std::string, std::string> sources = {
            {"inner.ez", "missing-from-module\n"}
        };

        EzEngineConfig config;
        config.importResolver = [&sources](const std::string&, const std::string& path) {
            const auto it = sources.find(path);
            if (it == sources.end()) {
                throw std::runtime_error("no such module: " + path);
            }
            return EzLoadedModule{.moduleName = path, .source = it->second};
        };

        EzEngine engine(config);
        EzRuntime runtime = engine.createRuntime(engine.compile(R"(#"inner.ez")", "outer.ez"));
        const auto result = runtime.pcallInitialize();

        require(!result.ok, "the included module should fail the program");
        require(result.error->module == "inner.ez",
                "the error should name the included module, got '" + result.error->module + "'");
        require(result.error->line == 1, "the error should be on the included module's line 1");
        require(result.error->snippet.find("missing-from-module") != std::string::npos,
                "the snippet should come from the included module, got '" + result.error->snippet + "'");
    }

    void aRuntimeErrorInACrlfModuleKeepsItsLine() {
        // A module whose line endings are CRLF must report the line the token
        // is on, and cut the snippet from that same line.
        const std::unordered_map<std::string, std::string> sources = {
            {"crlf.ez", "1 print\r\n2 print\r\nmissing-from-module\r\n"}
        };

        EzEngineConfig config;
        config.importResolver = [&sources](const std::string&, const std::string& path) {
            const auto it = sources.find(path);
            if (it == sources.end()) {
                throw std::runtime_error("no such module: " + path);
            }
            return EzLoadedModule{.moduleName = path, .source = it->second};
        };

        EzEngine engine(config);
        EzRuntime runtime = engine.createRuntime(engine.compile(R"(#"crlf.ez")", "crlf-root.ez"));
        const auto result = runtime.pcallInitialize();

        require(!result.ok, "the CRLF module should fail the program");
        require(result.error->module == "crlf.ez", "the error should name the CRLF module");
        require(result.error->line == 3,
                "the error should be on the module's line 3, got " + std::to_string(result.error->line));
        require(result.error->snippet.find("missing-from-module") != std::string::npos,
                "the snippet should be the failing line, got '" + result.error->snippet + "'");
    }

    void theInnermostTraceFrameAgreesWithTheErrorPosition() {
        // One failure, one position: a host showing `error.line` and the top of
        // `error.trace` must not see two different lines.
        const EzError error = requireRuntimeErrorInsideAWord("agree.ez");

        require(!error.trace.empty(), "a runtime error should carry a trace");
        require(error.trace.front().line == error.line,
                "the innermost trace frame should be on the reported line, " +
                std::to_string(error.trace.front().line) + " vs " + std::to_string(error.line));
        require(error.trace.front().module == error.module,
                "the innermost trace frame should be in the reported module");
    }

    // ---------------------------------------------------------------------
    // The throwing entry points use the same structured type.
    // ---------------------------------------------------------------------

    void throwingEntryPointsThrowEzException() {
        EzEngine engine;
        EzRuntime runtime = engine.createRuntime(engine.compile("dup", "throwing.ez"));

        try {
            runtime.initialize();
        } catch (const EzException& e) {
            require(e.error().phase == EzErrorPhase::Runtime,
                    std::string("expected Runtime, got ") + phaseName(e.error().phase));
            require(e.error().module == "throwing.ez", "the module should be named");
            return;
        } catch (const std::exception& e) {
            throw std::runtime_error("initialize threw a bare std::exception: " + std::string(e.what()));
        }

        throw std::runtime_error("initialize should have thrown for a stack underflow");
    }

    void vmFailuresAreStructuredErrors() {
        EzEngine engine;

        // This needs a token the VM really cannot compile, and that list kept
        // shrinking until it was empty: `swap` went, then `[ 1 ]`, then `.foo`,
        // then `trace` and `const` - so every token the tokenizer produces now
        // compiles. What is left is a token the compiler refuses in context, and
        // that is the case this checks: `return` outside a word is a compile
        // failure, so it must still arrive as structured data. The test is about
        // how a compile failure is reported, so it must keep failing for the
        // reason it names: check the message, not just that it failed.
        const auto program = engine.compile("return", "vm.ez");

        try {
            engine.runVm(program);
        } catch (const EzException& e) {
            require(e.error().phase == EzErrorPhase::Runtime,
                    std::string("expected Runtime, got ") + phaseName(e.error().phase));
            require(e.error().module == "vm.ez",
                    "a VM failure should name the module, got '" + e.error().module + "'");
            require(e.error().line == 1,
                    "a compile refusal should be reported at line 1, got " +
                    std::to_string(e.error().line));
            require(e.error().message.find("used outside of a word") != std::string::npos,
                    "the failure should say why the token is refused, got '" +
                    e.error().message + "'");
            require(e.error().column != 0, "a compile refusal should carry a column");
            return;
        } catch (const std::exception& e) {
            throw std::runtime_error("runVm threw a bare std::exception: " + std::string(e.what()));
        }

        throw std::runtime_error("the VM should refuse `return` outside a word");
    }

    void vmRuntimeFailuresCarryTheirSourceLine() {
        EzEngine engine;
        const auto program = engine.compile("1 2 +\n5 0 /\nprint", "vm_line.ez");

        try {
            engine.runVm(program);
        } catch (const EzException& e) {
            require(e.error().line == 2,
                    "the division on line 2 should be blamed, got line " +
                    std::to_string(e.error().line));
            require(e.error().column == 6,
                    "the division operator should be blamed, got column " +
                    std::to_string(e.error().column));
            require(e.error().message.find("Division by zero") != std::string::npos,
                    "the message should say what went wrong, got '" + e.error().message + "'");
            return;
        }

        throw std::runtime_error("the VM should have failed on the division by zero");
    }

    void vmTypeErrorsCarryTheirSourceLine() {
        EzEngine engine;
        const auto program = engine.compile("1 2 +\n\"x\" 3 -\nprint", "vm_types.ez");

        try {
            engine.runVm(program);
        } catch (const EzException& e) {
            require(e.error().line == 2,
                    "the subtraction on line 2 should be blamed, got line " +
                    std::to_string(e.error().line));
            return;
        }

        throw std::runtime_error("the VM should have rejected the mismatched subtraction");
    }

    // ---------------------------------------------------------------------
    // Host functions: the trace shows which script word was running.
    // ---------------------------------------------------------------------

    void hostFunctionFailuresCarryTheScriptTrace() {
        EzEngine engine;
        EzRuntime runtime = engine.createRuntime(engine.compile(R"(
word leaf 0
    host-explode
end
word branch 0
    leaf
end
branch
)", "host_trace.ez"));

        runtime.registerHostFunction("host-explode", 0, [](const std::vector<StackValue>&) -> std::vector<StackValue> {
            throw std::runtime_error("host said no");
        });

        const auto result = runtime.pcallInitialize();
        require(!result.ok, "the host function should fail the program");
        require(result.error.has_value(), "the failure should carry an EzError");

        const EzError& error = *result.error;
        require(error.phase == EzErrorPhase::Runtime,
                std::string("expected Runtime, got ") + phaseName(error.phase));
        require(error.line == 6,
                "the failure should be positioned at the call to 'leaf' on line 6, got line " +
                std::to_string(error.line));
        require(error.message.find("host said no") != std::string::npos,
                "the host's message should survive, got '" + error.message + "'");

        require(error.trace.size() == 3,
                "leaf, branch and the failing call should be on the trace, got " +
                std::to_string(error.trace.size()));
        require(error.trace.at(0).word == "host-explode",
                "the innermost frame should be the host function, got '" + error.trace.at(0).word + "'");
        require(error.trace.at(1).word == "leaf",
                "the script word that called the host should follow, got '" + error.trace.at(1).word + "'");
        require(error.trace.at(2).word == "branch",
                "the outermost script word should be last, got '" + error.trace.at(2).word + "'");
        require(error.trace.at(2).line == 8,
                "the call to 'branch' should be recorded at line 8, got " +
                std::to_string(error.trace.at(2).line));
    }

    void hostFunctionsThatReportStructureArePassedThrough() {
        EzEngine engine;
        EzRuntime runtime = engine.createRuntime(engine.compile(R"(
word outer 0
    host-fail-structured
end
outer
)", "host_structured.ez"));

        runtime.registerHostFunction("host-fail-structured", 0,
            [](const std::vector<StackValue>&) -> std::vector<StackValue> {
                throw EzException(EzError{
                    .phase = EzErrorPhase::Runtime,
                    .message = "host reported this itself",
                    .module = "host_side", .line = 42, .column = 7,
                    .snippet = {}
                });
            });

        const auto result = runtime.pcallInitialize();
        require(!result.ok, "the host function should fail the program");
        require(result.error->message == "host reported this itself",
                "the host's own EzException should be kept as-is, got '" + result.error->message + "'");
        require(result.error->line == 42,
                "the host's own position should be kept, got line " +
                std::to_string(result.error->line));
    }
}

int main() {
    const std::vector<TestCase> cases = {
        {"loadErrorsAreStructured", loadErrorsAreStructured},
        {"tokenizeErrorsCarryLineAndColumn", tokenizeErrorsCarryLineAndColumn},
        {"unclosedBlocksAreParseErrorsWithLocation", unclosedBlocksAreParseErrorsWithLocation},
        {"strayBlockKeywordsAreParseErrorsWithLocation", strayBlockKeywordsAreParseErrorsWithLocation},
        {"tryCatchStructureIsValidatedAtCompileTime", tryCatchStructureIsValidatedAtCompileTime},
        {"blockErrorsNameTheModuleThatContainsThem", blockErrorsNameTheModuleThatContainsThem},
        {"runtimeErrorsAreStructuredData", runtimeErrorsAreStructuredData},
        {"unknownWordsAreStructuredRuntimeErrors", unknownWordsAreStructuredRuntimeErrors},
        {"hostFunctionFailuresBecomeStructuredErrors", hostFunctionFailuresBecomeStructuredErrors},
        {"limitFailuresAreStructuredRuntimeErrors", limitFailuresAreStructuredRuntimeErrors},
        {"pcallRunReportsTopLevelFailuresAsData", pcallRunReportsTopLevelFailuresAsData},
        {"pcallRunSucceedsOnACleanProgram", pcallRunSucceedsOnACleanProgram},
        {"pcallRunNeverThrowsOnAPlainException", pcallRunNeverThrowsOnAPlainException},
        {"pcallRunAndPcallInitializeAgree", pcallRunAndPcallInitializeAgree},
        {"runtimeErrorsCarryTheWordCallTrace", runtimeErrorsCarryTheWordCallTrace},
        {"nativeWordFailuresCarryTheTraceToo", nativeWordFailuresCarryTheTraceToo},
        {"aSuccessfulCallLeavesNoTrace", aSuccessfulCallLeavesNoTrace},
        {"compileErrorsHaveNoTrace", compileErrorsHaveNoTrace},
        {"theHostSuppliesEveryModuleTheProgramNeeds", theHostSuppliesEveryModuleTheProgramNeeds},
        {"theHostCanRefuseAModule", theHostCanRefuseAModule},
        {"aProgramWithoutImportsNeedsNoResolver", aProgramWithoutImportsNeedsNoResolver},
        {"theRootModuleNameIsWhatTheResolverSees", theRootModuleNameIsWhatTheResolverSees},
        {"everyPhaseFillsTheSameFlatFields", everyPhaseFillsTheSameFlatFields},
        {"positionRendersModuleLineColumn", positionRendersModuleLineColumn},
        {"aPositionlessErrorStillNamesItsModule", aPositionlessErrorStillNamesItsModule},
        {"aRuntimeErrorInAnIncludedModuleNamesThatModule", aRuntimeErrorInAnIncludedModuleNamesThatModule},
        {"aRuntimeErrorInACrlfModuleKeepsItsLine", aRuntimeErrorInACrlfModuleKeepsItsLine},
        {"theInnermostTraceFrameAgreesWithTheErrorPosition", theInnermostTraceFrameAgreesWithTheErrorPosition},
        {"throwingEntryPointsThrowEzException", throwingEntryPointsThrowEzException},
        {"vmFailuresAreStructuredErrors", vmFailuresAreStructuredErrors},
        {"vmRuntimeFailuresCarryTheirSourceLine", vmRuntimeFailuresCarryTheirSourceLine},
        {"vmTypeErrorsCarryTheirSourceLine", vmTypeErrorsCarryTheirSourceLine},
        {"hostFunctionFailuresCarryTheScriptTrace", hostFunctionFailuresCarryTheScriptTrace},
        {"hostFunctionsThatReportStructureArePassedThrough", hostFunctionsThatReportStructureArePassedThrough}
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

    std::cout << '\n' << passed << '/' << cases.size() << " error contract tests passed\n";

    if (!failures.empty()) {
        std::cout << "error contract tests failed:\n";
        for (const auto& failure : failures) {
            std::cout << "  - " << failure << '\n';
        }
        return 1;
    }

    return 0;
}
