#ifndef EZLANG_JSON_H
#define EZLANG_JSON_H

#include <cstddef>
#include <functional>
#include <string>

#include "Common.h"

struct EzJsonBudget {
    std::size_t maxDepth = 128;
    std::function<void(std::size_t, std::size_t, const std::string&)> ensureTableCapacity;
    std::function<void(std::size_t, const std::string&)> ensureStringBytes;
    std::function<void(std::size_t, const std::string&)> chargeAllocation;
};

namespace EzJson {
    StackValue parse(const std::string& source, const EzJsonBudget& budget);
    std::string stringify(const StackValue& value, const EzJsonBudget& budget);
}

#endif // EZLANG_JSON_H
