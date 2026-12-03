// Tests for the structured error contract at the engine boundary.
//
// Every failure the engine can produce must arrive as an EzError with a
// phase, a message and a location — never as an anonymous std::runtime_error,
// never as a printed message, and never as a process exit. These cases pin
// that for each phase and for each entry point (throwing and protected).

#include <iostream>
#include <stdexcept>
#include <string>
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
        require(error.location.module == module,
                context + ": expected module '" + module + "', got '" + error.location.module + "'");
        require(error.location.line == line,
                context + ": expected line " + std::to_string(line) + ", got " +
                std::to_string(error.location.line));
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
            require(e.error().location.module == "root.ez",
                    "a load error should name the root module, got '" + e.error().location.module + "'");
        }

        require(threw, "a failing resolver should throw EzException");
    }

    void tokenizeErrorsCarryLineAndColumn() {
        const EzError error = requireCompileError("\"unterminated\n", "lex.ez");

        require(error.phase == EzErrorPhase::Tokenize,
                std::string("expected Tokenize, got ") + phaseName(error.phase));
        requireLocation(error, "lex.ez", 1, "unterminated string");
        require(error.location.column != 0, "a tokenize error should carry a column");
        require(!error.snippet.empty(), "a tokenize error should carry a source snippet");
    }

    void unclosedBlocksAreParseErrorsWithLocation() {
        const EzError error = requireCompileError("if 1\nprint\n", "blocks.ez");

        require(error.phase == EzErrorPhase::Parse,
                std::string("expected Parse, got ") + phaseName(error.phase));
        requireLocation(error, "blocks.ez", 1, "unclosed if");
        require(error.location.column == 3, "the unclosed block should point at its keyword");
        require(error.message.find("Unclosed if") != std::string::npos,
                "the message should say which block is unclosed, got '" + error.message + "'");
    }

    void strayBlockKeywordsAreParseErrorsWithLocation() {
        const EzError error = requireCompileError("1 print\nendif\n", "stray.ez");

        require(error.phase == EzErrorPhase::Parse,
                std::string("expected Parse, got ") + phaseName(error.phase));
        requireLocation(error, "stray.ez", 2, "stray endif");
        require(error.location.column == 6, "the stray endif should point at the keyword");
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
        require(error.location.module == "runtime.ez",
                "a runtime error should name the module, got '" + error.location.module + "'");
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
            require(e.error().location.module == "throwing.ez", "the module should be named");
            return;
        } catch (const std::exception& e) {
            throw std::runtime_error("initialize threw a bare std::exception: " + std::string(e.what()));
        }

        throw std::runtime_error("initialize should have thrown for a stack underflow");
    }

    void vmFailuresAreStructuredErrors() {
        EzEngine engine;
        const auto program = engine.compile("1 2 swap print", "vm.ez");

        try {
            engine.runVm(program);
        } catch (const EzException& e) {
            require(e.error().phase == EzErrorPhase::Runtime,
                    std::string("expected Runtime, got ") + phaseName(e.error().phase));
            require(e.error().location.module == "vm.ez",
                    "a VM failure should name the module, got '" + e.error().location.module + "'");
            return;
        } catch (const std::exception& e) {
            throw std::runtime_error("runVm threw a bare std::exception: " + std::string(e.what()));
        }

        throw std::runtime_error("the VM should reject an unsupported token");
    }
}

int main() {
    const std::vector<TestCase> cases = {
        {"loadErrorsAreStructured", loadErrorsAreStructured},
        {"tokenizeErrorsCarryLineAndColumn", tokenizeErrorsCarryLineAndColumn},
        {"unclosedBlocksAreParseErrorsWithLocation", unclosedBlocksAreParseErrorsWithLocation},
        {"strayBlockKeywordsAreParseErrorsWithLocation", strayBlockKeywordsAreParseErrorsWithLocation},
        {"blockErrorsNameTheModuleThatContainsThem", blockErrorsNameTheModuleThatContainsThem},
        {"runtimeErrorsAreStructuredData", runtimeErrorsAreStructuredData},
        {"unknownWordsAreStructuredRuntimeErrors", unknownWordsAreStructuredRuntimeErrors},
        {"hostFunctionFailuresBecomeStructuredErrors", hostFunctionFailuresBecomeStructuredErrors},
        {"limitFailuresAreStructuredRuntimeErrors", limitFailuresAreStructuredRuntimeErrors},
        {"throwingEntryPointsThrowEzException", throwingEntryPointsThrowEzException},
        {"vmFailuresAreStructuredErrors", vmFailuresAreStructuredErrors}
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
