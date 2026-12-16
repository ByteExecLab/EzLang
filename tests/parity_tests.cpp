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
#include <cstdlib>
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

    /** Every script under tests/, declared before the runners that use it. */
    std::vector<fs::path> scripts();

    /** The same run as runOn, from source text a test wrote itself. */
    Outcome runSource(const std::string& source, const std::string& moduleName, const bool useVm) {
        Outcome outcome;

        EzEngineConfig config;
        config.nativeRegistrars = {registerStdIo};
        config.importResolver = [](const std::string& fromModule,
                                   const std::string& requested) {
            fs::path testsDir;
#ifdef EZLANG_SOURCE_DIR
            if (fs::is_directory(fs::path(EZLANG_SOURCE_DIR) / "tests")) {
                testsDir = fs::path(EZLANG_SOURCE_DIR) / "tests";
            }
#endif
            if (testsDir.empty()) {
                fs::path dir = fs::current_path();
                for (int up = 0; up < 6; ++up) {
                    if (fs::is_directory(dir / "tests")) {
                        testsDir = dir / "tests";
                        break;
                    }
                    dir = dir.parent_path();
                }
            }

            fs::path from = testsDir;
            if (!fromModule.empty()) {
                for (const auto& candidate : fs::recursive_directory_iterator(testsDir)) {
                    if (candidate.is_regular_file() &&
                        candidate.path().filename().string() == fromModule) {
                        from = candidate.path();
                        break;
                    }
                }
            }

            fs::path resolved = from.parent_path() / requested;
            if (!std::ifstream(resolved, std::ios::binary)) {
                resolved = testsDir / requested;
            }
            if (!std::ifstream(resolved, std::ios::binary) &&
                requested.find('/') == std::string::npos &&
                requested.find("\\") == std::string::npos) {
                resolved = testsDir / "modules" / requested;
            }

            std::ifstream file(resolved, std::ios::binary);
            std::ostringstream text;
            text << file.rdbuf();
            return EzLoadedModule{.moduleName = resolved.filename().string(),
                                  .source = text.str()};
        };
        EzEngine engine(config);

        EzCompiledProgram compiled;
        try {
            compiled = engine.compile(source, moduleName);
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

    Outcome runOn(const fs::path& script, const bool useVm) {
        Outcome outcome;

        std::ifstream in(script, std::ios::binary);
        std::ostringstream buffer;
        buffer << in.rdbuf();
        const std::string source = buffer.str();

        EzEngineConfig config;
        config.nativeRegistrars = {registerStdIo};
        config.importResolver = [&script](const std::string& fromModule, const std::string& requested) {
            // Same rule the CLI uses: a sibling of the importing file, not of
            // the root script - a nested include resolves against its own
            // module, or a diamond include would not find the shared leaf.
            // A nested module resolves against its own file, so the first
            // match by name is not enough: `common.ez` also matches a sibling
            // of the root script. Prefer the file under the same directory
            // tree, and fall back to any match when the resolver is handed a
            // module the root's tree does not hold.
            fs::path from = script;
            if (!fromModule.empty() && fromModule != script.filename().string()) {
                // Candidates under the root's tree, so `include/common.ez` wins
                // over a same-named file beside the root.
                std::vector<fs::path> matches;
                for (const auto& candidate : scripts()) {
                    if (candidate.filename().string() == fromModule) {
                        matches.push_back(candidate);
                    }
                }
                const auto preferred = std::find_if(matches.begin(), matches.end(), [&](const fs::path& c) {
                    return fs::relative(c, script.parent_path()).string().rfind("..", 0) != 0;
                });
                if (preferred != matches.end()) {
                    from = *preferred;
                } else if (!matches.empty()) {
                    from = matches.front();
                }
            }
            const fs::path resolved = from.parent_path() / requested;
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
     * counted debt. Close one by fixing the VM and deleting its line. There are
     * none right now: every script under tests/ agrees on both engines.
     */
    const std::map<std::string, std::string>& knownVmGaps() {
        static const std::map<std::string, std::string> gaps = {};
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

        // The build directory can live anywhere - a host's scratch folder, a
        // CI workspace - so walking up from the working directory is only the
        // fallback. The source tree this binary was compiled from is the one
        // place the tests folder is guaranteed to be.
        fs::path dir = fs::current_path();
#ifdef EZLANG_SOURCE_DIR
        if (fs::is_directory(fs::path(EZLANG_SOURCE_DIR) / "tests")) {
            dir = fs::path(EZLANG_SOURCE_DIR);
        }
#endif
        for (int up = 0; up < 6; ++up) {
            const fs::path candidate = dir / "tests";
            if (fs::is_directory(candidate)) {
                // Recursive: a script in a subfolder is still a script, and an
                // included module has to be findable by name.
                for (const auto& entry : fs::recursive_directory_iterator(candidate)) {
                    if (entry.is_regular_file() && entry.path().extension() == ".ez") {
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
            if (std::getenv("EZLANG_PARITY_VERBOSE")) {
                std::cout << "    " << name << "\n"
                          << "      interpreter: " << interpreted.describe() << "\n"
                          << "      vm         : " << vm.describe() << "\n";
            }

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
     * The VM's variables refuse the same programs the interpreter refuses.
     *
     * A shared number of agreeing scripts is not enough on its own: a VM that
     * accepted `let x` twice, or a `set` of a name nothing bound, would still
     * agree on the scripts that never do that. These are the rules the two
     * engines have to share, checked on each one separately.
     */
    void bothEnginesRefuseTheSameVariableMistakes() {
        struct Case {
            std::string name;
            std::string source;
            std::string expected;
        };

        // Top-level statements only: `let` at the top level binds into the
        // program's own frame, which is the same scope a call's frame is for
        // these rules.
        const std::vector<Case> cases = {
            {"let twice in one call",
             "1 let x\n2 let x\n",
             "already a local in this frame"},
            {"set a name nothing bound",
             "5 set x\n",
             "local not defined in this frame"},
            {"let with an empty stack",
             "let x\n",
             "Stack underflow"},
            {"var twice",
             "0 var x\n0 var x\n",
             "has already been defined"},
            {"var with an empty stack",
             "var x\n",
             "expected an initial value"},
            {"const twice",
             "0 const x\n1 const x\n",
             "has already been defined"},
            {"const with an empty stack",
             "const x\n",
             "expected an initial value"},
            {"assign to a const",
             "0 const x\n1 ! x\n",
             "Cannot assign to const"},
            {"assign to an imported const",
             "import { locked } from \"modules/const_global.ez\"\n1 ! locked\n",
             "Cannot assign to const"},
            {"write an unexported imported global",
             "import { score } from \"modules/right.ez\"\n1 ! hidden-global\n",
             "Undefined variable"},
            {"write an ambiguous imported global",
             "#\"modules/left.ez\"\n#\"modules/right.ez\"\n1 ! score\n",
             "Ambiguous import of 'score'"},
            {"read a global nothing defined",
             "@nope\n",
             "Undefined variable"},
            {"write a global nothing defined",
             "5 ! nope\n",
             "Undefined variable"},
        };

        for (const auto& testCase : cases) {
            const Outcome interpreted = runSource(testCase.source, testCase.name + ".ez", false);
            const Outcome vm = runSource(testCase.source, testCase.name + ".ez", true);

            check(!interpreted.ok, testCase.name + ": the interpreter should refuse this");
            check(!vm.ok, testCase.name + ": the VM should refuse this too");
            check(interpreted.message.find(testCase.expected) != std::string::npos,
                  testCase.name + ": the interpreter's message should say '" + testCase.expected +
                      "', was '" + interpreted.message + "'");
            check(vm.message.find(testCase.expected) != std::string::npos,
                  testCase.name + ": the VM's message should say '" + testCase.expected +
                      "', was '" + vm.message + "'");
        }
    }

    /**
     * Both engines refuse the same arithmetic mistakes, with the same words.
     *
     * `%` is int-only and checks its type before its divisor, so a float or a
     * string reports the type mistake even when the right operand is zero. The
     * VM once dropped such a pair without pushing or throwing, which is the
     * silent corruption these cases pin shut.
     */
    void bothEnginesRefuseTheSameArithmeticMistakes() {
        struct Case {
            std::string name;
            std::string source;
            std::string expected;
        };

        const std::vector<Case> cases = {
            {"modulo of a float",
             "1.5 2 %\n",
             "Modulo only supported for INT types"},
            {"modulo of a string",
             "\"one\" 2 %\n",
             "Modulo only supported for INT types"},
            {"modulo by zero",
             "5 0 %\n",
             "Modulo by zero"},

            {"add int and string",
             "99 \"x\" +\n",
             "Mismatched types for + operation"},
            {"add string and int",
             "\"x\" 99 +\n",
             "Mismatched types for + operation"},
            {"add float and string",
             "1.5 \"x\" +\n",
             "Mismatched types for + operation"},
            {"add nil and int",
             "[ ] 0 table-get 1 +\n",
             "Mismatched types for + operation"},

            {"subtract two strings",
             "\"x\" \"y\" -\n",
             "Mismatched types for - operation"},
            {"subtract int and string",
             "99 \"x\" -\n",
             "Expected numeric value, got non-numeric type"},
            {"subtract string and int",
             "\"x\" 99 -\n",
             "Expected numeric value, got non-numeric type"},
            {"subtract nil and int",
             "[ ] 0 table-get 1 -\n",
             "Expected numeric value, got non-numeric type"},

            {"multiply two strings",
             "\"x\" \"y\" *\n",
             "Mismatched types for * operation"},
            {"multiply int and string",
             "99 \"x\" *\n",
             "Expected numeric value, got non-numeric type"},
            {"multiply string and int",
             "\"x\" 99 *\n",
             "Expected numeric value, got non-numeric type"},

            {"divide two strings",
             "\"x\" \"y\" /\n",
             "Mismatched types for / operation"},
            {"divide int and string",
             "99 \"x\" /\n",
             "Expected numeric value, got non-numeric type"},
            {"divide string and int before zero check",
             "\"x\" 0 /\n",
             "Expected numeric value, got non-numeric type"},

            {"divide int by zero",
             "5 0 /\n",
             "Division by zero"},
            {"divide float by zero",
             "5.0 0.0 /\n",
             "Division by zero"},
            {"divide int by float zero",
             "99 0.0 /\n",
             "Division by zero"},
        };

        for (const auto& testCase : cases) {
            const Outcome interpreted = runSource(testCase.source, testCase.name + ".ez", false);
            const Outcome vm = runSource(testCase.source, testCase.name + ".ez", true);

            check(!interpreted.ok, testCase.name + ": the interpreter should refuse this");
            check(!vm.ok, testCase.name + ": the VM should refuse this too");
            check(interpreted.message.find(testCase.expected) != std::string::npos,
                  testCase.name + ": the interpreter's message should say '" + testCase.expected +
                      "', was '" + interpreted.message + "'");
            check(vm.message.find(testCase.expected) != std::string::npos,
                  testCase.name + ": the VM's message should say '" + testCase.expected +
                      "', was '" + vm.message + "'");
            check(interpreted.message == vm.message,
                testCase.name + ": both engines should report the same full message");
        }
    }

    /**
     * Both engines refuse the same control-flow mistakes, with the same words.
     *
     * The VM compiles `if`, `while`, `break` and `continue` to jumps, so these
     * are the cases where the two engines could quietly drift apart: the
     * interpreter throws at run time and the VM at compile time, but a program
     * that is wrong must be refused by both and told why in the same words.
     */
    void bothEnginesRefuseTheSameControlFlowMistakes() {
        struct Case {
            std::string name;
            std::string source;
            std::string expected;
        };

        const std::vector<Case> cases = {
            {"if with an empty stack",
             "if\n  1 print\nendif\n",
             "Stack underflow: IF condition"},
            {"while with an empty stack",
             "while do\n  1 print\nend\n",
             "WHILE condition stack underflow"},
            {"for with an empty stack",
             "for i\n  1 print\nend\n",
             "'for' needs a start and a limit on the stack"},
            {"for with non-int operands",
             "1.5 3 for i\n  i print\nend\n",
             "'for' start and limit must be ints"},
            {"array-get past the end",
             "[ 1 2 ]\n5 array-get\n",
             "array-get index out of range"},
            {"array-get on something that is not a table",
             "5 0 array-get\n",
             "array-get expects table under index"},
            {"a struct literal with an odd number of items",
             "{ \"a\" 1 \"b\" }\n",
             "Struct literal expects key/value pairs"},
            {"a struct literal with a key that is not a string",
             "{ 1 \"one\" }\n",
             "Struct keys must be strings"},
            {"return outside a word",
             "return\n",
             "'return' used outside of a word"},
            {"break outside a loop",
             "break\n",
             "used outside of the loop"},
            {"continue outside a loop",
             "continue\n",
             "used outside of the loop"},
            {"break inside an uncalled quote",
             "quote break end\n",
             "used outside of the loop"},
            {"continue inside an uncalled quote",
             "quote continue end\n",
             "used outside of the loop"},
        };

        for (const auto& testCase : cases) {
            const Outcome interpreted = runSource(testCase.source, testCase.name + ".ez", false);
            const Outcome vm = runSource(testCase.source, testCase.name + ".ez", true);

            check(!interpreted.ok, testCase.name + ": the interpreter should refuse this");
            check(!vm.ok, testCase.name + ": the VM should refuse this too");
            check(interpreted.message.find(testCase.expected) != std::string::npos,
                  testCase.name + ": the interpreter's message should say '" + testCase.expected +
                      "', was '" + interpreted.message + "'");
            check(vm.message.find(testCase.expected) != std::string::npos,
                  testCase.name + ": the VM's message should say '" + testCase.expected +
                      "', was '" + vm.message + "'");
        }
    }

    /**
     * `return` leaves the word, from wherever it is written.
     *
     * The VM compiles it to the same RET that ends every body, so the cases
     * worth pinning are the ones a jump could get wrong: a return inside an
     * `if` inside a loop, a return in a body that has a word definition after
     * it, and a return with nothing left to do.
     */
    void bothEnginesReturnTheSameWay() {
        struct Case {
            std::string name;
            std::string source;
            std::string expected;
        };

        const std::vector<Case> cases = {
            {"return from inside an if inside a loop",
             "word find-first 0\n"
             "    1 let i\n"
             "    1 while i 6 < do\n"
             "        i 3 = if\n"
             "            i\n"
             "            return\n"
             "        endif\n"
             "        i 1 + set i\n"
             "    end\n"
             "    -1\n"
             "end\n"
             "find-first print\n",
             "3\n"},
            {"return leaves the rest of the body unrun",
             "word early 0\n"
             "    1 print\n"
             "    return\n"
             "    2 print\n"
             "end\n"
             "early\n",
             "1\n"},
            {"a body that ends in a return",
             "word ends 0\n"
             "    7 print\n"
             "    return\n"
             "end\n"
             "ends\n"
             "8 print\n",
             "7\n8\n"},
        };

        for (const auto& testCase : cases) {
            const Outcome interpreted = runSource(testCase.source, testCase.name + ".ez", false);
            const Outcome vm = runSource(testCase.source, testCase.name + ".ez", true);

            check(interpreted.ok, testCase.name + ": the interpreter should run this: " +
                                      interpreted.phase + " " + interpreted.message);
            check(vm.ok, testCase.name + ": the VM should run this: " +
                             vm.phase + " " + vm.message);
            check(interpreted.output == testCase.expected,
                  testCase.name + ": the interpreter's output should be '" + testCase.expected +
                      "', was '" + interpreted.output + "'");
            check(vm.output == testCase.expected,
                  testCase.name + ": the VM's output should be '" + testCase.expected +
                      "', was '" + vm.output + "'");
        }
    }

    /**
     * A native word runs on the VM, with its arguments and its result.
     *
     * The VM has no word table of its own: it hands the call to the
     * interpreter that owns the natives, moving the stack across. These are
     * the cases that would catch the handover going wrong: an argument taken,
     * a value left behind, and a name nothing registered.
     */
    void bothEnginesCallTheSameNatives() {
        struct Case {
            std::string name;
            std::string source;
            std::string expected;
        };

        const std::vector<Case> cases = {
            {"a native takes an argument",
             "\"one\" sys-write-line\n"
             "\"two\" sys-write-line\n",
             "one\ntwo\n"},
            {"values on the stack survive a native",
             "42 7\n"
             "\"text\" sys-write-line\n"
             "+ print\n",
             "text\n49\n"},
            // The condition is `dup 0 >`, not a value left on the stack: a
            // `while` compares whatever the condition leaves, and a bare value
            // followed by the loop reads the value below it.
            {"a native inside a word inside a loop",
             "word shout 1\n"
             "    dup 0 > while dup 0 > do\n"
             "        dup sys-write-line\n"
             "        1 -\n"
             "    end\n"
             "    drop\n"
             "end\n"
             "3 shout\n",
             "1\n"},
        };

        for (const auto& testCase : cases) {
            const Outcome interpreted = runSource(testCase.source, testCase.name + ".ez", false);
            const Outcome vm = runSource(testCase.source, testCase.name + ".ez", true);

            check(interpreted.ok, testCase.name + ": the interpreter should run this: " +
                                      interpreted.phase + " " + interpreted.message);
            check(vm.ok, testCase.name + ": the VM should run this: " +
                             vm.phase + " " + vm.message);
            check(interpreted.output == testCase.expected,
                  testCase.name + ": the interpreter's output should be '" + testCase.expected +
                      "', was '" + interpreted.output + "'");
            check(vm.output == testCase.expected,
                  testCase.name + ": the VM's output should be '" + testCase.expected +
                      "', was '" + vm.output + "'");
        }
    }

    /**
     * Table literals and the accessors agree, including where they refuse.
     *
     * A literal is a mark and a collection, so the cases worth pinning are the
     * ones a mark could get wrong: a literal inside a literal, a value already
     * on the stack below the mark, and an empty one.
     */
    void bothEnginesBuildTheSameTables() {
        struct Case {
            std::string name;
            std::string source;
            std::string expected;
        };

        const std::vector<Case> cases = {
            {"a literal nested in a literal",
             "[ 1 [ 2 3 ] ]\n"
             "dup 0 array-get print\n"
             "dup 1 array-get dup array-len print 1 array-get print\n"
             "drop\n",
             "1\n2\n3\n"},
            {"an empty literal is a table, not the stack",
             "99\n"
             "[ ]\n"
             "dup array-len print\n"
             "swap print\n",
             "0\n99\n"},
            {"a struct keeps string keys",
             "{ \"a\" 1 \"b\" \"two\" }\n"
             "dup \"a\" struct-get print\n"
             "dup \"b\" struct-get print\n"
             "\"missing\" struct-get print\n",
             "1\n\"two\"\nnil\n"},
            {"array-set leaves the table it changed",
             "[ 1 2 3 ]\n"
             "1 99 array-set\n"
             "dup 1 array-get print\n"
             "dup array-len print\n"
             "drop\n",
             "99\n3\n"},
            {"a literal built inside a word",
             "word three 0\n"
             "    [ 10 20 30 ]\n"
             "end\n"
             "three dup array-len print 2 array-get print\n",
             "3\n30\n"},
        };

        for (const auto& testCase : cases) {
            const Outcome interpreted = runSource(testCase.source, testCase.name + ".ez", false);
            const Outcome vm = runSource(testCase.source, testCase.name + ".ez", true);

            check(interpreted.ok, testCase.name + ": the interpreter should run this: " +
                                      interpreted.phase + " " + interpreted.message);
            check(vm.ok, testCase.name + ": the VM should run this: " +
                             vm.phase + " " + vm.message);
            check(interpreted.output == testCase.expected,
                  testCase.name + ": the interpreter's output should be '" + testCase.expected +
                      "', was '" + interpreted.output + "'");
            check(vm.output == testCase.expected,
                  testCase.name + ": the VM's output should be '" + testCase.expected +
                      "', was '" + vm.output + "'");
        }
    }

    /**
     * A block is a frame, and the frames come back the way they went out.
     *
     * The interpreter gives every block its own frame; the VM now does too, and
     * the cases worth pinning are the ones a frame stack can get wrong: a
     * binding that must not survive its block, one that is fresh each time
     * round a loop, and every way out of a block - `break`, `continue` and
     * `return` - leaving no frame behind for the next call.
     */
    void bothEnginesScopeBlocksTheSameWay() {
        struct Case {
            std::string name;
            std::string source;
            std::string expected;
        };

        const std::vector<Case> cases = {
            {"a binding does not survive its block",
             "1 1 = if\n"
             "    42 let only\n"
             "    only print\n"
             "endif\n"
             "7 let after\n"
             "after print\n",
             "42\n7\n"},
            {"a loop's binding is fresh each time round",
             "5 while dup 0 > do\n"
             "    let i\n"
             "    i print\n"
             "    i 1 -\n"
             "end\n"
             "drop\n",
             "5\n4\n3\n2\n1\n"},
            {"break leaves the body's frame",
             "word run 0\n"
             "    0 let total\n"
             "    10 while dup 0 > do\n"
             "        dup 5 = if\n"
             "            break\n"
             "        endif\n"
             "        total 1 + set total\n"
             "        1 -\n"
             "    end\n"
             "    drop\n"
             "    total print\n"
             "end\n"
             "run\n"
             "run\n",
             "5\n5\n"},
            {"continue leaves the body's frame",
             "word odds 0\n"
             "    5 while dup 0 > do\n"
             "        let i\n"
             "        i 1 -\n"
             "        i 2 % 0 = if\n"
             "            continue\n"
             "        endif\n"
             "        i print\n"
             "    end\n"
             "    drop\n"
             "end\n"
             "odds\n",
             "5\n3\n1\n"},
            {"return from inside a block leaves every frame",
             "word pick 0\n"
             "    1 1 = if\n"
             "        99 let inner\n"
             "        inner\n"
             "        return\n"
             "    endif\n"
             "    0\n"
             "end\n"
             "pick print\n"
             "pick print\n"
             "5 print\n",
             "99\n99\n5\n"},
        };

        for (const auto& testCase : cases) {
            const Outcome interpreted = runSource(testCase.source, testCase.name + ".ez", false);
            const Outcome vm = runSource(testCase.source, testCase.name + ".ez", true);

            check(interpreted.ok, testCase.name + ": the interpreter should run this: " +
                                      interpreted.phase + " " + interpreted.message);
            check(vm.ok, testCase.name + ": the VM should run this: " +
                             vm.phase + " " + vm.message);
            check(interpreted.output == testCase.expected,
                  testCase.name + ": the interpreter's output should be '" + testCase.expected +
                      "', was '" + interpreted.output + "'");
            check(vm.output == testCase.expected,
                  testCase.name + ": the VM's output should be '" + testCase.expected +
                      "', was '" + vm.output + "'");
        }
    }

    /**
     * Both engines push a block as a value and run it on the same stack.
     *
     * A quote is code, but it is still a value: printing one must not run it,
     * and calling one uses the stack the caller left behind. These cases also
     * pin the boundaries that are easy to get wrong in a compiler: a quote's
     * own locals, `return` ending only the quote, and a loop written inside a
     * quote being a real loop rather than a stray break/continue.
     */
    void bothEnginesCallTheSameBlocks() {
        struct Case {
            std::string name;
            std::string source;
            std::string expected;
        };

        const std::vector<Case> cases = {
            {"a block prints as a value without running",
             "quote 1 print end print\n",
             "<block>\n"},
            {"a block uses the caller's stack",
             "5 quote 2 * end call print\n",
             "10\n"},
            {"a stored block can be called twice",
             "quote dup * end let square\n"
             "4 square call print\n"
             "9 square call print\n",
             "16\n81\n"},
            {"a block has its own locals",
             "7 let outer\n"
             "quote 3 let inner inner print end call\n"
             "outer print\n",
             "3\n7\n"},
            {"a word defined in a block lives for that call",
             "quote word helper 0 11 end helper end call print\n",
             "11\n"},
            {"return leaves only the block",
             "quote 1 print return 2 print end call 3 print\n",
             "1\n3\n"},
            {"a loop inside a block can break",
             "quote 5 while dup 0 > do\n"
             "    dup 3 = if\n"
             "        break\n"
             "    endif\n"
             "    1 -\n"
             "end\n"
             "drop end call 9 print\n",
             "9\n"},
            {"array-map calls its callback",
             "#\"../std/std_array.ez\"\n"
             "[ 1 2 3 ] quote 2 * end array-map\n"
             "dup 0 array-get print\n"
             "dup 1 array-get print\n"
             "dup 2 array-get print\n"
             "array-len print\n",
             "2\n4\n6\n3\n"},
        };

        for (const auto& testCase : cases) {
            const Outcome interpreted = runSource(testCase.source, testCase.name + ".ez", false);
            const Outcome vm = runSource(testCase.source, testCase.name + ".ez", true);

            check(interpreted.ok, testCase.name + ": the interpreter should run this: " +
                                      interpreted.phase + " " + interpreted.message);
            check(vm.ok, testCase.name + ": the VM should run this: " +
                             vm.phase + " " + vm.message);
            check(interpreted.output == testCase.expected,
                  testCase.name + ": the interpreter's output should be '" + testCase.expected +
                      "', was '" + interpreted.output + "'");
            check(vm.output == testCase.expected,
                  testCase.name + ": the VM's output should be '" + testCase.expected +
                      "', was '" + vm.output + "'");
        }
    }

    /**
     * `try` handles explicit script throws and nothing else. The payload is
     * bound as the catch local without conversion, and the protected stack is
     * trimmed back to its entry depth when control reaches the handler.
     */
    void bothEnginesCatchTheSameExplicitThrows() {
        struct Case {
            std::string name;
            std::string source;
            std::string expected;
        };

        const std::vector<Case> cases = {
            {"catch an integer payload",
             "try 17 throw catch problem problem print end\n",
             "17\n"},
            {"catch nil without wrapping it",
             "try nil throw catch problem problem print end\n",
             "nil\n"},
            {"catch a table payload by reference",
             "try [ 99 ] throw catch problem problem 0 array-get print end\n",
             "99\n"},
            {"preserve values below the try and discard temporary values",
             "41 try 8 9 \"recoverable\" throw catch problem problem print end print\n",
             "\"recoverable\"\n41\n"},
            {"skip catch after normal completion",
             "try \"success\" print catch problem \"unexpected\" print end\n",
             "\"success\"\n"},
            {"catch a throw crossing a word call",
             "word fail 0 23 throw end\n"
             "try fail catch problem problem print end\n",
             "23\n"},
            {"nested handlers catch at the nearest try",
             "try\n"
             "    try 31 throw catch inner inner print end\n"
             "catch outer 99 print end\n",
             "31\n"},
            {"catch a throw from a called quote",
             "try quote \"from block\" throw end call\n"
             "catch problem problem print end\n",
             "\"from block\"\n"},
            {"continue leaves a try handler in a loop",
             "0 3 for i\n"
             "    try\n"
             "        i 1 = if continue endif\n"
             "        i print\n"
             "    catch problem 99 print\n"
             "    end\n"
             "end\n",
             "0\n2\n"},
            {"break leaves a try handler in a loop",
             "0 4 for i\n"
             "    try\n"
             "        i 2 = if break endif\n"
             "        i print\n"
             "    catch problem 99 print\n"
             "    end\n"
             "end\n"
             "8 print\n",
             "0\n1\n8\n"},
            {"return leaves a try handler with its word",
             "word early 0\n"
             "    try 1 print return 2 print catch problem 99 print end\n"
             "    3 print\n"
             "end\n"
             "early 4 print\n",
             "1\n4\n"},
        };

        for (const auto& testCase : cases) {
            const Outcome interpreted = runSource(testCase.source, testCase.name + ".ez", false);
            const Outcome vm = runSource(testCase.source, testCase.name + ".ez", true);

            check(interpreted.ok, testCase.name + ": the interpreter should run this: " +
                                      interpreted.phase + " " + interpreted.message);
            check(vm.ok, testCase.name + ": the VM should run this: " + vm.phase + " " + vm.message);
            check(interpreted.output == testCase.expected,
                  testCase.name + ": the interpreter's output should be '" + testCase.expected +
                      "', was '" + interpreted.output + "'");
            check(vm.output == testCase.expected,
                  testCase.name + ": the VM's output should be '" + testCase.expected +
                      "', was '" + vm.output + "'");
        }
    }

    /** Runtime failures are not script throws and cannot be swallowed by catch. */
    void bothEnginesKeepRuntimeFailuresOutsideCatch() {
        struct Case {
            std::string name;
            std::string source;
            std::string expected;
        };

        const std::vector<Case> cases = {
            {"uncaught explicit throw",
             "17 throw\n",
             "[ERROR]: Uncaught throw: 17"},
            {"throw requires a payload",
             "throw\n",
             "[ERROR]: throw: stack underflow"},
            {"runtime type errors remain uncatchable",
             "try 1 \"not a number\" + catch problem \"caught\" print end\n",
             "[ERROR]: Mismatched types for + operation"},
            {"catch binding is local to the catch block",
             "try 7 throw catch problem problem drop end\nproblem\n",
             "[ERROR]: Unknown word 'problem'"},
        };

        for (const auto& testCase : cases) {
            const Outcome interpreted = runSource(testCase.source, testCase.name + ".ez", false);
            const Outcome vm = runSource(testCase.source, testCase.name + ".ez", true);

            check(!interpreted.ok, testCase.name + ": the interpreter should refuse this");
            check(!vm.ok, testCase.name + ": the VM should refuse this too");
            check(interpreted.message == testCase.expected,
                  testCase.name + ": the interpreter's message should be '" + testCase.expected +
                      "', was '" + interpreted.message + "'");
            check(vm.message == testCase.expected,
                  testCase.name + ": the VM's message should be '" + testCase.expected +
                      "', was '" + vm.message + "'");
        }
    }

    /**
     * A bad `call` is refused in exactly the same words by both engines.
     *
     * The interpreter pops the value then reports the failure; the VM does the
     * same from its own instruction. Neither may print a partial result or
     * report a generic token error instead of the reason the call failed.
     */
    void bothEnginesRefuseTheSameBlockCalls() {
        struct Case {
            std::string name;
            std::string source;
            std::string expected;
        };

        const std::vector<Case> cases = {
            {"call with nothing on the stack",
             "call\n",
             "[ERROR]: call: stack underflow"},
            {"call a number",
             "5 call\n",
             "[ERROR]: call: expected block"},
            {"call nil",
             "nil call\n",
             "[ERROR]: call: expected block"},
            {"a word defined in a block does not outlive it",
             "quote word helper 0 11 end end call\nhelper\n",
             "[ERROR]: Unknown word 'helper'"},
            {"break inside an uncalled quote",
             "quote break end\n",
             "[ERROR]: 'break' used outside of the loop"},
            {"continue inside an uncalled quote",
             "quote continue end\n",
             "[ERROR]: 'continue' used outside of the loop"},
        };

        for (const auto& testCase : cases) {
            const Outcome interpreted = runSource(testCase.source, testCase.name + ".ez", false);
            const Outcome vm = runSource(testCase.source, testCase.name + ".ez", true);

            check(!interpreted.ok, testCase.name + ": the interpreter should refuse this");
            check(!vm.ok, testCase.name + ": the VM should refuse this too");
            check(interpreted.message == testCase.expected,
                  testCase.name + ": the interpreter's message should be '" + testCase.expected +
                      "', was '" + interpreted.message + "'");
            check(vm.message == testCase.expected,
                  testCase.name + ": the VM's message should be '" + testCase.expected +
                      "', was '" + vm.message + "'");
        }
    }

    /** JSON parse/serialize refusals are the same in both backends. */
    void bothEnginesRejectTheSameJsonInputs() {
        const std::vector<std::pair<std::string, std::string>> cases = {
            {"malformed JSON", "\"{\" json-parse\n"},
            {"duplicate object keys", "\"{\\\"a\\\":1,\\\"a\\\":2}\" json-parse\n"},
            {"non-string JSON input", "7 json-parse\n"},
            {"unsupported value type", "quote 1 end json-stringify\n"},
            {"sparse array table", "[ ] 1 4 table-set json-stringify\n"},
            {"mixed table keys", "{ \"a\" 1 } 0 2 table-set json-stringify\n"},
            {"cyclic table", "[ ] dup 0 over table-set drop json-stringify\n"},
        };

        for (const auto& [name, source] : cases) {
            const Outcome interpreted = runSource(source, "json_" + name + ".ez", false);
            const Outcome vm = runSource(source, "json_" + name + ".ez", true);

            check(!interpreted.ok, name + ": the interpreter should refuse this JSON operation");
            check(!vm.ok, name + ": the VM should refuse this JSON operation too");
            check(interpreted.phase == vm.phase,
                  name + ": interpreter/VM phases differ ('" + interpreted.phase + "' vs '" + vm.phase + "')");
            check(interpreted.message == vm.message,
                  name + ": interpreter/VM messages differ ('" + interpreted.message + "' vs '" +
                      vm.message + "')");
        }
    }

    /**
     * Managed memory is native to both engines.
     *
     * The VM runs the same native words against its host interpreter, so an
     * arena, a pointer and every load/store must behave identically. Offsets
     * are bounds checked, and no pointer ever exposes a numeric address.
     */
    void bothEnginesUseManagedMemory() {
        struct Case {
            std::string name;
            std::string source;
            std::string expected;
        };

        const std::vector<Case> cases = {
            {"arena cells keep values like a tiny buffer",
             "arena-new let a\n"
             "a 3 alloc let p\n"
             "p 10 store drop\n"
             "p 1 ptr-add 20 store drop\n"
             "p 2 ptr-add 30 store drop\n"
             "p 2 ptr-add load print\n"
             "p load print\n"
             "p 1 ptr-add load print\n",
             "30\n10\n20\n"},
            {"a pointer can be kept in a table",
             "arena-new let a\n"
             "a 2 alloc let p\n"
             "p 42 store drop\n"
             "[ p ] 0 array-get load print\n",
             "42\n"},
            {"nil is the null pointer",
             "nil is-pointer print\n"
             "arena-new let a\n"
             "a is-arena print\n"
             "a 1 alloc is-pointer print\n",
             "false\ntrue\ntrue\n"},
        };

        for (const auto& testCase : cases) {
            const Outcome interpreted = runSource(testCase.source, testCase.name + ".ez", false);
            const Outcome vm = runSource(testCase.source, testCase.name + ".ez", true);

            check(interpreted.ok, testCase.name + ": the interpreter should run this: " +
                                      interpreted.phase + " " + interpreted.message);
            check(vm.ok, testCase.name + ": the VM should run this: " + vm.phase + " " + vm.message);
            check(interpreted.output == testCase.expected,
                  testCase.name + ": the interpreter's output should be '" + testCase.expected +
                      "', was '" + interpreted.output + "'");
            check(vm.output == testCase.expected,
                  testCase.name + ": the VM's output should be '" + testCase.expected +
                      "', was '" + vm.output + "'");
        }
    }

    /**
     * Bounds and lifetime failures are reported in the same words by both
     * engines. A stale pointer must fail on use rather than read recycled
     * memory, which is the whole point of a managed handle.
     */
    void bothEnginesRefuseTheSameMemoryMistakes() {
        struct Case {
            std::string name;
            std::string source;
            std::string expected;
        };

        const std::vector<Case> cases = {
            {"load through a freed pointer",
             "arena-new let a a 1 alloc let p p free p load\n",
             "[ERROR]: load: dangling pointer"},
            {"load after the arena is freed",
             "arena-new let a a 1 alloc let p a arena-free p load\n",
             "[ERROR]: load: dangling pointer"},
            {"an offset past the allocation",
             "arena-new let a a 2 alloc let p p 2 ptr-add\n",
             "[ERROR]: ptr-add: out of bounds"},
            {"a negative offset before the allocation",
             "arena-new let a a 2 alloc let p p -1 ptr-add\n",
             "[ERROR]: ptr-add: out of bounds"},
            {"free twice",
             "arena-new let a a 1 alloc let p p free p free\n",
             "[ERROR]: free: dangling pointer"},
            {"reusing freed cells does not revive old pointers",
             "arena-new let a a 1 alloc let p p free a 1 alloc let q q 9 store drop p load\n",
             "[ERROR]: load: dangling pointer"},
            {"store into a stale pointer",
             "arena-new let a a 1 alloc let p p free p 7 store\n",
             "[ERROR]: store: dangling pointer"},
            {"allocate from a freed arena",
             "arena-new let a a arena-free a 1 alloc\n",
             "[ERROR]: alloc: arena is freed"},
            {"allocate with a non-positive size",
             "arena-new let a a 0 alloc\n",
             "[ERROR]: alloc: size must be positive"},
            {"load a number",
             "7 load\n",
             "[ERROR]: load: expected pointer"},
            {"reject an owning table in arena storage",
             "arena-new let a a 1 alloc let p p [ 1 ] store\n",
             "[ERROR]: store: expected scalar or pointer value"},
        };

        for (const auto& testCase : cases) {
            const Outcome interpreted = runSource(testCase.source, testCase.name + ".ez", false);
            const Outcome vm = runSource(testCase.source, testCase.name + ".ez", true);

            check(!interpreted.ok, testCase.name + ": the interpreter should refuse this");
            check(!vm.ok, testCase.name + ": the VM should refuse this too");
            check(interpreted.message == testCase.expected,
                  testCase.name + ": the interpreter's message should be '" + testCase.expected +
                      "', was '" + interpreted.message + "'");
            check(vm.message == testCase.expected,
                  testCase.name + ": the VM's message should be '" + testCase.expected +
                      "', was '" + vm.message + "'");
        }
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
            // A behaviour gap is one where both engines run and disagree, so
            // there is no failure to check - only the mismatch above.
            if (kind == "behaviour") {
                continue;
            }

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
    bothEnginesRefuseTheSameVariableMistakes();
    bothEnginesRefuseTheSameArithmeticMistakes();
    bothEnginesRefuseTheSameControlFlowMistakes();
    bothEnginesReturnTheSameWay();
    bothEnginesCallTheSameNatives();
    bothEnginesBuildTheSameTables();
    bothEnginesScopeBlocksTheSameWay();
    bothEnginesCallTheSameBlocks();
    bothEnginesCatchTheSameExplicitThrows();
    bothEnginesKeepRuntimeFailuresOutsideCatch();
    bothEnginesRejectTheSameJsonInputs();
    bothEnginesRefuseTheSameBlockCalls();
    bothEnginesUseManagedMemory();
    bothEnginesRefuseTheSameMemoryMistakes();
    everyRecordedGapStillFailsTheWayItIsRecorded();

    std::cout << (failures == 0 ? "  ok   " : "  FAIL ") << (checks - failures) << "/" << checks
              << " parity checks passed\n";

    return failures == 0 ? 0 : 1;
}
