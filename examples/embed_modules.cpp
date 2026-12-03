// Compile modules from memory, select their public API, and inspect private state.
// No filesystem access is used by the embedded import resolver.

#include <iostream>
#include <stdexcept>
#include <string>
#include <unordered_map>

#include "EzEngine.h"
#include "EzRuntime.h"

namespace {
    int requireInt(const StackValue& value) {
        if (!std::holds_alternative<int>(value)) {
            throw std::runtime_error("example expected an integer");
        }
        return std::get<int>(value);
    }

    void requireOk(const EzCallResult& result, const std::string& operation) {
        if (!result.ok) {
            throw std::runtime_error(operation + ": " +
                (result.error ? result.error->message : "unknown script error"));
        }
    }
}

int main() {
    try {
        const std::unordered_map<std::string, std::string> files = {
            {"counter.ez", R"(
export { increment, reads }

0 var count

word increment 1
    @count + dup ! count
end

word reads 0
    @count
end

word private-reset 0
    0 ! count
end
)"},
            {"audit.ez", R"(
export { audit-reads }

0 var audit-count

word audit-reads 0
    @audit-count
end
)"}
        };

        EzEngine engine(EzEngineConfig{
            .nativeRegistrars = {},
            .importResolver = [&files](const std::string& fromModule, const std::string& importPath) {
                std::cout << "resolve " << fromModule << " -> " << importPath << '\n';
                const auto file = files.find(importPath);
                if (file == files.end()) {
                    throw std::runtime_error("module not found: " + importPath);
                }

                // moduleName is the include-once and environment identity key.
                return EzLoadedModule{.moduleName = importPath, .source = file->second};
            }
        });

        const auto program = engine.compile(R"(
import { increment, reads } from "counter.ez"

word run-counter 0
    2 increment
    3 increment
    reads
end

; A trailing include must not leave the host call context in audit.ez.
import { audit-reads } from "audit.ez"
)", "app.ez");

        // The example intentionally uses one name in two modules. Host-side
        // module-qualified calls can address either definition explicitly.
        EzRuntime runtime = engine.createRuntime(program);
        requireOk(runtime.pcallInitialize(), "initialize");
        requireOk(runtime.pcallWord("run-counter"), "run counter");

        const auto count = runtime.pcallWordInModule("counter.ez", "reads");
        const auto audit = runtime.pcallWordInModule("audit.ez", "audit-reads");
        requireOk(count, "read counter");
        requireOk(audit, "read audit");

        std::cout << "counter = " << requireInt(count.values.at(0)) << '\n';
        std::cout << "audit = " << requireInt(audit.values.at(0)) << '\n';

        // Export restrictions apply to script imports. The host can still
        // inspect the module's own environment for diagnostics or integration.
        const auto environment = runtime.moduleEnvironment("counter.ez");
        if (!environment || !environment->table) {
            throw std::runtime_error("counter module environment is missing");
        }
        std::cout << "private module binding count = " << requireInt(*environment->table->entries.at(EzTableKey{"count"})) << '\n';
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "embed_modules: " << e.what() << '\n';
        return 1;
    }
}
