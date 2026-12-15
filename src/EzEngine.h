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
#include "EzRuntimeLimits.h"

class Interpreter;
class EzRuntime;

enum class EzExecutionBackend {
    Interpreter,
    VM
};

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

    /**
     * Resolves `#"path"` and `import { ... } from "path"` for the compiler.
     *
     * Called with the importing module's name and the path as written, and
     * returns that module's name and source text. The engine never opens a
     * file, fetches a URL or knows what a path is: a host serves modules from
     * disk, a bundle, memory, a sandbox or the network, and controls exactly
     * which modules a script can reach.
     *
     * Empty by default, and a program that imports anything then fails with a
     * Load error naming the import. A program with no imports compiles without
     * one.
     */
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

    /**
     * Compiles source text the host already has.
     *
     * No loader is involved for the root module: this is the entry point for a
     * host that keeps scripts in memory or generates them. Imports inside it
     * still go through `importResolver`.
     */
    [[nodiscard]] EzCompiledProgram compile(std::string source, std::string moduleName = "<memory>") const;

    /**
     * Compiles a root module the host has loaded itself.
     *
     * `root.moduleName` is what diagnostics report and what `importResolver`
     * receives as `fromModule`, so it should be a name the host can resolve
     * imports against — a path, a bundle key, whatever its store uses.
     */
    [[nodiscard]] EzCompiledProgram compile(const EzLoadedModule& root) const;
    [[nodiscard]] EzRuntime createRuntime(const EzCompiledProgram& program) const;
    [[nodiscard]] EzRuntime createRuntime(const EzCompiledProgram& program, const EzRuntimeLimits& limits) const;
    [[nodiscard]] EzRuntime createRuntime(const EzCompiledProgram& program,
                                          const EzRuntimeLimits& limits,
                                          EzHostIo hostIo) const;
    [[nodiscard]] EzRuntime createRuntime(const EzCompiledProgram& program,
                                          EzExecutionBackend backend) const;
    [[nodiscard]] EzRuntime createRuntime(const EzCompiledProgram& program,
                                          const EzRuntimeLimits& limits,
                                          EzExecutionBackend backend) const;
    [[nodiscard]] EzRuntime createRuntime(const EzCompiledProgram& program,
                                          const EzRuntimeLimits& limits,
                                          EzHostIo hostIo,
                                          EzExecutionBackend backend) const;

    void runInterpreted(const EzCompiledProgram& program, const EzInterpreterSetup& extraSetup  = {}) const;

    /**
     * Runs the program on the interpreter with an explicit host I/O sink,
     * ignoring the sink configured on the engine.
     */
    void runInterpreted(const EzCompiledProgram& program, EzHostIo hostIo,
                        const EzInterpreterSetup& extraSetup = {}) const;

    void runVm(const EzCompiledProgram& program) const;
    void runVm(const EzCompiledProgram& program, EzHostIo hostIo) const;
    void runVm(const EzCompiledProgram& program, const EzRuntimeLimits& limits) const;
    void runVm(const EzCompiledProgram& program, const EzRuntimeLimits& limits,
               EzHostIo hostIo) const;

private:
    EzEngineConfig m_config;
};


#endif //EZLANG_EZENGINE_H
