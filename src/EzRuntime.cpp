#include "EzError.h"
#include "EzRuntime.h"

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
                     EzHostIo hostIo)
    : m_program(program),
      m_globalEnv(std::make_shared<EzEnvironment>()),
      m_interpreter(m_program.tokens, Stack{}, m_program.source, m_program.moduleName, m_globalEnv, m_program.modules,
                    EzModuleVisibility{.imports = m_program.moduleImports, .exports = m_program.moduleExports}),
      m_limits(std::move(limits)),
      m_hostIo(std::move(hostIo)) {
    m_interpreter.setHostIo(m_hostIo);

    for (const auto& registrar : registrars) {
        registrar(m_interpreter);
    }

    applyRuntimeLimits();
}

void EzRuntime::setHostIo(EzHostIo hostIo) {
    m_hostIo = std::move(hostIo);
    m_interpreter.setHostIo(m_hostIo);
}

const EzHostIo& EzRuntime::hostIo() const {
    return m_hostIo;
}

void EzRuntime::initialize() {
    if (m_initialized) {
        return;
    }

    prepareExecution();
    m_interpreter.execute();
    m_interpreter.resetModuleContext();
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
}

void EzRuntime::registerHostFunction(const std::string& name, const int arity, EzHostFunction fn) {
    m_interpreter.registerHostFunction(name, arity, std::move(fn));
}

void EzRuntime::pushUserData(std::shared_ptr<void> handle, std::string typeName) {
    m_interpreter.pushUserData(std::move(handle), std::move(typeName));
}

void EzRuntime::setRuntimeLimits(EzRuntimeLimits limits) {
    m_limits = std::move(limits);
    applyRuntimeLimits();
}

bool EzRuntime::hasWord(const std::string& name) const {
    return m_initialized && m_interpreter.hasWord(name);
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
    return m_initialized && m_interpreter.hasWordInModule(moduleName, name);
}

std::vector<StackValue> EzRuntime::callWordInModule(const std::string& moduleName,
                                                    const std::string& name,
                                                    const std::vector<StackValue>& args) {
    if (!m_initialized) {
        initialize();
    }
    prepareExecution();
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
}
