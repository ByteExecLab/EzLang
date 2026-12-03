// Tests for the CLI's error output format.
//
// Editor integrations (the VS Code extension in particular) parse this text to
// place squiggles and to build a clickable call path, so the shape is a
// contract: these cases pin the header line, the field names, the snippet and
// the trace frames. Changing them here means changing the parser there.

#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "EzCli.h"
#include "EzError.h"

namespace {
    using TestFn = void (*)();

    struct TestCase {
        const char* name;
        TestFn fn;
    };

    void require(const bool condition, const std::string& message) {
        if (!condition) {
            throw std::runtime_error(message);
        }
    }

    std::string render(const EzError& error) {
        std::ostringstream out;
        ezcli::printEzError(error, out);
        return out.str();
    }

    std::vector<std::string> linesOf(const std::string& text) {
        std::vector<std::string> lines;
        std::istringstream stream(text);
        std::string line;
        while (std::getline(stream, line)) {
            lines.push_back(line);
        }
        return lines;
    }

    bool contains(const std::string& haystack, const std::string& needle) {
        return haystack.find(needle) != std::string::npos;
    }

    void theHeaderNamesThePhase() {
        require(contains(render(EzError{.phase = EzErrorPhase::Load, .message = "x"}), "load error encountered"),
                "a Load error should say load");
        require(contains(render(EzError{.phase = EzErrorPhase::Tokenize, .message = "x"}), "tokenize error encountered"),
                "a Tokenize error should say tokenize");
        require(contains(render(EzError{.phase = EzErrorPhase::Parse, .message = "x"}), "parse error encountered"),
                "a Parse error should say parse");
        require(contains(render(EzError{.phase = EzErrorPhase::Runtime, .message = "x"}), "runtime error encountered"),
                "a Runtime error should say runtime");
    }

    void theFieldsKeepTheirExactLabels() {
        const std::string text = render(EzError{
            .phase = EzErrorPhase::Runtime,
            .message = "boom",
            .module = "/src/main.ez",
            .line = 4,
            .column = 9,
            .snippet = "    boom\n        ^\n"
        });

        require(contains(text, "[ERROR]: "), "the header should start with [ERROR]:");
        require(contains(text, "Message      : boom"), "the message field should keep its label and spacing");
        require(contains(text, "Module       : /src/main.ez"), "the module field should keep its label");
        require(contains(text, "Line         : 4"), "the line field should keep its label");
        require(contains(text, "Column       : 9"), "the column field should keep its label");
        require(contains(text, "    boom\n        ^"), "the snippet should be printed as given");
    }

    void aPositionlessErrorOmitsLineAndColumn() {
        // A load error that could not even open the file has nowhere to point,
        // so the fields are left out rather than printed as 0: a parser must
        // not read a position that was never reported.
        const std::string text = render(EzError{
            .phase = EzErrorPhase::Load,
            .message = "Could not open source file: /src/missing.ez",
            .module = "/src/missing.ez"
        });

        require(!contains(text, "Line         :"), "no Line field without a line");
        require(!contains(text, "Column       :"), "no Column field without a column");
        require(!contains(text, "Trace        :"), "no Trace block without frames");
        require(contains(text, "Module       : /src/missing.ez"), "the module should still be named");
    }

    void traceFramesAreNumberedAndLocated() {
        EzError error{
            .phase = EzErrorPhase::Runtime,
            .message = "boom",
            .module = "/src/main.ez",
            .line = 5,
            .column = 8
        };
        error.trace.push_back(EzCallFrame{.word = "inner", .module = "/src/main.ez", .line = 5, .column = 8});
        error.trace.push_back(EzCallFrame{.word = "outer", .module = "/src/main.ez", .line = 7, .column = 6});

        const std::vector<std::string> lines = linesOf(render(error));

        require(!lines.empty(), "there should be output");
        require(lines[lines.size() - 2] == "  1. inner  (/src/main.ez:5:8)",
                "the innermost frame should be printed first, got '" + lines[lines.size() - 2] + "'");
        require(lines[lines.size() - 1] == "  2. outer  (/src/main.ez:7:6)",
                "the next frame should follow, got '" + lines[lines.size() - 1] + "'");
    }

    void aFrameWithoutAColumnKeepsWhatItHas() {
        EzError error{.phase = EzErrorPhase::Runtime, .message = "boom", .module = "/src/main.ez"};
        error.trace.push_back(EzCallFrame{.word = "outer", .module = "/src/main.ez", .line = 7});

        require(contains(render(error), "  1. outer  (/src/main.ez:7)"),
                "a frame with a line but no column should print only the line");
    }

    void aFrameWithoutAModulePrintsOnlyTheWord() {
        // A host function called from the root module has no source position of
        // its own; printing "()" would look like a path.
        EzError error{.phase = EzErrorPhase::Runtime, .message = "boom", .module = "/src/main.ez"};
        error.trace.push_back(EzCallFrame{.word = "hostfn"});

        require(contains(render(error), "  1. hostfn\n"), "a positionless frame should be just the word");
    }

    void theCallPathMatchesTheErrorPosition() {
        // The extension shows the error's position and the innermost frame as
        // the same place; if the CLI ever prints them differently, one of the
        // two is wrong.
        EzError error{
            .phase = EzErrorPhase::Runtime,
            .message = "boom",
            .module = "/src/main.ez",
            .line = 5,
            .column = 8
        };
        error.trace.push_back(EzCallFrame{.word = "inner", .module = "/src/main.ez", .line = 5, .column = 8});

        const std::string text = render(error);
        require(contains(text, "Line         : 5"), "the error should report its line");
        require(contains(text, "(/src/main.ez:5:8)"), "the innermost frame should agree");
    }
}

int main() {
    const TestCase tests[] = {
        {"theHeaderNamesThePhase", theHeaderNamesThePhase},
        {"theFieldsKeepTheirExactLabels", theFieldsKeepTheirExactLabels},
        {"aPositionlessErrorOmitsLineAndColumn", aPositionlessErrorOmitsLineAndColumn},
        {"traceFramesAreNumberedAndLocated", traceFramesAreNumberedAndLocated},
        {"aFrameWithoutAColumnKeepsWhatItHas", aFrameWithoutAColumnKeepsWhatItHas},
        {"aFrameWithoutAModulePrintsOnlyTheWord", aFrameWithoutAModulePrintsOnlyTheWord},
        {"theCallPathMatchesTheErrorPosition", theCallPathMatchesTheErrorPosition},
    };

    int failed = 0;
    for (const auto& [name, fn] : tests) {
        try {
            fn();
            std::cout << "  ok   " << name << "\n";
        } catch (const std::exception& e) {
            failed++;
            std::cout << "  FAIL " << name << "\n";
            std::cout << "       " << e.what() << "\n";
        }
    }

    const int total = static_cast<int>(std::size(tests));
    std::cout << "\n" << (total - failed) << "/" << total << " CLI error format tests passed\n";
    return failed == 0 ? 0 : 1;
}
