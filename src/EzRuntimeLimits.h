#ifndef EZLANG_EZRUNTIMELIMITS_H
#define EZLANG_EZRUNTIMELIMITS_H

#include <cstddef>
#include <functional>
#include <limits>

struct EzRuntimeLimits {
    std::size_t instructionBudget = std::numeric_limits<std::size_t>::max();
    std::size_t maxCallDepth = 256;
    std::function<bool()> cancelRequested;
    std::size_t maxStackDepth = 1024;
    std::size_t maxTableEntries = 10000;
    std::size_t maxStringBytes = 1024 * 1024;
    std::size_t maxAllocationBudget = 100000;
    std::size_t maxJsonDepth = 128;
};

#endif // EZLANG_EZRUNTIMELIMITS_H
