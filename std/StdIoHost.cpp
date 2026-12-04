#include "StdIoHost.h"

#include "platform_io.h"

#include <iostream>

namespace stdio_host {
    EzHostIo makeHostIo(const bool interactive) {
        return EzHostIo{
            .write = [](const std::string& text) {
                platform_io::write_string(text);
            },
            .readLine = [] {
                return platform_io::read_line();
            },
            .isInteractive = [interactive] {
                return interactive;
            }
        };
    }

    void writeLine(const std::string& text) {
        std::cout << text << std::endl;
    }
}
