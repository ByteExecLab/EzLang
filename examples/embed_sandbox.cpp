// Protect a host from script failures and runaway execution.
// Prefer pcallInitialize/pcallWord at the host boundary: failures become data.

#include <iostream>
#include <stdexcept>
#include <string>

#include "EzEngine.h"
#include "EzRuntime.h"

namespace {
    void printResult(const std::string& label, const EzCallResult& result) {
        std::cout << label << ": ";
        if (result.ok) {
            std::cout << "ok";
            for (const auto& value : result.values) {
                if (std::holds_alternative<int>(value)) {
                    std::cout << ' ' << std::get<int>(value);
                }
            }
            std::cout << '\n';
            return;
        }

        if (!result.error) {
            std::cout << "failed without error details\n";
            return;
        }

        const auto& error = *result.error;
        std::cout << error.message << " [" << error.location.module << ':'
                  << error.location.line << ':' << error.location.column << "]\n";
    }
}

int main() {
    try {
        EzEngine engine;
        const auto program = engine.compile(R"(
word safe-add 2
    +
end

word fail-now 0
    missing-word
end

word spin-forever 0
    while 1 do
    end
end
)", "untrusted-plugin.ez");

        bool cancel = false;
        EzRuntime runtime = engine.createRuntime(program, EzRuntimeLimits{
            .instructionBudget = 100,
            .maxCallDepth = 16,
            .cancelRequested = [&cancel] { return cancel; },
            .maxStackDepth = 64,
            .maxTableEntries = 32,
            .maxStringBytes = 1024,
            .maxAllocationBudget = 100
        });

        // A host could set cancel from its own cancellation mechanism. The
        // interpreter checks this callback between instructions.
        (void)cancel;

        printResult("initialize", runtime.pcallInitialize());
        printResult("safe-add(20, 22)", runtime.pcallWord("safe-add", {StackValue{20}, StackValue{22}}));
        printResult("fail-now()", runtime.pcallWord("fail-now"));
        printResult("spin-forever()", runtime.pcallWord("spin-forever"));

        // Each protected call gets a fresh instruction/allocation budget, so a
        // rejected operation does not terminate the process or poison the host.
        printResult("safe-add after failure", runtime.pcallWord("safe-add", {StackValue{1}, StackValue{2}}));
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "embed_sandbox host error: " << e.what() << '\n';
        return 1;
    }
}
