#include "EzError.h"
#include "EzRuntime.h"
#include "compiler.h"

#include <utility>

namespace {
    EzCallResult unexpectedError(const std::string& moduleName, const std::exception& e) {
        return EzCallResult{
            .ok = false,
            .values = {},
            .error = EzError{
                .phase = EzErrorPhase::Runtime,
                .message = e.what(),
                .module = moduleName, .line = 0, .column = 0,
                .snippet = {}
            }
        };
    }
}

EzRuntime::EzRuntime(const EzCompiledProgram& program,
                     std::vector<EzNativeRegistrar> registrars,
                     EzRuntimeLimits limits,
                     EzHostIo hostIo,
                     EzExecutionBackend backend)
    : m_program(program),
      m_globalEnv(std::make_shared<EzEnvironment>()),
      m_interpreter(m_program.tokens, Stack{}, m_program.source, m_program.moduleName, m_globalEnv, m_program.modules,
                    EzModuleVisibility{.imports = m_program.moduleImports, .exports = m_program.moduleExports}),
      m_limits(std::move(limits)),
      m_hostIo(std::move(hostIo)),
      m_backend(backend) {
    m_interpreter.setHostIo(m_hostIo);

    for (const auto& registrar : registrars) {
        registrar(m_interpreter);
    }

    applyRuntimeLimits();
}

void EzRuntime::setHostIo(EzHostIo hostIo) {
    m_hostIo = std::move(hostIo);
    m_interpreter.setHostIo(m_hostIo);
    if (m_vm) {
        m_vm->setHostIo(m_hostIo);
    }
}

const EzHostIo& EzRuntime::hostIo() const {
    return m_hostIo;
}

void EzRuntime::initialize() {
    if (m_initialized) {
        return;
    }

    prepareExecution();
    if (m_backend == EzExecutionBackend::VM) {
        ensureVm();
        syncGlobalsToVm();
        m_vm->run();
        syncGlobalsFromVm();
    } else {
        m_interpreter.execute();
        m_interpreter.resetModuleContext();
    }
    m_initialized = true;
}

void EzRuntime::run() {
    initialize();
}

EzCallResult EzRuntime::protect(const std::string& context, const std::function<std::vector<StackValue>()>& body) {
    try {
        return EzCallResult{
            .ok = true,
            .values = body(),
            .error = std::nullopt
        };
    } catch (const EzException& e) {
        return EzCallResult{
            .ok = false,
            .values = {},
            .error = e.error()
        };
    } catch (const std::exception& e) {
        // Anything below the engine's own wrapping: still data, never a throw,
        // and it names the runtime call that failed.
        EzCallResult result = unexpectedError(m_program.moduleName, e);
        result.error->message = context + ": " + result.error->message;
        return result;
    }
}

EzCallResult EzRuntime::pcallInitialize() {
    return protect("initializing '" + m_program.moduleName + "'", [this] {
        initialize();
        return std::vector<StackValue>{};
    });
}

EzCallResult EzRuntime::pcallRun() {
    return protect("running '" + m_program.moduleName + "'", [this] {
        run();
        return std::vector<StackValue>{};
    });
}

EzCallResult EzRuntime::pcallRun(EzHostIo hostIo) {
    setHostIo(std::move(hostIo));
    return pcallRun();
}

bool EzRuntime::isInitialized() const {
    return m_initialized;
}

std::vector<StackValue> EzRuntime::callWord(const std::string& name,
                                            const std::vector<StackValue>& args) {
    if (!m_initialized) {
        initialize();
    }

    prepareExecution();
    if (m_backend == EzExecutionBackend::VM) {
        ensureVm();
        syncGlobalsToVm();
        try {
            auto result = m_vm->callWord(name, args);
            syncGlobalsFromVm();
            return result;
        } catch (...) {
            // Keep globals in sync on errors too where possible.
            try { syncGlobalsFromVm(); } catch (...) {}
            throw;
        }
    }
    return m_interpreter.callWord(name, args);
}

EzCallResult EzRuntime::pcallWord(const std::string& name,
                                  const std::vector<StackValue>& args) {
    return protect("calling '" + name + "'", [this, &name, &args] {
        return callWord(name, args);
    });
}

void EzRuntime::registerNativeWord(const std::string& name,
                                   const int arity,
                                   std::function<ControlSignal(Interpreter&)> fn) {
    m_interpreter.registerNativeWord(name, arity, std::move(fn));
    if (!m_initialized) {
        m_vm.reset();
    }
}

void EzRuntime::registerHostFunction(const std::string& name, const int arity, EzHostFunction fn) {
    m_interpreter.registerHostFunction(name, arity, std::move(fn));
    if (!m_initialized) {
        m_vm.reset();
    }
}

void EzRuntime::pushUserData(std::shared_ptr<void> handle, std::string typeName) {
    m_interpreter.pushUserData(std::move(handle), std::move(typeName));
}

void EzRuntime::setRuntimeLimits(EzRuntimeLimits limits) {
    m_limits = std::move(limits);
    applyRuntimeLimits();
    if (m_vm) {
        m_vm->setRuntimeLimits(m_limits);
    }
}

bool EzRuntime::hasWord(const std::string& name) const {
    if (!m_initialized) return false;
    if (m_backend == EzExecutionBackend::VM) {
        return m_vm && m_vm->hasNamedWord(name);
    }
    return m_interpreter.hasWord(name);
}

bool EzRuntime::hasGlobal(const std::string& name) const {
    return m_interpreter.hasGlobal(name);
}

EzEnvironmentPtr EzRuntime::moduleEnvironment(const std::string& moduleName) const {
    return m_interpreter.moduleEnvironment(moduleName);
}

std::vector<std::string> EzRuntime::moduleNames() const {
    return m_interpreter.moduleNames();
}

std::string EzRuntime::rootModuleName() const {
    return m_interpreter.rootModuleName();
}

StackValue EzRuntime::getGlobal(const std::string& name) const {
    return m_interpreter.getGlobal(name);
}

void EzRuntime::setGlobal(const std::string& name, const StackValue& value, const bool isConst) {
    m_interpreter.setGlobal(name, value, isConst);
}

EzEnvironmentPtr EzRuntime::globalEnvironment() const {
    return m_globalEnv;
}

bool EzRuntime::hasWordInModule(const std::string& moduleName, const std::string& name) const {
    if (!m_initialized) return false;
    if (m_backend == EzExecutionBackend::VM) {
        return m_vm && m_vm->hasNamedWordInModule(moduleName, name);
    }
    return m_interpreter.hasWordInModule(moduleName, name);
}

std::vector<StackValue> EzRuntime::callWordInModule(const std::string& moduleName,
                                                    const std::string& name,
                                                    const std::vector<StackValue>& args) {
    if (!m_initialized) {
        initialize();
    }
    prepareExecution();
    if (m_backend == EzExecutionBackend::VM) {
        ensureVm();
        syncGlobalsToVm();
        try {
            auto result = m_vm->callWordInModule(moduleName, name, args);
            syncGlobalsFromVm();
            return result;
        } catch (...) {
            try { syncGlobalsFromVm(); } catch (...) {}
            throw;
        }
    }
    return m_interpreter.callWordInModule(moduleName, name, args);
}

EzCallResult EzRuntime::pcallWordInModule(const std::string& moduleName,
                                          const std::string& name,
                                          const std::vector<StackValue>& args) {
    return protect("calling '" + name + "' in '" + moduleName + "'", [this, &moduleName, &name, &args] {
        return callWordInModule(moduleName, name, args);
    });
}

void EzRuntime::setGlobalEnvironment(EzEnvironmentPtr env) {
    if (m_initialized) {
        throw EzRuntimeFailure("[EZRUNTIME][ERROR]: Cannot replace the global environment after initialization");
    }
    if (!env) {
        throw EzRuntimeFailure("[EZRUNTIME][ERROR]: Global environment cannot be null");
    }
    if (!env->table) {
        env->table = std::make_shared<EzTable>();
    }

    m_globalEnv = std::move(env);
    m_interpreter.setGlobalEnvironment(m_globalEnv);
}

Interpreter& EzRuntime::rawInterpreter() {
    return m_interpreter;
}

const Interpreter& EzRuntime::rawInterpreter() const {
    return m_interpreter;
}

void EzRuntime::applyRuntimeLimits() {
    m_interpreter.setRuntimeLimits(
        m_limits.instructionBudget,
        m_limits.maxCallDepth,
        m_limits.cancelRequested,
        m_limits.maxStackDepth,
        m_limits.maxTableEntries,
        m_limits.maxStringBytes,
        m_limits.maxAllocationBudget,
        m_limits.maxJsonDepth
    );
}

void EzRuntime::prepareExecution() {
    applyRuntimeLimits();
    m_interpreter.resetRuntimeCounters();
    if (m_vm) {
        m_vm->setRuntimeLimits(m_limits);
        m_vm->resetRuntimeCounters();
    }
}

void EzRuntime::ensureVm() {
    if (m_vm) {
        return;
    }

    m_vmProgram = compiler::compileToBytecode(
        m_program.tokens,
        m_interpreter.nativeWordNames(),
        m_program.moduleImports,
        m_program.moduleExports);

    m_vm = std::make_unique<VM>(m_vmProgram, m_hostIo, m_program.moduleName);
    m_vm->setRuntimeLimits(m_limits);
    m_vm->setNativeHost(m_interpreter);
    m_vm->setNativeLookup([](Interpreter& host, const std::string& name) {
        host.invokeNativeWordByName(name);
        return ControlSignal::None;
    });
}

void EzRuntime::syncGlobalsToVm() {
    if (!m_vm) return;

    const auto names = m_vm->modules();
    for (std::size_t i = 0; i < names.size(); ++i) {
        auto& globals = m_vm->moduleGlobals(i);
        auto& consts = m_vm->moduleConstNames(i);
        globals.clear();
        consts.clear();

        EzEnvironmentPtr env = m_interpreter.moduleEnvironment(names[i]);
        if (env && env->table) {
            for (const auto& [key, value] : env->table->entries) {
                if (const auto* name = std::get_if<std::string>(&key.value)) {
                    if (value) globals[*name] = *value;
                }
            }
            consts = env->constNames;
        }
    }

    // Make host-injected globals visible in root module (VM resolves from root).
    const std::string root = m_program.moduleName;
    const auto names2 = m_vm->modules();
    for (std::size_t i = 0; i < names2.size(); ++i) {
        if (names2[i] != root) continue;
        auto& globals = m_vm->moduleGlobals(i);
        if (m_globalEnv && m_globalEnv->table) {
            for (const auto& [key, value] : m_globalEnv->table->entries) {
                if (const auto* name = std::get_if<std::string>(&key.value)) {
                    if (value) {
                        globals[*name] = *value;
                        if (m_globalEnv->constNames.contains(*name)) {
                            m_vm->moduleConstNames(i).insert(*name);
                        }
                    }
                }
            }
        }
        break;
    }
}

void EzRuntime::syncGlobalsFromVm() {
    if (!m_vm) return;

    const auto names = m_vm->modules();
    for (std::size_t i = 0; i < names.size(); ++i) {
        EzEnvironmentPtr env = m_interpreter.moduleEnvironment(names[i]);
        if (!env) continue;
        if (!env->table) env->table = std::make_shared<EzTable>();

        const auto& globals = m_vm->moduleGlobals(i);
        // Update/add values from VM.
        for (const auto& [name, value] : globals) {
            env->table->entries[EzTableKey{name}] = std::make_shared<StackValue>(value);
        }
        // Remove globals that no longer exist? (usually not needed)
        // Keep const names in sync.
        for (const auto& c : m_vm->moduleConstNames(i)) {
            env->constNames.insert(c);
        }
    }

    // Also sync root module globals back to host env for globals that were set there.
    const std::string root = m_program.moduleName;
    const auto names2 = m_vm->modules();
    for (std::size_t i = 0; i < names2.size(); ++i) {
        if (names2[i] != root) continue;
        const auto& globals = m_vm->moduleGlobals(i);
        if (m_globalEnv && m_globalEnv->table) {
            for (const auto& [key, valuePtr] : m_globalEnv->table->entries) {
                if (const auto* name = std::get_if<std::string>(&key.value)) {
                    auto it = globals.find(*name);
                    if (it != globals.end() && valuePtr) {
                        *valuePtr = it->second;
                    }
                }
            }
        }
        break;
    }
}
