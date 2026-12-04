#ifndef EZLANG_EZERROR_H
#define EZLANG_EZERROR_H
#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

/**
 * Which stage of the engine produced a failure.
 */
enum class EzErrorPhase {
    Load,
    Tokenize,
    Parse,
    Runtime
};

/**
 * One word on the way to a failure.
 *
 * Runtime errors record the words that were running when the failure
 * happened, innermost first, so a host can show `main -> helper -> crash`
 * instead of a single line. `line` and `column` are where that word was
 * called from.
 */
struct EzCallFrame {
    std::string word;
    std::string module;
    size_t line = 0;
    size_t column = 0;

    [[nodiscard]] std::string position() const {
        std::string out = module.empty() ? std::string("<unknown>") : module;

        if (line != 0) {
            out += ":" + std::to_string(line);
            if (column != 0) {
                out += ":" + std::to_string(column);
            }
        }

        return out;
    }
};

/**
 * One host-facing failure.
 *
 * This is the single error type at the engine boundary: it is what
 * `EzException` carries, what `EzCallResult::error` holds, and what the CLI
 * renders. Nothing in the engine prints an error or terminates the process.
 *
 * Everything a host needs to show a failure is a plain member, so reading an
 * error never means chasing a nested struct:
 *
 * @code
 * auto result = runtime.pcallRun();
 * if (!result.ok) {
 *     std::cerr << result.error->message
 *               << " at " << result.error->module
 *               << ":" << result.error->line
 *               << ":" << result.error->column << "\n";
 * }
 * @endcode
 */
struct EzError {
    EzErrorPhase phase = EzErrorPhase::Runtime;
    std::string message;

    /**
     * The module the failure happened in.
     *
     * Always filled in for a compile failure (the module being compiled) and
     * for a runtime failure (the module of the failing token). It is empty
     * only for a failure that happened before any module was known.
     */
    std::string module;

    /**
     * Where in `module` the failure happened, 1-based.
     *
     * Both are 0 when the failure has no meaningful position: a runtime limit
     * hit between instructions, a missing file, a rejected word call.
     */
    size_t line = 0;
    size_t column = 0;

    /**
     * The offending source line with a caret under the column, ready to print.
     *
     * Empty when the position is unknown or the source is no longer available.
     */
    std::string snippet;

    /**
     * The words that were running when the failure happened, innermost first.
     *
     * Only runtime failures filled in by the interpreter have a trace; compile
     * phases leave it empty. The innermost entry repeats the failing word.
     */
    std::vector<EzCallFrame> trace;

    /**
     * `"module:line:column"`, with the parts that are known.
     *
     * A host that just wants one line for a log can print this.
     */
    [[nodiscard]] std::string position() const {
        std::string out = module.empty() ? std::string("<unknown>") : module;

        if (line != 0) {
            out += ":" + std::to_string(line);
            if (column != 0) {
                out += ":" + std::to_string(column);
            }
        }

        return out;
    }

    /**
     * True when the failure knows where it happened.
     */
    [[nodiscard]] bool hasPosition() const {
        return line != 0;
    }
};

/**
 * Throwing form of a structured failure.
 *
 * `what()` is the message, so a host that does not care about structure can
 * still catch `std::exception`. Hosts at an untrusted-plugin boundary should
 * prefer the `pcall*` family, which returns `EzError` as data instead.
 */
class EzException : public std::runtime_error {
public:
    explicit EzException(EzError error) : std::runtime_error(error.message), m_error(std::move(error)) {}

    [[nodiscard]] const EzError& error() const noexcept {
        return m_error;
    }

private:
    EzError m_error;
};

/**
 * A runtime failure that has not been given a source position yet.
 *
 * The stack, the native-word dispatch and the table helpers sit below the
 * interpreter's token cursor, so they cannot fill in module/line/column
 * themselves. They throw this, and the interpreter converts it to a full
 * `EzException` at the first boundary that does know where it is.
 *
 * `what()` is the message, so a caller that only wants text keeps working.
 */
class EzRuntimeFailure : public std::runtime_error {
public:
    explicit EzRuntimeFailure(std::string message) : std::runtime_error(message), m_message(std::move(message)) {}

    [[nodiscard]] const std::string& message() const noexcept {
        return m_message;
    }

private:
    std::string m_message;
};

/**
 * Wraps a plain `std::exception` (a stack underflow, a native-word failure)
 * as a structured runtime error, so no failure ever escapes the engine as an
 * anonymous `std::runtime_error`.
 *
 * An existing `EzException` is returned untouched: it already knows its phase
 * and position.
 */
inline EzException toEzException(const std::exception& error,
                                 const std::string& moduleName,
                                 const EzErrorPhase phase = EzErrorPhase::Runtime) {
    if (const auto* structured = dynamic_cast<const EzException*>(&error)) {
        return EzException(structured->error());
    }

    return EzException(EzError{
        .phase = phase,
        .message = error.what(),
        .module = moduleName,
        .line = 0,
        .column = 0,
        .snippet = {},
        .trace = {}
    });
}

#endif //EZLANG_EZERROR_H
