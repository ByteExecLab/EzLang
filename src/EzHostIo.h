//
// Host I/O boundary: the engine never writes to std::cout / std::cin directly.
//
// A host installs a sink on the runtime (or the CLI installs the stdio one).
// When no sink is installed the engine stays silent: PRINT and TRACE produce
// no output and the sys-* words are simply not registered.
//

#ifndef EZLANG_EZHOSTIO_H
#define EZLANG_EZHOSTIO_H

#include <functional>
#include <optional>
#include <string>

/**
 * Everything the engine may ask of the host for text I/O.
 *
 * The default instance is silent: `write` discards, `readLine` reports
 * end-of-input, and `isInteractive()` is false.
 */
struct EzHostIo {
    /** Writes text to the host's output. Must not append a newline. */
    std::function<void(const std::string&)> write;

    /**
     * Reads one line of input without its terminator.
     * Returns std::nullopt at end of input.
     */
    std::function<std::optional<std::string>()> readLine;

    /**
     * Whether input is interactive. The CLI uses this to decide whether to
     * install the sys-read-* words at all; a file-driven run leaves them out.
     */
    std::function<bool()> isInteractive;

    [[nodiscard]] bool hasWrite() const {
        return static_cast<bool>(write);
    }

    [[nodiscard]] bool hasReadLine() const {
        return static_cast<bool>(readLine);
    }

    /** Writes text if a sink is installed, otherwise does nothing. */
    void tryWrite(const std::string& text) const {
        if (write) {
            write(text);
        }
    }

    [[nodiscard]] std::optional<std::string> tryReadLine() const {
        if (!readLine) {
            return std::nullopt;
        }

        return readLine();
    }

    [[nodiscard]] bool interactive() const {
        return isInteractive && isInteractive();
    }
};

#endif //EZLANG_EZHOSTIO_H
