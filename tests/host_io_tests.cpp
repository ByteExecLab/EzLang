// Tests for the host boundary: the engine must be usable without any CLI
// policy, and the CLI's own policy (argv parsing, error rendering, the exit
// code) must be testable without spawning a process.
//
// The cases here pin three promises:
//   1. A runtime with no EzHostIo writes nothing at all (silent by default).
//   2. An installed sink receives PRINT output and sys-write* text.
//   3. ezcli::parseArgs / ezcli::run render usage and errors and return codes.

#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "EzCli.h"
#include "EzEngine.h"
#include "EzError.h"
#include "EzHostIo.h"
#include "EzRuntime.h"
#include "std/StdIo.h"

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

    /**
     * parseArgs takes an argv that includes the program name at index 0, the
     * way a real main() does. These helpers build one from the arguments after
     * it so the tests read like a command line.
     */
    struct Argv {
        explicit Argv(const std::vector<std::string>& args) {
            for (const auto& arg : args) {
                m_args.push_back(arg);
            }
        }

        [[nodiscard]] int argc() const {
            return static_cast<int>(m_args.size());
        }

        [[nodiscard]] char** argv() {
            m_argv.clear();
            for (auto& arg : m_args) {
                m_argv.push_back(arg.data());
            }
            return m_argv.data();
        }

        std::vector<std::string> m_args = {"ezlang"};
        std::vector<char*> m_argv;
    };

    /**
     * A host sink that records everything the engine writes, so a test can
     * assert on script output without touching the real stdout.
     */
    struct CapturingHost {
        std::string output;
        std::vector<std::string> lines;
        std::vector<std::string> pendingLines;

        EzHostIo io() {
            return EzHostIo{
                .write = [this](const std::string& text) { output += text; },
                .readLine = [this]() -> std::optional<std::string> {
                    if (pendingLines.empty()) {
                        return std::nullopt;
                    }
                    std::string line = pendingLines.front();
                    pendingLines.erase(pendingLines.begin());
                    return line;
                },
                .isInteractive = [] { return true; }
            };
        }
    };

    EzCompiledProgram compile(const std::string& source) {
        EzEngine engine;
        return engine.compile(source, "host_io_test.ez");
    }

    void runtimeWithoutSinkWritesNothing() {
        EzRuntime runtime = EzEngine{}.createRuntime(compile("1 2 + print"));

        require(runtime.hostIo().hasWrite() == false, "default runtime should have no output sink");

        const auto result = runtime.pcallInitialize();
        require(result.ok, "a print-only program should initialize: " + result.error->message);
        require(runtime.rawInterpreter().stack().empty(), "print should still consume its value");
    }

    void installedSinkReceivesPrintOutput() {
        CapturingHost host;
        EzEngine engine(EzEngineConfig{.hostIo = host.io()});
        EzRuntime runtime = engine.createRuntime(compile("1 2 + print 7 print"));

        const auto result = runtime.pcallInitialize();
        require(result.ok, "program should initialize: " + result.error->message);
        require(host.output == "3\n7\n", "print should reach the host sink, got: [" + host.output + "]");
    }

    void sinkSetAfterConstructionIsUsed() {
        CapturingHost host;
        EzRuntime runtime = EzEngine{}.createRuntime(compile("40 2 + print"));
        runtime.setHostIo(host.io());

        const auto result = runtime.pcallInitialize();
        require(result.ok, "program should initialize: " + result.error->message);
        require(host.output == "42\n", "setHostIo before initialize should be used, got: [" + host.output + "]");
        require(runtime.hostIo().hasWrite(), "hostIo() should report the installed sink");
    }

    void sysWriteGoesToTheSinkNotTheTerminal() {
        CapturingHost host;
        EzEngine engine(EzEngineConfig{
            .nativeRegistrars = { registerStdIo },
            .hostIo = host.io()
        });
        EzRuntime runtime = engine.createRuntime(compile(R"("hello" sys-write " world" sys-write-line)"));

        const auto result = runtime.pcallInitialize();
        require(result.ok, "program should initialize: " + result.error->message);
        require(host.output == "hello world\n", "sys-write should reach the sink, got: [" + host.output + "]");
    }

    void sysReadUsesTheHostInputSink() {
        CapturingHost host;
        host.pendingLines = {"7", "8"};

        EzEngine engine(EzEngineConfig{
            .nativeRegistrars = { registerStdIo },
            .hostIo = host.io()
        });
        EzRuntime runtime = engine.createRuntime(compile("sys-read-int sys-read-int + print"));

        const auto result = runtime.pcallInitialize();
        require(result.ok, "program should initialize: " + result.error->message);
        require(host.output == "15\n", "sys-read-int should consume host lines, got: [" + host.output + "]");
        require(host.pendingLines.empty(), "both queued lines should be consumed");
    }

    void sysReadWithoutInputYieldsNil() {
        CapturingHost host; // no queued lines: end of input
        EzEngine engine(EzEngineConfig{
            .nativeRegistrars = { registerStdIo },
            .hostIo = host.io()
        });
        EzRuntime runtime = engine.createRuntime(compile("sys-read-line print"));

        const auto result = runtime.pcallInitialize();
        require(result.ok, "program should initialize: " + result.error->message);
        require(host.output == "nil\n", "end of input should read as nil, got: [" + host.output + "]");
    }

    void parseArgsAcceptsFlagsInAnyOrder() {
        Argv argv({"--vm", "script.ez", "--dump-tokens"});

        const auto parsed = ezcli::parseArgs(argv.argc(), argv.argv());
        require(parsed.status == ezcli::ParseStatus::Ok, "expected a successful parse");
        require(parsed.options.filename == "script.ez", "the source file should be picked up");
        require(parsed.options.useVm, "--vm should be honoured");
        require(parsed.options.dumpTokens, "--dump-tokens should be honoured");
    }

    void parseArgsReportsMissingAndUnknownArguments() {
        Argv none({});
        const auto missing = ezcli::parseArgs(none.argc(), none.argv());
        require(missing.status == ezcli::ParseStatus::Error, "no file should be an error");
        require(missing.message.find("No source file") != std::string::npos, "missing file should be named");

        Argv argv({"--bogus", "script.ez"});
        const auto unknown = ezcli::parseArgs(argv.argc(), argv.argv());
        require(unknown.status == ezcli::ParseStatus::Error, "an unknown option should be an error");
        require(unknown.message.find("--bogus") != std::string::npos, "the unknown option should be named");

        Argv two({"a.ez", "b.ez"});
        const auto extra = ezcli::parseArgs(two.argc(), two.argv());
        require(extra.status == ezcli::ParseStatus::Error, "two source files should be an error");
    }

    void parseArgsHandlesHelp() {
        Argv argv({"--help"});

        const auto parsed = ezcli::parseArgs(argv.argc(), argv.argv());
        require(parsed.status == ezcli::ParseStatus::Help, "--help should request usage");
    }

    void parseArgsHandlesVersion() {
        for (const std::string flag : {std::string("--version"), std::string("-v")}) {
            Argv argv({flag});
            const auto parsed = ezcli::parseArgs(argv.argc(), argv.argv());
            require(parsed.status == ezcli::ParseStatus::Version, flag + " should request the version");
        }

        const std::string version = ezcli::versionString();
        require(version.rfind("ezlang ", 0) == 0, "the version should name the program");
        require(version.size() > std::string("ezlang ").size(), "the version should not be empty");
    }

    void runRendersLoadErrorsWithoutTerminating() {
        std::ostringstream err;
        const int code = ezcli::run(
            ezcli::Options{.filename = "definitely-missing-host-io-test.ez"},
            err);

        require(code == 1, "a missing file should return 1");
        require(err.str().find("load error") != std::string::npos,
                "the CLI should render a load error, got: [" + err.str() + "]");
    }
}

int main() {
    const std::vector<TestCase> cases = {
        {"runtimeWithoutSinkWritesNothing", runtimeWithoutSinkWritesNothing},
        {"installedSinkReceivesPrintOutput", installedSinkReceivesPrintOutput},
        {"sinkSetAfterConstructionIsUsed", sinkSetAfterConstructionIsUsed},
        {"sysWriteGoesToTheSinkNotTheTerminal", sysWriteGoesToTheSinkNotTheTerminal},
        {"sysReadUsesTheHostInputSink", sysReadUsesTheHostInputSink},
        {"sysReadWithoutInputYieldsNil", sysReadWithoutInputYieldsNil},
        {"parseArgsAcceptsFlagsInAnyOrder", parseArgsAcceptsFlagsInAnyOrder},
        {"parseArgsReportsMissingAndUnknownArguments", parseArgsReportsMissingAndUnknownArguments},
        {"parseArgsHandlesHelp", parseArgsHandlesHelp},
        {"parseArgsHandlesVersion", parseArgsHandlesVersion},
        {"runRendersLoadErrorsWithoutTerminating", runRendersLoadErrorsWithoutTerminating}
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

    std::cout << '\n' << passed << '/' << cases.size() << " host boundary tests passed\n";

    if (!failures.empty()) {
        std::cout << "host boundary tests failed:\n";
        for (const auto& failure : failures) {
            std::cout << "  - " << failure << '\n';
        }
        return 1;
    }

    return 0;
}
