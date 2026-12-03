//
// Created by marek on 3/27/2026.
//

#include "EzEngine.h"

#include <cstdlib>
#include <unordered_set>
#include <utility>
#include <vector>

#include "compiler.h"
#include "EzError.h"
#include "Interpreter.h"
#include "EzRuntime.h"
#include "vm.h"

namespace {
    std::string maskIncludeDirectives(const EzModuleNode& module) {
        if (module.imports.empty() && module.exportLine == 0) {
            return module.source;
        }

        std::unordered_set<size_t> includeLines;
        includeLines.reserve(module.imports.size());
        for (const auto& import : module.imports) {
            includeLines.insert(import.line);
        }
        if (module.exportLine != 0) {
            includeLines.insert(module.exportLine);
        }

        std::string source = module.source;
        size_t lineNumber = 1;

        for (char& c : source) {
            if (c == '\n') {
                ++lineNumber;
                continue;
            }

            if (c != '\r' && includeLines.contains(lineNumber)) {
                c = ' ';
            }
        }

        return source;
    }

    void appendModuleTokens(const size_t moduleIndex,
                            const EzModuleGraph& graph,
                            const std::vector<std::vector<Token>>& moduleTokens,
                            std::unordered_set<size_t>& emitted,
                            std::vector<Token>& output) {
        if (!emitted.insert(moduleIndex).second) {
            return;
        }

        const EzModuleNode& module = graph.modules[moduleIndex];
        const std::vector<Token>& tokens = moduleTokens[moduleIndex];
        size_t tokenIndex = 0;

        for (const auto& import : module.imports) {
            while (tokenIndex < tokens.size() && tokens[tokenIndex].line < import.line &&
                   tokens[tokenIndex].line != module.exportLine) {
                output.push_back(tokens[tokenIndex++]);
            }

            appendModuleTokens(import.moduleIndex, graph, moduleTokens, emitted, output);

            while (tokenIndex < tokens.size() && tokens[tokenIndex].line <= import.line) {
                ++tokenIndex;
            }
        }

        while (tokenIndex < tokens.size()) {
            if (tokens[tokenIndex].line != module.exportLine) {
                output.push_back(tokens[tokenIndex]);
            }
            ++tokenIndex;
        }
    }
}

EzEngine::EzEngine(EzEngineConfig config): m_config(std::move(config)) {}

EzCompiledProgram EzEngine::compile(std::string source, std::string moduleName) const {
    return compile(EzLoadedModule{
        .moduleName = std::move(moduleName),
        .source = std::move(source)
    });
}

EzCompiledProgram EzEngine::compile(const EzLoadedModule& root) const {
    EzModuleGraph graph;
    std::vector<std::vector<Token>> moduleTokens;

    try {
        graph = resolveModuleGraph(root, m_config.importResolver);

        moduleTokens.reserve(graph.modules.size());

        for (const auto& module : graph.modules) {
            Tokenizer tokenizer(maskIncludeDirectives(module), module.moduleName);
            moduleTokens.push_back(tokenizer.tokenize());
        }
    } catch (const EzException&) {
        throw;
    } catch (const std::runtime_error& e) {
        throw EzException(EzError{
            .phase = EzErrorPhase::Load,
            .message = e.what(),
            .location = EzSourceLocation{root.moduleName, 0, 0},
            .snippet = {}
        });
    }

    std::unordered_set<size_t> emitted;
    std::vector<Token> tokens;
    appendModuleTokens(graph.rootIndex, graph, moduleTokens, emitted, tokens);

    try {
        Interpreter::validateBlocks(tokens);
    } catch (const EzException&) {
        throw;
    } catch (const std::runtime_error& e) {
        // Block errors already carry module/line/column in the message; mirror
        // them into the structured location so hosts do not have to parse text.
        EzSourceLocation location{root.moduleName, 0, 0};

        const std::string message = e.what();
        if (const auto lineAt = message.find(" at line "); lineAt != std::string::npos) {
            location.line = static_cast<size_t>(std::strtoull(message.c_str() + lineAt + 9, nullptr, 10));

            if (const auto columnAt = message.find(", column ", lineAt); columnAt != std::string::npos) {
                location.column = static_cast<size_t>(std::strtoull(message.c_str() + columnAt + 9, nullptr, 10));
            }

            if (const auto moduleAt = message.find(" in module '", lineAt); moduleAt != std::string::npos) {
                const auto nameBegin = moduleAt + std::string(" in module '").size();
                if (const auto nameEnd = message.find('\'', nameBegin); nameEnd != std::string::npos) {
                    location.module = message.substr(nameBegin, nameEnd - nameBegin);
                }
            }
        }

        throw EzException(EzError{
            .phase = EzErrorPhase::Parse,
            .message = message,
            .location = std::move(location),
            .snippet = {}
        });
    }

    std::vector<EzLoadedModule> modules;
    modules.reserve(graph.modules.size());
    for (const auto& module : graph.modules) {
        modules.push_back(EzLoadedModule{
            .moduleName = module.moduleName,
            .source = module.source
        });
    }

    std::vector<EzModuleExport> moduleExports;
    for (const auto& module : graph.modules) {
        if (module.exportLine != 0) {
            moduleExports.push_back(EzModuleExport{.moduleName = module.moduleName, .names = module.exports});
        }
    }

    std::vector<EzModuleLink> moduleImports;
    for (const auto& module : graph.modules) {
        for (const auto& import : module.imports) {
            moduleImports.push_back(EzModuleLink{
                .fromModule = module.moduleName,
                .importPath = import.importPath,
                .toModule = graph.modules[import.moduleIndex].moduleName,
                .importAll = import.importAll,
                .importedNames = import.importedNames
            });
        }
    }

    return EzCompiledProgram{
        .moduleName = root.moduleName,
        .source = root.source,
        .tokens = std::move(tokens),
        .modules = std::move(modules),
        .moduleImports = std::move(moduleImports),
        .moduleExports = std::move(moduleExports)
    };
}

EzRuntime EzEngine::createRuntime(const EzCompiledProgram& program) const {
    return EzRuntime(program, m_config.nativeRegistrars, EzRuntimeLimits{}, m_config.hostIo);
}

EzRuntime EzEngine::createRuntime(const EzCompiledProgram& program, const EzRuntimeLimits& limits) const {
    return EzRuntime(program, m_config.nativeRegistrars, limits, m_config.hostIo);
}

EzRuntime EzEngine::createRuntime(const EzCompiledProgram& program,
                                  const EzRuntimeLimits& limits,
                                  EzHostIo hostIo) const {
    return EzRuntime(program, m_config.nativeRegistrars, limits, std::move(hostIo));
}

void EzEngine::runInterpreted(const EzCompiledProgram& program,const EzInterpreterSetup& extraSetup) const {
    runInterpreted(program, m_config.hostIo, extraSetup);
}

void EzEngine::runInterpreted(const EzCompiledProgram& program, EzHostIo hostIo,
                              const EzInterpreterSetup& extraSetup) const {
    EzRuntime runtime = createRuntime(program, EzRuntimeLimits{}, std::move(hostIo));

    if (extraSetup) {
        extraSetup(runtime.rawInterpreter());
    }

    runtime.initialize();
}

void EzEngine::runVm(const EzCompiledProgram& program) const {
    runVm(program, m_config.hostIo);
}

void EzEngine::runVm(const EzCompiledProgram& program, EzHostIo hostIo) const {
    auto bytecode = compiler::compileToBytecode(program.tokens);
    VM vm(std::move(bytecode), std::move(hostIo));
    vm.run();
}
