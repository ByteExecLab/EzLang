//
// Created by marek on 3/27/2026.
//

#ifndef EZLANG_EZCLI_H
#define EZLANG_EZCLI_H

#include <iosfwd>
#include <string>

/**
 * Command-line front end for the engine.
 *
 * Everything below is CLI policy — argument parsing, the filesystem import
 * resolver, stdio wiring, error rendering and the exit code. The reusable
 * engine (EzEngine / EzRuntime) knows nothing about any of it, so an embedder
 * can link ezlang_core without pulling in this file.
 */
namespace ezcli {
    struct Options {
        std::string filename;
        bool dumpTokens = false;
        bool useVm = false;
    };

    enum class ParseStatus {
        Ok,
        Help,        ///< --help/-h was requested; print usage and exit 0.
        Error        ///< Invalid arguments; the message was written to err.
    };

    struct ParseResult {
        ParseStatus status = ParseStatus::Ok;
        Options options;
        std::string message;
    };

    /**
     * The absolute path an import path names, resolved against the importing
     * module's directory.
     *
     * Path arithmetic only: it reads nothing. The CLI uses it to find the file
     * a `#"..."` directive names, so `#"../std/std_math.ez"` means what it says
     * and a file's imports do not depend on the current directory. A host with
     * its own module store does not need it.
     */
    std::string resolveImportPath(const std::string& fromModule, const std::string& importPath);

    /** Parses argv (excluding argv[0]). */
    ParseResult parseArgs(int argc, char** argv);

    /** Writes the usage line for the given program name. */
    void printUsage(const std::string& programName, std::ostream& out);

    /**
     * Runs one source file: load, compile, then dump tokens, run the VM, or run
     * the interpreter. Returns the process exit code (0 on success).
     */
    int run(const Options& options, std::ostream& err);

    /** Runs the CLI over argv; the return value is the process exit code. */
    int runMain(int argc, char** argv);
}

#endif //EZLANG_EZCLI_H
