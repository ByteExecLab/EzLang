//
// Created by marek on 12/3/2025.
//

#include "../src/EzError.h"
#include "StdIo.h"
#include "../src/Interpreter.h"
#include "../src/Utils.h"

#include <cctype>
#include <string>

namespace {
    /**
     * Reads one line through the interpreter's host I/O sink.
     *
     * The words below never touch std::cin: a host that wants input installs
     * an EzHostIo with a readLine callback, and one that does not gets nil.
     */
    std::optional<std::string> readLine(Interpreter& I) {
        return I.hostIo().tryReadLine();
    }
}

void registerStdIo(Interpreter &interpreter) {
    // Raw line -> string | nil
    interpreter.registerNativeWord("sys-read-line", 0,
        [](Interpreter& I) -> ControlSignal {
            if (auto lineOpt = readLine(I); !lineOpt.has_value()) {
                I.executePush(StackValue{std::monostate{}});
            } else {
                I.executePush(StackValue{lineOpt.value()});
            }
            return ControlSignal::None;
        });

    // line -> int | nil
    interpreter.registerNativeWord("sys-read-int", 0,
        [](Interpreter& I) -> ControlSignal {
            const auto lineOpt = readLine(I);
            if (!lineOpt) {
                I.executePush(StackValue{std::monostate{}});
                return ControlSignal::None;
            }

            std::string line = *lineOpt;

            auto trim = [](std::string& s) {
                auto isSpace = [](unsigned char c){ return std::isspace(c); };
                while (!s.empty() && isSpace(s.front())) s.erase(s.begin());
                while (!s.empty() && isSpace(s.back()))  s.pop_back();
            };

            trim(line);
            if (line.empty()) {
                I.executePush(StackValue{std::monostate{}});
                return ControlSignal::None;
            }

            try {
                int v = std::stoi(line);
                I.executePush(StackValue{v});
            } catch (...) {
                I.executePush(StackValue{std::monostate{}});
            }

            return ControlSignal::None;
        });

    // line -> float | nil
    interpreter.registerNativeWord("sys-read-float", 0,
        [](Interpreter& I) -> ControlSignal {
            const auto lineOpt = readLine(I);
            if (!lineOpt) {
                I.executePush(StackValue{std::monostate{}});
                return ControlSignal::None;
            }

            std::string line = *lineOpt;

            auto trim = [](std::string& s) {
                auto isSpace = [](unsigned char c){ return std::isspace(c); };
                while (!s.empty() && isSpace(s.front())) s.erase(s.begin());
                while (!s.empty() && isSpace(s.back()))  s.pop_back();
            };

            trim(line);
            if (line.empty()) {
                I.executePush(StackValue{std::monostate{}});
                return ControlSignal::None;
            }

            try {
                double v = std::stod(line);
                I.executePush(StackValue{v});
            } catch (...) {
                I.executePush(StackValue{std::monostate{}});
            }

            return ControlSignal::None;
        });


    // sys-write ( string -- )
    interpreter.registerNativeWord("sys-write", 1,
        [](Interpreter& I) -> ControlSignal {
            auto& st = I.stack();
            if (st.empty()) {
                throw EzRuntimeFailure("[ERROR]: sys-write requires 1 argument");
            }
            StackValue v = st.pop();
            const std::string out = Utils::toDisplayString(v, false);
            I.hostIo().tryWrite(out);
            return ControlSignal::None;
        });

    // sys-write-line ( string -- )
    interpreter.registerNativeWord("sys-write-line", 1,
        [](Interpreter& I) -> ControlSignal {
            auto& st = I.stack();
            if (st.empty()) {
                throw EzRuntimeFailure("[ERROR]: sys-write-line requires 1 argument");
            }
            StackValue v = st.pop();
            const std::string out = Utils::toDisplayString(v, false);
            I.hostIo().tryWrite(out);
            I.hostIo().tryWrite("\n");
            return ControlSignal::None;
        });
}
