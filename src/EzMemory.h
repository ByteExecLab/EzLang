#ifndef EZLANG_EZMEMORY_H
#define EZLANG_EZMEMORY_H

#include <cstddef>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

// Common.h defines StackValue and includes this header at the bottom, so
// StackValue is complete by the time these structs are declared. Including
// EzMemory.h first also works: its include of Common.h is skipped by this
// guard, then Common.h reaches the (now skipped) include and returns.
#include "Common.h"

/**
 * One contiguous range inside an arena.
 *
 * Allocations are never renumbered or merged. A freed allocation keeps its id
 * forever, so a stale pointer can be recognised even if a later allocation
 * happens to use the same cells.
 */
struct EzAllocation {
    std::size_t id = 0;
    std::size_t start = 0;
    std::size_t length = 0;
    bool live = true;
};

/**
 * A managed heap visible to EzLang as an `arena` value.
 *
 * The arena owns the cells and the allocations that describe them. `free` and
 * `arena-free` clear cells and mark records dead; they never compact, which is
 * what keeps every pointer's index stable until its own allocation is freed.
 */
struct EzArena {
    std::vector<StackValue> cells;
    std::vector<EzAllocation> allocations;
    std::size_t nextAllocationId = 1;
    bool live = true;
};

/**
 * A bounds- and lifetime-checked handle into one arena allocation.
 *
 * The arena is held weakly on purpose: dropping the last arena value destroys
 * the heap, and every remaining pointer then fails validation instead of
 * keeping dead memory alive.
 */
struct EzPointer {
    std::weak_ptr<EzArena> arena;
    std::size_t allocationId = 0;
    std::size_t index = 0;
};

namespace EzMemory {
    inline std::string error(const char* op, const char* reason) {
        return std::string("[ERROR]: ") + op + ": " + reason;
    }

    inline EzArenaPtr requireArena(const StackValue& value, const char* op) {
        if (!std::holds_alternative<EzArenaPtr>(value) || !std::get<EzArenaPtr>(value)) {
            throw std::runtime_error(error(op, "expected arena"));
        }
        return std::get<EzArenaPtr>(value);
    }

    inline EzArenaPtr requireLiveArena(const StackValue& value, const char* op) {
        const auto arena = requireArena(value, op);
        if (!arena->live) {
            throw std::runtime_error(error(op, "arena is freed"));
        }
        return arena;
    }

    inline EzPointerPtr requirePointer(const StackValue& value, const char* op) {
        if (!std::holds_alternative<EzPointerPtr>(value) || !std::get<EzPointerPtr>(value)) {
            throw std::runtime_error(error(op, "expected pointer"));
        }
        return std::get<EzPointerPtr>(value);
    }

    struct LivePointer {
        EzArenaPtr arena;
        EzAllocation* allocation = nullptr;
        std::size_t index = 0;
    };

    inline LivePointer requireLivePointer(const StackValue& value, const char* op) {
        const auto pointer = requirePointer(value, op);
        const auto arena = pointer->arena.lock();
        if (!arena || !arena->live) {
            throw std::runtime_error(error(op, "dangling pointer"));
        }

        for (auto& allocation : arena->allocations) {
            if (allocation.id != pointer->allocationId) {
                continue;
            }
            if (!allocation.live) {
                throw std::runtime_error(error(op, "dangling pointer"));
            }
            if (pointer->index < allocation.start ||
                pointer->index >= allocation.start + allocation.length) {
                throw std::runtime_error(error(op, "out of bounds"));
            }
            return LivePointer{arena, &allocation, pointer->index};
        }

        throw std::runtime_error(error(op, "dangling pointer"));
    }
}

#endif // EZLANG_EZMEMORY_H
