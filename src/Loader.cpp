#include "Loader.h"

#include <filesystem>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "EzError.h"

namespace {
    struct IncludeDirective {
        size_t line = 0;
        std::string importPath;
        bool importAll = false;
        std::vector<std::string> importedNames;
    };

    std::vector<std::string> parseImportedNames(const std::string& text) {
        std::vector<std::string> names;
        std::istringstream input(text);
        std::string name;
        while (std::getline(input, name, ',')) {
            const auto first = name.find_first_not_of(" \t");
            if (first == std::string::npos) {
                continue;
            }
            const auto last = name.find_last_not_of(" \t");
            names.push_back(name.substr(first, last - first + 1));
        }
        return names;
    }

    [[noreturn]] void throwLoadError(const std::string& message, const std::string& module, size_t line = 0, size_t column = 0, const std::string& snippet = {}) {
        throw EzException(EzError{
            .phase = EzErrorPhase::Load,
            .message = message,
            .module = module, .line = line, .column = column,
            .snippet = snippet
        });
    }

    std::vector<IncludeDirective> parseIncludeDirectives(EzModuleNode& module) {
        std::vector<IncludeDirective> directives;

        std::istringstream input(module.source);
        std::string line;
        size_t lineNumber = 0;

        while (std::getline(input, line)) {
            ++lineNumber;

            std::string trimmed = line;
            trimmed.erase(0, trimmed.find_first_not_of(" \t"));

            if (trimmed.empty() || (trimmed[0] != '#' && trimmed.rfind("import", 0) != 0 && trimmed.rfind("export", 0) != 0)) {
                continue;
            }

            bool importAll = true;
            std::vector<std::string> importedNames;
            if (trimmed.rfind("export", 0) == 0 && (trimmed.size() == 6 || trimmed[6] == ' ' || trimmed[6] == '\t' || trimmed[6] == '{')) {
                const auto open = trimmed.find('{');
                const auto close = trimmed.find('}', open == std::string::npos ? 0 : open + 1);
                if (module.exportLine != 0 || open == std::string::npos || close == std::string::npos) {
                    throwLoadError("Malformed or duplicate export directive; expected export { name, ... }", module.moduleName, lineNumber, 1, "    " + line + "\n    ^\n");
                }
                module.exports = parseImportedNames(trimmed.substr(open + 1, close - open - 1));
                module.exportLine = lineNumber;
                if (module.exports.empty()) {
                    throwLoadError("Export directive must name at least one binding", module.moduleName, lineNumber, 1, "    " + line + "\n    ^\n");
                }
                continue;
            }
            if (trimmed.rfind("import", 0) == 0 && (trimmed.size() == 6 || trimmed[6] == ' ' || trimmed[6] == '\t' || trimmed[6] == '{')) {
                const auto open = trimmed.find('{');
                const auto close = trimmed.find('}', open == std::string::npos ? 0 : open + 1);
                if (open == std::string::npos || close == std::string::npos || trimmed.find("from", close + 1) == std::string::npos) {
                    throwLoadError("Malformed import directive; expected import { name, ... } from \"module\"", module.moduleName, lineNumber, 1, "    " + line + "\n    ^\n");
                }
                importedNames = parseImportedNames(trimmed.substr(open + 1, close - open - 1));
                if (importedNames.empty()) {
                    throwLoadError("Import directive must name at least one binding", module.moduleName, lineNumber, 1, "    " + line + "\n    ^\n");
                }
                importAll = false;
                trimmed = trimmed.substr(close + 1);
                const auto from = trimmed.find("from");
                trimmed = trimmed.substr(from + 4);
            } else if (trimmed.empty() || trimmed[0] != '#') {
                continue;
            }

            const auto firstQuote = trimmed.find('"');
            const auto secondQuote = firstQuote == std::string::npos
                ? std::string::npos
                : trimmed.find('"', firstQuote + 1);

            if (firstQuote == std::string::npos || secondQuote == std::string::npos) {
                throwLoadError(
                    "Malformed include directive",
                    module.moduleName,
                    lineNumber,
                    1,
                    "    " + line + "\n    ^\n"
                );
            }

            directives.push_back(IncludeDirective{
                .line = lineNumber,
                .importPath = trimmed.substr(firstQuote + 1, secondQuote - firstQuote - 1),
                .importAll = importAll,
                .importedNames = std::move(importedNames)
            });
        }

        return directives;
    }

    class ModuleGraphBuilder {
    public:
        ModuleGraphBuilder(const EzImportResolver& resolver, EzModuleGraph& graph)
            : m_resolver(resolver), m_graph(graph) {}

        size_t addModule(const EzLoadedModule& module) {
            if (m_activeStack.contains(module.moduleName)) {
                throwLoadError("Detected recursive include of file: " + module.moduleName, module.moduleName);
            }

            if (const auto existing = m_moduleIndices.find(module.moduleName); existing != m_moduleIndices.end()) {
                return existing->second;
            }

            const size_t moduleIndex = m_graph.modules.size();
            m_moduleIndices.emplace(module.moduleName, moduleIndex);
            m_activeStack.insert(module.moduleName);

            m_graph.modules.push_back(EzModuleNode{
                .moduleName = module.moduleName,
                .source = module.source,
                .imports = {},
                .exportLine = 0,
                .exports = {}
            });

            for (const auto& directive : parseIncludeDirectives(m_graph.modules[moduleIndex])) {
                if (!m_resolver) {
                    throwLoadError(
                        "No import resolver configured for include: " + directive.importPath,
                        module.moduleName,
                        directive.line,
                        1,
                        "    #" + std::string("\"") + directive.importPath + "\"\n    ^\n"
                    );
                }

                // A resolver that throws is refusing or failing to provide a
                // module: report it at the directive that asked, so the host's
                // own reason reaches the error with a position a host can show.
                EzLoadedModule imported;
                try {
                    imported = m_resolver(module.moduleName, directive.importPath);
                } catch (const EzException&) {
                    throw;
                } catch (const std::exception& e) {
                    throwLoadError(
                        e.what(),
                        module.moduleName,
                        directive.line,
                        1,
                        "    #" + std::string("\"") + directive.importPath + "\"\n    ^\n"
                    );
                }

                if (imported.moduleName.empty()) {
                    throwLoadError(
                        "Import resolver returned an empty module name for: " + directive.importPath,
                        module.moduleName,
                        directive.line,
                        1,
                        "    #" + std::string("\"") + directive.importPath + "\"\n    ^\n"
                    );
                }

                const size_t importedIndex = addModule(imported);
                m_graph.modules[moduleIndex].imports.push_back(EzModuleImport{
                    .line = directive.line,
                    .moduleIndex = importedIndex,
                    .importPath = directive.importPath,
                    .importAll = directive.importAll,
                    .importedNames = directive.importedNames
                });
            }

            m_activeStack.erase(module.moduleName);
            return moduleIndex;
        }

    private:
        const EzImportResolver& m_resolver;
        EzModuleGraph& m_graph;
        std::unordered_map<std::string, size_t> m_moduleIndices;
        std::unordered_set<std::string> m_activeStack;
    };

    void appendExpandedModule(const size_t moduleIndex,
                              const EzModuleGraph& graph,
                              std::unordered_set<size_t>& emitted,
                              std::ostringstream& output) {
        if (!emitted.insert(moduleIndex).second) {
            return;
        }

        const EzModuleNode& module = graph.modules[moduleIndex];
        std::istringstream input(module.source);
        std::string line;
        size_t lineNumber = 0;
        size_t importCursor = 0;

        while (std::getline(input, line)) {
            ++lineNumber;

            while (importCursor < module.imports.size() && module.imports[importCursor].line < lineNumber) {
                ++importCursor;
            }

            if (importCursor < module.imports.size() && module.imports[importCursor].line == lineNumber) {
                appendExpandedModule(module.imports[importCursor].moduleIndex, graph, emitted, output);
                output << "\n";
                ++importCursor;
            } else {
                output << line << "\n";
            }
        }
    }
}

EzModuleGraph resolveModuleGraph(const EzLoadedModule& root, const EzImportResolver& resolver) {
    EzModuleGraph graph;
    ModuleGraphBuilder builder(resolver, graph);
    graph.rootIndex = builder.addModule(root);
    return graph;
}

std::string expandIncludes(const EzLoadedModule& root, const EzImportResolver& resolver) {
    const EzModuleGraph graph = resolveModuleGraph(root, resolver);

    std::unordered_set<size_t> emitted;
    std::ostringstream output;
    appendExpandedModule(graph.rootIndex, graph, emitted, output);
    return output.str();
}

std::string resolveImportPath(const std::string& fromModule, const std::string& importPath) {
    const auto baseDir = std::filesystem::path(fromModule).parent_path();
    return std::filesystem::absolute(baseDir / importPath).lexically_normal().string();
}
