#include "Loader.h"

#include <fstream>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "EzError.h"

namespace {
    struct IncludeDirective {
        size_t line = 0;
        std::string importPath;
    };

    [[noreturn]] void throwLoadError(const std::string& message, const std::string& module, size_t line = 0, size_t column = 0, const std::string& snippet = {}) {
        throw EzException(EzError{
            .phase = EzErrorPhase::Load,
            .message = message,
            .location = EzSourceLocation{module, line, column},
            .snippet = snippet
        });
    }

    std::string readFileText(const std::filesystem::path& path) {
        std::ifstream in(path);
        if (!in) {
            throwLoadError("Could not open source file: " + path.string(), path.string());
        }

        std::ostringstream out;
        out << in.rdbuf();
        return out.str();
    }

    std::vector<IncludeDirective> parseIncludeDirectives(const EzLoadedModule& module) {
        std::vector<IncludeDirective> directives;

        std::istringstream input(module.source);
        std::string line;
        size_t lineNumber = 0;

        while (std::getline(input, line)) {
            ++lineNumber;

            std::string trimmed = line;
            trimmed.erase(0, trimmed.find_first_not_of(" \t"));

            if (trimmed.empty() || trimmed[0] != '#') {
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
                .importPath = trimmed.substr(firstQuote + 1, secondQuote - firstQuote - 1)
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
                .imports = {}
            });

            for (const auto& directive : parseIncludeDirectives(module)) {
                if (!m_resolver) {
                    throwLoadError(
                        "No import resolver configured for include: " + directive.importPath,
                        module.moduleName,
                        directive.line,
                        1,
                        "    #" + std::string("\"") + directive.importPath + "\"\n    ^\n"
                    );
                }

                EzLoadedModule imported = m_resolver(module.moduleName, directive.importPath);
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
                    .moduleIndex = importedIndex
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

EzLoadedModule loadModuleFromFilesystem(const std::filesystem::path& path) {
    const auto absPath = std::filesystem::absolute(path);
    return EzLoadedModule{
        .moduleName = absPath.string(),
        .source = readFileText(absPath)
    };
}

EzLoadedModule resolveModuleFromFilesystem(const std::string& fromModule, const std::string& importPath) {
    const auto baseDir = std::filesystem::path(fromModule).parent_path();
    const auto absPath = std::filesystem::absolute(baseDir / importPath);

    return EzLoadedModule{
        .moduleName = absPath.string(),
        .source = readFileText(absPath)
    };
}
