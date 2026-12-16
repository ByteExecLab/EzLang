//
// Created by marek on 12/16/2026.
//

#include "EzStringStd.h"

#include "Common.h"
#include "Interpreter.h"

#include <cctype>
#include <charconv>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace {
    using Args = std::vector<StackValue>;

    [[noreturn]] void fail(const char* op, const std::string& message) {
        throw std::runtime_error(std::string("[ERROR]: ") + op + ": " + message);
    }

    const std::string& expectString(const StackValue& v, const char* op) {
        if (const auto* s = std::get_if<std::string>(&v)) {
            return *s;
        }
        fail(op, "expected string");
    }

    int expectInt(const StackValue& v, const char* op) {
        if (const auto* i = std::get_if<int>(&v)) {
            return *i;
        }
        fail(op, "expected integer");
    }

    void requireAddressable(const std::string& s, const char* op) {
        if (s.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
            fail(op, "string is too long for int offsets/results");
        }
    }

    void pushBounded(Interpreter& I, std::string out, const char* op) {
        I.ensureStringBytes(out.size(), op);
        I.chargeAllocation(out.size(), op);
        I.stack().push(StackValue{std::move(out)});
    }

    std::size_t checkedAdd(const std::size_t a, const std::size_t b, const char* op) {
        if (b > std::numeric_limits<std::size_t>::max() - a) {
            fail(op, "size overflow");
        }
        return a + b;
    }

    std::size_t checkedMul(const std::size_t a, const std::size_t b, const char* op) {
        if (a != 0 && b > std::numeric_limits<std::size_t>::max() / a) {
            fail(op, "size overflow");
        }
        return a * b;
    }

    std::size_t countOccurrences(const std::string& s, const std::string& needle) {
        if (needle.empty()) {
            return 0;
        }

        std::size_t count = 0;
        std::size_t pos = 0;
        while ((pos = s.find(needle, pos)) != std::string::npos) {
            ++count;
            pos += needle.size();   // non-overlapping matches
        }
        return count;
    }

    const EzTable& expectTable(const StackValue& v, const char* op) {
        const auto* t = std::get_if<EzTablePtr>(&v);
        if (!t || !*t) {
            fail(op, "expected table");
        }
        return **t;
    }

    std::vector<const std::string*> denseStringParts(
        const EzTable& table,
        std::size_t& totalBytes,
        const char* op
    ) {
        if (table.entries.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
            fail(op, "array has too many entries");
        }

        std::vector<const std::string*> parts;
        parts.reserve(table.entries.size());
        totalBytes = 0;

        for (std::size_t i = 0; i < table.entries.size(); ++i) {
            const auto it = table.entries.find(EzTableKey{static_cast<int>(i)});
            if (it == table.entries.end() || !it->second) {
                fail(op, "expected dense array of strings");
            }

            const auto* s = std::get_if<std::string>(&*it->second);
            if (!s) {
                fail(op, "array elements must be strings");
            }

            totalBytes = checkedAdd(totalBytes, s->size(), op);
            parts.push_back(s);
        }

        return parts;
    }

    bool isAsciiSpace(const unsigned char c) {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
    }

    std::string formatInt(const int value) {
        return std::to_string(value);
    }

    std::string formatDouble(const double value, const char* op) {
        if (!std::isfinite(value)) {
            fail(op, "non-finite number cannot be converted");
        }

        char buffer[64];
        const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::general);
        if (result.ec != std::errc{}) {
            fail(op, "number formatting failed");
        }
        return std::string(buffer, result.ptr);
    }

    double parseDoubleStrict(const std::string& s, const char* op) {
        // Strict: parse the whole string, no trailing junk, no locale surprises.
        // std::from_chars for double is preferred; fall back to stod with checks.
        if (s.empty()) {
            fail(op, "invalid number string");
        }

        double value = 0.0;
#if defined(__cpp_lib_to_chars) && __cpp_lib_to_chars >= 201611L
        const char* first = s.data();
        const char* last = first + s.size();
        const auto [ptr, ec] = std::from_chars(first, last, value, std::chars_format::general);
        if (ec == std::errc{} && ptr == last && std::isfinite(value)) {
            return value;
        }
        // Fall through to stod for cases/platforms where from_chars(double) is limited.
#endif
        try {
            std::size_t idx = 0;
            value = std::stod(s, &idx);
            if (idx != s.size() || !std::isfinite(value)) {
                fail(op, "invalid number string");
            }
            return value;
        } catch (...) {
            fail(op, "invalid number string");
        }
    }
}

namespace EzStringStd {
    void registerWords(Interpreter& I) {
        I.registerNativeWord("string-len", 1, [](Interpreter& I) -> ControlSignal {
            const StackValue v = I.stack().pop();
            const auto& s = expectString(v, "string-len");
            requireAddressable(s, "string-len");
            I.stack().push(static_cast<int>(s.size()));
            return ControlSignal::None;
        });

        I.registerNativeWord("string-slice", 3, [](Interpreter& I) -> ControlSignal {
            const StackValue countV = I.stack().pop(); // Top
            const StackValue startV = I.stack().pop();
            const StackValue value = I.stack().pop(); // Bottom

            const auto& s = expectString(value, "string-slice");
            const int start = expectInt(startV, "string-slice");
            const int count = expectInt(countV, "string-slice");
            requireAddressable(s, "string-slice");

            // start: 0-based byte offset. Negative count from the end
            std::size_t from = 0;
            if (start >= 0) {
                from = static_cast<std::size_t>(start);
            } else {
                if (start < -static_cast<int>(s.size())) {
                    fail("string-slice", "start out of range");
                }
                from = s.size() - static_cast<std::size_t>(-start);
            }

            if (from > s.size()) {
                fail("string-slice", "start out of range");
            }

            // count: number of bytes, or -1 meaning "through the end".
            std::size_t take = 0;
            if (count == -1) {
                take = s.size() - from;
            } else if (count < 0) {
                fail("string-slice", "count must be non-negative or -1");
            } else {
                take = static_cast<std::size_t>(count);
                if (take > s.size() - from) {
                    fail("string-slice", "slice extends past end");
                }
            }

            pushBounded(I, s.substr(from, take), "string-slice");
            return ControlSignal::None;
        });

        I.registerNativeWord("string-find", 2, [](Interpreter& I) -> ControlSignal {
            const StackValue needleV = I.stack().pop(); // Top
            const StackValue hayV = I.stack().pop(); // Bottom

            const auto& hay = expectString(hayV, "string-find");
            const auto& needle = expectString(needleV, "string-find");
            requireAddressable(hay, "string-find");

            const std::size_t pos = hay.find(needle);
            I.stack().push(pos == std::string::npos ? -1 : static_cast<int>(pos));

            return ControlSignal::None;
        });

        I.registerNativeWord("string-contains", 2, [](Interpreter& I) -> ControlSignal {
            const StackValue needleV = I.stack().pop(); // Top
            const StackValue hayV = I.stack().pop(); // Bottom

            const auto& hay = expectString(hayV, "string-contains");
            const auto& needle = expectString(needleV, "string-contains");

            I.stack().push(hay.find(needle) != std::string::npos);

            return ControlSignal::None;
        });

        I.registerNativeWord("string-starts-with", 2, [](Interpreter& I) -> ControlSignal {
            const StackValue prefixV = I.stack().pop(); // top
            const StackValue valueV  = I.stack().pop(); // bottom

            const auto& s = expectString(valueV, "string-starts-with");
            const auto& prefix = expectString(prefixV, "string-starts-with");

            I.stack().push(
                s.size() >= prefix.size() &&
                s.compare(0, prefix.size(), prefix) == 0
            );
            return ControlSignal::None;
        });

        I.registerNativeWord("string-ends-with", 2, [](Interpreter& I) -> ControlSignal {
            const StackValue suffixV = I.stack().pop(); // top
            const StackValue valueV  = I.stack().pop(); // bottom

            const auto& s = expectString(valueV, "string-ends-with");
            const auto& suffix = expectString(suffixV, "string-ends-with");

            I.stack().push(
                s.size() >= suffix.size() &&
                s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0
            );
            return ControlSignal::None;
        });

        I.registerNativeWord("string-split", 2, [](Interpreter& I) -> ControlSignal {
            const StackValue sepV   = I.stack().pop(); // top
            const StackValue valueV = I.stack().pop(); // bottom

            const auto& s = expectString(valueV, "string-split");
            const auto& sep = expectString(sepV, "string-split");

            if (sep.empty()) {
                fail("string-split", "separator must not be empty");
            }
            requireAddressable(s, "string-split");

            const std::size_t matches = countOccurrences(s, sep);
            const std::size_t partsCount = checkedAdd(matches, 1, "string-split");

            if (partsCount > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
                fail("string-split", "too many parts for an array");
            }

            I.ensureTableCapacity(0, partsCount, "string-split");
            I.chargeAllocation(partsCount, "string-split");

            // Result bytes = input bytes minus removed separators.
            const std::size_t removed = checkedMul(matches, sep.size(), "string-split");
            if (removed > s.size()) {
                fail("string-split", "invalid separator count");
            }
            const std::size_t totalBytes = s.size() - removed;

            I.ensureStringBytes(totalBytes, "string-split");
            I.chargeAllocation(totalBytes, "string-split");

            std::vector<StackValue> parts;
            parts.reserve(partsCount);

            std::size_t pos = 0;
            for (;;) {
                const std::size_t next = s.find(sep, pos);
                if (next == std::string::npos) {
                    parts.emplace_back(s.substr(pos));
                    break;
                }
                parts.emplace_back(s.substr(pos, next - pos));
                pos = next + sep.size();
            }

            I.stack().push(std::make_shared<EzTable>(std::move(parts)));
            return ControlSignal::None;
        });

        I.registerNativeWord("string-join", 2, [](Interpreter& I) -> ControlSignal {
            const StackValue sepV   = I.stack().pop(); // top
            const StackValue arrayV = I.stack().pop(); // bottom

            const auto& sep = expectString(sepV, "string-join");
            const auto& table = expectTable(arrayV, "string-join");

            std::size_t totalBytes = 0;
            const auto parts = denseStringParts(table, totalBytes, "string-join");

            if (!parts.empty()) {
                const std::size_t separators = checkedMul(parts.size() - 1, sep.size(), "string-join");
                totalBytes = checkedAdd(totalBytes, separators, "string-join");
            }

            I.ensureStringBytes(totalBytes, "string-join");
            I.chargeAllocation(totalBytes, "string-join");

            std::string out;
            out.reserve(totalBytes);

            for (std::size_t i = 0; i < parts.size(); ++i) {
                if (i != 0) {
                    out += sep;
                }
                out += *parts[i];
            }

            I.stack().push(StackValue{std::move(out)});
            return ControlSignal::None;
        });

        I.registerNativeWord("string-replace", 3, [](Interpreter& I) -> ControlSignal {
            const StackValue replV   = I.stack().pop(); // top
            const StackValue needleV = I.stack().pop();
            const StackValue valueV  = I.stack().pop(); // bottom

            const auto& s = expectString(valueV, "string-replace");
            const auto& needle = expectString(needleV, "string-replace");
            const auto& repl = expectString(replV, "string-replace");

            if (needle.empty()) {
                fail("string-replace", "needle must not be empty");
            }

            const std::size_t matches = countOccurrences(s, needle);

            // outSize = s.size() - matches*needle.size() + matches*repl.size()
            const std::size_t removed = checkedMul(matches, needle.size(), "string-replace");
            const std::size_t added   = checkedMul(matches, repl.size(), "string-replace");
            if (removed > s.size()) {
                fail("string-replace", "invalid match count");
            }
            const std::size_t outSize = checkedAdd(s.size() - removed, added, "string-replace");

            I.ensureStringBytes(outSize, "string-replace");
            I.chargeAllocation(outSize, "string-replace");

            std::string out;
            out.reserve(outSize);

            std::size_t pos = 0;
            for (;;) {
                const std::size_t next = s.find(needle, pos);
                if (next == std::string::npos) {
                    out.append(s, pos, std::string::npos);
                    break;
                }
                out.append(s, pos, next - pos);
                out.append(repl);
                pos = next + needle.size(); // non-overlapping
            }

            I.stack().push(StackValue{std::move(out)});
            return ControlSignal::None;
        });

        I.registerNativeWord("string-trim", 1, [](Interpreter& I) -> ControlSignal {
            const StackValue valueV = I.stack().pop();
            const auto& s = expectString(valueV, "string-trim");

            std::size_t begin = 0;
            while (begin < s.size() && isAsciiSpace(static_cast<unsigned char>(s[begin]))) {
                ++begin;
            }

            std::size_t end = s.size();
            while (end > begin && isAsciiSpace(static_cast<unsigned char>(s[end - 1]))) {
                --end;
            }

            pushBounded(I, s.substr(begin, end - begin), "string-trim");
            return ControlSignal::None;
        });

        I.registerNativeWord("to-string", 1, [](Interpreter& I) -> ControlSignal {
            const StackValue v = I.stack().pop();

            if (const auto* s = std::get_if<std::string>(&v)) {
                I.stack().push(*s); // identity; no new allocation
                return ControlSignal::None;
            }

            std::string out;
            if (std::holds_alternative<std::monostate>(v)) {
                out = "nil";
            } else if (const auto* b = std::get_if<bool>(&v)) {
                out = *b ? "true" : "false";
            } else if (const auto* i = std::get_if<int>(&v)) {
                out = formatInt(*i);
            } else if (const auto* d = std::get_if<double>(&v)) {
                out = formatDouble(*d, "to-string");
            } else {
                fail("to-string", "unsupported value type");
            }

            pushBounded(I, std::move(out), "to-string");
            return ControlSignal::None;
        });

        I.registerNativeWord("to-int", 1, [](Interpreter& I) -> ControlSignal {
            const StackValue v = I.stack().pop();

            if (const auto* i = std::get_if<int>(&v)) {
                I.stack().push(*i);
                return ControlSignal::None;
            }
            if (const auto* b = std::get_if<bool>(&v)) {
                I.stack().push(*b ? 1 : 0);
                return ControlSignal::None;
            }
            if (const auto* d = std::get_if<double>(&v)) {
                if (!std::isfinite(*d) || std::trunc(*d) != *d ||
                    *d < static_cast<double>(std::numeric_limits<int>::min()) ||
                    *d > static_cast<double>(std::numeric_limits<int>::max())) {
                    fail("to-int", "double is not an int in range");
                }
                I.stack().push(static_cast<int>(*d));
                return ControlSignal::None;
            }
            if (const auto* s = std::get_if<std::string>(&v)) {
                if (s->empty()) {
                    fail("to-int", "invalid integer string");
                }
                int parsed = 0;
                const char* first = s->data();
                const char* last = first + s->size();
                const auto [ptr, ec] = std::from_chars(first, last, parsed, 10);
                if (ec != std::errc{} || ptr != last) {
                    fail("to-int", "invalid integer string");
                }
                I.stack().push(parsed);
                return ControlSignal::None;
            }

            fail("to-int", "unsupported value type");
        });

        I.registerNativeWord("to-float", 1, [](Interpreter& I) -> ControlSignal {
            const StackValue v = I.stack().pop();

            if (const auto* d = std::get_if<double>(&v)) {
                if (!std::isfinite(*d)) {
                    fail("to-float", "non-finite number cannot be converted");
                }
                I.stack().push(*d);
                return ControlSignal::None;
            }
            if (const auto* i = std::get_if<int>(&v)) {
                I.stack().push(static_cast<double>(*i));
                return ControlSignal::None;
            }
            if (const auto* b = std::get_if<bool>(&v)) {
                I.stack().push(*b ? 1.0 : 0.0);
                return ControlSignal::None;
            }
            if (const auto* s = std::get_if<std::string>(&v)) {
                I.stack().push(parseDoubleStrict(*s, "to-float"));
                return ControlSignal::None;
            }

            fail("to-float", "unsupported value type");
        });
    }
}
