//
// Interpreter/VM parity.
//
// The interpreter is the semantic reference. The VM is only trustworthy when a
// program produces the same observable result on both, so this test runs every
// script in tests/*.ez through both engines and compares what a host would see:
// the text written to the sink, and the shape of the failure if there was one.
//
// It is written to fail. A script the VM cannot compile is a parity gap, not a
// skip: that is the whole point, and the gap list below is the honest count.
//
// How to use it:
//   - a script that passes on both is silent;
//   - a script the VM cannot compile is a *compile gap*;
//   - a script that compiles but disagrees is a *behaviour gap*.
// Both are failures. `knownVmGaps()` records the gaps that existed when this
// test was written, so the suite reports a real number instead of a wall of red:
// closing a gap without removing it from that list also fails, so the list
// cannot rot.
//

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "EzEngine.h"
#include "EzError.h"
#include "EzHostIo.h"
#include "std/StdIo.h"

namespace fs = std::filesystem;

namespace {

    int failures = 0;
    int checks = 0;

    void check(const bool condition, const std::string& what) {
        ++checks;
        if (!condition) {
            ++failures;
            std::cout << "  FAIL " << what << "\n";
        }
    }

    const char* phaseName(const EzErrorPhase phase) {
        switch (phase) {
            case EzErrorPhase::Load:     return "load";
            case EzErrorPhase::Tokenize: return "tokenize";
            case EzErrorPhase::Parse:    return "parse";
            case EzErrorPhase::Runtime:  return "runtime";
        }
        return "unknown";
    }

    /** What one engine produced: its output text, or the phase and message it failed with. */
    struct Outcome {
        bool ok = false;
        std::string output;
        std::string phase;
        std::string message;

        [[nodiscard]] std::string describe() const {
            if (ok) {
                return "ok, output [" + output + "]";
            }
            return phase + ": " + message;
        }
    };

    Outcome runOn(const fs::path& script, const bool useVm) {
        Outcome outcome;

        std::ifstream in(script, std::ios::binary);
        std::ostringstream buffer;
        buffer << in.rdbuf();
        const std::string source = buffer.str();

        EzEngineConfig config;
        config.nativeRegistrars = {registerStdIo};
        config.importResolver = [&script](const std::string&, const std::string& requested) {
            // Same rule the CLI uses: a sibling of the importing file.
            const fs::path resolved = script.parent_path() / requested;
            std::ifstream file(resolved, std::ios::binary);
            std::ostringstream text;
            text << file.rdbuf();
            return EzLoadedModule{.moduleName = resolved.filename().string(), .source = text.str()};
        };
        EzEngine engine(config);

        EzCompiledProgram compiled;
        try {
            compiled = engine.compile(source, script.filename().string());
        } catch (const EzException& failure) {
            outcome.phase = phaseName(failure.error().phase);
            outcome.message = failure.error().message;
            return outcome;
        }

        std::string captured;
        EzHostIo sink;
        sink.write = [&captured](const std::string& text) { captured += text; };

        try {
            if (useVm) {
                engine.runVm(compiled, sink);
            } else {
                engine.runInterpreted(compiled, sink);
            }
            outcome.ok = true;
            outcome.output = captured;
        } catch (const EzException& failure) {
            outcome.phase = phaseName(failure.error().phase);
            outcome.message = failure.error().message;
        }

        return outcome;
    }

    /**
     * Whether the VM refused the program rather than running it wrongly.
     *
     * The VM's compiler reports an unsupported token as a Runtime-phase error
     * because it is reached during a run, so the phase alone cannot tell a
     * compile gap from a behaviour gap. The message can: it names the token.
     */
    bool isVmCompileGap(const Outcome& outcome) {
        return !outcome.ok &&
               (outcome.phase == "parse" || outcome.phase == "load" ||
                outcome.message.find("unsupported token") != std::string::npos);
    }

    /**
     * The gaps that existed when this test was written.
     *
     * A script named here is expected to disagree; it is not a pass, it is a
     * counted debt. Close one by fixing the VM and deleting its line.
     */
    const std::map<std::string, std::string>& knownVmGaps() {
        static const std::map<std::string, std::string> gaps = {
            {"block_scope.ez", "compile"},
            {"collections.ez", "compile"},
            {"empty_literals.ez", "compile"},
            {"global_runtime_lookup.ez", "compile"},
            {"global_word_reads_global.ez", "compile"},
            {"if_basic.ez", "compile"},
            {"if_else_nested.ez", "compile"},
            {"include_once.ez", "compile"},
            {"lexical_words.ez", "compile"},
            {"local_basic.ez", "compile"},
            {"local_scope_frames.ez", "compile"},
            {"local_shadows_global.ez", "compile"},
            {"module_environments.ez", "compile"},
            {"negatives_compare.ez", "compile"},
            {"return_classify.ez", "compile"},
            {"string_escapes.ez", "compile"},
            {"table_basic.ez", "compile"},
            {"table_helpers.ez", "compile"},
            {"table_reference.ez", "compile"},
            {"var_initial_value.ez", "compile"},
            {"while_basic.ez", "compile"},
            {"while_break.ez", "compile"},
        };
        return gaps;
    }

    /**
     * Every script under tests/, found next to the executable.
     *
     * The build copies nothing, so the test walks up from its own directory
     * until it finds the repository's tests folder.
     */
    std::vector<fs::path> scripts() {
        std::vector<fs::path> found;

        fs::path dir = fs::current_path();
        for (int up = 0; up < 6; ++up) {
            const fs::path candidate = dir / "tests";
            if (fs::is_directory(candidate)) {
                for (const auto& entry : fs::directory_iterator(candidate)) {
                    if (entry.path().extension() == ".ez") {
                        found.push_back(entry.path());
                    }
                }
                break;
            }
            dir = dir.parent_path();
        }

        std::sort(found.begin(), found.end());
        return found;
    }

    /**
     * Both engines run the same program and produce the same observable result.
     *
     * This is the test that can fail: every script is checked, so a script the
     * VM silently mishandles shows up as a mismatch rather than as a green run.
     */
    void theInterpreterAndTheVmAgreeOnEveryScript() {
        const auto all = scripts();
        check(!all.empty(), "the tests folder should hold at least one script");

        int agreeing = 0;
        int gaps = 0;
        std::vector<std::string> unexpected;
        std::vector<std::string> closed;

        for (const auto& script : all) {
            const std::string name = script.filename().string();
            const Outcome interpreted = runOn(script, false);
            const Outcome vm = runOn(script, true);

            const bool same = interpreted.ok == vm.ok &&
                              interpreted.output == vm.output &&
                              interpreted.phase == vm.phase &&
                              interpreted.message == vm.message;

            const auto known = knownVmGaps().find(name);
            const bool isKnownGap = known != knownVmGaps().end();

            if (same) {
                ++agreeing;
                if (isKnownGap) {
                    closed.push_back(name + " now agrees, remove it from knownVmGaps()");
                }
                continue;
            }

            ++gaps;
            if (!isKnownGap) {
                unexpected.push_back(name + "\n      interpreter: " + interpreted.describe() +
                                     "\n      vm         : " + vm.describe());
            }
        }

        for (const auto& line : unexpected) {
            check(false, "unexpected parity gap: " + line);
        }
        for (const auto& line : closed) {
            check(false, line);
        }

        check(unexpected.empty(), "every disagreeing script should be a recorded gap");

        // The number itself is reported, so a run says how far the VM really is
        // rather than just whether it failed.
        std::cout << "  parity: " << agreeing << "/" << all.size() << " scripts agree, "
                  << gaps << " known gaps\n";

        check(agreeing + gaps == static_cast<int>(all.size()),
              "every script should be counted exactly once");
    }

    /**
     * A gap is recorded for the right reason.
     *
     * A script listed as a compile gap must fail on the VM at compile time: if
     * it starts failing at runtime instead, the list is describing something
     * that is no longer true, and a reader trusting it would be misled.
     */
    void everyRecordedGapStillFailsTheWayItIsRecorded() {
        for (const auto& [name, kind] : knownVmGaps()) {
            fs::path script;
            for (const auto& candidate : scripts()) {
                if (candidate.filename().string() == name) {
                    script = candidate;
                    break;
                }
            }
            check(!script.empty(), "recorded gap '" + name + "' should still exist as a script");

            const Outcome vm = runOn(script, true);
            check(!vm.ok, "recorded gap '" + name + "' should still fail on the VM");
            if (kind == "compile") {
                check(isVmCompileGap(vm),
                      "recorded gap '" + name + "' should still be a compile gap, was '" +
                          vm.phase + "': " + vm.message);
            }
        }
    }

}

int main() {
    std::cout << "Interpreter/VM parity\n";

    theInterpreterAndTheVmAgreeOnEveryScript();
    everyRecordedGapStillFailsTheWayItIsRecorded();

    std::cout << (failures == 0 ? "  ok   " : "  FAIL ") << (checks - failures) << "/" << checks
              << " parity checks passed\n";

    return failures == 0 ? 0 : 1;
}
