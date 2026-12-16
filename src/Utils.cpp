#include "Utils.h"

#include <algorithm>
#include <type_traits>
#include <variant>

bool Utils::isNumber(const StackValue& value) {
    return std::holds_alternative<int>(value) || std::holds_alternative<double>(value) ||
           std::holds_alternative<bool>(value);
}

bool Utils::bothInt(const StackValue& a, const StackValue& b) {
    return std::holds_alternative<int>(a) && std::holds_alternative<int>(b);
}

double Utils::toDouble(const StackValue& value) {
    if (std::holds_alternative<int>(value)) {
        return std::get<int>(value);
    }

    if (std::holds_alternative<double>(value)) {
        return std::get<double>(value);
    }

    if (std::holds_alternative<bool>(value)) {
        return std::get<bool>(value) ? 1.0 : 0.0;
    }

    throw EzRuntimeFailure("[ERROR]: Expected numeric value, got non-numeric type");
}

std::string Utils::toDisplayString(const StackValue& value, const bool quoteStrings) {
    return std::visit([quoteStrings](const auto& v) -> std::string {
        using T = std::decay_t<decltype(v)>;

        if constexpr (std::is_same_v<T, std::monostate>) {
            return "nil";
        } else if constexpr (std::is_same_v<T, int>) {
            return std::to_string(v);
        } else if constexpr (std::is_same_v<T, double>) {
            return std::to_string(v);
        } else if constexpr (std::is_same_v<T, std::string>) {
            return quoteStrings ? ('"' + v + '"') : v;
        } else if constexpr (std::is_same_v<T, bool>) {
            return v ? "true" : "false";
        } else if constexpr (std::is_same_v<T, EzTablePtr>) {
            if (!v) {
                return "<table:null>";
            }

            return "<table entries=" + std::to_string(v->entries.size()) + ">";
        } else if constexpr (std::is_same_v<T, EzUserDataPtr>) {
            if (!v) {
                return "<userdata:null>";
            }

            return "<userdata:" + v->typeName + ">";
        } else if constexpr (std::is_same_v<T, EzBlockPtr>) {
            // A quote is an opaque callable value, not a listing of its body:
            // the same text comes from both engines.
            return "<block>";
        } else if constexpr (std::is_same_v<T, EzArenaPtr>) {
            if (!v) {
                return "<arena:null>";
            }
            return "<arena>";
        } else if constexpr (std::is_same_v<T, EzPointerPtr>) {
            if (!v) {
                return "<ptr:null>";
            }
            // No addresses: a pointer is a checked handle, and its text must
            // stay identical between runs and between engines.
            return "<ptr>";
        } else {
            return "<unknown>";
        }
    }, value);
}

std::string Utils::traceText(const std::vector<StackValue>& values) {
    std::string out;
    auto put = [&out](const std::string& text) { out += text; };

    put("\n[TRACE] Current Stack State:\n");
    put("-------------------------------------\n");
    put("Index     Type      Value\n");
    put("-------------------------------------\n");

    for (size_t i = 0; i < values.size(); ++i) {
        std::string row = std::to_string(i);
        row.resize(std::max<size_t>(row.size(), 10), ' ');
        out += row;

        const std::string type = std::visit([](const auto& v) -> std::string {
            using T = std::decay_t<decltype(v)>;
            if constexpr (std::is_same_v<T, std::monostate>) {
                return "nil";
            } else if constexpr (std::is_same_v<T, int>) {
                return "int";
            } else if constexpr (std::is_same_v<T, double>) {
                return "double";
            } else if constexpr (std::is_same_v<T, std::string>) {
                return "string";
            } else if constexpr (std::is_same_v<T, bool>) {
                return "bool";
            } else if constexpr (std::is_same_v<T, EzTablePtr>) {
                return "table";
            } else if constexpr (std::is_same_v<T, EzUserDataPtr>) {
                return "userdata";
            } else if constexpr (std::is_same_v<T, EzBlockPtr>) {
                return "block";
            } else if constexpr (std::is_same_v<T, EzArenaPtr>) {
                return "arena";
            } else if constexpr (std::is_same_v<T, EzPointerPtr>) {
                return "ptr";
            } else {
                return "unknown";
            }
        }, values[i]);

        std::string paddedType = type;
        paddedType.resize(10, ' ');
        out += paddedType;
        out += Utils::toDisplayString(values[i], true);
        out += '\n';
    }

    if (values.empty()) {
        put("[empty stack]\n");
    }

    put("-------------------------------------\n");
    put("Top of stack is at index: ");
    put(std::to_string(values.empty() ? 0 : values.size() - 1));
    put("\n\n");

    return out;
}
