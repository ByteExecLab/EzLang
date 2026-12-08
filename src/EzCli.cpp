#include "EzCli.h"

#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "EzEngine.h"
#include "EzError.h"
#include "EzHostIo.h"
#include "Loader.h"
#include "std/StdIo.h"
#include "std/StdIoHost.h"

#ifndef EZLANG_VERSION
#define EZLANG_VERSION "dev"
#endif

namespace {
    /**
     * The CLI is the host, so the CLI owns the disk.
     *
     * The engine hands over a module name and an import path and gets source
     * text back; it never opens a file itself. Everything below is policy an
     * embedder replaces with its own store.
     */
    EzLoadedModule loadSourceFile(const std::filesystem::path& path) {
        const auto absPath = std::filesystem::absolute(path).lexically_normal();

        std::ifstream in(absPath);
        if (!in) {
            throw EzException(EzError{
                .phase = EzErrorPhase::Load,
                .message = "Could not open source file: " + absPath.string(),
                .module = absPath.string()
            });
        }

        std::ostringstream text;
        text << in.rdbuf();

        return EzLoadedModule{
            .moduleName = absPath.string(),
            .source = text.str()
        };
    }

    const char* phaseToString(const EzErrorPhase phase) {
        switch (phase) {
            case EzErrorPhase::Load:     return "load";
            case EzErrorPhase::Tokenize: return "tokenize";
            case EzErrorPhase::Parse:    return "parse";
            case EzErrorPhase::Runtime:  return "runtime";
        }
        return "unknown";
    }

} // namespace

namespace ezcli {
    std::string quoteForConsole(const std::string& value) {
        std::string quoted = "\"";
        for (const char c : value) {
            if (c == '"') {
                quoted += "\\\"";
            } else {
                quoted += c;
            }
        }
        quoted += '"';
        return quoted;
    }

    void printEzError(const EzError& error, std::ostream& out) {
        out << "[ERROR]: " << phaseToString(error.phase) << " error encountered!\n";
        out << "Message      : " << error.message << "\n";

        if (!error.module.empty()) {
            out << "Module       : " << error.module << "\n";
        }
        if (error.line != 0) {
            out << "Line         : " << error.line << "\n";
        }
        if (error.column != 0) {
            out << "Column       : " << error.column << "\n";
        }
        if (!error.snippet.empty()) {
            out << error.snippet;
        }
        if (!error.trace.empty()) {
            out << "Trace        :\n";

            // Innermost first, the way the failure was reached.
            for (size_t i = 0; i < error.trace.size(); ++i) {
                const EzCallFrame& frame = error.trace[i];
                out << "  " << (i + 1) << ". " << frame.word;

                if (!frame.module.empty()) {
                    out << "  (" << frame.module;
                    if (frame.line != 0) {
                        out << ":" << frame.line;
                        if (frame.column != 0) {
                            out << ":" << frame.column;
                        }
                    }
                    out << ")";
                }

                out << "\n";
            }
        }
    }

    void dumpTokensFn(const std::vector<Token>& tokens, const EzHostIo& io) {
        std::string out;
        auto put = [&out](const std::string& text) { out += text; };

        put("==== TOKEN DUMP ====\n\n");
        put("Idx Line:Col  Type                Value\n");
        put("---- ---------- ------------------- ---------------------\n");

        for (size_t i = 0; i < tokens.size(); ++i) {
            const auto& t = tokens[i];

            std::string index = std::to_string(i);
            index.resize(std::max<size_t>(index.size(), 4), ' ');

            std::string pos = std::to_string(t.line) + ":" + std::to_string(t.column);
            pos.resize(std::max<size_t>(pos.size(), 11), ' ');

            std::string type = tokenTypeToString(t.type);
            type.resize(std::max<size_t>(type.size(), 20), ' ');

            std::string val;
            if (std::holds_alternative<int>(t.value)) {
                val = std::to_string(std::get<int>(t.value));
            } else if (std::holds_alternative<double>(t.value)) {
                val = std::to_string(std::get<double>(t.value));
            } else if (std::holds_alternative<std::string>(t.value)) {
                const auto& s = std::get<std::string>(t.value);
                if (!s.empty()) val = "\"" + s + "\"";
            } else if (std::holds_alternative<bool>(t.value)) {
                val = std::get<bool>(t.value) ? "true" : "false";
            }

            put(index + pos + type + val + "\n");
        }

        put("\n");
        io.tryWrite(out);
    }
}

namespace ezcli {
    std::string resolveImportPath(const std::string& fromModule, const std::string& importPath) {
        const auto baseDir = std::filesystem::path(fromModule).parent_path();
        return std::filesystem::absolute(baseDir / importPath).lexically_normal().string();
    }

    namespace {
        /**
         * Resolves an import the way a command-line compiler does: relative to
         * the importing file's own directory, so `#"../std/std_math.ez"` means
         * what it says and a file's imports do not depend on the current
         * directory.
         */
        EzLoadedModule resolveSourceImport(const std::string& fromModule, const std::string& importPath) {
            return loadSourceFile(resolveImportPath(fromModule, importPath));
        }
    }

    ParseResult parseArgs(const int argc, char** argv) {
        ParseResult result;

        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];

            if (arg == "--dump-tokens") {
                result.options.dumpTokens = true;
            } else if (arg == "--vm") {
                result.options.useVm = true;
            } else if (arg == "--version" || arg == "-v") {
                result.status = ParseStatus::Version;
                return result;
            } else if (arg == "--help" || arg == "-h") {
                result.status = ParseStatus::Help;
                return result;
            } else if (!arg.empty() && arg[0] == '-') {
                result.status = ParseStatus::Error;
                result.message = "Unknown option: " + arg;
                return result;
            } else if (!result.options.filename.empty()) {
                result.status = ParseStatus::Error;
                result.message = "Only one source file can be run at a time.";
                return result;
            } else {
                result.options.filename = arg;
            }
        }

        if (result.options.filename.empty()) {
            result.status = ParseStatus::Error;
            result.message = "No source file provided.";
        }

        return result;
    }

    void printUsage(const std::string& programName, std::ostream& out) {
        out << "Usage: " << programName << " [--dump-tokens] [--vm] <source-file>\n";
        out << "       " << programName << " --version\n";
    }

    std::string versionString() {
        return std::string("ezlang ") + EZLANG_VERSION;
    }

    int run(const Options& options, std::ostream& err) {
        try {
            const std::filesystem::path path = options.filename;

            // The CLI owns all disk access: the engine only ever sees source
            // text handed to it by these two functions.
            EzLoadedModule root = loadSourceFile(path);

            const EzHostIo hostIo = stdio_host::makeHostIo();

            EzEngine engine(EzEngineConfig{
                .nativeRegistrars = { registerStdIo },
                .importResolver = resolveSourceImport,
                .hostIo = hostIo
            });

            const EzCompiledProgram program = engine.compile(root);

            if (options.dumpTokens) {
                dumpTokensFn(program.tokens, hostIo);
                return 0;
            }

            if (options.useVm) {
                engine.runVm(program, hostIo);
                return 0;
            }

            engine.runInterpreted(program, hostIo);
            return 0;
        } catch (const EzException& e) {
            printEzError(e.error(), err);
            return 1;
        } catch (const std::exception& e) {
            err << "[ERROR]: unhandled host error\n";
            err << "Message      : " << e.what() << "\n";
            return 1;
        }
    }

    int runMain(const int argc, char** argv) {
        const ParseResult parsed = parseArgs(argc, argv);

        switch (parsed.status) {
            case ParseStatus::Help:
                printUsage(argv[0], std::cout);
                return 0;
            case ParseStatus::Version:
                std::cout << versionString() << "\n";
                return 0;
            case ParseStatus::Error:
                std::cerr << "Error: " << parsed.message << "\n";
                printUsage(argv[0], std::cerr);
                return 1;
            case ParseStatus::Ok:
                break;
        }

        return run(parsed.options, std::cerr);
    }
}
