#ifndef COMMON_H
#define COMMON_H

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <typeinfo>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include "EzError.h"

struct EzTable;
struct EzUserData;
struct EzBlock;
struct EzArena;
struct EzPointer;
struct EzEnvironment;

using EzTablePtr = std::shared_ptr<EzTable>;
using EzUserDataPtr = std::shared_ptr<EzUserData>;
using EzBlockPtr = std::shared_ptr<EzBlock>;
using EzArenaPtr = std::shared_ptr<EzArena>;
using EzPointerPtr = std::shared_ptr<EzPointer>;
using EzEnvironmentPtr = std::shared_ptr<EzEnvironment>;

using StackValue = std::variant<
    std::monostate,
    int,
    double,
    std::string,
    bool,
    EzTablePtr,
    EzUserDataPtr,
    EzBlockPtr,
    EzArenaPtr,
    EzPointerPtr
>;

/** A script-level throw. Kept distinct from runtime/sandbox failures. */
class EzThrownValue final : public std::exception {
public:
    explicit EzThrownValue(StackValue value, EzError location = {})
        : m_value(std::move(value)), m_location(std::move(location)) {}

    [[nodiscard]] const StackValue& value() const noexcept { return m_value; }
    [[nodiscard]] const EzError& location() const noexcept { return m_location; }
    [[nodiscard]] const char* what() const noexcept override { return "EzLang script throw"; }

private:
    StackValue m_value;
    EzError m_location;
};

struct EzTableKey {
    std::variant<int, std::string> value;

    EzTableKey() = default;

    explicit EzTableKey(const int v) : value(v) {}
    explicit EzTableKey(std::string v) : value(std::move(v)) {}
    explicit EzTableKey(const char* v) : value(std::string(v)) {}

    bool operator==(const EzTableKey& other) const = default;
};

struct EzTableKeyHash {
    size_t operator()(const EzTableKey& key) const {
        if (std::holds_alternative<int>(key.value)) {
            return std::hash<int>{}(std::get<int>(key.value));
        }

        return std::hash<std::string>{}(std::get<std::string>(key.value));
    }
};

enum class EzTableKind : std::uint8_t { Generic, Array, Object };

struct EzTable {
    std::unordered_map<EzTableKey, std::shared_ptr<StackValue>, EzTableKeyHash> entries;
    // Arrays and structs share a table representation; the kind preserves their
    // distinction when an empty value is serialized to JSON.
    EzTableKind kind = EzTableKind::Generic;

    EzTable() = default;
    explicit EzTable(std::vector<StackValue> src);

    [[nodiscard]] size_t arrayEntryCount() const;
};

struct EzUserData {
    std::shared_ptr<void> handle;
    std::string typeName;
    const std::type_info* type = nullptr;
};

/**
 * Wraps a typed shared_ptr as userdata. The C++ type is recorded so typed
 * extraction can be checked without relying on a string name alone.
 */
template <typename T>
EzUserDataPtr makeUserData(std::shared_ptr<T> handle, std::string typeName = {}) {
    if (typeName.empty()) {
        typeName = typeid(T).name();
    }

    return std::make_shared<EzUserData>(EzUserData{
        .handle = std::move(handle),
        .typeName = std::move(typeName),
        .type = &typeid(T)
    });
}

template <typename T>
StackValue makeUserDataValue(std::shared_ptr<T> handle, std::string typeName = {}) {
    return StackValue{makeUserData<T>(std::move(handle), std::move(typeName))};
}

/**
 * Returns true when value holds non-null userdata whose recorded C++ type is T.
 * If expectedType is supplied, its host-visible type name must also match.
 * Legacy userdata without a recorded C++ type is accepted by type name only.
 */
template <typename T>
bool isUserData(const StackValue& value, const std::string& expectedType = {}) {
    if (!std::holds_alternative<EzUserDataPtr>(value)) {
        return false;
    }

    const auto& userData = std::get<EzUserDataPtr>(value);
    if (!userData || !userData->handle) {
        return false;
    }

    if (expectedType.empty()) {
        return userData->type && *userData->type == typeid(T);
    }
    if (userData->typeName != expectedType) {
        return false;
    }

    return !userData->type || *userData->type == typeid(T);
}

template <typename T>
std::shared_ptr<T> getUserData(const StackValue& value, const std::string& expectedType = {}) {
    if (!isUserData<T>(value, expectedType)) {
        const std::string expected = expectedType.empty() ? typeid(T).name() : expectedType;
        std::string actual = "<none>";

        if (const auto* userData = std::get_if<EzUserDataPtr>(&value); userData && *userData) {
            actual = (*userData)->typeName.empty() ? "<unnamed>" : (*userData)->typeName;
        }

        throw EzRuntimeFailure("[INTERPRETER][ERROR]: Expected userdata of type '" + expected +
                                 "', got '" + actual + "'");
    }

    const auto userData = std::get<EzUserDataPtr>(value);
    return std::static_pointer_cast<T>(userData->handle);
}

struct EzEnvironment {
    EzTablePtr table = std::make_shared<EzTable>();
    std::unordered_set<std::string> constNames;
    EzEnvironmentPtr parent;
};

inline EzTable::EzTable(std::vector<StackValue> src) : kind(EzTableKind::Array) {
    entries.reserve(src.size());

    for (size_t i = 0; i < src.size(); ++i) {
        entries.emplace(EzTableKey{static_cast<int>(i)}, std::make_shared<StackValue>(std::move(src[i])));
    }
}

inline size_t EzTable::arrayEntryCount() const {
    size_t count = 0;

    for (const auto& [key, _] : entries) {
        if (std::holds_alternative<int>(key.value)) {
            ++count;
        }
    }

    return count;
}

// StackValue is complete now. EzMemory.h defines the arena and pointer structs
// that the variant above names, plus the shared validation helpers used by the
// native words on both execution paths.
#include "EzMemory.h"

#endif //COMMON_H
