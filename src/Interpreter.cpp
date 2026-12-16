#include "Interpreter.h"

#include <algorithm>
#include <functional>
#include <map>
#include <sstream>
#include <utility>
#include <variant>
#include <type_traits>
#include <iomanip> // for std::setw, std::left

#include "EzError.h"
#include "Json.h"
#include "Utils.h"
#include "WhileSyntax.h"
#include "EzBlock.h"

namespace {
    EzEnvironmentPtr findEnvironmentWithBinding(const EzEnvironmentPtr& env, const std::string& name) {
        for (auto current = env; current; current = current->parent) {
            if (!current->table) {
                continue;
            }

            if (current->table->entries.contains(EzTableKey{name})) {
                return current;
            }
        }

        return nullptr;
    }

    std::shared_ptr<StackValue> findEnvironmentBinding(const EzEnvironmentPtr& env, const std::string& name) {
        if (const auto owner = findEnvironmentWithBinding(env, name)) {
            return owner->table->entries.at(EzTableKey{name});
        }

        return {};
    }

    const EzTable& expectTable(const StackValue& value, const char* message) {
        if (!std::holds_alternative<EzTablePtr>(value)) {
            throw std::runtime_error(message);
        }

        const auto& table = std::get<EzTablePtr>(value);
        if (!table) {
            throw std::runtime_error(message);
        }

        return *table;
    }

    EzTable& expectTable(StackValue& value, const char* message) {
        if (!std::holds_alternative<EzTablePtr>(value)) {
            throw std::runtime_error(message);
        }

        const auto& table = std::get<EzTablePtr>(value);
        if (!table) {
            throw std::runtime_error(message);
        }

        return *table;
    }
}

Interpreter::Interpreter(std::vector<Token> tokens,
                         Stack stack,
                         std::string source,
                         std::string moduleName,
                         EzEnvironmentPtr globalEnv,
                         const std::vector<EzLoadedModule>& modules,
                         EzModuleVisibility visibility)
    : m_source(std::move(source)),
      m_stack(std::move(stack)),
      m_tokens(std::move(tokens)),
      m_moduleName(std::move(moduleName)),
      m_globalEnv(std::move(globalEnv)) {

    m_rootModuleName = m_moduleName;

    for (const auto& module : modules) {
        if (!module.moduleName.empty()) {
            m_moduleSources.emplace(module.moduleName, module.source);
        }
    }
    if (!m_moduleSources.contains(m_moduleName)) {
        m_moduleSources.emplace(m_moduleName, m_source);
    }

    if (!m_globalEnv) {
        m_globalEnv = std::make_shared<EzEnvironment>();
    }
    if (!m_globalEnv->table) {
        m_globalEnv->table = std::make_shared<EzTable>();
    }
    m_hostEnv = m_globalEnv;

    const auto ensureModule = [this](const std::string& name, const std::string& sourceText) {
        if (name.empty()) {
            return std::shared_ptr<EzModuleRuntime>{};
        }

        if (const auto existing = m_modules.find(name); existing != m_modules.end()) {
            return existing->second;
        }

        auto state = std::make_shared<EzModuleRuntime>();
        state->name = name;
        state->source = sourceText;
        state->environment = std::make_shared<EzEnvironment>();
        state->environment->parent = m_hostEnv;
        m_modules.emplace(name, state);
        return state;
    };

    for (const auto& module : modules) {
        ensureModule(module.moduleName, module.source);
    }
    ensureModule(m_moduleName, m_source);

    // The module a token belongs to is its tokenizer's module, which is the
    // root for a single-file program but the included module for a token that
    // came from an import. Keep a source per module name so a snippet can be
    // cut from the right text, and let an empty recorded source fall back to
    // the text that module was actually built from.
    for (const auto& [name, state] : m_modules) {
        if (state && !state->source.empty()) {
            m_moduleSources.insert_or_assign(name, state->source);
        }
    }

    for (const auto& link : visibility.imports) {
        const auto from = ensureModule(link.fromModule, {});
        const auto to = ensureModule(link.toModule, {});
        if (from && to) {
            from->imports.push_back(link);
        }
    }

    // Legacy visibility records only carried selected names. Fold them into
    // the link list so lookup has a single source of truth.
    for (const auto& fromEntry : visibility.importedNames) {
        const auto from = ensureModule(fromEntry.first, {});
        if (!from) {
            continue;
        }

        for (const auto& toEntry : fromEntry.second) {
            ensureModule(toEntry.first, {});

            auto link = std::find_if(from->imports.begin(), from->imports.end(),
                                     [&](const EzModuleLink& existing) {
                                         return existing.toModule == toEntry.first;
                                     });
            if (link == from->imports.end()) {
                from->imports.push_back(EzModuleLink{
                    .fromModule = fromEntry.first,
                    .importPath = toEntry.first,
                    .toModule = toEntry.first,
                    .importAll = false,
                    .importedNames = {toEntry.second.begin(), toEntry.second.end()}
                });
                continue;
            }

            // A plain link already exposes every exported name. Only a
            // selective link needs the legacy selected-name list merged in.
            if (!link->importAll) {
                link->importedNames.insert(link->importedNames.end(),
                                           toEntry.second.begin(), toEntry.second.end());
            }
        }
    }

    for (const auto& moduleExport : visibility.exports) {
        const auto target = ensureModule(moduleExport.moduleName, {});
        if (!target) {
            continue;
        }
        target->hasExportList = true;
        target->exports.insert(moduleExport.names.begin(), moduleExport.names.end());
    }

    resetModuleContext();

    // Global frame
    m_frames.emplace_back();

    executionMap = {
        // Stack operations
        // TODO: Move below operations to stack class?
        {
            TokenType::DUP, [this]() {
                consume(TokenType::DUP, "[Error:dup]: Expected DUP operation");
                m_stack.dup();
            }
        },
        {
            TokenType::SWAP, [this]() {
                consume(TokenType::SWAP, "[Error:swap]: Expected SWAP operation");
                m_stack.swap();
            }
        },
        {
            TokenType::DROP, [this]() {
                consume(TokenType::DROP, "[Error:drop]: Expected DROP operation");
                m_stack.drop();
            }
        },
        {
            TokenType::TUCK, [this]() {
                consume(TokenType::TUCK, "[Error:tuck]: Expected TUCK operation");
                m_stack.tuck();
            }
        },
        {
            TokenType::OVER, [this]() {
                consume(TokenType::OVER, "[Error:over]: Expected OVER operation");
                m_stack.over();
            }
        },
        {TokenType::NIP, [this] { executeNip(); }},

        // Binary operations
        {TokenType::ADD, [this]() { executeBinary(TokenType::ADD); }},
        {TokenType::SUB, [this]() { executeBinary(TokenType::SUB); }},
        {TokenType::MUL, [this]() { executeBinary(TokenType::MUL); }},
        {TokenType::DIV, [this]() { executeBinary(TokenType::DIV); }},
        {TokenType::MOD, [this]() { executeBinary(TokenType::MOD); }},

        // Variables
        // {TokenType::CONST, [this]() { executeDefineVariable(); }},
        { TokenType::IDENTIFIER, [this]() { executeIdentifier(); }},

        // Logical Operators
        {TokenType::EQUALS, [this]() { executeLogical(TokenType::EQUALS); }},
        {TokenType::LESS_THAN, [this]() { executeLogical(TokenType::LESS_THAN); }},
        {TokenType::GREATER_THAN, [this]() { executeLogical(TokenType::GREATER_THAN); }},
        {TokenType::LESS_THAN_EQUALS, [this]() { executeLogical(TokenType::LESS_THAN_EQUALS); }},
        {TokenType::GREATER_THAN_EQUALS, [this]() { executeLogical(TokenType::GREATER_THAN_EQUALS); }},
        {TokenType::NOT_EQUALS, [this]() { executeLogical(TokenType::NOT_EQUALS); }},
        {TokenType::ZERO_CHECK, [this]() { executeZeroCheck(); }},

        // Control flow
        {TokenType::IF, [this]() { executeIf(); }},
        {TokenType::WHILE, [this]() { executeWhile(); }},
        {TokenType::FOR, [this]() { executeFor(); }},
        {TokenType::CONTINUE, [this]() { executeContinue(); }},
        {TokenType::BREAK, [this]() { executeBreak(); }},
        {TokenType::RETURN, [this]() { executeReturn(); }},
        {TokenType::QUOTE, [this]() { executeQuote(); }},
        {TokenType::CALL, [this]() { executeCall(); }},
        {TokenType::TRY, [this]() { m_controlSignal = executeTry(); }},
        {TokenType::THROW, [this]() { executeThrow(); }},

        // Utils
        {TokenType::PRINT, [this]() { executePrint(); }},
        {TokenType::TRACE, [this]() { executeTrace(); }},
        {TokenType::WORD, [this]() { executeWordDefinition(); }},

        // Arrays & Structs
        {TokenType::ARRAY_START,  [this]() { executeArrayStart(); }},
        {TokenType::ARRAY_END,    [this]() { executeArrayEnd(); }},
        {TokenType::STRUCT_START, [this]() { executeStructStart(); }},
        {TokenType::STRUCT_END,   [this]() { executeStructEnd(); }},

        {TokenType::ARRAY_LEN,     [this]() { executeArrayLen(); }},
        {TokenType::ARRAY_GET,     [this]() { executeArrayGet(); }},
        {TokenType::ARRAY_SET,     [this]() { executeArraySet(); }},
        {TokenType::STRUCT_GET,    [this]() { executeStructGet(); }},
        {TokenType::STRUCT_SET,    [this]() { executeStructSet(); }},
        {TokenType::STRUCT_ACCESS, [this]() { executeStructAccess(); }},
    };

    registerCollectionWords();
    registerMemoryWords();
    registerJsonWords();
    registerTypeWords();
}

void Interpreter::registerCollectionWords() {
    auto requireKey = [](const StackValue& value, const char* who) -> EzTableKey {
        if (std::holds_alternative<int>(value)) {
            return EzTableKey{std::get<int>(value)};
        }

        if (std::holds_alternative<std::string>(value)) {
            return EzTableKey{std::get<std::string>(value)};
        }

        throw std::runtime_error(std::string(who) + ": expected int or string key");
    };

    // ( table value -- table )
    registerNativeWord("array-push", 2, [](Interpreter& I) -> ControlSignal {
        auto& st = I.stack();
        const StackValue valueV = st.pop();
        StackValue tableV = st.pop();

        auto& table = expectTable(tableV, "[ERROR]: array-push: expected table");

        I.ensureTableCapacity(table.entries.size(), 1, "array-push");
        I.chargeAllocation(1, "array-push");

        int nextIndex = 0;
        for (const auto& [key, _] : table.entries) {
            if (std::holds_alternative<int>(key.value)) {
                const int candidate = std::get<int>(key.value) + 1;
                if (candidate > nextIndex) {
                    nextIndex = candidate;
                }
            }
        }

        table.entries[EzTableKey{nextIndex}] = std::make_shared<StackValue>(valueV);
        st.push(tableV);
        return ControlSignal::None;
    });

    // ( table -- value )
    registerNativeWord("array-pop", 1, [](Interpreter& I) -> ControlSignal {
        auto& st = I.stack();
        StackValue tableV = st.pop();

        auto& table = expectTable(tableV, "[ERROR]: array-pop: expected table");

        int maxIndex = 0;
        bool found = false;
        for (const auto& [key, _] : table.entries) {
            if (!std::holds_alternative<int>(key.value)) {
                continue;
            }

            const int index = std::get<int>(key.value);
            if (!found || index > maxIndex) {
                maxIndex = index;
                found = true;
            }
        }

        if (!found) {
            throw std::runtime_error("[ERROR]: array-pop: array is empty");
        }

        const StackValue value = *table.entries.at(EzTableKey{maxIndex});
        table.entries.erase(EzTableKey{maxIndex});
        st.push(value);
        return ControlSignal::None;
    });

    // ( table index -- table )
    registerNativeWord("array-del", 2, [](Interpreter& I) -> ControlSignal {
        auto& st = I.stack();
        const StackValue indexV = st.pop();
        StackValue tableV = st.pop();

        if (!std::holds_alternative<int>(indexV)) {
            throw std::runtime_error("[ERROR]: array-del: expected int index");
        }

        auto& table = expectTable(tableV, "[ERROR]: array-del: expected table");
        table.entries.erase(EzTableKey{std::get<int>(indexV)});
        st.push(tableV);
        return ControlSignal::None;
    });

    // ( table -- int )
    registerNativeWord("table-len", 1, [](Interpreter& I) -> ControlSignal {
        auto& st = I.stack();
        const StackValue tableV = st.pop();

        const auto& table = expectTable(tableV, "[ERROR]: table-len: expected table");
        st.push(static_cast<int>(table.entries.size()));
        return ControlSignal::None;
    });

    // ( table key -- bool )
    registerNativeWord("table-has", 2, [requireKey](Interpreter& I) -> ControlSignal {
        auto& st = I.stack();
        const StackValue keyV = st.pop();
        const StackValue tableV = st.pop();

        const auto& table = expectTable(tableV, "[ERROR]: table-has: expected table");
        const EzTableKey key = requireKey(keyV, "[ERROR]: table-has");
        st.push(table.entries.contains(key) ? 1 : 0);
        return ControlSignal::None;
    });

    // ( table -- array )
    registerNativeWord("table-keys", 1, [](Interpreter& I) -> ControlSignal {
        auto& st = I.stack();
        const StackValue tableV = st.pop();

        const auto& table = expectTable(tableV, "[ERROR]: table-keys: expected table");

        I.ensureTableCapacity(0, table.entries.size(), "table-keys");
        I.chargeAllocation(table.entries.size(), "table-keys");

        std::vector<EzTableKey> keys;
        keys.reserve(table.entries.size());
        for (const auto& [key, _] : table.entries) {
            keys.push_back(key);
        }

        std::sort(keys.begin(), keys.end(), [](const EzTableKey& a, const EzTableKey& b) {
            const bool aIsInt = std::holds_alternative<int>(a.value);
            const bool bIsInt = std::holds_alternative<int>(b.value);

            if (aIsInt != bIsInt) {
                return aIsInt; // integer keys first
            }

            if (aIsInt) {
                return std::get<int>(a.value) < std::get<int>(b.value);
            }

            return std::get<std::string>(a.value) < std::get<std::string>(b.value);
        });

        std::vector<StackValue> keyValues;
        keyValues.reserve(keys.size());
        for (const auto& key : keys) {
            if (std::holds_alternative<int>(key.value)) {
                keyValues.emplace_back(std::get<int>(key.value));
            } else {
                keyValues.emplace_back(std::get<std::string>(key.value));
            }
        }

        st.push(std::make_shared<EzTable>(std::move(keyValues)));
        return ControlSignal::None;
    });

    // ( table key -- value )  missing key yields nil, like struct-get
    registerNativeWord("table-get", 2, [requireKey](Interpreter& I) -> ControlSignal {
        auto& st = I.stack();
        const StackValue keyV = st.pop();
        StackValue tableV = st.pop();

        const auto& table = expectTable(tableV, "[ERROR]: table-get: expected table");
        const EzTableKey key = requireKey(keyV, "[ERROR]: table-get");

        const auto it = table.entries.find(key);
        st.push(it == table.entries.end() ? StackValue{std::monostate{}} : *it->second);
        return ControlSignal::None;
    });

    // ( table key value -- table )  unlike struct-set, the key may be an int
    registerNativeWord("table-set", 3, [requireKey](Interpreter& I) -> ControlSignal {
        auto& st = I.stack();
        const StackValue valueV = st.pop();
        const StackValue keyV = st.pop();
        StackValue tableV = st.pop();

        auto& table = expectTable(tableV, "[ERROR]: table-set: expected table");
        const EzTableKey key = requireKey(keyV, "[ERROR]: table-set");

        if (!table.entries.contains(key)) {
            I.ensureTableCapacity(table.entries.size(), 1, "table-set");
            I.chargeAllocation(1, "table-set");
        }

        table.entries[key] = std::make_shared<StackValue>(valueV);
        st.push(tableV);
        return ControlSignal::None;
    });

    // ( table -- array )  values in the same order table-keys uses
    registerNativeWord("table-values", 1, [](Interpreter& I) -> ControlSignal {
        auto& st = I.stack();
        StackValue tableV = st.pop();

        const auto& table = expectTable(tableV, "[ERROR]: table-values: expected table");

        I.ensureTableCapacity(0, table.entries.size(), "table-values");
        I.chargeAllocation(table.entries.size(), "table-values");

        std::vector<EzTableKey> keys;
        keys.reserve(table.entries.size());
        for (const auto& [key, _] : table.entries) {
            keys.push_back(key);
        }

        std::sort(keys.begin(), keys.end(), [](const EzTableKey& a, const EzTableKey& b) {
            const bool aIsInt = std::holds_alternative<int>(a.value);
            const bool bIsInt = std::holds_alternative<int>(b.value);

            if (aIsInt != bIsInt) {
                return aIsInt; // integer keys first
            }

            if (aIsInt) {
                return std::get<int>(a.value) < std::get<int>(b.value);
            }

            return std::get<std::string>(a.value) < std::get<std::string>(b.value);
        });

        std::vector<StackValue> values;
        values.reserve(keys.size());
        for (const auto& key : keys) {
            values.push_back(*table.entries.at(key));
        }

        st.push(std::make_shared<EzTable>(std::move(values)));
        return ControlSignal::None;
    });

    // ( table -- table )  shallow copy; the entries are new, the values are shared
    registerNativeWord("table-copy", 1, [](Interpreter& I) -> ControlSignal {
        auto& st = I.stack();
        StackValue tableV = st.pop();

        const auto& table = expectTable(tableV, "[ERROR]: table-copy: expected table");

        I.ensureTableCapacity(0, table.entries.size(), "table-copy");
        I.chargeAllocation(table.entries.size(), "table-copy");

        auto copy = std::make_shared<EzTable>();
        copy->entries = table.entries;
        copy->kind = table.kind;
        st.push(copy);
        return ControlSignal::None;
    });

    // ( table other -- table )  copies other's entries into table and returns it
    registerNativeWord("table-merge", 2, [](Interpreter& I) -> ControlSignal {
        auto& st = I.stack();
        const StackValue otherV = st.pop();
        StackValue tableV = st.pop();

        auto& table = expectTable(tableV, "[ERROR]: table-merge: expected table");
        const auto& other = expectTable(otherV, "[ERROR]: table-merge: expected table to merge in");

        size_t added = 0;
        for (const auto& [key, _] : other.entries) {
            if (!table.entries.contains(key)) {
                ++added;
            }
        }

        I.ensureTableCapacity(table.entries.size(), added, "table-merge");
        I.chargeAllocation(added, "table-merge");

        for (const auto& entry : other.entries) {
            table.entries[entry.first] = entry.second;
        }

        st.push(tableV);
        return ControlSignal::None;
    });

    // ( table key -- table )
    registerNativeWord("table-del", 2, [requireKey](Interpreter& I) -> ControlSignal {
        auto& st = I.stack();
        const StackValue keyV = st.pop();
        StackValue tableV = st.pop();

        auto& table = expectTable(tableV, "[ERROR]: table-del: expected table");
        const EzTableKey key = requireKey(keyV, "[ERROR]: table-del");
        table.entries.erase(key);
        st.push(tableV);
        return ControlSignal::None;
    });
}

void Interpreter::registerMemoryWords() {
    // ( -- arena )
    registerNativeWord("arena-new", 0, [](Interpreter& I) -> ControlSignal {
        I.chargeAllocation(1, "arena-new");
        I.stack().push(StackValue{std::make_shared<EzArena>()});
        return ControlSignal::None;
    });

    // ( arena -- )
    registerNativeWord("arena-free", 1, [](Interpreter& I) -> ControlSignal {
        StackValue arenaV = I.stack().pop();
        const auto arena = EzMemory::requireLiveArena(arenaV, "arena-free");
        arena->live = false;
        std::vector<EzAllocation>().swap(arena->allocations);
        std::vector<StackValue>().swap(arena->cells);
        return ControlSignal::None;
    });

    // ( arena size -- ptr )
    registerNativeWord("alloc", 2, [](Interpreter& I) -> ControlSignal {
        auto& st = I.stack();
        const StackValue sizeV = st.pop();
        StackValue arenaV = st.pop();

        const auto arena = EzMemory::requireLiveArena(arenaV, "alloc");
        if (!std::holds_alternative<int>(sizeV)) {
            throw std::runtime_error("[ERROR]: alloc: expected int size");
        }
        const int size = std::get<int>(sizeV);
        if (size <= 0) {
            throw std::runtime_error("[ERROR]: alloc: size must be positive");
        }

        const auto count = static_cast<size_t>(size);
        I.chargeAllocation(count, "alloc");

        const std::size_t id = arena->nextAllocationId++;
        auto reusable = std::find_if(arena->allocations.begin(), arena->allocations.end(),
                                     [count](const EzAllocation& allocation) {
                                         return !allocation.live && allocation.length >= count;
                                     });
        std::size_t start = 0;
        if (reusable != arena->allocations.end()) {
            // Reusing a dead range gets a fresh id. Pointers that refer to the
            // old allocation therefore remain stale even at the same address.
            start = reusable->start;
            *reusable = EzAllocation{
                .id = id,
                .start = start,
                .length = count,
                .live = true
            };
        } else {
            I.ensureTableCapacity(arena->cells.size(), count, "alloc");
            start = arena->cells.size();
            arena->cells.resize(start + count);
            arena->allocations.push_back(EzAllocation{
                .id = id,
                .start = start,
                .length = count,
                .live = true
            });
        }

        st.push(StackValue{std::make_shared<EzPointer>(EzPointer{
            .arena = arena,
            .allocationId = id,
            .index = start
        })});
        return ControlSignal::None;
    });

    // ( ptr -- )
    registerNativeWord("free", 1, [](Interpreter& I) -> ControlSignal {
        StackValue pointerV = I.stack().pop();
        const auto live = EzMemory::requireLivePointer(pointerV, "free");
        live.allocation->live = false;
        for (std::size_t i = live.allocation->start;
             i < live.allocation->start + live.allocation->length; ++i) {
            live.arena->cells[i] = StackValue{};
        }
        return ControlSignal::None;
    });

    // ( ptr -- value )
    registerNativeWord("load", 1, [](Interpreter& I) -> ControlSignal {
        StackValue pointerV = I.stack().pop();
        const auto live = EzMemory::requireLivePointer(pointerV, "load");
        I.stack().push(live.arena->cells[live.index]);
        return ControlSignal::None;
    });

    // ( ptr value -- ptr )
    registerNativeWord("store", 2, [](Interpreter& I) -> ControlSignal {
        auto& st = I.stack();
        StackValue valueV = st.pop();
        StackValue pointerV = st.pop();
        const auto live = EzMemory::requireLivePointer(pointerV, "store");

        // Arena cells hold scalar values and pointer handles. Rejecting owning
        // containers/arenas prevents scripts from creating reference cycles
        // that would keep managed heaps alive after every external handle is
        // dropped. Pointer handles are safe here because they hold arenas weakly.
        const bool scalarOrPointer =
            std::holds_alternative<std::monostate>(valueV) ||
            std::holds_alternative<int>(valueV) ||
            std::holds_alternative<double>(valueV) ||
            std::holds_alternative<std::string>(valueV) ||
            std::holds_alternative<bool>(valueV) ||
            std::holds_alternative<EzPointerPtr>(valueV);
        if (!scalarOrPointer) {
            throw std::runtime_error("[ERROR]: store: expected scalar or pointer value");
        }

        live.arena->cells[live.index] = std::move(valueV);
        st.push(std::move(pointerV));
        return ControlSignal::None;
    });

    // ( ptr offset -- ptr )
    registerNativeWord("ptr-add", 2, [](Interpreter& I) -> ControlSignal {
        auto& st = I.stack();
        const StackValue offsetV = st.pop();
        StackValue pointerV = st.pop();
        const auto live = EzMemory::requireLivePointer(pointerV, "ptr-add");

        if (!std::holds_alternative<int>(offsetV)) {
            throw std::runtime_error("[ERROR]: ptr-add: expected int offset");
        }

        const long long next = static_cast<long long>(live.index) +
                               static_cast<long long>(std::get<int>(offsetV));
        const long long begin = static_cast<long long>(live.allocation->start);
        const long long end = begin + static_cast<long long>(live.allocation->length);
        if (next < begin || next >= end) {
            throw std::runtime_error("[ERROR]: ptr-add: out of bounds");
        }

        EzPointer pointer = *std::get<EzPointerPtr>(pointerV);
        pointer.index = static_cast<std::size_t>(next);
        st.push(StackValue{std::make_shared<EzPointer>(std::move(pointer))});
        return ControlSignal::None;
    });

    // Type predicates: nil is the null pointer, so `?` is already a null test.
    registerNativeWord("is-arena", 1, [](Interpreter& I) -> ControlSignal {
        const StackValue value = I.stack().pop();
        I.stack().push(std::holds_alternative<EzArenaPtr>(value) ? 1 : 0);
        return ControlSignal::None;
    });

    registerNativeWord("is-pointer", 1, [](Interpreter& I) -> ControlSignal {
        const StackValue value = I.stack().pop();
        I.stack().push(std::holds_alternative<EzPointerPtr>(value) ? 1 : 0);
        return ControlSignal::None;
    });
}

void Interpreter::registerTypeWords() {
    registerHostFunction("is-string", 1, [](const std::vector<StackValue>& args) {
        return std::vector<StackValue>{ std::holds_alternative<std::string>(args[0]) };
    });

    registerHostFunction("is-int", 1, [](const std::vector<StackValue>& args) {
        return std::vector<StackValue>{ std::holds_alternative<int>(args[0]) };
    });

    registerHostFunction("is-float", 1, [](const std::vector<StackValue>& args) {
        return std::vector<StackValue>{ std::holds_alternative<double>(args[0]) };
    });

    registerHostFunction("is-number", 1, [](const std::vector<StackValue>& args) {
        return std::vector<StackValue>{ std::holds_alternative<int>(args[0]) || std::holds_alternative<double>(args[0]) };
    });

    registerHostFunction("is-bool", 1, [](const std::vector<StackValue>& args) {
        return std::vector<StackValue>{ std::holds_alternative<bool>(args[0]) };
    });

    registerHostFunction("is-nil", 1, [](const std::vector<StackValue>& args) {
        return std::vector<StackValue>{ std::holds_alternative<std::monostate>(args[0])};
    });

    registerHostFunction("is-table", 1, [](const std::vector<StackValue>& args) {
        return std::vector<StackValue>{ std::holds_alternative<EzTablePtr>(args[0])};
    });

    registerHostFunction("is-array", 1, [](const std::vector<StackValue>& args) {
        const auto* t = std::get_if<EzTablePtr>(&args[0]);
        return std::vector<StackValue>{t && *t && (*t)->kind == EzTableKind::Array};
    });

    registerHostFunction("is-object", 1, [](const std::vector<StackValue>& args) {
        const auto* t = std::get_if<EzTablePtr>(&args[0]);
        return std::vector<StackValue>{t && *t && (*t)->kind == EzTableKind::Object};
    });

    registerHostFunction("is-block", 1, [](const std::vector<StackValue>& args) {
        return std::vector<StackValue>{ std::holds_alternative<EzBlockPtr>(args[0]) };
    });

    registerHostFunction("is-userdata", 1, [](const std::vector<StackValue>& args) {
        return std::vector<StackValue>{ std::holds_alternative<EzUserDataPtr>(args[0]) };
    });

    registerHostFunction("is-arena", 1, [](const std::vector<StackValue>& args) {
        return std::vector<StackValue>{ std::holds_alternative<EzArenaPtr>(args[0]) };
    });

    registerHostFunction("is-pointer", 1, [](const std::vector<StackValue>& args) {
        return std::vector<StackValue>{ std::holds_alternative<EzPointerPtr>(args[0]) };
    });
}

void Interpreter::registerJsonWords() {
    auto makeBudget = [](Interpreter& interpreter) {
        return EzJsonBudget{
            .maxDepth = interpreter.m_maxJsonDepth,
            .ensureTableCapacity = [&interpreter](const size_t current,
                                                  const size_t additional,
                                                  const std::string& operation) {
                interpreter.ensureTableCapacity(current, additional, operation);
            },
            .ensureStringBytes = [&interpreter](const size_t bytes,
                                                const std::string& operation) {
                interpreter.ensureStringBytes(bytes, operation);
            },
            .chargeAllocation = [&interpreter](const size_t units,
                                               const std::string& operation) {
                interpreter.chargeAllocation(units, operation);
            }
        };
    };

    // ( json-text -- value )
    registerNativeWord("json-parse", 1, [makeBudget](Interpreter& I) -> ControlSignal {
        const StackValue sourceValue = I.stack().pop();
        if (!std::holds_alternative<std::string>(sourceValue)) {
            throw std::runtime_error("[ERROR]: json-parse: expected string");
        }
        I.stack().push(EzJson::parse(std::get<std::string>(sourceValue), makeBudget(I)));
        return ControlSignal::None;
    });

    // ( value -- json-text )
    registerNativeWord("json-stringify", 1, [makeBudget](Interpreter& I) -> ControlSignal {
        const StackValue value = I.stack().pop();
        I.stack().push(EzJson::stringify(value, makeBudget(I)));
        return ControlSignal::None;
    });
}

void Interpreter::setHostIo(EzHostIo hostIo) {
    m_hostIo = std::move(hostIo);
}

const EzHostIo& Interpreter::hostIo() const {
    return m_hostIo;
}

void Interpreter::printVariant(const StackValue& value) {
    m_hostIo.tryWrite(Utils::toDisplayString(value));
}

Token Interpreter::getCurrentToken() const {
    return m_tokens.at(m_pos);
}


template<typename T>
bool Interpreter::isOfType(StackValue &value) {
    return std::holds_alternative<T>(value);
}

int Interpreter::GetIntOrThrow(const StackValue &value) {
    if (std::holds_alternative<int>(value)) {
        return std::get<int>(value);
    }
    throw std::runtime_error("[ERROR]: Expected int value on stack");
}

bool Interpreter::isNumber(const StackValue &v) {
    return std::holds_alternative<int>(v) || std::holds_alternative<double>(v);
}

bool Interpreter::bothInt(const StackValue &a, const StackValue &b) {
    return std::holds_alternative<int>(a) && std::holds_alternative<int>(b);
}

bool Interpreter::toBool(const StackValue &v) {
    return isTruly(v);
}

double Interpreter::toDouble(const StackValue &v) {
    if (std::holds_alternative<int>(v)) {
        return std::get<int>(v);
    }

    if (std::holds_alternative<double>(v)) {
        return std::get<double>(v);
    }

    if (std::holds_alternative<bool>(v)) {
        return std::get<bool>(v) ? 1.0 : 0.0;
    }

    throw std::runtime_error("[ERROR]: Expected numeric value, got non-numeric type");
}

std::string Interpreter::tokenModule(const Token& token, const std::string& fallbackModule) {
    if (!token.module.empty()) {
        return token.module;
    }

    return fallbackModule;
}

void Interpreter::validateBlocks(const std::vector<Token> &tokens) {
     std::vector<BlockFrame> stack;

    // Tokens keep the module they came from, so block errors can name the file
    // that actually contains the mismatched keyword.
    // A block-structure problem is a parse error with a real position: report
    // it as a structured EzError so hosts never have to parse the message to
    // learn which module and line failed.
    auto errorAt = [](const std::string& msg, const Token& tok) {
        throw EzException(EzError{
            .phase = EzErrorPhase::Parse,
            .message = msg,
            .module = tok.module.empty() ? "<unknown>" : tok.module, .line = tok.line, .column = tok.column,
            .snippet = {}
        });
    };

    for (std::size_t tokenIndex = 0; tokenIndex < tokens.size(); ++tokenIndex) {
        const Token& tok = tokens[tokenIndex];
        switch (tok.type) {

            // ----- Block openers -----
            case TokenType::IF:
                stack.push_back({.kind = BlockKind::If, .startToken = tok, .sawElse = false});
                break;

            case TokenType::WHILE:
                stack.push_back({.kind = BlockKind::While, .startToken = tok, .sawElse = false});
                break;

            case TokenType::FOR:
                stack.push_back({.kind = BlockKind::For, .startToken = tok, .sawElse = false});
                break;

            // If you have a WORD token for `word` definitions:
            case TokenType::WORD:
                stack.push_back({.kind = BlockKind::Word, .startToken = tok, .sawElse = false});
                break;
            case TokenType::QUOTE:
                stack.push_back({.kind = BlockKind::Quote, .startToken = tok, .sawElse = false});
                break;

            case TokenType::TRY:
                stack.push_back({.kind = BlockKind::Try, .startToken = tok, .sawElse = false});
                break;

            // ----- ELSE -----
            case TokenType::ELSE: {
                if (stack.empty() || stack.back().kind != BlockKind::If) {
                    errorAt("[ERROR]: 'else' without matching 'if'", tok);
                }
                if (stack.back().sawElse) {
                    errorAt("[ERROR]: Multiple 'else' clauses for one 'if'", tok);
                }
                stack.back().sawElse = true;
                break;
            }

            // ----- CATCH -----
            case TokenType::CATCH: {
                if (stack.empty() || stack.back().kind != BlockKind::Try) {
                    errorAt("[ERROR]: 'catch' without matching 'try'", tok);
                }
                if (tokenIndex + 1 >= tokens.size() ||
                    tokens[tokenIndex + 1].type != TokenType::IDENTIFIER) {
                    errorAt("[ERROR]: Expected a name after 'catch'", tok);
                }
                if (stack.back().sawElse) {
                    errorAt("[ERROR]: Multiple 'catch' clauses for one 'try'", tok);
                }
                stack.back().sawElse = true;
                break;
            }

            // ----- ENDIF -----
            case TokenType::ENDIF: {
                if (stack.empty() || stack.back().kind != BlockKind::If) {
                    errorAt("[ERROR]: 'endif' without matching 'if'", tok);
                }
                stack.pop_back();
                break;
            }

            // ----- DO -----
            case TokenType::DO: {
                if (stack.empty() || stack.back().kind != BlockKind::While) {
                    errorAt("[ERROR]: 'do' without matching 'while'", tok);
                }
                // no push/pop; DO is just a separator inside WHILE
                break;
            }

            // ----- END -----
            case TokenType::END: {
                if (stack.empty()) {
                    // This could be too strict if you use bare `end` for other things.
                    // If that’s the case, either:
                    //   - treat unmatched END as error (strict), or
                    //   - just ignore it (lenient).
                    //
                    // Strict is better long-term, but for now we’ll error:
                    errorAt("[ERROR]: 'end' without matching block", tok);
                }

                if (const BlockKind kind = stack.back().kind; kind == BlockKind::While || kind == BlockKind::Word || kind == BlockKind::For || kind == BlockKind::Quote || kind == BlockKind::Try) {
                    if (kind == BlockKind::Try && !stack.back().sawElse) {
                        errorAt("[ERROR]: 'try' requires a 'catch' clause", tok);
                    }
                    stack.pop_back();
                } else {
                    errorAt("[ERROR]: 'end' used to close non-loop / non-word block", tok);
                }
                break;
            }

            // A break/continue reaches the nearest loop, but never crosses a
            // word or quote boundary. Validating here refuses a stray one in a
            // quote even when that quote is never called, which is what the
            // bytecode compiler already does at compile time.
            case TokenType::BREAK:
            case TokenType::CONTINUE: {
                bool inLoop = false;
                for (auto it = stack.rbegin(); it != stack.rend(); ++it) {
                    if (it->kind == BlockKind::While || it->kind == BlockKind::For) {
                        inLoop = true;
                        break;
                    }
                    if (it->kind == BlockKind::Word || it->kind == BlockKind::Quote) {
                        break;
                    }
                }

                if (!inLoop) {
                    errorAt(std::string("[ERROR]: '") +
                            (tok.type == TokenType::BREAK ? "break" : "continue") +
                            "' used outside of the loop", tok);
                }
                break;
            }

            default:
                break;
        }
    }

    // Unclosed blocks
    if (!stack.empty()) {
        const BlockFrame& unclosed = stack.back();
        std::string kindStr;
        switch (unclosed.kind) {
            case BlockKind::If:    kindStr = "if";    break;
            case BlockKind::While: kindStr = "while"; break;
            case BlockKind::Word:  kindStr = "word";  break;
            case BlockKind::For:   kindStr = "for";   break;
            case BlockKind::Quote: kindStr = "quote"; break;
            case BlockKind::Try: kindStr = "try"; break;
        }

        const Token& start = unclosed.startToken;

        throw EzException(EzError{
            .phase = EzErrorPhase::Parse,
            .message = "[ERROR]: Unclosed " + kindStr + " block",
            .module = start.module.empty() ? "<unknown>" : start.module, .line = start.line, .column = start.column,
            .snippet = {}
        });
    }
}

// TODO: Move this to stack class
void Interpreter::ensureStackSize(const size_t needed, const std::string &opName) const {
     if (m_stack.size() < needed) {
         throw std::runtime_error(
             "[ERROR]: Stack underflow for '" + opName +
             "' — requires " + std::to_string(needed) +
             " values, but only " + std::to_string(m_stack.size()) + " present"
         );
     }
}

std::string Interpreter::GetStringOrThrow(const StackValue &value) {
    if (std::holds_alternative<std::string>(value)) {
        return std::get<std::string>(value);
    }
    throw std::runtime_error("[ERROR]: Expected string value on stack");
}

Token Interpreter::consume() {
    if (m_pos >= m_tokens.size()) {
        throw std::runtime_error("[ERROR]: Unexpected end of tokens");
    }
    return m_tokens.at(m_pos++);
}

Token Interpreter::consume(const TokenType tokenType, const std::string &errorMessage) {
    if (m_pos >= m_tokens.size()) {
        throw std::runtime_error("Unexpected end of tokens");
    }

    const Token &token = m_tokens.at(m_pos);
    if (token.type != tokenType) {
        throw std::runtime_error(errorMessage);
    }

    m_pos++;
    return token;
}

std::optional<Token> Interpreter::peek(const size_t offset) {
    if (m_pos + offset >= m_tokens.size()) {
        return std::nullopt;
    }

    return m_tokens.at(m_pos + offset);
}

void Interpreter::executePrint() {
    consume(TokenType::PRINT, "[ERROR]: Expected PRINT");
    if (m_stack.empty()) {
        throw std::runtime_error("[ERROR]: Stack underflow for print operation");
    }

    const StackValue v = m_stack.pop();
    printVariant(v);
    m_hostIo.tryWrite("\n");
}

void Interpreter::executePush(const StackValue &value) {
    if (const auto* text = std::get_if<std::string>(&value)) {
        ensureStringBytes(text->size(), "string value");
    }

    m_stack.push(value);
}

void Interpreter::executeStrLiteral() {
    const auto [type, value, line, col, module] =
        consume(TokenType::STR_LITERAL, "[ERROR]: Expected string literal");
    m_stack.push(value);
}

void Interpreter::executeIntLiteral() {
    const auto [type, value, line, col, module] = consume(TokenType::INT_LITERAL, "[ERROR]: Expected integer literal");
    m_stack.push(value);
}

void Interpreter::executeTrace() {
    consume(TokenType::TRACE, "Expected Trace");

    // `getContents()` copies, so this never disturbs the stack being shown.
    m_hostIo.tryWrite(Utils::traceText(m_stack.getContents()));
}

void Interpreter::executeContinue() {
    consume(TokenType::CONTINUE, "[ERROR]: Expected CONTINUE");

    // Without this, `continue` at the top level was accepted and silently did
    // nothing: the signal has to reach `execute()` for it to be refused.
    m_controlSignal = ControlSignal::Continue;
}

void Interpreter::executeOver() {
    if (m_stack.size() < 2) {
        throw std::runtime_error("[ERROR]: Stack underflow for over operation");
    }

    consume(TokenType::OVER, "[ERROR]: Expected over operation");

    const StackValue top_value = m_stack.pop();
    const StackValue second_value = m_stack.peek();

    m_stack.push(top_value);
    m_stack.push(second_value);
}

void Interpreter::executeNip() {
    if (m_stack.size() < 2) {
        throw std::runtime_error("[ERROR]: Stack underflow for nip operation");
    }

    consume(TokenType::NIP, "Expected NIP operation");

    // Get first value
    const StackValue top_value = m_stack.pop();

    // Remove second value
    m_stack.pop();

    // Push the first value back
    m_stack.push(top_value);
}

void Interpreter::executeBinary(const TokenType tokenType) {
    if (m_stack.size() < 2) {
        throw std::runtime_error("[ERROR]: Stack underflow for binary operation");
    }

    // Stack: [..., left, right]
    const StackValue r_value = m_stack.pop(); // TOP
    const StackValue l_value = m_stack.pop(); // Below TOP

    // Result store
    StackValue result;

    auto consumeOp = [&](TokenType t, const char* msg) {
        consume(t, msg);
    };

    switch (tokenType) {
        case TokenType::ADD: {
            // Consume ADD token
            consumeOp(TokenType::ADD, "[ERROR]: Expected ADD operation");

            // String concatenation
            if (std::holds_alternative<std::string>(l_value) && std::holds_alternative<std::string>(r_value)) {
                const auto& a = std::get<std::string>(l_value);
                const auto& b = std::get<std::string>(r_value);

                if (a.size() > m_maxStringBytes || b.size() > m_maxStringBytes - a.size()) {
                    throw std::runtime_error(
                        "[ERROR]: +: string size limit exceeded (max " +
                        std::to_string(m_maxStringBytes) + " bytes)"
                    );
                }

                const size_t combined = a.size() + b.size();
                chargeAllocation(combined, "+");
                result = a + b;
            }

            // Numeric addition
            else if (isNumber(l_value) && isNumber(r_value)) {
                if (bothInt(l_value, r_value)) {
                    const int a = std::get<int>(l_value);
                    const int b = std::get<int>(r_value);
                    result = a + b;
                }
                else {
                    const double a = toDouble(l_value);
                    const double b = toDouble(r_value);
                    result = a + b;
                }
            }
            else {
                throw std::runtime_error("[ERROR]: Mismatched types for + operation");
            }
            break;
        };
        case TokenType::SUB: {
            // Consume SUB token
            consumeOp(TokenType::SUB, "[ERROR]: Expected SUB operation");

            if (!isNumber(l_value) && !isNumber(r_value)) {
                throw std::runtime_error("[ERROR]: Mismatched types for - operation");
            }

            if (bothInt(l_value, r_value)) {
                const int a = std::get<int>(l_value);
                const int b = std::get<int>(r_value);

                // Left - Right
                result = a - b;
            } else {
                const double a = toDouble(l_value);
                const double b = toDouble(r_value);
                result = a - b;
            }

            break;
        }
        case TokenType::MUL: {
            // Consume MUL token
            consumeOp(TokenType::MUL, "[ERROR]: Expected MUL operation");

            if (!isNumber(l_value) && !isNumber(r_value)) {
                throw std::runtime_error("[ERROR]: Mismatched types for * operation");
            }

            if (bothInt(l_value, r_value)) {
                const int a = std::get<int>(l_value);
                const int b = std::get<int>(r_value);

                result = a * b;
            } else {
                const double a = toDouble(l_value);
                const double b = toDouble(r_value);

                result = a * b;
            }

            break;
        }
        case TokenType::DIV: {
            // Consume DIV token
            consumeOp(TokenType::DIV, "[ERROR]: Expected DIV operation");

            if (!isNumber(l_value) && !isNumber(r_value)) {
                throw std::runtime_error("[ERROR]: Mismatched types for / operation");
            }

            const double a = toDouble(l_value);
            const double b = toDouble(r_value);

            if (b == 0.0) {
                throw std::runtime_error("[ERROR]: Division by zero");
            }

            // Int / Int = Int, else double
            if (bothInt(l_value, r_value)) {
                const int ia = std::get<int>(l_value);
                const int ib = std::get<int>(r_value);

                result = ia / ib; // Integer division
            } else {
                result = a / b;
            }

            break;;

        }
        case TokenType::MOD: {
            // Consume MOD token
            consumeOp(TokenType::MOD, "[ERROR]: Expected MOD operation");

            // Modulo only for ints
            if (!bothInt(l_value, r_value)) {
                throw std::runtime_error("[ERROR]: Modulo only supported for INT types");
            }

            const int a = std::get<int>(l_value);
            const int b = std::get<int>(r_value);

            if (b == 0) {
                throw std::runtime_error("[ERROR]: Modulo by zero");
            }

            result = a % b; // left % right
            break;
        }
        default: {
            //
        }
    }

    m_stack.push(result);
}

void Interpreter::executeLogical(const TokenType op) {
    if (m_stack.size() < 2) {
        throw std::runtime_error("[ERROR]: Stack underflow for logical operation");
    }

    const StackValue r_value = m_stack.pop(); //top
    const StackValue l_value = m_stack.pop(); // below top

    // Helper lambda for numeric comparison
    auto toDouble = [&](const StackValue& v) -> double {
        return std::visit([]<typename T0>(T0&& val) -> double {
            using T = std::decay_t<T0>;

            if constexpr (std::is_same_v<T, int>) {
                return static_cast<double>(val);
            }

            if constexpr (std::is_same_v<T, double>) {
                return val;
            }

            throw std::runtime_error("Expected number for comparison");
        }, v);
    };

    // Helper labda for string comparison
    auto toString = [&](const StackValue& v) -> std::string {
        if (auto s = std::get_if<std::string>(&v)) {
            return *s;
        }

        throw std::runtime_error("Expected string for comparison");
    };

    // Comparison result
    bool result = false;

    switch (op) {
        case TokenType::EQUALS: {
            // string == string
            if (std::holds_alternative<std::string>(l_value) && std::holds_alternative<std::string>(r_value)) {
                result = (toString(l_value) == toString(r_value));
            }
            // numeric == numeric
            else {
                result = (toDouble(l_value) == toDouble(r_value));
            }
            consume(TokenType::EQUALS, "[ERROR]: Expected EQUALS operation");
            break;
        }
        case TokenType::NOT_EQUALS: {
            // string == string
            if (std::holds_alternative<std::string>(l_value) && std::holds_alternative<std::string>(r_value)) {
                result = (toString(l_value) != toString(r_value));
            }
            // numeric != numeric
            else {
                result = (toDouble(l_value) != toDouble(r_value));
            }

            consume(TokenType::NOT_EQUALS, "[ERROR]: Expected NOT_EQUALS operation");
            break;
        }
        case TokenType::LESS_THAN: {
            result = (toDouble(l_value) < toDouble(r_value));

            consume(TokenType::LESS_THAN, "[ERROR]: Expected LESS_THAN operation");
            break;
        }
        case TokenType::LESS_THAN_EQUALS: {
            result = toDouble(l_value) <= toDouble(r_value);

            consume(TokenType::LESS_THAN_EQUALS, "[ERROR]: Expected LESS_THAN_EQUALS operation");
            break;
        }
        case TokenType::GREATER_THAN: {
            result = (toDouble(l_value) > toDouble(r_value));

            consume(TokenType::GREATER_THAN, "[ERROR]: Expected GREATER_THAN operation");
            break;
        }
        case TokenType::GREATER_THAN_EQUALS: {
            result = (toDouble(l_value) >= toDouble(r_value));

            consume(TokenType::GREATER_THAN_EQUALS, "[ERROR]: Expected GREATER_THAN_EQUALS operation");
            break;
        }
        default: {
            throw std::runtime_error("Unknown logical operator");
        }
    }

    // Push bool as int (1 or 0)
    m_stack.push(result ? 1 : 0);
}

void Interpreter::executeIf() {
    const size_t ifIndex = m_pos; // index of IF

    consume(TokenType::IF, "[ERROR]: Expected IF operation");

    if (m_stack.empty()) {
        throw std::runtime_error("Stack underflow: IF condition");
    }

    // POP condition from the stack
    const StackValue conditionResult = m_stack.pop();
    const bool conditionIsTrue = isTruly(conditionResult);

    // Collect tokens
    auto [ifBranch, elseBranch] = collectIfElseEndif(ifIndex);

    // The branch that runs gets a frame of its own: a `let` inside it is not
    // visible after the `endif`.
    const Token& opener = m_tokens[ifIndex];
    ControlSignal signal = executeBlockScoped(conditionIsTrue ? ifBranch : elseBranch, opener);

    if (signal != ControlSignal::None) {
        m_controlSignal = signal;
    }

    // If inside a loop, caller (executeBlock for the loop body) will see this.
    // If at top level, execute() will treat it as error if it bubbles that far.
    if (signal == ControlSignal::Continue || signal == ControlSignal::Break) {
        // just propagate it upward: do NOT handle here
        // You can store in m_controlSignal if you prefer, but returning via executeBlock is cleaner.
        // So just return; caller’s executeBlock will see it as return value.
        // (No need to do anything else in this function.)
    }

}

void Interpreter::executeWhile() {
    const std::size_t whileIndex = m_pos;
    const Token whileOpener = m_tokens[m_pos];
    const EzWhileSyntax loop = findWhileSyntax(m_tokens, whileIndex);
    const std::size_t conditionStart = loop.conditionFirst ? loop.conditionStart : whileIndex + 1;
    const std::size_t conditionEnd = loop.conditionFirst ? whileIndex : loop.doToken;
    const std::size_t bodyStart = loop.conditionFirst ? whileIndex + 1 : loop.doToken + 1;
    const std::size_t bodyEnd = loop.conditionFirst ? loop.doToken : loop.endToken;

    std::vector<Token> conditionTokens(
        m_tokens.begin() + static_cast<std::ptrdiff_t>(conditionStart),
        m_tokens.begin() + static_cast<std::ptrdiff_t>(conditionEnd));
    std::vector<Token> bodyTokens(
        m_tokens.begin() + static_cast<std::ptrdiff_t>(bodyStart),
        m_tokens.begin() + static_cast<std::ptrdiff_t>(bodyEnd));
    m_pos = loop.endToken + 1;

    // Save outer signal so we don't leak inner loop control outwards
    m_controlSignal = ControlSignal::None;

    while (true) {
        // Evaluate condition. A condition that leaves nothing behind is a
        // mistake, not an empty stack to read: say so, rather than blame the
        // loop, which is what a reader would otherwise go looking in.
        const std::size_t before = m_stack.size();
        ControlSignal condSig = executeBlock(conditionTokens);
        if (condSig == ControlSignal::Return) {
            // RETURN inside condition is weird, but we propagate
            m_controlSignal = ControlSignal::Return;
            return;
        } else if (condSig == ControlSignal::Break || condSig == ControlSignal::Continue) {
            // Using break/continue in condition is invalid → treat as error
            throw std::runtime_error("[ERROR]: 'break' or 'continue' used inside WHILE condition");
        }

        if (m_stack.size() == before) {
            throw std::runtime_error("[ERROR]: WHILE condition stack underflow");
        }

        if (!isTruly(m_stack.pop())) {
            break; // Exit loop normally
        }

        // Execute body, in a frame of its own: every iteration starts with the
        // bindings the first one did.
        ControlSignal bodySig = executeBlockScoped(bodyTokens, whileOpener);

        if (bodySig == ControlSignal::Continue) {
            // Just restart the loop
            continue;
        }

        if (bodySig == ControlSignal::Break) {
            // Exit loop entirely
            break;
        }

        if (bodySig == ControlSignal::Return) {
            // Propagate RETURN upward, don't consume it here
            m_controlSignal = ControlSignal::Return;
            return;
        }
    }
}

void Interpreter::executeFor() {
    const Token opener = m_tokens[m_pos];
    consume(TokenType::FOR, "[ERROR]: Expected 'for'");

    const Token nameTok = consume(
        TokenType::IDENTIFIER,
        "[INTERPRETER][ERROR]: Expected a loop variable after 'for'");
    const std::string name = std::get<std::string>(nameTok.value);

    if (m_stack.size() < 2) {
        throw makeRuntimeException(
    "[ERROR]: 'for' needs a start and a limit on the stack");
    }

    const StackValue limitValue = m_stack.pop();
    const StackValue startValue = m_stack.pop();
    if (!std::holds_alternative<int>(startValue) ||
        !std::holds_alternative<int>(limitValue)) {
        throw makeRuntimeException(
          "[ERROR]: 'for' start and limit must be ints");
    }

    const int start = std::get<int>(startValue);
    const int limit = std::get<int>(limitValue);
    const std::vector<Token> body = collectBlockUntilEnd(); // Consumes END

    for (int i = start; i < limit; ++i) {
        checkRuntime();
        const StackValue binding = i;
        const ControlSignal sig = executeBlockScoped(body, opener, &name, &binding);

        if (sig == ControlSignal::Continue) continue;
        if (sig == ControlSignal::Break) break;
        if (sig == ControlSignal::Return) {
            m_controlSignal = ControlSignal::Return;
            return;
        }
    }
}

ControlSignal Interpreter::executeQuote() {
    const size_t quotePos = m_pos;
    const Token quoteToken = consume(TokenType::QUOTE, "[ERROR]: Expected 'quote'");

    // Collect the quote body. collectBlockUntilEnd() expects m_pos to be at the
    // first token inside the block and consumes the matching END.
    std::vector<Token> body = collectBlockUntilEnd();

    // Quote creation is one allocation unit. Report a budget failure against
    // the `quote` token, not the token after its `end`.
    m_errorPos = quotePos;
    chargeAllocation(1, "quote");
    m_errorPos = static_cast<size_t>(-1);

    auto block = std::make_shared<EzBlock>();
    block->body = std::move(body);
    block->moduleName = currentModuleName();
    block->line = quoteToken.line;
    block->column = quoteToken.column;
    block->codeIndex = -1; // interpreter-created; VM-compiled blocks fill this in

    m_stack.push(StackValue{std::move(block)});
    return ControlSignal::None;
}

ControlSignal Interpreter::executeCall() {
    const size_t callPos = m_pos;
    const Token callToken = consume(TokenType::CALL, "[ERROR]: Expected 'call'");

    // Every refusal below points at the `call` that caused it, the same
    // instruction the VM's CALL_BLOCK reports against. Remember where the
    // caller was reporting from so a successful call leaves no trace behind.
    const size_t previousErrorPos = m_errorPos;
    m_errorPos = callPos;

    if (m_stack.empty()) {
        throw std::runtime_error("[ERROR]: call: stack underflow");
    }

    const StackValue callee = m_stack.pop();
    if (!std::holds_alternative<EzBlockPtr>(callee)) {
        throw std::runtime_error("[ERROR]: call: expected block");
    }

    const auto block = std::get<EzBlockPtr>(callee);
    if (!block) {
        throw std::runtime_error("[ERROR]: call: expected block");
    }

    const std::string moduleName = block->moduleName.empty() ? currentModuleName() : block->moduleName;
    const auto module = moduleRuntime(moduleName);
    if (!module) {
        throw std::runtime_error("[ERROR]: call: block has no module environment");
    }

    if (m_callDepth >= m_maxCallDepth) {
        throw std::runtime_error("[ERROR]: Maximum call depth exceeded");
    }

    const EzError frameSite {
        .module = callToken.module.empty() ? currentModuleName() : callToken.module,
        .line = callToken.line,
        .column = callToken.column,
    };

    const auto previousReportLocation = m_reportLocation;
    m_reportLocation = frameSite;

    struct RestoreReportLocation {
        Interpreter& interpreter;
        std::optional<EzError> previous;
        ~RestoreReportLocation() { interpreter.m_reportLocation = previous; }
    } restoreReportLocation{*this, previousReportLocation};

    m_errorPos = static_cast<size_t>(-1);

    // Run in the quote's defining module: globals/words resolve there.
    ModuleScope scope(*this, moduleName);

    // Isolated call frame: no caller locals, own local-word table.
    pushFrame("<block>", frameSite.module, frameSite.line, frameSite.column);
    ++m_callDepth;

    module->localWords.emplace_back();
    struct LeaveLocalWords {
        std::shared_ptr<EzModuleRuntime> module;
        ~LeaveLocalWords() {
            if (module && !module->localWords.empty()) {
                module->localWords.pop_back();
            }
        }
    } leaveLocalWords{module};

    try {
        const ControlSignal sig = executeBlock(block->body);

        --m_callDepth;
        popFrame();
        m_errorPos = previousErrorPos;

        // `return` ends only the quote.
        if (sig == ControlSignal::Return) {
            return ControlSignal::None;
        }

        // Stray break/continue should be rejected at declaration/compile time,
        // but refuse defensively if they escape.
        if (sig == ControlSignal::Break) {
            throw std::runtime_error("[ERROR]: 'break' used outside of the loop");
        }
        if (sig == ControlSignal::Continue) {
            throw std::runtime_error("[ERROR]: 'continue' used outside of the loop");
        }

        return ControlSignal::None;
    } catch (...) {
        --m_callDepth;
        popFrame();
        m_errorPos = previousErrorPos;
        throw;
    }
}

ControlSignal Interpreter::executeTry() {
    const std::size_t tryPos = m_pos;
    const Token tryToken = consume(TokenType::TRY, "[ERROR]: Expected 'try'");
    std::vector<Token> tryBody;
    std::vector<Token> catchBody;
    Token catchToken(TokenType::CATCH);
    std::string catchName;
    bool inCatch = false;
    int nestedDepth = 0;

    while (m_pos < m_tokens.size()) {
        const Token token = m_tokens[m_pos];
        switch (token.type) {
            case TokenType::WORD:
            case TokenType::IF:
            case TokenType::WHILE:
            case TokenType::FOR:
            case TokenType::QUOTE:
            case TokenType::TRY:
                ++nestedDepth;
                (inCatch ? catchBody : tryBody).push_back(consume());
                break;
            case TokenType::ENDIF:
                --nestedDepth;
                (inCatch ? catchBody : tryBody).push_back(consume());
                break;
            case TokenType::END:
                if (nestedDepth == 0) {
                    if (!inCatch) {
                        throw std::runtime_error("[ERROR]: 'try' requires a 'catch' clause");
                    }
                    consume(TokenType::END, "[ERROR]: Expected 'end' to close try");
                    const std::size_t stackBase = m_stack.size();
                    const std::size_t arrayMarkBase = m_arrayMarks.size();
                    const std::size_t structMarkBase = m_structMarks.size();
                    const std::size_t previousErrorPos = m_errorPos;

                    try {
                        const ControlSignal signal = executeBlockScoped(tryBody, tryToken);
                        m_errorPos = previousErrorPos;
                        return signal;
                    } catch (const EzThrownValue& thrown) {
                        // A throw unwinds values produced by the protected body,
                        // but values it consumed from below the entry depth are
                        // intentionally not reconstructed.
                        while (m_stack.size() > stackBase) {
                            m_stack.pop();
                        }
                        m_arrayMarks.resize(arrayMarkBase);
                        m_structMarks.resize(structMarkBase);
                        m_errorPos = previousErrorPos;

                        const ControlSignal signal = executeBlockScoped(
                            catchBody, catchToken, &catchName, &thrown.value());
                        return signal;
                    }
                }
                --nestedDepth;
                (inCatch ? catchBody : tryBody).push_back(consume());
                break;
            case TokenType::CATCH:
                if (nestedDepth == 0 && !inCatch) {
                    catchToken = consume(TokenType::CATCH, "[ERROR]: Expected 'catch'");
                    if (m_pos >= m_tokens.size() || m_tokens[m_pos].type != TokenType::IDENTIFIER) {
                        m_errorPos = m_pos;
                        throw std::runtime_error("[ERROR]: Expected a name after 'catch'");
                    }
                    catchName = std::get<std::string>(consume().value);
                    inCatch = true;
                } else {
                    (inCatch ? catchBody : tryBody).push_back(consume());
                }
                break;
            default:
                (inCatch ? catchBody : tryBody).push_back(consume());
                break;
        }
    }

    m_errorPos = tryPos;
    throw std::runtime_error("[ERROR]: Unbalanced try: missing 'end'");
}

ControlSignal Interpreter::executeThrow() {
    const std::size_t throwPos = m_pos;
    consume(TokenType::THROW, "[ERROR]: Expected 'throw'");
    if (m_stack.empty()) {
        m_errorPos = throwPos;
        throw std::runtime_error("[ERROR]: throw: stack underflow");
    }

    StackValue value = m_stack.pop();
    m_errorPos = throwPos;
    EzError location = locationAt(throwPos);
    location.trace = callTrace();
    throw EzThrownValue(std::move(value), std::move(location));
}

void Interpreter::defineVariable(const bool isConst) {
    // Stack: [..., initialValue]
    // `0 var x` is the same as `0 ! x`: the value on top of the stack becomes the
    // binding's initial value, so a declaration always leaves a usable variable.
    if (m_stack.empty()) {
        throw std::runtime_error(
            std::string("[INTERPRETER][ERROR]: Cannot define a variable: expected an initial value on the stack before ") +
            (isConst ? "'const'" : "'var'"));
    }

    // The next token must be identifier
    const Token nameTok = consume(TokenType::IDENTIFIER, "[INTERPRETER][ERROR]: Expected identifier after const/var");
    const auto& name = std::get<std::string>(nameTok.value);

    if (m_globalEnv->table->entries.contains(EzTableKey{name})) {
        throw std::runtime_error("[INTERPRETER][ERROR]: Variable '" + name + "' has already been defined");
    }

    const StackValue initial = m_stack.pop();
    m_globalEnv->table->entries[EzTableKey{name}] = std::make_shared<StackValue>(initial);

    if (isConst) {
        m_globalEnv->constNames.insert(name);
    } else {
        m_globalEnv->constNames.erase(name);
    }
}

void Interpreter::executeDefineConst() {
    consume(TokenType::CONST, "[INTERPRETER][ERROR]: expected const");
    defineVariable(true);
}

void Interpreter::executeDefineVar() {
    consume(TokenType::VAR, "[INTERPRETER][ERROR]: expected var");
    defineVariable(false);
}

Interpreter::ModuleScope::ModuleScope(Interpreter& interpreter, const std::string& moduleName)
    : m_interpreter(interpreter),
      m_previousModule(interpreter.m_currentModuleName),
      m_previousEnv(interpreter.m_globalEnv) {
    if (const auto module = interpreter.m_modules.find(moduleName); module != interpreter.m_modules.end()) {
        m_interpreter.m_currentModuleName = module->second->name;
        m_interpreter.m_globalEnv = module->second->environment;
        return;
    }

    m_interpreter.m_currentModuleName = interpreter.m_rootModuleName;
    if (const auto root = interpreter.m_modules.find(interpreter.m_rootModuleName);
        root != interpreter.m_modules.end()) {
        m_interpreter.m_globalEnv = root->second->environment;
    } else {
        m_interpreter.m_globalEnv = interpreter.m_hostEnv;
    }
}

Interpreter::ModuleScope::~ModuleScope() {
    m_interpreter.m_currentModuleName = m_previousModule;
    m_interpreter.m_globalEnv = m_previousEnv;
}

void Interpreter::registerNativeWord(const std::string &name, const int arity, std::function<ControlSignal(Interpreter &)> fn) {
    m_nativeWords[name] = NativeWord{arity, std::move(fn)};
}

void Interpreter::registerHostFunction(const std::string& name, const int arity, EzHostFunction fn) {
    registerNativeWord(name, arity, [arity, fn = std::move(fn)](Interpreter& interpreter) -> ControlSignal {
        auto& st = interpreter.stack();
        if (arity > 0 && static_cast<int>(st.size()) < arity) {
            throw std::runtime_error(
                "[ERROR]: Host function expects " + std::to_string(arity) +
                " argument(s), but only " + std::to_string(st.size()) + " present"
            );
        }

        std::vector<StackValue> args;
        args.reserve(arity);
        for (int i = 0; i < arity; ++i) {
            args.push_back(st.pop());
        }

        std::reverse(args.begin(), args.end());

        std::vector<StackValue> outputs;
        try {
            outputs = fn(args);
        } catch (const EzException&) {
            // The host already reported structure (it may have called back into
            // the engine): keep its phase, position and trace.
            throw;
        } catch (const std::exception& e) {
            // A host exception has no script position of its own. Report it
            // here, inside the call, so the word call trace shows which script
            // word was running when the host failed.
            throw interpreter.makeRuntimeException(e.what());
        }

        for (const auto& value : outputs) {
            st.push(value);
        }

        return ControlSignal::None;
    });
}

Stack &Interpreter::stack() {
    return m_stack;
}

const Stack &Interpreter::stack() const {
    return m_stack;
}

void Interpreter::setRuntimeLimits(const size_t instructionBudget,
                                   const size_t maxCallDepth,
                                   std::function<bool()> cancelRequested,
                                   const size_t maxStackDepth,
                                   const size_t maxTableEntries,
                                   const size_t maxStringBytes,
                                   const size_t maxAllocationBudget,
                                   const size_t maxJsonDepth) {
    m_instructionBudget = instructionBudget;
    m_maxCallDepth = maxCallDepth;
    m_cancelRequested = std::move(cancelRequested);
    m_maxStackDepth = maxStackDepth;
    m_maxTableEntries = maxTableEntries;
    m_maxStringBytes = maxStringBytes;
    m_maxAllocationBudget = maxAllocationBudget;
    m_maxJsonDepth = maxJsonDepth;
    m_stack.setMaxDepth(maxStackDepth);
}

void Interpreter::resetRuntimeCounters() {
    m_instructionCount = 0;
    m_callDepth = 0;
    m_allocationUsed = 0;
}

void Interpreter::ensureTableCapacity(const size_t currentEntries,
                                      const size_t additional,
                                      const std::string& opName) const {
    if (additional > m_maxTableEntries || currentEntries > m_maxTableEntries - additional) {
        throw std::runtime_error(
            "[ERROR]: " + opName + ": table entry limit exceeded (max " +
            std::to_string(m_maxTableEntries) + ")"
        );
    }
}

void Interpreter::ensureStringBytes(const size_t bytes, const std::string& opName) const {
    if (bytes > m_maxStringBytes) {
        throw std::runtime_error(
            "[ERROR]: " + opName + ": string size limit exceeded (max " +
            std::to_string(m_maxStringBytes) + " bytes)"
        );
    }
}

void Interpreter::chargeAllocation(const size_t units, const std::string& opName) {
    if (units > m_maxAllocationBudget || m_allocationUsed > m_maxAllocationBudget - units) {
        throw std::runtime_error(
            "[ERROR]: " + opName + ": allocation budget exceeded (max " +
            std::to_string(m_maxAllocationBudget) + " units)"
        );
    }

    m_allocationUsed += units;
}

void Interpreter::pushUserData(std::shared_ptr<void> handle, std::string typeName) {
    m_stack.push(std::make_shared<EzUserData>(EzUserData{
        .handle = std::move(handle),
        .typeName = std::move(typeName)
    }));
}

void Interpreter::executeWordDefinition() {
    const Token wordToken = m_tokens[m_pos];
    consume(TokenType::WORD, "Expected 'word'");

    // name
    const Token nameTok = consume(TokenType::IDENTIFIER, "Expected word name after 'word'");
    const std::string name = std::get<std::string>(nameTok.value);

    // optional arity
    int arity = 0;
    if (m_pos < m_tokens.size() && m_tokens[m_pos].type == TokenType::INT_LITERAL) {
        arity = std::get<int>(m_tokens[m_pos].value);
        consume(TokenType::INT_LITERAL, "Expected integer arity after word name");
    }
    std::vector<Token> body = collectBlockUntilEnd();

    WordDef def;
    def.body  = std::move(body);
    def.arity = arity;
    def.moduleName = currentModuleName();
    def.line = wordToken.line;
    def.column = wordToken.column;

    const auto module = currentModuleRuntime();
    if (!module) {
        throw std::runtime_error("[INTERPRETER][ERROR]: Word '" + name + "' has no module environment");
    }

    // Inside a call, `word` defines a word for that call. The definition is
    // lexical: it is visible to the words this call defines and to the call
    // itself, and it is gone when the call returns.
    if (!module->localWords.empty()) {
        def.isLocal = true;
        module->localWords.back()[name] = std::move(def);
        return;
    }

    // At the top level it belongs to the module. Redefining is allowed and the
    // last definition wins; the engine stays silent, so the host decides
    // whether to warn.
    module->words[name] = std::move(def);
}

void Interpreter::executeIdentifier() {
    const Token& identToken = m_tokens[m_pos];
    const std::string name = std::get<std::string>(identToken.value);

    // Bare identifiers first resolve against the local frames. This keeps
    // locals frame-scoped and prevents implicit reads from globals: a word call
    // sees only its own call's locals, while a block body sees those of the
    // call it runs inside.
    if (const StackValue* local = findLocal(name)) {
        ++m_pos; // consume IDENTIFIER
        m_stack.push(*local);
        return;
    }

    if (const auto* word = findVisibleWord(currentModuleName(), name)) {
        // The call site is this token, and `m_pos` moves off it as soon as the
        // word is consumed: take it now, not from inside the call.
        const CallScope callScope(*this, name, locationAt(m_pos));
        ++m_pos; // consume IDENTIFIER
        const ControlSignal sig = invokeUserWord(name, *word);

        if (sig == ControlSignal::Break || sig == ControlSignal::Continue) {
            m_controlSignal = sig;
        }
        return;
    }

    const auto next = peek(1);
    if (next && next->type == TokenType::LOAD_VARIABLE) {
        executeLoadVariable();
        return;
    }
    if (next && next->type == TokenType::STORE_VARIABLE) {
        executeStoreVariable();
        return;
    }

    if (const auto itNative = m_nativeWords.find(name); itNative != m_nativeWords.end()) {
        const CallScope callScope(*this, name, locationAt(m_pos));
        ++m_pos; // consume IDENTIFIER
        const ControlSignal sig = invokeNativeWord(name, itNative->second);

        if (sig == ControlSignal::Break || sig == ControlSignal::Continue) {
            m_controlSignal = sig;
        }
        return;
    }

    // The cursor is still on the offending token here, so this position is
    // exact; record it for the caller the way a nested block failure would.
    // This word is also the innermost call frame, recorded against the same
    // token, so a host reading `error.line` and `error.trace[0]` sees one
    // position instead of two.
    const CallScope callScope(*this, name, locationAt(m_pos));
    m_errorPos = m_pos;
    throw std::runtime_error("[ERROR]: Unknown word '" + name + "'");
}

void Interpreter::executeBreak() {
    consume(TokenType::BREAK, "[ERROR]: Expected 'break']");
    m_controlSignal = ControlSignal::Break;
}


void Interpreter::executeReturn() {
    consume(TokenType::RETURN, "[ERROR]: Expected 'return'");

    // We *don’t* know here whether we’re in a word or not.
    // We just signal RETURN and let callers decide if that is legal.
    m_controlSignal = ControlSignal::Return;
}

void Interpreter::executeLoadVariable() {
    const Token nameTok = consume(TokenType::LOAD_VARIABLE,
        "[INTERPRETER][ERROR]: Expected '@' before identifier");

    const auto& name = std::get<std::string>(nameTok.value);
    m_stack.push(getVisibleGlobal(name));
}

void Interpreter::executeAnd() {
    consume(TokenType::AND, "Expected 'and'");
    ensureStackSize(2, "AND");

    const StackValue b = m_stack.pop();
    const StackValue a = m_stack.pop();

    const bool result = isTruly(a) && isTruly(b);
    m_stack.push(static_cast<int>(result));
}

void Interpreter::executeOr() {
    consume(TokenType::OR, "Expected 'or'");
    ensureStackSize(2, "OR");

    const StackValue b = m_stack.pop();
    const StackValue a = m_stack.pop();

    const bool result = isTruly(a) || isTruly(b);
    m_stack.push(static_cast<int>(result));
}

void Interpreter::executeNot() {
    consume(TokenType::NOT, "Expected 'not'");
    ensureStackSize(1, "NOT");

    const StackValue a = m_stack.pop();

    const bool result = !isTruly(a);
    m_stack.push(static_cast<int>(result));
}

void Interpreter::executeArrayStart() {
    consume(TokenType::ARRAY_START, "Expected '['");
    m_arrayMarks.push_back(m_stack.size());
}

void Interpreter::executeArrayEnd() {
    consume(TokenType::ARRAY_END, "Expected ']'");

    if (m_arrayMarks.empty()) {
        throw std::runtime_error("[ERROR]: Unmatched ']' with no '['");
    }

    const size_t startSize = m_arrayMarks.back();
    m_arrayMarks.pop_back();

    if (m_stack.size() < startSize) {
        throw std::runtime_error("[ERROR]: Internal: stack smaller than array start mark");
    }

    const size_t count = m_stack.size() - startSize;
    ensureTableCapacity(0, count, "array literal");
    chargeAllocation(count, "array literal");

    std::vector<StackValue> elements;
    elements.reserve(count);

    // Pop values above the mark
    for (size_t i = 0; i < count; ++i) {
        elements.push_back(m_stack.pop());
    }

    // Reverse to restore left-to-right literal order
    std::reverse(elements.begin(), elements.end());

    // An empty literal is still a table: `[ ]` must not look like "leave the
    // stack alone", which silently reused whatever value was already there.
    m_stack.push(std::make_shared<EzTable>(std::move(elements)));
}

void Interpreter::executeStructStart() {
    consume(TokenType::STRUCT_START, "Expected '{'");
    m_structMarks.push_back(m_stack.size());
}

bool Interpreter::hasWord(const std::string &name) const {
    if (m_nativeWords.contains(name)) {
        return true;
    }

    const auto& moduleName = m_rootModuleName.empty() ? m_moduleName : m_rootModuleName;
    return findVisibleWord(moduleName, name) != nullptr;
}

bool Interpreter::hasWordInModule(const std::string& moduleName, const std::string& name) const {
    if (m_nativeWords.contains(name)) {
        return true;
    }

    const auto module = moduleRuntime(moduleName);
    return module && module->words.contains(name);
}

std::vector<StackValue> Interpreter::callWordFrom(const std::string& moduleName,
                                                  const std::string& name,
                                                  const std::vector<StackValue>& args) {
    ModuleScope scope(*this, moduleName);
    if (moduleRuntime(moduleName) == nullptr) {
        const CallScope callScope(*this, name, EzError{.module = moduleName});
        throw makeRuntimeException("[ERROR]: Unknown module '" + moduleName + "'");
    }

    if (!m_nativeWords.contains(name) && !findVisibleWord(moduleName, name)) {
        // Rejected before `callWordImpl` records the call, so report it here to
        // keep the trace of a host-initiated failure.
        // A host-initiated call has no source position: name the module it
        // was rejected in, and leave line and column at 0 rather than making
        // up a position from the last token the program ran.
        const CallScope callScope(*this, name, EzError{.module = moduleName});
        m_errorPos = static_cast<size_t>(-1);
        throw EzException(EzError{
            .phase = EzErrorPhase::Runtime,
            .message = "[ERROR]: Unknown word '" + name + "'",
            .module = moduleName,
            .line = 0,
            .column = 0,
            .snippet = {},
            .trace = callTrace()
        });
    }

    return callWordImpl(name, args);
}

std::vector<StackValue> Interpreter::callWordInModule(const std::string& moduleName,
                                                      const std::string& name,
                                                      const std::vector<StackValue>& args) {
    ModuleScope scope(*this, moduleName);
    if (moduleRuntime(moduleName) == nullptr) {
        throw std::runtime_error("[ERROR]: Unknown module '" + moduleName + "'");
    }
    if (!m_nativeWords.contains(name)) {
        const auto module = moduleRuntime(moduleName);
        if (!module || !module->words.contains(name)) {
            const CallScope callScope(*this, name, EzError{.module = moduleName});
            throw makeRuntimeException("[ERROR]: Unknown word '" + name + "' in module '" + moduleName + "'");
        }
    }
    return callWordImpl(name, args);
}

std::vector<StackValue> Interpreter::callWord(const std::string &name, const std::vector<StackValue> &args) {
    return callWordFrom(m_rootModuleName.empty() ? m_moduleName : m_rootModuleName, name, args);
}

std::vector<StackValue> Interpreter::callWordImpl(const std::string& name, const std::vector<StackValue>& args) {
    const size_t stackBase = m_stack.size();
    const size_t arrayMarkDepth = m_arrayMarks.size();
    const size_t structMarkDepth = m_structMarks.size();

    const auto restoreMarks = [&]() {
        if (m_arrayMarks.size() > arrayMarkDepth) {
            m_arrayMarks.resize(arrayMarkDepth);
        }
        if (m_structMarks.size() > structMarkDepth) {
            m_structMarks.resize(structMarkDepth);
        }
    };

    // A host call has no source position. Left alone, a failure would be
    // reported against the last token the program ran, which is a place in the
    // script that has nothing to do with this call. Point every failure of this
    // call at the word it enters instead: module named, no line or column.
    const auto previousReportLocation = m_reportLocation;
    m_reportLocation = EzError{.module = m_rootModuleName.empty() ? m_moduleName : m_rootModuleName};

    struct RestoreReportLocation {
        Interpreter& interpreter;
        std::optional<EzError> previous;
        ~RestoreReportLocation() { interpreter.m_reportLocation = previous; }
    } restoreReportLocation{*this, previousReportLocation};

    for (const auto& arg : args) {
        m_stack.push(arg);
    }

    // A host call has no invoking token, so it is recorded against the module
    // it enters: the trace still shows which word the host was running.
    const CallScope callScope(*this, name, EzError{
        .module = m_rootModuleName.empty() ? m_moduleName : m_rootModuleName
    });

    try {
        ControlSignal sig = ControlSignal::None;

        if (const auto* word = findVisibleWord(currentModuleName(), name)) {
            sig = invokeUserWord(name, *word);
        } else if (const auto itNative = m_nativeWords.find(name); itNative != m_nativeWords.end()) {
            sig = invokeNativeWord(name, itNative->second);
        } else {
            throw std::runtime_error("[ERROR]: Unknown word '" + name + "'");
        }

        if (sig == ControlSignal::Break) {
            throw std::runtime_error("[ERROR]: 'break' propagated out of word '" + name + "'");
        }
        if (sig == ControlSignal::Continue) {
            throw std::runtime_error("[ERROR]: 'continue' propagated out of word '" + name + "'");
        }

        std::vector<StackValue> outputs;
        while (m_stack.size() > stackBase) {
            outputs.push_back(m_stack.pop());
        }

        std::reverse(outputs.begin(), outputs.end());
        restoreMarks();
        return outputs;
    } catch (const EzException&) {
        while (m_stack.size() > stackBase) {
            m_stack.pop();
        }
        restoreMarks();
        throw;
    } catch (const EzThrownValue& thrown) {
        while (m_stack.size() > stackBase) {
            m_stack.pop();
        }
        restoreMarks();
        EzException wrapped = makeRuntimeException(
            "[ERROR]: Uncaught throw: " + Utils::toDisplayString(thrown.value(), true),
            thrown.location());
        EzError error = wrapped.error();
        if (!thrown.location().trace.empty()) {
            error.trace = thrown.location().trace;
        }
        throw EzException(std::move(error));
    } catch (const std::exception& e) {
        // A plain failure from below (stack, native word, table helper) becomes
        // a structured runtime error positioned at the current token.
        while (m_stack.size() > stackBase) {
            m_stack.pop();
        }
        restoreMarks();
        throw makeRuntimeException(e.what());
    }
}

void Interpreter::executeStructEnd() {
    consume(TokenType::STRUCT_END, "Expected '}'");

    if (m_structMarks.empty()) {
        throw std::runtime_error("[ERROR]: Unmatched '}' with no '{'");
    }

    const size_t startSize = m_structMarks.back();
    m_structMarks.pop_back();

    if (m_stack.size() < startSize) {
        throw std::runtime_error("[ERROR]: Internal: stack smaller than struct start mark");
    }

    const size_t count = m_stack.size() - startSize;

    if (count % 2 != 0) {
        throw std::runtime_error("[ERROR]: Struct literal expects key/value pairs (even number of stack items)");
    }

    const size_t fieldCount = count / 2;
    ensureTableCapacity(0, fieldCount, "struct literal");
    chargeAllocation(fieldCount, "struct literal");

    EzTable obj;
    obj.kind = EzTableKind::Object;

    // We pop value then key, in reverse of push order.
    for (size_t i = 0; i < count / 2; ++i) {
        StackValue value = m_stack.pop();
        StackValue key   = m_stack.pop();

        if (!std::holds_alternative<std::string>(key)) {
            throw std::runtime_error("[ERROR]: Struct keys must be strings");
        }

        auto keyStr = std::get<std::string>(key);
        obj.entries.emplace(EzTableKey{std::move(keyStr)}, std::make_shared<StackValue>(std::move(value)));
    }

    // Order doesn't matter because it's a map.
    m_stack.push(std::make_shared<EzTable>(std::move(obj)));
}

void Interpreter::executeArrayLen() {
    consume(TokenType::ARRAY_LEN, "[ERROR]: Expected array-len");

    if (m_stack.empty()) {
        throw std::runtime_error("[ERROR]: array-len: stack underflow");
    }

    StackValue v = m_stack.pop();

    const auto& arr = expectTable(v, "[ERROR]: array-len: expected table on stack");
    const int len = static_cast<int>(arr.arrayEntryCount());

    // push length back
    m_stack.push(len);
}

void Interpreter::executeArrayGet() {
    consume(TokenType::ARRAY_GET, "Expected 'array-get'");

    if (m_stack.size() < 2) {
        throw std::runtime_error("[ERROR]: array-get requires array and index");
    }

    const StackValue idxV  = m_stack.pop();
    const StackValue arrV  = m_stack.pop();

    const int idx = GetIntOrThrow(idxV);

    const auto& arr = expectTable(arrV, "[ERROR]: array-get expects table under index");
    const auto it = arr.entries.find(EzTableKey{idx});
    if (idx < 0 || it == arr.entries.end()) {
        throw std::runtime_error("[ERROR]: array-get index out of range");
    }

    m_stack.push(*it->second);
}


 void Interpreter::executeArraySet() {
    consume(TokenType::ARRAY_SET, "Expected 'array-set'");

    if (m_stack.size() < 3) {
        throw std::runtime_error("[ERROR]: array-set requires array, index, value");
    }

    StackValue valueV = m_stack.pop();
    const StackValue idxV   = m_stack.pop();
    StackValue arrV   = m_stack.pop();

    const int idx = GetIntOrThrow(idxV);

    auto& arr = expectTable(arrV, "[ERROR]: array-set expects table under index/value");
    const auto it = arr.entries.find(EzTableKey{idx});
    if (idx < 0 || it == arr.entries.end()) {
        throw std::runtime_error("[ERROR]: array-set index out of range");
    }

    arr.entries[EzTableKey{idx}] = std::make_shared<StackValue>(std::move(valueV));

    m_stack.push(arrV);
 }

void Interpreter::executeStructGet() {
    consume(TokenType::STRUCT_GET, "Expected 'struct-get'");

    if (m_stack.size() < 2) {
        throw std::runtime_error("[ERROR]: struct-get requires struct and key");
    }

    StackValue keyV = m_stack.pop();
    StackValue objV = m_stack.pop();

    if (!std::holds_alternative<std::string>(keyV)) {
        throw std::runtime_error("[ERROR]: struct-get expects string key");
    }
    const std::string& key = std::get<std::string>(keyV);
    const auto& obj = expectTable(objV, "[ERROR]: struct-get expects table under key");

    const auto it = obj.entries.find(EzTableKey{key});
    if (it == obj.entries.end()) {
        m_stack.push(StackValue{std::monostate{}});
    } else {
        m_stack.push(*it->second);
    }
}

void Interpreter::executeStructSet() {
    consume(TokenType::STRUCT_SET, "Expected 'struct-set'");

    if (m_stack.size() < 3) {
        throw std::runtime_error("[ERROR]: struct-set requires struct, key, value");
    }

    StackValue valueV = m_stack.pop();
    StackValue keyV   = m_stack.pop();
    StackValue objV   = m_stack.pop();

    if (!std::holds_alternative<std::string>(keyV)) {
        throw std::runtime_error("[ERROR]: struct-set expects string key");
    }
    auto key = std::get<std::string>(keyV);
    auto& obj = expectTable(objV, "[ERROR]: struct-set expects table under key/value");

    EzTableKey tableKey{std::move(key)};
    if (!obj.entries.contains(tableKey)) {
        ensureTableCapacity(obj.entries.size(), 1, "struct-set");
        chargeAllocation(1, "struct-set");
    }

    obj.entries[std::move(tableKey)] = std::make_shared<StackValue>(std::move(valueV));

    m_stack.push(objV);
}

void Interpreter::executeStructAccess() {
    consume(TokenType::STRUCT_ACCESS, "Expected '.'");

    if (m_stack.size() < 2) {
        throw std::runtime_error("[ERROR]: '.' requires struct and key on stack");
    }

    StackValue keyV = m_stack.pop();
    StackValue objV = m_stack.pop();

    if (!std::holds_alternative<std::string>(keyV)) {
        throw std::runtime_error("[ERROR]: '.' expects string key on top");
    }
    const std::string& key = std::get<std::string>(keyV);
    const auto& obj = expectTable(objV, "[ERROR]: '.' expects table under key");

    const auto it = obj.entries.find(EzTableKey{key});
    if (it == obj.entries.end()) {
        m_stack.push(StackValue{std::monostate{}});
    } else {
        m_stack.push(*it->second);
    }
}

void Interpreter::executeStoreVariable() {
    if (m_stack.empty()) {
        throw std::runtime_error("[INTERPRETER][ERROR]: Cannot store variable: Stack is empty");
    }

    // Consume '!' (STORE_VARIABLE); the tokenizer stores the target name on it.
    const Token storeTok = consume(TokenType::STORE_VARIABLE, "[INTERPRETER][ERROR]: Expected '!'");

    std::string name;
    if (const auto* tokenName = std::get_if<std::string>(&storeTok.value); tokenName && !tokenName->empty()) {
        name = *tokenName;
    } else {
        // Older call sites still emit a bare '!' followed by an identifier.
        name = std::get<std::string>(
            consume(TokenType::IDENTIFIER, "[INTERPRETER][ERROR]: Expected identifier after '!'").value);
    }

    const auto envWithBinding = findVisibleEnvironment(currentModuleName(), name);
    if (!envWithBinding) {
        throw std::runtime_error("[INTERPRETER][ERROR]: Undefined variable '" + name + "'");
    }

    if (envWithBinding->constNames.contains(name)) {
        throw std::runtime_error("[INTERPRETER][ERROR]: Cannot assign to const '" + name + "'");
    }

    const StackValue value = m_stack.pop();
    envWithBinding->table->entries[EzTableKey{name}] = std::make_shared<StackValue>(value);
}

void Interpreter::executeLet() {
    consume(TokenType::LET, "[INTERPRETER][ERROR]: Expected 'let'");

    const Token nameTok = consume(TokenType::IDENTIFIER, "[INTERPRETER][ERROR]: Expected identifier name after 'let'");
    const std::string name = std::get<std::string>(nameTok.value);

    if (m_stack.empty()) {
        throw std::runtime_error("[INTERPRETER][ERROR]: 'let " + name + "': Stack underflow");
    }

    const StackValue value = m_stack.pop();

    // `let` binds into this call's own frame, and only there. It never writes
    // a global, never reaches a block it does not own, and never rebinds a
    // name the same frame already holds: `set` is how a local changes, and a
    // second `let` is a mistake, not a quiet reassignment.
    Frame& frame = currentFrame();
    if (frame.locals.contains(name)) {
        throw std::runtime_error(
            "[INTERPRETER][ERROR]: 'let " + name + "': already a local in this frame; "
            "use 'set " + name + "' to change it"
        );
    }

    frame.locals[name] = value;
}

void Interpreter::executeSet() {
    consume(TokenType::SET, "[INTERPRETER][ERROR]: Expected 'set'");

    const Token nameTok = consume(TokenType::IDENTIFIER, "[INTERPRETER][ERROR]: Expected identifier name after 'set'");
    const std::string name = std::get<std::string>(nameTok.value);

    StackValue* local = findWritableLocal(name);
    if (local == nullptr) {
        throw std::runtime_error("[INTERPRETER][ERROR]: 'set " + name + "': local not defined in this frame");
    }

    if (m_stack.empty()) {
        throw std::runtime_error("[INTERPRETER][ERROR]: 'set " + name + "': Stack underflow");
    }

    const StackValue value = m_stack.pop();
    *local = value;
}

ControlSignal Interpreter::executeBlock(const std::vector<Token> &block) {
    const auto oldTokens = m_tokens;
    const auto oldPos = m_pos;
    const auto oldControlSignal = m_controlSignal;

    m_tokens = block;
    m_pos = 0;
    m_controlSignal = ControlSignal::None;

    try {
        auto result = ControlSignal::None;

        while (m_pos < m_tokens.size()) {
            if (const ControlSignal sig = executeSingleToken(); sig != ControlSignal::None) {
                result = sig;
                break;
            }
        }

        m_tokens = oldTokens;
        m_pos = oldPos;
        m_controlSignal = oldControlSignal;
        return result;
    } catch (const EzException&) {
        m_tokens = oldTokens;
        m_pos = oldPos;
        m_controlSignal = oldControlSignal;
        throw;
    } catch (const EzThrownValue&) {
        m_tokens = oldTokens;
        m_pos = oldPos;
        m_controlSignal = oldControlSignal;
        throw;
    } catch (const std::exception& e) {
        const auto wrapped = makeRuntimeException(e.what());
        m_tokens = oldTokens;
        m_pos = oldPos;
        m_controlSignal = oldControlSignal;
        throw wrapped;
    }
}

bool Interpreter::isTruly(const StackValue &value) {
    if (std::holds_alternative<std::monostate>(value)) {
        return false; // Nil is always false
    }

    if (std::holds_alternative<bool>(value)) {
        return std::get<bool>(value);
    }

    if (std::holds_alternative<int>(value)) {
        return std::get<int>(value) != 0; // Includes negative
    }

    if (std::holds_alternative<double>(value)) {
        return std::get<double>(value) != 0.0; // Includes negative
    }

    if (std::holds_alternative<std::string>(value)) {
        const auto& s = std::get<std::string>(value);
        return !s.empty();
    }

    if (std::holds_alternative<EzTablePtr>(value)) {
        return true;
    }

    if (std::holds_alternative<EzUserDataPtr>(value)) {
        return true;
    }

    // A callable block is a value, and like a table it is always truthy.
    if (std::holds_alternative<EzBlockPtr>(value)) {
        return true;
    }

    // An arena and a pointer handle are values, not zero. Null is `nil`.
    if (std::holds_alternative<EzArenaPtr>(value) ||
        std::holds_alternative<EzPointerPtr>(value)) {
        return true;
    }

    return false;
}

ControlSignal Interpreter::executeBlockScoped(const std::vector<Token>& block, const Token& opener, const std::string* bindName, const StackValue* bindValue) {
    // A block body is one frame, and the frame is entered where the block is
    // written: that is what a reader of the frame stack wants to see.
    const std::string module = tokenModule(opener, currentModuleName());
    pushFrame({}, module, opener.line, opener.column, FrameKind::Block);

    if (bindName != nullptr && bindValue != nullptr) {
        m_frames.back().locals[*bindName] = *bindValue;
    }

    struct LeaveFrame {
        Interpreter& interpreter;
        ~LeaveFrame() { interpreter.popFrame(); }
    } leaveFrame{*this};

    return executeBlock(block);
}

std::vector<Token> Interpreter::collectUntil(const TokenType endType) {
    std::vector<Token> out;

    while (m_pos < m_tokens.size() && m_tokens[m_pos].type != endType) {
        out.push_back(consume());
    }

    if (m_pos >= m_tokens.size()) {
        throw std::runtime_error("[ERROR]: Unexpected end of input. Expected token: " + tokenTypeToString(endType));
    }

    return out;
}

Frame &Interpreter::currentFrame() {
    if (m_frames.empty()) {
        throw std::runtime_error("[ERROR]: No active frame");
    }

    return m_frames.back();
}

size_t Interpreter::frameDepth() const {
    return m_frames.size();
}

Frame* Interpreter::frameHoldingLocal(const std::string& name) {
    for (size_t depth = m_frames.size(); depth-- > 0;) {
        Frame& frame = m_frames[depth];

        if (frame.locals.contains(name)) {
            return &frame;
        }

        if (frame.kind != FrameKind::Block || depth == frame.parentDepth) {
            break;
        }

        depth = frame.parentDepth + 1;
    }

    return nullptr;
}

StackValue* Interpreter::findLocal(const std::string& name) {
    for (size_t depth = m_frames.size(); depth-- > 0;) {
        Frame& frame = m_frames[depth];

        if (const auto it = frame.locals.find(name); it != frame.locals.end()) {
            return &it->second;
        }

        // A word frame is the end of the chain: its locals are its own call's.
        if (frame.kind != FrameKind::Block || depth == frame.parentDepth) {
            break;
        }

        depth = frame.parentDepth + 1; // the loop's -- takes it to the parent
    }

    return nullptr;
}

StackValue* Interpreter::findWritableLocal(const std::string& name) {
    return findLocal(name);
}

std::vector<Frame> Interpreter::callFrames() const {
    return m_frames;
}

void Interpreter::pushFrame(std::string word, std::string module, const size_t line, const size_t column,
                            const FrameKind kind) {
    Frame frame;
    frame.word = std::move(word);
    frame.kind = kind;
    frame.module = std::move(module);
    frame.line = line;
    frame.column = column;

    // Only a block body chains to the frame it runs inside. A word call does
    // not: its locals are its own, which is the isolation a call has.
    //
    // A parent is addressed by depth, never by pointer: `m_frames` is a vector,
    // so every frame in it moves when it grows, and a pointer taken before a
    // nested call would dangle. The depth is stable for as long as the frame
    // below is alive, which is exactly as long as this frame is.
    const bool chains = kind == FrameKind::Block && !m_frames.empty();
    frame.parentDepth = chains ? m_frames.size() - 1 : 0;

    m_frames.push_back(std::move(frame));
}

void Interpreter::popFrame() {
    if (m_frames.empty()) {
        throw std::runtime_error("[ERROR]: Frame stack underflow");
    }

    m_frames.pop_back();
}

std::pair<std::vector<Token>, std::vector<Token>> Interpreter::collectIfElseEndif(size_t ifIndex) {
    std::vector<Token> ifBranch;
    std::vector<Token> elseBranch;

    bool inElse = false;
    bool sawElse = false;
    int ifDepth = 1; // We are already inside an IF
    int otherBlockDepth = 0;

    while (m_pos < m_tokens.size()) {
        const Token& tok = m_tokens[m_pos];

        switch (tok.type) {
            case TokenType::IF: {
                // Nested IF - increase depth, and store token in current branch
                ++ifDepth;
                (inElse ? elseBranch : ifBranch).push_back(consume());
                break;
            }
            case TokenType::WORD:
            case TokenType::WHILE:
            case TokenType::FOR:
            case TokenType::QUOTE:
            case TokenType::TRY: {
                ++otherBlockDepth;
                (inElse ? elseBranch : ifBranch).push_back(consume());
                break;
            }
            case TokenType::ELSE: {
                if (ifDepth == 1 && otherBlockDepth == 0) {
                    // ELSE for the current IF
                    if (sawElse) {
                        m_errorPos = m_pos;
                        throw std::runtime_error("[ERROR]: Multiple ELSE clauses in IF block");
                    }
                    sawElse = true;
                    inElse = true;
                    consume(TokenType::ELSE, "Expected ELSE after IF clause");
                    // DO NOT store the ELSE token itself
                } else {
                    // ELSE belongs to inner IF, treat as normal token
                    (inElse ? elseBranch : ifBranch).push_back(consume());
                }
                break;
            }
            case TokenType::ENDIF: {
                --ifDepth;
                if (ifDepth == 0) {
                    // This ENDIF closes the outer IF we are parsing
                    consume(TokenType::ENDIF, "[ERROR]: Expected ENDIF for IF block");
                    return {ifBranch, elseBranch};
                } else {
                    // ENDIF for inner IF, just store it
                    (inElse ? elseBranch : ifBranch).push_back(consume());
                }
                break;
            }
            case TokenType::END: {
                if (otherBlockDepth > 0) {
                    --otherBlockDepth;
                }
                (inElse ? elseBranch : ifBranch).push_back(consume());
                break;
            }
            default: {
                (inElse ? elseBranch : ifBranch).push_back(consume());
                break;
            }
        }
    }

    if (ifIndex < m_tokens.size()) {
        m_errorPos = ifIndex;
    } else {
        m_errorPos = static_cast<size_t>(-1); // Unknown, fallback
    }

    // If we reach this point, we ran out of tokens without closing the IF
    throw std::runtime_error("[ERROR]: Unbalanced IF: missing ENDIF before end of input");
}

ControlSignal Interpreter::invokeUserWord(const std::string& name, const WordDef& def) {
    const auto moduleName = def.moduleName.empty() ? currentModuleName() : def.moduleName;
    // The caller already recorded this call's site: it reads the invoking
    // token before consuming it, which this function no longer sees.
    const auto previousErrorPos = m_errorPos;

    // A failure this call raises itself points at the invoking token, so the
    // error and its trace agree. `m_errorPos` is left alone: it may be a
    // deliberate position recorded by the caller (an unbalanced `if`, say).
    const auto invocationLocation = [&]() -> EzError {
        if (m_pos > 0) {
            return locationAt(m_pos - 1);
        }
        return locationAt(m_pos);
    };

    const auto reportFailure = [&](const std::string& message) {
        return makeRuntimeException(message, invocationLocation());
    };

    // A failing host function raises its error from inside the native-word
    // call, where the interpreter's cursor is on the body's tokens; point it
    // at the word's own invocation instead.
    const auto previousReportLocation = m_reportLocation;
    m_reportLocation = invocationLocation();

    struct RestoreReportLocation {
        Interpreter& interpreter;
        std::optional<EzError> previous;
        ~RestoreReportLocation() { interpreter.m_reportLocation = previous; }
    } restoreReportLocation{*this, previousReportLocation};

    const auto module = moduleRuntime(moduleName);
    if (!module) {
        throw reportFailure("[ERROR]: Word '" + name + "' has no module environment");
    }

    m_errorPos = static_cast<size_t>(-1);

    {
        ModuleScope scope(*this, moduleName);

        if (def.arity > 0 && static_cast<int>(m_stack.size()) < def.arity) {
            throw reportFailure(
                "[ERROR]: Word '" + name + "' expects " +
                std::to_string(def.arity) + " argument(s) on the stack, but only " +
                std::to_string(m_stack.size()) + " present"
            );
        }

        if (m_callDepth >= m_maxCallDepth) {
            throw reportFailure("[ERROR]: Maximum call depth exceeded");
        }

        // The frame knows which call it is: the word, and the site it was
        // called from, so a host reading the frame stack can tell one call of
        // a word from the next.
        const auto frameSite = invocationLocation();
        pushFrame(name, frameSite.module, frameSite.line, frameSite.column);
        ++m_callDepth;

        // A call is the scope of the words it defines: they can see each other
        // and the definitions of the call that made this one, and they vanish
        // with it.
        module->localWords.emplace_back();
        struct LeaveLocalWords {
            std::shared_ptr<EzModuleRuntime> module;
            ~LeaveLocalWords() {
                if (module && !module->localWords.empty()) {
                    module->localWords.pop_back();
                }
            }
        } leaveLocalWords{module};

        try {
            const ControlSignal sig = executeBlock(def.body);
            --m_callDepth;
            popFrame();
            m_errorPos = previousErrorPos;

            if (sig == ControlSignal::Return) {
                return ControlSignal::None;
            }

            return sig;
        } catch (...) {
            --m_callDepth;
            popFrame();
            m_errorPos = previousErrorPos;
            throw;
        }
    }
}

std::vector<std::string> Interpreter::nativeWordNames() const {
    std::vector<std::string> names;
    names.reserve(m_nativeWords.size());
    for (const auto& [name, def] : m_nativeWords) {
        names.push_back(name);
    }
    // Sorted so a compiled program's list does not depend on hash order.
    std::sort(names.begin(), names.end());
    return names;
}

void Interpreter::invokeNativeWordByName(const std::string& name) {
    const auto it = m_nativeWords.find(name);
    if (it == m_nativeWords.end()) {
        throw std::runtime_error("[ERROR]: Unknown word '" + name + "'");
    }

    // The frame records the word, as a call from a script would, so a host
    // reading the trace sees a native where it was called.
    const CallScope callScope(*this, name, locationAt(m_pos));
    invokeNativeWord(name, it->second);
}

ControlSignal Interpreter::invokeNativeWord(const std::string& name, NativeWord& def) {
    if (def.arity > 0 && static_cast<int>(m_stack.size()) < def.arity) {
        throw std::runtime_error(
            "[ERROR]: Native word '" + name + "' expects " +
            std::to_string(def.arity) + " argument(s) on the stack, but only " +
            std::to_string(m_stack.size()) + " present"
        );
    }

    const ControlSignal sig = def.fn(*this);

    if (sig == ControlSignal::Return) {
        return ControlSignal::None;
    }

    return sig;
}

std::vector<Token> Interpreter::collectBlockUntilEnd() {
    std::vector<Token> block;
    int depth = 1;

    while (m_pos < m_tokens.size()) {
        const Token& tok = m_tokens[m_pos];

        switch (tok.type) {
            // Any token that starts a nested block
            case TokenType::WHILE:
            case TokenType::FOR:
            case TokenType::WORD:
            case TokenType::QUOTE:
            case TokenType::TRY:
            case TokenType::IF: {
                ++depth;
                block.push_back(consume());
                break;
            }
            // Any token that ends a nested block
            case TokenType::END:
            case TokenType::ENDIF: {
                --depth;

                if (depth == 0) {
                    // This END/ENDIF closes the outer block we are collecting
                    consume(tok.type, "[ERROR]: Expected END/ENDIF to close block");
                    return block; // Do not include closing token
                }
                // It's an inner END/ENDIF, keep it in the body
                block.push_back(consume());
                break;
            }
            default: {
                block.push_back(consume());
                break;
            }
        }
    }

    // If we get here, we ran out of tokens before depth returned to 0
    throw std::runtime_error("[ERROR]: Unbalanced block: missing END before end of input");
}

void Interpreter::executeZeroCheck() {
    // Consume the ZERO_CHECK token itself
    consume(TokenType::ZERO_CHECK, "[ERROR]: Expected ?");

    if (m_stack.empty()) {
        throw std::runtime_error("[ERROR]: Stack underflow for zero-check");
    }

    const StackValue v = m_stack.pop();

    const bool zeroLike = !isTruly(v);

    m_stack.push(zeroLike ? 1 : 0);
}

ControlSignal Interpreter::executeSingleToken() {
    if (m_pos >= m_tokens.size()) {
        return ControlSignal::None;
    }

    checkRuntime();

    const Token& tok = m_tokens[m_pos];
    const auto type = tok.type;

    const std::string tokenModuleName = tokenModule(tok, m_moduleName);
    ModuleScope moduleScope(*this, tokenModuleName);

    switch (tok.type) {
        case TokenType::INT_LITERAL:
        case TokenType::FLOAT_LITERAL:
        case TokenType::STR_LITERAL:
        case TokenType::BOOL_LITERAL:
        case TokenType::NIL_LITERAL: {
            executePush(tok.value);
            consume();
            return ControlSignal::None;
        }
        case TokenType::IDENTIFIER: {
            m_controlSignal = ControlSignal::None;
            executeIdentifier();
            return m_controlSignal;
        }

        // Variables
        case TokenType::CONST: {
            executeDefineConst();
            return ControlSignal::None;
        }
        case TokenType::VAR: {
            executeDefineVar();
            return ControlSignal::None;
        }
        case TokenType::LOAD_VARIABLE: {
            executeLoadVariable();
            return ControlSignal::None;
        }
        case TokenType::STORE_VARIABLE: {
            executeStoreVariable();
            return ControlSignal::None;
        }
        // logical ops:
        case TokenType::AND: {
            executeAnd();
            return ControlSignal::None;
        }
        case TokenType::OR: {
            executeOr();
            return ControlSignal::None;
        }
        case TokenType::NOT: {
            executeNot();
            return ControlSignal::None;
        }
        // Locals
        case TokenType::LET: {
            executeLet();
            return ControlSignal::None;
        }
        case TokenType::SET: {
            executeSet();
            return ControlSignal::None;
        }
        default: {
            // everything else via executionMap
            if (const auto it = executionMap.find(type); it != executionMap.end()) {
                m_controlSignal = ControlSignal::None;
                it->second();            // handlers themselves call consume(TokenType::X, ...)
                return m_controlSignal;
            }
        }
    }

    throw std::runtime_error("[ERROR]: Unknown token type: " + tokenTypeToString(type));
}

bool Interpreter::hasGlobal(const std::string &name) const {
    const auto& rootName = m_rootModuleName.empty() ? m_moduleName : m_rootModuleName;
    return findVisibleEnvironment(rootName, name) != nullptr;
}

StackValue Interpreter::getGlobal(const std::string &name) const {
    const auto& rootName = m_rootModuleName.empty() ? m_moduleName : m_rootModuleName;
    if (const auto env = findVisibleEnvironment(rootName, name)) {
        return *env->table->entries.at(EzTableKey{name});
    }

    throw std::runtime_error("[INTERPRETER][ERROR]: Undefined variable '" + name + "'");
}

void Interpreter::setGlobal(const std::string &name, const StackValue &value, bool isConst) {
    auto env = m_hostEnv ? m_hostEnv : m_globalEnv;
    if (!env->table) {
        env->table = std::make_shared<EzTable>();
    }
    if (m_hostEnv && !findEnvironmentWithBinding(m_hostEnv, name)) {
        const auto& rootName = m_rootModuleName.empty() ? m_moduleName : m_rootModuleName;
        if (const auto scriptEnv = findVisibleEnvironment(rootName, name)) {
            env = scriptEnv;
        }
    }
    auto& entries = env->table->entries;
    const auto it = entries.find(EzTableKey{name});

    if (it != entries.end()) {
        if (env->constNames.contains(name)) {
            throw std::runtime_error("[INTERPRETER][ERROR]: Cannot assign to const '" + name + "'");
        }

        it->second = std::make_shared<StackValue>(value);
        return;
    }

    entries[EzTableKey{name}] = std::make_shared<StackValue>(value);
    if (isConst) {
        env->constNames.insert(name);
    }
}

void Interpreter::setGlobalEnvironment(EzEnvironmentPtr env) {
    if (!env) {
        throw std::runtime_error("[INTERPRETER][ERROR]: Global environment cannot be null");
    }
    if (!env->table) {
        env->table = std::make_shared<EzTable>();
    }

    m_hostEnv = std::move(env);
    for (auto& [_, module] : m_modules) {
        if (module && module->environment) {
            module->environment->parent = m_hostEnv;
        }
    }
    resetModuleContext();
}

void Interpreter::resetModuleContext() {
    m_currentModuleName = m_rootModuleName.empty() ? m_moduleName : m_rootModuleName;
    if (const auto root = moduleRuntime(m_currentModuleName)) {
        m_globalEnv = root->environment;
    } else {
        m_globalEnv = m_hostEnv;
    }
}

EzEnvironmentPtr Interpreter::globalEnvironment() const {
    return m_hostEnv ? m_hostEnv : m_globalEnv;
}

const WordDef* Interpreter::findLocalWord(const std::string& moduleName, const std::string& name) const {
    const auto module = moduleRuntime(moduleName);
    if (!module) {
        return nullptr;
    }

    for (auto scope = module->localWords.rbegin(); scope != module->localWords.rend(); ++scope) {
        if (const auto it = scope->find(name); it != scope->end()) {
            return &it->second;
        }
    }

    return nullptr;
}

const std::string& Interpreter::currentModuleName() const {
    return m_currentModuleName;
}

std::shared_ptr<EzModuleRuntime> Interpreter::moduleRuntime(const std::string& moduleName) const {
    if (const auto module = m_modules.find(moduleName); module != m_modules.end()) {
        return module->second;
    }

    return {};
}

std::shared_ptr<EzModuleRuntime> Interpreter::currentModuleRuntime() const {
    return moduleRuntime(currentModuleName());
}

EzEnvironmentPtr Interpreter::currentModuleEnvironment() const {
    if (const auto module = currentModuleRuntime()) {
        return module->environment;
    }

    return m_globalEnv;
}

EzEnvironmentPtr Interpreter::moduleEnvironment(const std::string& moduleName) const {
    if (const auto module = moduleRuntime(moduleName)) {
        return module->environment;
    }

    return nullptr;
}

std::unordered_map<std::string, EzEnvironmentPtr> Interpreter::moduleEnvironments() const {
    std::unordered_map<std::string, EzEnvironmentPtr> result;
    result.reserve(m_modules.size());
    for (const auto& [name, module] : m_modules) {
        if (module && module->environment) {
            result.emplace(name, module->environment);
        }
    }
    return result;
}

std::vector<std::string> Interpreter::moduleNames() const {
    std::vector<std::string> result;
    result.reserve(m_modules.size());
    for (const auto& [name, module] : m_modules) {
        if (module) {
            result.push_back(name);
        }
    }
    return result;
}

const std::string& Interpreter::rootModuleName() const {
    return m_rootModuleName.empty() ? m_moduleName : m_rootModuleName;
}

bool Interpreter::isNameExported(const EzModuleRuntime& module, const std::string& name) const {
    return !module.hasExportList || module.exports.contains(name);
}

bool Interpreter::isImportAllowed(const EzModuleLink& link, const std::string& name) const {
    return link.importAll || std::find(link.importedNames.begin(), link.importedNames.end(), name) !=
                             link.importedNames.end();
}

bool Interpreter::isBindingVisible(const std::string& fromModule,
                                   const std::string& toModule,
                                   const std::string& name) const {
    if (fromModule == toModule) {
        return true;
    }

    const auto from = moduleRuntime(fromModule);
    const auto to = moduleRuntime(toModule);
    if (!from || !to || !isNameExported(*to, name)) {
        return false;
    }

    return std::any_of(from->imports.begin(), from->imports.end(), [&](const EzModuleLink& link) {
        return link.toModule == toModule && isImportAllowed(link, name);
    });
}

void Interpreter::checkRuntime() {
    if (++m_instructionCount > m_instructionBudget) {
        throw makeRuntimeException("[ERROR]: Instruction budget exceeded");
    }

    if (m_cancelRequested && m_cancelRequested()) {
        throw makeRuntimeException("[ERROR]: Execution cancelled by host");
    }
}

EzEnvironmentPtr Interpreter::findVisibleEnvironment(const std::string& moduleName, const std::string& name) const {
    const auto module = moduleRuntime(moduleName);
    if (!module || !module->environment) {
        return nullptr;
    }

    if (module->environment->table && module->environment->table->entries.contains(EzTableKey{name})) {
        return module->environment;
    }

    // Host bindings are reached through every module environment's parent and
    // intentionally take precedence over imported bindings.
    if (const auto hostOwner = findEnvironmentWithBinding(m_hostEnv, name)) {
        return hostOwner;
    }

    std::unordered_set<std::string> visited{moduleName};
    std::vector<EzEnvironmentPtr> results;
    findVisibleModuleEnvironments(moduleName, name, visited, results);

    if (results.size() > 1) {
        throw std::runtime_error("[INTERPRETER][ERROR]: Ambiguous import of '" + name +
                                 "' in module '" + moduleName + "'");
    }

    return results.empty() ? nullptr : results.front();
}

void Interpreter::findVisibleModuleEnvironments(const std::string& moduleName,
                                                const std::string& name,
                                                std::unordered_set<std::string>& visited,
                                                std::vector<EzEnvironmentPtr>& results) const {
    const auto from = moduleRuntime(moduleName);
    if (!from) {
        return;
    }

    for (const auto& link : from->imports) {
        if (!isImportAllowed(link, name) || !isBindingVisible(moduleName, link.toModule, name)) {
            continue;
        }

        if (visited.contains(link.toModule)) {
            continue;
        }

        const auto to = moduleRuntime(link.toModule);
        if (!to || !to->environment) {
            continue;
        }

        auto branchVisited = visited;
        branchVisited.insert(link.toModule);

        if (to->environment->table && to->environment->table->entries.contains(EzTableKey{name})) {
            if (std::find(results.begin(), results.end(), to->environment) == results.end()) {
                results.push_back(to->environment);
            }
            continue;
        }

        // Named imports are not re-exported. Plain includes behave like textual
        // includes and can expose bindings imported by the included module.
        if (link.importAll) {
            findVisibleModuleEnvironments(link.toModule, name, branchVisited, results);
        }
    }
}

StackValue Interpreter::getVisibleGlobal(const std::string& name) const {
    if (const auto env = findVisibleEnvironment(currentModuleName(), name)) {
        return *env->table->entries.at(EzTableKey{name});
    }

    throw std::runtime_error("[INTERPRETER][ERROR]: Undefined variable '" + name + "'");
}

const WordDef* Interpreter::findVisibleWord(const std::string& moduleName, const std::string& name) const {
    const auto module = moduleRuntime(moduleName);
    if (!module) {
        return nullptr;
    }

    // A word a running call defined shadows the module's words and imports, so
    // a nested definition is lexical: it is found without becoming global.
    if (const WordDef* local = findLocalWord(moduleName, name)) {
        return local;
    }

    if (const auto own = module->words.find(name); own != module->words.end()) {
        return &own->second;
    }

    std::unordered_set<std::string> visited{moduleName};
    std::vector<const WordDef*> results;
    findVisibleWords(moduleName, name, visited, results);

    if (results.size() > 1) {
        throw std::runtime_error("[INTERPRETER][ERROR]: Ambiguous import of word '" + name +
                                 "' in module '" + moduleName + "'");
    }

    return results.empty() ? nullptr : results.front();
}

void Interpreter::findVisibleWords(const std::string& moduleName,
                                   const std::string& name,
                                   std::unordered_set<std::string>& visited,
                                   std::vector<const WordDef*>& results) const {
    const auto from = moduleRuntime(moduleName);
    if (!from) {
        return;
    }

    for (const auto& link : from->imports) {
        if (!isImportAllowed(link, name) || !isBindingVisible(moduleName, link.toModule, name)) {
            continue;
        }

        if (visited.contains(link.toModule)) {
            continue;
        }

        const auto to = moduleRuntime(link.toModule);
        if (!to) {
            continue;
        }

        auto branchVisited = visited;
        branchVisited.insert(link.toModule);

        if (const auto word = to->words.find(name); word != to->words.end()) {
            if (std::find(results.begin(), results.end(), &word->second) == results.end()) {
                results.push_back(&word->second);
            }
            continue;
        }

        if (link.importAll) {
            findVisibleWords(link.toModule, name, branchVisited, results);
        }
    }
}

void Interpreter::execute() {
    while (m_pos < m_tokens.size()) {
        try {
            if (const ControlSignal signal = executeSingleToken(); signal == ControlSignal::Continue || signal == ControlSignal::Break || signal == ControlSignal::Return) {
                // At the top level, these are illegal
                std::string msg;
                if (signal == ControlSignal::Continue) msg = "[ERROR]: 'continue' used outside of the loop";
                else if (signal == ControlSignal::Break) msg = "[ERROR]: 'break' used outside of the loop";
                else msg = "[ERROR]: 'return' used outside of a word";

                throw std::runtime_error(msg);
            }
        }
        catch (const EzException&) {
            throw;
        }
        catch (const EzThrownValue& thrown) {
            EzException wrapped = makeRuntimeException(
                "[ERROR]: Uncaught throw: " + Utils::toDisplayString(thrown.value(), true),
                thrown.location());
            EzError error = wrapped.error();
            if (!thrown.location().trace.empty()) {
                error.trace = thrown.location().trace;
            }
            throw EzException(std::move(error));
        }
        catch (const std::exception& e) {
            throw makeRuntimeException(e.what());
        }
        catch (...) {
            // A host that throws something that is not a std::exception still
            // fails the program; the engine never lets it escape unwrapped.
            throw makeRuntimeException("Unhandled non-standard exception from a host word");
        }
    }

    resetModuleContext();
}

std::string Interpreter::buildRuntimeErrorContext(const size_t line, const size_t column) const {
    return buildRuntimeErrorContext(m_source, line, column);
}

std::string Interpreter::buildRuntimeErrorContext(const std::string& source, const size_t line, const size_t column) const {
    size_t idx = 0;
    size_t currentLine = 1;

    // Count line breaks exactly the way the tokenizer does, so a module read
    // with CRLF endings still shows the line the token was reported on. A
    // "\r\n" pair is one break, not two.
    while (currentLine < line && idx < source.size()) {
        if (source[idx] == '\r' && idx + 1 < source.size() && source[idx + 1] == '\n') {
            ++idx;
        }
        if (source[idx] == '\n' || source[idx] == '\r') {
            currentLine++;
        }
        idx++;
    }

    const size_t lineStart = idx;
    while (idx < source.size() && source[idx] != '\n' && source[idx] != '\r') {
        idx++;
    }
    const size_t lineEnd = idx;

    const std::string lineStr = source.substr(lineStart, lineEnd - lineStart);

    std::ostringstream out;
    out << "    " << lineStr << "\n";
    out << "    ";
    for (size_t i = 1; i < column; ++i) {
        out << ' ';
    }
    out << "^\n";
    return out.str();
}

EzException Interpreter::makeRuntimeException(const std::string& message) {
    size_t reportPos = m_pos;

    if (m_errorPos != static_cast<size_t>(-1) && m_errorPos < m_tokens.size()) {
        reportPos = m_errorPos;
    }

    EzError location{.module = m_moduleName};

    if (reportPos < m_tokens.size()) {
        location = locationAt(reportPos);
    }

    // A word being called reports against its invocation, not against whatever
    // its body happens to be executing (a host function raises from inside).
    // The whole position travels, module included: an included module's call
    // site must not be reported against the module that was running.
    if (m_reportLocation) {
        location = *m_reportLocation;
    }

    // A failure with no position of its own still belongs somewhere: point at
    // the last token the program ran, so a host always gets a line and column
    // for a top-level failure. Unless the caller said where it belongs: a host
    // call names its word and module and has no line to point at, so that
    // location stands as it is.
    if (location.line == 0 && !m_reportLocation && !m_tokens.empty()) {
        location = locationAt(m_tokens.size() - 1);
    }

    // A position with no module is one taken from a token that did not carry
    // its own, so it belongs to the module running right now.
    if (location.module.empty()) {
        location.module = m_moduleName;
    }

    m_errorPos = static_cast<size_t>(-1);

    // Take the snippet before moving the module name out of `location`.
    std::string snippet = snippetAt(location);

    return EzException(EzError{
        .phase = EzErrorPhase::Runtime,
        .message = message,
        .module = std::move(location.module),
        .line = location.line,
        .column = location.column,
        .snippet = std::move(snippet),
        .trace = callTrace()
    });
}

EzException Interpreter::makeRuntimeException(const std::string& message, const EzError& location) {
    m_errorPos = static_cast<size_t>(-1);

    return EzException(EzError{
        .phase = EzErrorPhase::Runtime,
        .message = message,
        .module = location.module.empty() ? m_moduleName : location.module,
        .line = location.line,
        .column = location.column,
        .snippet = snippetAt(location),
        .trace = callTrace()
    });
}

std::string Interpreter::snippetAt(const EzError& location) const {
    if (location.line == 0) {
        return {};
    }

    if (const auto moduleSource = m_moduleSources.find(location.module); moduleSource != m_moduleSources.end()) {
        return buildRuntimeErrorContext(moduleSource->second, location.line, location.column);
    }

    // A module the compiler knew about but this interpreter was not handed a
    // source for: ask the runtime module, which is built from the same text
    // its tokens were tokenized from.
    if (const auto module = m_modules.find(location.module); module != m_modules.end() && module->second &&
        !module->second->source.empty()) {
        return buildRuntimeErrorContext(module->second->source, location.line, location.column);
    }

    return buildRuntimeErrorContext(location.line, location.column);
}

EzError Interpreter::locationAt(const size_t pos) const {
    if (pos >= m_tokens.size()) {
        return EzError{.module = m_moduleName};
    }

    const Token& token = m_tokens[pos];
    return EzError{
        .module = tokenModule(token, m_moduleName),
        .line = token.line,
        .column = token.column
    };
}

std::vector<EzCallFrame> Interpreter::callTrace() const {
    std::vector<EzCallFrame> trace;
    trace.reserve(m_callStack.size());

    for (auto it = m_callStack.rbegin(); it != m_callStack.rend(); ++it) {
        trace.push_back(EzCallFrame{
            .word = it->word,
            .module = it->module,
            .line = it->line,
            .column = it->column
        });
    }

    return trace;
}

Interpreter::CallScope::CallScope(Interpreter& interpreter,
                                  const std::string& word,
                                  const EzError& site)
    : m_interpreter(interpreter) {
    m_interpreter.m_callStack.push_back(CallSite{word, site.module, site.line, site.column});
}

Interpreter::CallScope::~CallScope() {
    // Pop unconditionally: the stack is unwound by destruction, so a failure
    // between construction and the end of the scope leaves it balanced.
    if (!m_interpreter.m_callStack.empty()) {
        m_interpreter.m_callStack.pop_back();
    }
}


