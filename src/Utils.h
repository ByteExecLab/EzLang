#ifndef EZLANG_UTILS_H
#define EZLANG_UTILS_H

#include <ostream>
#include <string>
#include <vector>

#include "Common.h"

class Utils {
public:
    static bool isNumber(const StackValue& value);
    static bool bothInt(const StackValue& a, const StackValue& b);
    static double toDouble(const StackValue& value);
    static std::string toDisplayString(const StackValue& value, bool quoteStrings = true);

    /**
     * Renders the `trace` debug word's stack dump.
     *
     * Both engines write this text, so it lives here to keep the two outputs
     * byte-identical rather than copied in each.
     */
    static std::string traceText(const std::vector<StackValue>& values);

    /**
     * Renders a value to a std::ostream.
     *
     * This is a debugging helper for hosts, not part of the script output
     * path: script output goes through EzHostIo, so the engine itself never
     * writes to std::cout.
     */
    struct PrintVisitor {
        explicit PrintVisitor(std::ostream& out) : m_out(out) {}

        void operator()(const std::monostate&) const {
            m_out << "nil";
        }

        void operator()(const int v) const {
            m_out << v;
        }

        void operator()(const double v) const {
            m_out << v;
        }

        void operator()(const std::string& s) const {
            m_out << '"' << s << '"';
        }

        void operator()(const bool b) const {
            m_out << (b ? "true" : "false");
        }

        void operator()(const EzTablePtr& table) const {
            if (!table) {
                m_out << "<table:null>";
                return;
            }

            m_out << "<table entries=" << table->entries.size() << ">";
        }

        void operator()(const EzUserDataPtr& data) const {
            if (!data) {
                m_out << "<userdata:null>";
                return;
            }

            m_out << "<userdata:" << data->typeName << ">";
        }

        template <typename T>
        void operator()(const T&) const {
            m_out << "<unknown>";
        }

    private:
        std::ostream& m_out;
    };
};

#endif //EZLANG_UTILS_H
