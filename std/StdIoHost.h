//
// stdio host I/O for command-line hosts.
//
// The engine never touches std::cout/std::cin itself. A console host installs
// the sink returned here so PRINT reaches the terminal and sys-read-* read the
// keyboard. Embedders that want no output simply install nothing.
//

#ifndef EZLANG_STDIOHOST_H
#define EZLANG_STDIOHOST_H

#include <string>

#include "../src/EzHostIo.h"

namespace stdio_host {
    /**
     * An EzHostIo backed by std::cout and std::cin.
     *
     * @param interactive whether input should be treated as interactive; pass
     *        false for a script driven from a file so hosts can skip the
     *        sys-read-* words.
     */
    EzHostIo makeHostIo(bool interactive = true);

    /**
     * Writes one line of text to std::cout and flushes it.
     */
    void writeLine(const std::string& text);
}

#endif //EZLANG_STDIOHOST_H
