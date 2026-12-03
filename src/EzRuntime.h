#ifndef EZLANG_EZRUNTIME_H
#define EZLANG_EZRUNTIME_H

#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "EzEngine.h"
#include "EzError.h"
#include "EzHostIo.h"
#include "Interpreter.h"

struct EzRuntimeLimits {
    size_t instructionBudget = std::numeric_limits<size_t>::max();
    size_t maxCallDepth = 256;
    std::function<bool()> cancelRequested;
    size_t maxStackDepth = 1024;
    size_t maxTableEntries = 10000;
    size_t maxStringBytes = 1024 * 1024; // 1 MiB per string
    size_t maxAllocationBudget = 100000; // aggregate per initialize/call cycle
};

struct EzCallResult {
    bool ok = false;
    std::vector<StackValue> values;
    std::optional<EzError> error;
};

class EzRuntime {
public:
    EzRuntime(const EzCompiledProgram& program,
              std::vector<EzNativeRegistrar> registrars = {},
              EzRuntimeLimits limits = {},
              EzHostIo hostIo = {});

    /**
     * Runs the program's top-level code.
     *
     * Runs it once: a second call is a no-op, so a host may call it from
     * anywhere. Throws `EzException` on failure.
     */
    void initialize();

    /**
     * The whole program, top level included, with the error returned as data.
     *
     * This is the protected form of "run this script": `initialize()` for the
     * top-level code, then whatever the host does with `pcallWord`. Nothing is
     * thrown, not even a failure that is not an `EzException`.
     */
    EzCallResult pcallRun();

    /**
     * The same, with the host's text I/O installed first.
     *
     * The convenience an embedding host usually wants: `engine.createRuntime(
     * program).pcallRun(hostIo)` never throws and never needs a sink set up
     * beforehand.
     */
    EzCallResult pcallRun(EzHostIo hostIo);

    EzCallResult pcallInitialize();
    [[nodiscard]] bool isInitialized() const;

    std::vector<StackValue> callWord(const std::string& name,
                                     const std::vector<StackValue>& args = {});
    EzCallResult pcallWord(const std::string& name,
                           const std::vector<StackValue>& args = {});

    void registerNativeWord(const std::string& name,
                            int arity,
                            std::function<ControlSignal(Interpreter&)> fn);
    void registerHostFunction(const std::string& name, int arity, EzHostFunction fn);
    void pushUserData(std::shared_ptr<void> handle, std::string typeName);

    template <typename T>
    void pushUserData(std::shared_ptr<T> handle, std::string typeName = {}) {
        m_interpreter.pushUserData<T>(std::move(handle), std::move(typeName));
    }

    template <typename T>
    [[nodiscard]] bool isUserData(const StackValue& value, const std::string& expectedType = {}) const {
        return ::isUserData<T>(value, expectedType);
    }

    template <typename T>
    [[nodiscard]] std::shared_ptr<T> getUserData(const StackValue& value,
                                                 const std::string& expectedType = {}) const {
        return ::getUserData<T>(value, expectedType);
    }

    template <typename T>
    void setGlobalUserData(const std::string& name,
                           std::shared_ptr<T> handle,
                           std::string typeName = {},
                           bool isConst = false) {
        setGlobal(name, makeUserDataValue<T>(std::move(handle), std::move(typeName)), isConst);
    }

    template <typename T>
    [[nodiscard]] std::shared_ptr<T> getGlobalUserData(const std::string& name,
                                                       const std::string& expectedType = {}) const {
        return ::getUserData<T>(getGlobal(name), expectedType);
    }

    void setRuntimeLimits(EzRuntimeLimits limits);

    /**
     * Installs the host's text I/O sink (output, input, interactivity).
     *
     * Call it before initialize() so top-level script output reaches the host.
     * Without a sink the runtime writes nothing and installs no sys-* words.
     */
    void setHostIo(EzHostIo hostIo);
    [[nodiscard]] const EzHostIo& hostIo() const;

    [[nodiscard]] bool hasWord(const std::string& name) const;
    [[nodiscard]] bool hasGlobal(const std::string& name) const;
    [[nodiscard]] StackValue getGlobal(const std::string& name) const;
    void setGlobal(const std::string& name, const StackValue& value, bool isConst = false);
    [[nodiscard]] EzEnvironmentPtr globalEnvironment() const;
    [[nodiscard]] EzEnvironmentPtr moduleEnvironment(const std::string& moduleName) const;
    [[nodiscard]] std::vector<std::string> moduleNames() const;
    [[nodiscard]] std::string rootModuleName() const;
    [[nodiscard]] bool hasWordInModule(const std::string& moduleName, const std::string& name) const;
    std::vector<StackValue> callWordInModule(const std::string& moduleName, const std::string& name,
                                             const std::vector<StackValue>& args = {});
    EzCallResult pcallWordInModule(const std::string& moduleName, const std::string& name,
                                   const std::vector<StackValue>& args = {});
    void setGlobalEnvironment(EzEnvironmentPtr env);

    Interpreter& rawInterpreter();
    const Interpreter& rawInterpreter() const;

private:
    /**
     * Runs `body`, turning a failure into an `EzCallResult`.
     *
     * The one place the protected entry points get their error handling, so
     * they all behave the same: an `EzException` keeps its structure, anything
     * else is wrapped and prefixed with what the runtime was doing.
     */
    EzCallResult protect(const std::string& context, const std::function<std::vector<StackValue>()>& body);

    void run();
    void applyRuntimeLimits();
    void prepareExecution();

    EzCompiledProgram m_program;
    EzEnvironmentPtr m_globalEnv;
    Interpreter m_interpreter;
    bool m_initialized = false;
    EzRuntimeLimits m_limits;
    EzHostIo m_hostIo;
};

#endif //EZLANG_EZRUNTIME_H
