#ifndef EZLANG_EZRUNTIME_H
#define EZLANG_EZRUNTIME_H

#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "EzEngine.h"
#include "EzError.h"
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
              EzRuntimeLimits limits = {});

    void initialize();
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
    void setRuntimeLimits(EzRuntimeLimits limits);

    [[nodiscard]] bool hasWord(const std::string& name) const;
    [[nodiscard]] bool hasGlobal(const std::string& name) const;
    [[nodiscard]] StackValue getGlobal(const std::string& name) const;
    void setGlobal(const std::string& name, const StackValue& value, bool isConst = false);
    [[nodiscard]] EzEnvironmentPtr globalEnvironment() const;
    [[nodiscard]] EzEnvironmentPtr moduleEnvironment(const std::string& moduleName) const;
    [[nodiscard]] bool hasWordInModule(const std::string& moduleName, const std::string& name) const;
    std::vector<StackValue> callWordInModule(const std::string& moduleName, const std::string& name,
                                             const std::vector<StackValue>& args = {});
    EzCallResult pcallWordInModule(const std::string& moduleName, const std::string& name,
                                   const std::vector<StackValue>& args = {});
    void setGlobalEnvironment(EzEnvironmentPtr env);

    Interpreter& rawInterpreter();
    const Interpreter& rawInterpreter() const;

private:
    void applyRuntimeLimits();
    void prepareExecution();

    EzCompiledProgram m_program;
    EzEnvironmentPtr m_globalEnv;
    Interpreter m_interpreter;
    bool m_initialized = false;
    EzRuntimeLimits m_limits;
};

#endif //EZLANG_EZRUNTIME_H
