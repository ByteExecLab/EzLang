#include "Json.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {
    bool validUtf8(const std::string& value) {
        std::size_t i = 0;
        while (i < value.size()) {
            const auto first = static_cast<unsigned char>(value[i]);
            if (first <= 0x7f) {
                ++i;
                continue;
            }

            std::size_t length = 0;
            if (first >= 0xc2 && first <= 0xdf) {
                length = 2;
            } else if (first >= 0xe0 && first <= 0xef) {
                length = 3;
            } else if (first >= 0xf0 && first <= 0xf4) {
                length = 4;
            } else {
                return false;
            }
            if (i + length > value.size()) {
                return false;
            }

            for (std::size_t j = 1; j < length; ++j) {
                const auto next = static_cast<unsigned char>(value[i + j]);
                if (next < 0x80 || next > 0xbf) {
                    return false;
                }
            }

            const auto second = static_cast<unsigned char>(value[i + 1]);
            if ((first == 0xe0 && second < 0xa0) ||
                (first == 0xed && second > 0x9f) ||
                (first == 0xf0 && second < 0x90) ||
                (first == 0xf4 && second > 0x8f)) {
                return false;
            }
            i += length;
        }
        return true;
    }

    void appendUtf8(std::string& out, const std::uint32_t codepoint) {
        if (codepoint <= 0x7f) {
            out.push_back(static_cast<char>(codepoint));
        } else if (codepoint <= 0x7ff) {
            out.push_back(static_cast<char>(0xc0 | (codepoint >> 6)));
            out.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
        } else if (codepoint <= 0xffff) {
            out.push_back(static_cast<char>(0xe0 | (codepoint >> 12)));
            out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f)));
            out.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
        } else {
            out.push_back(static_cast<char>(0xf0 | (codepoint >> 18)));
            out.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3f)));
            out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f)));
            out.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
        }
    }

    class Parser {
    public:
        Parser(const std::string& source, const EzJsonBudget& budget)
            : m_source(source), m_budget(budget) {
            m_budget.ensureStringBytes(m_source.size(), "json-parse");
        }

        StackValue parseDocument() {
            skipWhitespace();
            StackValue value = parseValue(0);
            skipWhitespace();
            if (m_pos != m_source.size()) {
                fail("unexpected trailing characters");
            }
            return value;
        }

    private:
        [[noreturn]] void fail(const std::string& reason) const {
            throw std::runtime_error("[ERROR]: json-parse: invalid JSON at byte " +
                                     std::to_string(m_pos) + ": " + reason);
        }

        void skipWhitespace() {
            while (m_pos < m_source.size()) {
                const char c = m_source[m_pos];
                if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
                    break;
                }
                ++m_pos;
            }
        }

        bool consume(const char c) {
            if (m_pos < m_source.size() && m_source[m_pos] == c) {
                ++m_pos;
                return true;
            }
            return false;
        }

        void expect(const char c, const char* message) {
            if (!consume(c)) {
                fail(message);
            }
        }

        StackValue parseValue(const std::size_t depth) {
            skipWhitespace();
            if (m_pos >= m_source.size()) {
                fail("expected a value");
            }
            if (depth > m_budget.maxDepth) {
                fail("maximum nesting depth exceeded (max " +
                     std::to_string(m_budget.maxDepth) + ")");
            }

            switch (m_source[m_pos]) {
                case 'n': return parseLiteral("null", StackValue{std::monostate{}});
                case 't': return parseLiteral("true", StackValue{true});
                case 'f': return parseLiteral("false", StackValue{false});
                case '"': return StackValue{parseString()};
                case '[':
                    if (depth >= m_budget.maxDepth) {
                        fail("maximum nesting depth exceeded (max " +
                             std::to_string(m_budget.maxDepth) + ")");
                    }
                    return StackValue{parseArray(depth)};
                case '{':
                    if (depth >= m_budget.maxDepth) {
                        fail("maximum nesting depth exceeded (max " +
                             std::to_string(m_budget.maxDepth) + ")");
                    }
                    return StackValue{parseObject(depth)};
                default:
                    if (m_source[m_pos] == '-' ||
                        (m_source[m_pos] >= '0' && m_source[m_pos] <= '9')) {
                        return parseNumber();
                    }
                    fail("expected a value");
            }
        }

        StackValue parseLiteral(const char* literal, StackValue value) {
            const std::string_view expected(literal);
            if (m_source.compare(m_pos, expected.size(), expected) != 0) {
                fail(std::string("expected '") + literal + "'");
            }
            m_pos += expected.size();
            return value;
        }

        std::uint32_t parseHexQuad() {
            if (m_pos + 4 > m_source.size()) {
                fail("incomplete unicode escape");
            }
            std::uint32_t value = 0;
            for (int i = 0; i < 4; ++i) {
                const char c = m_source[m_pos++];
                value <<= 4;
                if (c >= '0' && c <= '9') value |= static_cast<std::uint32_t>(c - '0');
                else if (c >= 'a' && c <= 'f') value |= static_cast<std::uint32_t>(c - 'a' + 10);
                else if (c >= 'A' && c <= 'F') value |= static_cast<std::uint32_t>(c - 'A' + 10);
                else fail("invalid unicode escape");
            }
            return value;
        }

        std::string parseString() {
            expect('"', "expected string");
            std::string value;
            bool closed = false;
            while (m_pos < m_source.size()) {
                const unsigned char c = static_cast<unsigned char>(m_source[m_pos++]);
                if (c == '"') {
                    closed = true;
                    break;
                }
                if (c < 0x20) {
                    fail("unescaped control character in string");
                }
                if (c != '\\') {
                    value.push_back(static_cast<char>(c));
                    continue;
                }
                if (m_pos >= m_source.size()) {
                    fail("incomplete escape sequence");
                }
                const char escape = m_source[m_pos++];
                switch (escape) {
                    case '"': value.push_back('"'); break;
                    case '\\': value.push_back('\\'); break;
                    case '/': value.push_back('/'); break;
                    case 'b': value.push_back('\b'); break;
                    case 'f': value.push_back('\f'); break;
                    case 'n': value.push_back('\n'); break;
                    case 'r': value.push_back('\r'); break;
                    case 't': value.push_back('\t'); break;
                    case 'u': {
                        std::uint32_t codepoint = parseHexQuad();
                        if (codepoint >= 0xd800 && codepoint <= 0xdbff) {
                            if (m_pos + 2 > m_source.size() || m_source[m_pos] != '\\' ||
                                m_source[m_pos + 1] != 'u') {
                                fail("high surrogate must be followed by a low surrogate");
                            }
                            m_pos += 2;
                            const std::uint32_t low = parseHexQuad();
                            if (low < 0xdc00 || low > 0xdfff) {
                                fail("invalid low surrogate");
                            }
                            codepoint = 0x10000 + ((codepoint - 0xd800) << 10) + (low - 0xdc00);
                        } else if (codepoint >= 0xdc00 && codepoint <= 0xdfff) {
                            fail("unexpected low surrogate");
                        }
                        appendUtf8(value, codepoint);
                        break;
                    }
                    default:
                        fail("invalid escape sequence");
                }
            }
            if (!closed) {
                fail("unterminated string");
            }
            if (!validUtf8(value)) {
                fail("string contains invalid UTF-8");
            }
            m_budget.ensureStringBytes(value.size(), "json-parse");
            m_budget.chargeAllocation(value.size(), "json-parse");
            return value;
        }

        StackValue parseNumber() {
            const std::size_t start = m_pos;
            consume('-');
            if (consume('0')) {
                if (m_pos < m_source.size() && m_source[m_pos] >= '0' && m_source[m_pos] <= '9') {
                    fail("leading zeros are not allowed in numbers");
                }
            } else {
                if (m_pos >= m_source.size() || m_source[m_pos] < '1' || m_source[m_pos] > '9') {
                    fail("invalid number");
                }
                while (m_pos < m_source.size() && m_source[m_pos] >= '0' && m_source[m_pos] <= '9') {
                    ++m_pos;
                }
            }

            bool integral = true;
            if (consume('.')) {
                integral = false;
                if (m_pos >= m_source.size() || m_source[m_pos] < '0' || m_source[m_pos] > '9') {
                    fail("fraction requires at least one digit");
                }
                while (m_pos < m_source.size() && m_source[m_pos] >= '0' && m_source[m_pos] <= '9') {
                    ++m_pos;
                }
            }
            if (m_pos < m_source.size() && (m_source[m_pos] == 'e' || m_source[m_pos] == 'E')) {
                integral = false;
                ++m_pos;
                if (m_pos < m_source.size() && (m_source[m_pos] == '+' || m_source[m_pos] == '-')) {
                    ++m_pos;
                }
                if (m_pos >= m_source.size() || m_source[m_pos] < '0' || m_source[m_pos] > '9') {
                    fail("exponent requires at least one digit");
                }
                while (m_pos < m_source.size() && m_source[m_pos] >= '0' && m_source[m_pos] <= '9') {
                    ++m_pos;
                }
            }

            const char* first = m_source.data() + start;
            const char* last = m_source.data() + m_pos;
            if (integral) {
                int value = 0;
                const auto result = std::from_chars(first, last, value);
                if (result.ec == std::errc{} && result.ptr == last) {
                    return value;
                }
            }

            double value = 0.0;
            const auto result = std::from_chars(first, last, value, std::chars_format::general);
            if (result.ec != std::errc{} || result.ptr != last || !std::isfinite(value)) {
                fail("number is outside the supported numeric range");
            }
            return value;
        }

        EzTablePtr parseArray(const std::size_t depth) {
            expect('[', "expected '['");
            auto table = std::make_shared<EzTable>();
            table->kind = EzTableKind::Array;
            skipWhitespace();
            if (consume(']')) {
                return table;
            }

            std::size_t index = 0;
            while (true) {
                m_budget.ensureTableCapacity(table->entries.size(), 1, "json-parse");
                m_budget.chargeAllocation(1, "json-parse");
                StackValue value = parseValue(depth + 1);
                if (index > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
                    fail("array has too many elements");
                }
                table->entries.emplace(EzTableKey{static_cast<int>(index++)},
                                       std::make_shared<StackValue>(std::move(value)));
                skipWhitespace();
                if (consume(']')) {
                    return table;
                }
                expect(',', "expected ',' or ']' in array");
                skipWhitespace();
            }
        }

        EzTablePtr parseObject(const std::size_t depth) {
            expect('{', "expected '{'");
            auto table = std::make_shared<EzTable>();
            table->kind = EzTableKind::Object;
            skipWhitespace();
            if (consume('}')) {
                return table;
            }

            while (true) {
                if (m_pos >= m_source.size() || m_source[m_pos] != '"') {
                    fail("object keys must be strings");
                }
                std::string key = parseString();
                if (table->entries.contains(EzTableKey{key})) {
                    fail("duplicate object key");
                }
                skipWhitespace();
                expect(':', "expected ':' after object key");
                m_budget.ensureTableCapacity(table->entries.size(), 1, "json-parse");
                m_budget.chargeAllocation(1, "json-parse");
                StackValue value = parseValue(depth + 1);
                table->entries.emplace(EzTableKey{std::move(key)},
                                       std::make_shared<StackValue>(std::move(value)));
                skipWhitespace();
                if (consume('}')) {
                    return table;
                }
                expect(',', "expected ',' or '}' in object");
                skipWhitespace();
            }
        }

        const std::string& m_source;
        const EzJsonBudget& m_budget;
        std::size_t m_pos = 0;
    };

    class Writer {
    public:
        explicit Writer(const EzJsonBudget& budget) : m_budget(budget) {}

        std::string write(const StackValue& value) {
            writeValue(value, 0);
            return std::move(m_output);
        }

    private:
        void append(const std::string_view text) {
            if (text.size() > std::numeric_limits<std::size_t>::max() - m_output.size()) {
                throw std::runtime_error("[ERROR]: json-stringify: output is too large");
            }
            const std::size_t size = m_output.size() + text.size();
            m_budget.ensureStringBytes(size, "json-stringify");
            m_budget.chargeAllocation(text.size(), "json-stringify");
            m_output.append(text.data(), text.size());
        }

        void appendEscapedString(const std::string& value) {
            if (!validUtf8(value)) {
                throw std::runtime_error("[ERROR]: json-stringify: string contains invalid UTF-8");
            }
            append("\"");
            static constexpr char hex[] = "0123456789abcdef";
            for (const unsigned char c : value) {
                switch (c) {
                    case '"': append("\\\""); break;
                    case '\\': append("\\\\"); break;
                    case '\b': append("\\b"); break;
                    case '\f': append("\\f"); break;
                    case '\n': append("\\n"); break;
                    case '\r': append("\\r"); break;
                    case '\t': append("\\t"); break;
                    default:
                        if (c < 0x20) {
                            char escaped[] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 0x0f]};
                            append(std::string_view(escaped, sizeof(escaped)));
                        } else {
                            const char byte = static_cast<char>(c);
                            append(std::string_view(&byte, 1));
                        }
                        break;
                }
            }
            append("\"");
        }

        void writeTable(const EzTablePtr& table, const std::size_t depth) {
            if (!table) {
                throw std::runtime_error("[ERROR]: json-stringify: null table handle");
            }
            if (depth >= m_budget.maxDepth) {
                throw std::runtime_error("[ERROR]: json-stringify: maximum nesting depth exceeded (max " +
                                         std::to_string(m_budget.maxDepth) + ")");
            }
            if (!m_activeTables.insert(table.get()).second) {
                throw std::runtime_error("[ERROR]: json-stringify: cyclic table reference");
            }
            struct RemoveFromPath {
                std::unordered_set<const EzTable*>& path;
                const EzTable* table;
                ~RemoveFromPath() { path.erase(table); }
            } remove{m_activeTables, table.get()};

            if (table->entries.empty()) {
                append(table->kind == EzTableKind::Object ? "{}" : "[]");
                return;
            }

            bool allArrayKeys = true;
            bool allObjectKeys = true;
            for (const auto& [key, _] : table->entries) {
                allArrayKeys = allArrayKeys && std::holds_alternative<int>(key.value);
                allObjectKeys = allObjectKeys && std::holds_alternative<std::string>(key.value);
            }
            if (!allArrayKeys && !allObjectKeys) {
                throw std::runtime_error("[ERROR]: json-stringify: table cannot mix array and object keys");
            }

            if (allArrayKeys) {
                std::vector<std::pair<int, const StackValue*>> elements;
                elements.reserve(table->entries.size());
                for (const auto& [key, value] : table->entries) {
                    elements.emplace_back(std::get<int>(key.value), value.get());
                }
                std::sort(elements.begin(), elements.end(), [](const auto& left, const auto& right) {
                    return left.first < right.first;
                });
                for (std::size_t i = 0; i < elements.size(); ++i) {
                    if (elements[i].first < 0 || static_cast<std::size_t>(elements[i].first) != i) {
                        throw std::runtime_error("[ERROR]: json-stringify: array keys must be dense from zero");
                    }
                }
                append("[");
                for (std::size_t i = 0; i < elements.size(); ++i) {
                    if (i != 0) append(",");
                    writeValue(*elements[i].second, depth + 1);
                }
                append("]");
                return;
            }

            std::vector<std::pair<std::string, const StackValue*>> fields;
            fields.reserve(table->entries.size());
            for (const auto& [key, value] : table->entries) {
                fields.emplace_back(std::get<std::string>(key.value), value.get());
            }
            std::sort(fields.begin(), fields.end(), [](const auto& left, const auto& right) {
                return left.first < right.first;
            });
            append("{");
            for (std::size_t i = 0; i < fields.size(); ++i) {
                if (i != 0) append(",");
                appendEscapedString(fields[i].first);
                append(":");
                writeValue(*fields[i].second, depth + 1);
            }
            append("}");
        }

        void writeValue(const StackValue& value, const std::size_t depth) {
            if (std::holds_alternative<std::monostate>(value)) {
                append("null");
            } else if (const auto* integer = std::get_if<int>(&value)) {
                append(std::to_string(*integer));
            } else if (const auto* number = std::get_if<double>(&value)) {
                if (!std::isfinite(*number)) {
                    throw std::runtime_error("[ERROR]: json-stringify: non-finite numbers are not valid JSON");
                }
                char buffer[128];
                const auto result = std::to_chars(buffer, buffer + sizeof(buffer), *number,
                                                   std::chars_format::general,
                                                   std::numeric_limits<double>::max_digits10);
                if (result.ec != std::errc{}) {
                    throw std::runtime_error("[ERROR]: json-stringify: number conversion failed");
                }
                append(std::string_view(buffer, static_cast<std::size_t>(result.ptr - buffer)));
            } else if (const auto* boolean = std::get_if<bool>(&value)) {
                append(*boolean ? "true" : "false");
            } else if (const auto* string = std::get_if<std::string>(&value)) {
                appendEscapedString(*string);
            } else if (const auto* table = std::get_if<EzTablePtr>(&value)) {
                writeTable(*table, depth);
            } else {
                throw std::runtime_error("[ERROR]: json-stringify: unsupported EzLang value type");
            }
        }

        const EzJsonBudget& m_budget;
        std::string m_output;
        std::unordered_set<const EzTable*> m_activeTables;
    };
}

namespace EzJson {
    StackValue parse(const std::string& source, const EzJsonBudget& budget) {
        return Parser(source, budget).parseDocument();
    }

    std::string stringify(const StackValue& value, const EzJsonBudget& budget) {
        return Writer(budget).write(value);
    }
}
