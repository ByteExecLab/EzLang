//
// Created by marek on 3/27/2026.
//

#ifndef EZLANG_EZENGINE_H
#define EZLANG_EZENGINE_H
#include <functional>
#include <string>
#include <vector>

#include "EzHostIo.h"
#include "Loader.h"
#include "Tokenizer.h"

class Interpreter;
class EzRuntime;
struct EzRuntimeLimits;

struct EzCompiledProgram {
    std::string moduleName;
    std::string source;
    std::vector<Token> tokens;
    std::vector<EzLoadedModule> modules;
    std::vector<EzModuleLink> moduleImports;
    std::vector<EzModuleExport> moduleExports;
};

using EzNativeRegistrar = std::function<void(Interpreter&)>;
using EzInterpreterSetup = std::function<void(Interpreter&)>;

struct EzEngineConfig {
    std::vector<EzNativeRegistrar> nativeRegistrars;
    EzImportResolver importResolver;

    /**
     * Text I/O handed to every runtime this engine creates.
     *
     * Empty by default: the engine writes nothing and reads nothing, which is
     * what an embedded host wants. A CLI installs the stdio sink here (or on
     * the runtime it creates) so PRINT reaches the terminal.
     */
    EzHostIo hostIo;
};

class EzEngine {
public:
    explicit EzEngine(EzEngineConfig config = {});

    [[nodiscard]] EzCompiledProgram compile(std::string source, std::string moduleName = "<memory>") const;
    [[nodiscard]] EzCompiledProgram compile(const EzLoadedModule& root) const;
    [[nodiscard]] EzRuntime createRuntime(const EzCompiledProgram& program) const;
    [[nodiscard]] EzRuntime createRuntime(const EzCompiledProgram& program, const EzRuntimeLimits& limits) const;
    [[nodiscard]] EzRuntime createRuntime(const EzCompiledProgram& program,
                                          const EzRuntimeLimits& limits,
                                          EzHostIo hostIo) const;

    void runInterpreted(const EzCompiledProgram& program, const EzInterpreterSetup& extraSetup  = {}) const;

    /**
     * Runs the program on the interpreter with an explicit host I/O sink,
     * ignoring the sink configured on the engine.
     */
    void runInterpreted(const EzCompiledProgram& program, EzHostIo hostIo,
                        const EzInterpreterSetup& extraSetup = {}) const;

    void runVm(const EzCompiledProgram& program) const;
    void runVm(const EzCompiledProgram& program, EzHostIo hostIo) const;

private:
    EzEngineConfig m_config;
};


#endif //EZLANG_EZENGINE_H
