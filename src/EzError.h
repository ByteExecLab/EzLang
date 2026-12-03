//
// Created by marek on 3/27/2026.
//

#ifndef EZLANG_EZERROR_H
#define EZLANG_EZERROR_H
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

enum class EzErrorPhase {
    Load,
    Tokenize,
    Parse,
    Runtime
};

/**
 * Where a failure happened.
 *
 * `line` and `column` are 0 when the failure has no meaningful position (a
 * runtime limit hit between instructions, a missing file).
 */
struct EzSourceLocation {
    std::string module = "<unknown>";
    size_t line = 0;
    size_t column = 0;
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
};

/**
 * One host-facing failure.
 *
 * This is the single structured error type at the engine boundary: it is what
 * `EzException` carries, what `EzCallResult::error` holds, and what the CLI
 * renders. Nothing in the engine prints an error or terminates the process.
 */
struct EzError {
    EzErrorPhase phase;
    std::string message;
    EzSourceLocation location;
    std::string snippet;
    /**
     * The words that were running when the failure happened, innermost first.
     *
     * Only runtime failures filled in by the interpreter have a trace; compile
     * phases leave it empty. The innermost entry repeats the failing word.
     */
    std::vector<EzCallFrame> trace;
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
    explicit EzException(EzError error) : std::runtime_error(error.message), m_error(std::move(error)){}
    [[nodiscard]] EzError error() const {
        return m_error;
    }
private:
    EzError m_error;
};

/**
 * A structured runtime failure that has not been given a source position yet.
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
    [[nodiscard]] const std::string& message() const {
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
        .location = EzSourceLocation{moduleName, 0, 0},
        .snippet = {}
    });
}

#endif //EZLANG_EZERROR_H
