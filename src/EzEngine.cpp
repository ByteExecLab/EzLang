//
// Created by marek on 3/27/2026.
//

#include "EzEngine.h"

#include <algorithm>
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

            // A bare `\r` is a line break too. Tokens are positioned by a
            // tokenizer that counts it as one, so the masking has to agree, or
            // a CRLF module loses its last line and its columns drift.
            if (c == '\r') {
                ++lineNumber;
                continue;
            }

            if (includeLines.contains(lineNumber)) {
                c = ' ';
            }
        }

        return source;
    }

    /**
     * A module's tokens with its `import` directives spliced in.
     *
     * The module's own tokens are already in the order it was written, so this
     * does not walk a cursor across them. It reads them once, copying each to
     * the output, and where a directive line starts it drops that line and
     * recurses into the imported module instead. There is no second cursor and
     * no line arithmetic to keep in step: a directive is a line to drop, and
     * the import takes its place.
     *
     * Lines are compared rather than token positions because that is all the
     * loader records, and masking has already blanked the directive's text, so
     * a line that holds a directive holds nothing else.
     */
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
        // Every directive of this module, in source order, so one pass over the
        // tokens can meet them all.
        std::vector<const EzModuleImport*> directives;
        directives.reserve(module.imports.size());
        for (const auto& import : module.imports) {
            directives.push_back(&import);
        }
        std::sort(directives.begin(), directives.end(),
                  [](const EzModuleImport* a, const EzModuleImport* b) {
                      return a->line < b->line;
                  });

        // One pass over the module's own tokens. A directive's line is
        // dropped where it sits and the imported module is spliced in its
        // place; every other token is copied through in the order it was
        // written. The cursor only ever moves forward, so nothing can be
        // emitted twice.
        std::size_t nextDirective = 0;
        std::size_t index = 0;
        while (index < tokens.size()) {
            const Token& token = tokens[index];

            if (nextDirective < directives.size() &&
                directives[nextDirective]->line <= token.line) {
                const EzModuleImport& directive = *directives[nextDirective++];

                while (index < tokens.size() && tokens[index].line == directive.line) {
                    ++index;
                }

                appendModuleTokens(directive.moduleIndex, graph, moduleTokens, emitted, output);
                continue;
            }

            if (token.line != module.exportLine) {
                output.push_back(token);
            }
            ++index;
        }

        // A directive can sit below every token the module has - the module's
        // code ends and the import follows. It still has to be spliced in, or
        // its words never reach the program.
        for (; nextDirective < directives.size(); ++nextDirective) {
            appendModuleTokens(directives[nextDirective]->moduleIndex, graph, moduleTokens, emitted,
                               output);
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
    } catch (const std::exception& e) {
        // resolveModuleGraph failures are load errors; tokenizer failures are
        // tokenize errors. Either way the host gets a structured EzError, never
        // a bare std::runtime_error. A failure that already knows where it
        // happened (a resolver's refusal, reported at the directive) is passed
        // through; only a positionless one is given the root module.
        if (const auto* structured = dynamic_cast<const EzException*>(&e)) {
            throw;
        }

        throw EzException(EzError{
            .phase = EzErrorPhase::Load,
            .message = e.what(),
            .module = root.moduleName
        });
    }

    std::unordered_set<size_t> emitted;
    std::vector<Token> tokens;
    appendModuleTokens(graph.rootIndex, graph, moduleTokens, emitted, tokens);

    try {
        Interpreter::validateBlocks(tokens);
    } catch (const EzException&) {
        // validateBlocks reports the phase, module, line and column itself.
        throw;
    } catch (const std::exception& e) {
        throw EzException(EzError{
            .phase = EzErrorPhase::Parse,
            .message = e.what(),
            .module = root.moduleName, .line = 0, .column = 0,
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
    runVm(program, EzRuntimeLimits{}, m_config.hostIo);
}

void EzEngine::runVm(const EzCompiledProgram& program, EzHostIo hostIo) const {
    runVm(program, EzRuntimeLimits{}, std::move(hostIo));
}

void EzEngine::runVm(const EzCompiledProgram& program, const EzRuntimeLimits& limits) const {
    runVm(program, limits, m_config.hostIo);
}

void EzEngine::runVm(const EzCompiledProgram& program, const EzRuntimeLimits& limits,
                     EzHostIo hostIo) const {
    try {
        // The natives belong to the interpreter, so the VM is given one to run
        // them against. It is built the same way a run would build it, and
        // never has a script of its own: it exists only to hold the natives and
        // the stack a native reads and writes.
        EzRuntime runtime = createRuntime(program, limits, hostIo);

        auto bytecode = compiler::compileToBytecode(program.tokens,
                                                    runtime.rawInterpreter().nativeWordNames(),
                                                    program.moduleImports,
                                                    program.moduleExports);

        VM vm(std::move(bytecode), std::move(hostIo), program.moduleName);
        vm.setRuntimeLimits(limits);
        vm.setNativeHost(runtime.rawInterpreter());
        vm.setNativeLookup([](Interpreter& host, const std::string& name) {
            host.invokeNativeWordByName(name);
            return ControlSignal::None;
        });
        vm.run();
    } catch (const EzException&) {
        throw;
    } catch (const std::exception& e) {
        // The VM and the bytecode compiler only ever throw std::runtime_error;
        // promote them so callers of runVm see the same structured contract as
        // the interpreter path.
        throw toEzException(e, program.moduleName, EzErrorPhase::Runtime);
    }
}
