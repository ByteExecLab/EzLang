//
// Created by marek on 11/24/2025.
//
#include "EzError.h"
#include "vm.h"
#include "Interpreter.h"
#include "EzBlock.h"

#include <algorithm>
#include <variant>

namespace {
    /** The table inside a value, or a failure saying what was expected. */
    const EzTable& expectTableFor(const StackValue& value, const char* message) {
        if (!std::holds_alternative<EzTablePtr>(value)) {
            throw std::runtime_error(message);
        }
        const auto& table = std::get<EzTablePtr>(value);
        if (!table) {
            throw std::runtime_error(message);
        }
        return *table;
    }

    EzTable& expectTableFor(StackValue& value, const char* message) {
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

void VM::ensureTableCapacity(const std::size_t current, const std::size_t additional,
                             const std::string& operation) const {
    if (additional > m_limits.maxTableEntries ||
        current > m_limits.maxTableEntries - additional) {
        throw fail("[ERROR]: " + operation + ": table entry limit exceeded (max " +
                   std::to_string(m_limits.maxTableEntries) + ")");
    }
}

void VM::ensureStringBytes(const std::size_t bytes, const std::string& operation) const {
    if (bytes > m_limits.maxStringBytes) {
        throw fail("[ERROR]: " + operation + ": string size limit exceeded (max " +
                   std::to_string(m_limits.maxStringBytes) + " bytes)");
    }
}

void VM::chargeAllocation(const std::size_t units, const std::string& operation) {
    // The native words belong to the interpreter, and they charge their own
    // allocations there. One budget has to cover both engines, or a script
    // could spend the whole budget in table helpers and then spend it again in
    // VM literals. When there is a host, its counter is the one that counts.
    if (m_nativeHost != nullptr) {
        try {
            m_nativeHost->chargeAllocation(units, operation);
        } catch (const std::exception& e) {
            throw fail(e.what());
        }
        return;
    }

    if (units > m_limits.maxAllocationBudget ||
        m_allocationUsed > m_limits.maxAllocationBudget - units) {
        throw fail("[ERROR]: " + operation + ": allocation budget exceeded (max " +
                   std::to_string(m_limits.maxAllocationBudget) + " units)");
    }
    m_allocationUsed += units;
}

void VM::checkRuntime() {
    // The interpreter's order: count the instruction, then compare, then ask
    // the host whether execution should stop. A budget of zero therefore
    // rejects the first instruction on both engines.
    ++m_instructionCount;
    if (m_instructionCount > m_limits.instructionBudget) {
        throw fail("[ERROR]: Instruction budget exceeded");
    }
    if (m_limits.cancelRequested && m_limits.cancelRequested()) {
        throw fail("[ERROR]: Execution cancelled by host");
    }
}

std::unordered_map<std::string, StackValue>& VM::globalsFor(const Instruction& ins) {
    // A program that never named a module still needs one table to use.
    if (m_moduleGlobals.empty()) {
        m_moduleGlobals.emplace_back();
    }
    const std::size_t index = ins.argModule < 0 ? 0 : static_cast<std::size_t>(ins.argModule);
    if (index >= m_moduleGlobals.size()) {
        throw fail("[VM]: Invalid module index for a global");
    }
    return m_moduleGlobals[index];
}

std::unordered_set<std::string>& VM::constNamesFor(const Instruction& ins) {
    // Sized with `m_moduleGlobals` at construction, so the same index is valid.
    if (m_moduleConstNames.empty()) {
        m_moduleConstNames.emplace_back();
    }
    const std::size_t index = ins.argModule < 0 ? 0 : static_cast<std::size_t>(ins.argModule);
    if (index >= m_moduleConstNames.size()) {
        throw fail("[VM]: Invalid module index for a const");
    }
    return m_moduleConstNames[index];
}

void VM::leaveBlockFrame() {
    if (m_blockFrameIndex.empty()) {
        return;
    }

    const std::size_t index = m_blockFrameIndex.back();
    // Never past the caller's own frames: those are not this body's to drop.
    if (index == 0 || (!m_frames.empty() && index <= m_frames.back().blockBase)) {
        return;
    }

    m_frames.erase(m_frames.begin() + static_cast<long>(index));
    m_blockFrameIndex.pop_back();
    m_blockOwners.pop_back();

    // A non-local break/continue/return can jump out of a protected body before
    // its compiler-emitted TRY_POP. The handler belongs to that body and must
    // not accidentally catch a later throw elsewhere in the program.
    while (!m_exceptionHandlers.empty() &&
           m_exceptionHandlers.back().bodyBlockDepth > m_blockFrameIndex.size()) {
        m_exceptionHandlers.pop_back();
    }
}

bool VM::isTruly(const StackValue& value) {
    if (std::holds_alternative<std::monostate>(value)) {
        return false; // nil is always false
    }
    if (std::holds_alternative<bool>(value)) {
        return std::get<bool>(value);
    }
    if (std::holds_alternative<int>(value)) {
        return std::get<int>(value) != 0;
    }
    if (std::holds_alternative<double>(value)) {
        return std::get<double>(value) != 0.0;
    }
    if (std::holds_alternative<std::string>(value)) {
        return !std::get<std::string>(value).empty();
    }
    // A table, block, arena, pointer or userdata value is truthy; nil is the
    // null pointer and stays false in both engines.
    return true;
}

void VM::advanceIP() {
    ++m_ip;
}

EzError VM::locationAt(const std::size_t ip) const {
    if (ip >= m_program.tokenIndex.size()) {
        return EzError{.module = m_moduleName};
    }

    const std::size_t tokenIndex = m_program.tokenIndex[ip];
    if (tokenIndex >= m_program.tokens.size()) {
        return EzError{.module = m_moduleName};
    }

    const Token& token = m_program.tokens[tokenIndex];
    return EzError{
        .module = token.module.empty() ? m_moduleName : token.module,
        .line = token.line,
        .column = token.column
    };
}

EzException VM::fail(const std::string& message) const {
    // Operands are popped before the check in most opcodes, so the current
    // instruction is the one to report; fall back to the previous one only
    // when it has no token of its own.
    EzError location = locationAt(m_ip);

    if (location.line == 0 && m_ip > 0) {
        location = locationAt(m_ip - 1);
    }

    return EzException(EzError{
        .phase = EzErrorPhase::Runtime,
        .message = message,
        .module = std::move(location.module),
        .line = location.line,
        .column = location.column,
        .snippet = {},
        .trace = {}
    });
}

double VM::numberOrFail(const StackValue& value) const {
    try {
        return Utils::toDouble(value);
    } catch (const std::exception& e) {
        throw fail(e.what());
    }
}

const std::string& VM::nameAt(const Instruction& ins, const char* opcode) const {
    const auto index = ins.argIndex;
    if (index < 0 || static_cast<std::size_t>(index) >= m_program.constants.size()) {
        throw fail(std::string("[VM]: Invalid name index for ") + opcode);
    }

    const StackValue& constant = m_program.constants[static_cast<std::size_t>(index)];
    if (const auto* name = std::get_if<std::string>(&constant)) {
        return *name;
    }

    throw fail(std::string("[VM]: ") + opcode + " needs a name");
}

const StackValue* VM::findLocal(const std::string& name) const {
    for (auto frame = m_frames.rbegin(); frame != m_frames.rend(); ++frame) {
        if (const auto it = frame->locals.find(name); it != frame->locals.end()) {
            return &it->second;
        }
        // A call frame is a visibility boundary: locals from the caller are not
        // visible inside a nested call/block execution context.
        if (!frame->isBlock) {
            break;
        }
    }
    return nullptr;
}

StackValue* VM::findWritableLocal(const std::string& name) {
    for (auto frame = m_frames.rbegin(); frame != m_frames.rend(); ++frame) {
        if (const auto it = frame->locals.find(name); it != frame->locals.end()) {
            return &it->second;
        }
        // Do not write into caller locals across a call boundary.
        if (!frame->isBlock) {
            break;
        }
    }
    return nullptr;
}

bool VM::isImportAllowed(const EzModuleLink& link, const std::string& name) const {
    return link.importAll || std::find(link.importedNames.begin(), link.importedNames.end(), name) !=
                             link.importedNames.end();
}

bool VM::isExported(const std::size_t module, const std::string& name) const {
    if (module >= m_program.modules.size()) {
        return false;
    }
    const std::string& moduleName = m_program.modules[module];
    for (const auto& exported : m_program.moduleExports) {
        if (exported.moduleName == moduleName) {
            return std::find(exported.names.begin(), exported.names.end(), name) != exported.names.end();
        }
    }
    return true;
}

void VM::collectVisibleGlobals(const std::size_t from, const std::string& name,
                               std::unordered_set<std::size_t>& visited,
                               std::vector<const StackValue*>& found) const {
    for (const auto& link : m_program.moduleImports) {
        if (link.fromModule != m_program.modules[from] || !isImportAllowed(link, name)) {
            continue;
        }
        const auto target = std::find(m_program.modules.begin(), m_program.modules.end(), link.toModule);
        if (target == m_program.modules.end()) {
            continue;
        }
        const std::size_t to = static_cast<std::size_t>(target - m_program.modules.begin());
        if (visited.contains(to) || !isExported(to, name)) {
            continue;
        }
        auto branchVisited = visited;
        branchVisited.insert(to);
        if (const auto it = m_moduleGlobals[to].find(name); it != m_moduleGlobals[to].end()) {
            if (std::find(found.begin(), found.end(), &it->second) == found.end()) {
                found.push_back(&it->second);
            }
            continue;
        }
        if (link.importAll) {
            collectVisibleGlobals(to, name, branchVisited, found);
        }
    }
}

void VM::collectVisibleGlobalOwners(std::size_t from, const std::string &name, std::unordered_set<std::size_t> &visited, std::vector<std::size_t> &found) const {
    for (const auto& link : m_program.moduleImports) {
        if (link.fromModule != m_program.modules[from] || !isImportAllowed(link, name)) {
            continue;
        }

        const auto target = std::ranges::find(m_program.modules, link.toModule);
        if (target == m_program.modules.end()) {
            continue;
        }

        const std::size_t to = static_cast<std::size_t>(target - m_program.modules.begin());
        if (visited.contains(to) || !isExported(to, name)) {
            continue;
        }

        auto branchVisited = visited;
        branchVisited.insert(to);

        if (m_moduleGlobals[to].contains(name)) {
            if (std::ranges::find(found, to) == found.end()) {
                found.push_back(to);
            }
            continue;
        }

        if (link.importAll) {
            collectVisibleGlobalOwners(to, name, visited, found);
        }
    }
}

std::optional<std::size_t> VM::findVisibleGlobalOwners(std::size_t from, const std::string &name) const {
    if (from < m_moduleGlobals.size() && m_moduleGlobals[from].contains(name)) {
        return from;
    }

    if (from  >= m_program.modules.size()) {
        return std::nullopt;
    }

    std::unordered_set<std::size_t> visited{from};
    std::vector<std::size_t> found;
    collectVisibleGlobalOwners(from, name, visited, found);

    if (found.size() > 1) {
        throw std::runtime_error(
            "[INTERPRETER][ERROR]: Ambiguous import of '" + name +
            "' in module '" + m_program.modules[from] + "'");
    }

    if (found.empty()) {
        return std::nullopt;
    }

    return found.front();
}

const StackValue* VM::findVisibleGlobal(const std::size_t from, const std::string& name) const {
    if (from < m_moduleGlobals.size()) {
        if (const auto it = m_moduleGlobals[from].find(name); it != m_moduleGlobals[from].end()) {
            return &it->second;
        }
    }
    if (from >= m_program.modules.size()) {
        return nullptr;
    }
    std::unordered_set<std::size_t> visited{from};
    std::vector<const StackValue*> found;
    collectVisibleGlobals(from, name, visited, found);
    if (found.size() > 1) {
        throw std::runtime_error("[INTERPRETER][ERROR]: Ambiguous import of '" + name +
                                 "' in module '" + m_program.modules[from] + "'");
    }
    return found.empty() ? nullptr : found.front();
}

void VM::run() {
    const auto& code = m_program.code;

    while (m_ip < code.size()) {
        checkRuntime();

        try {
        switch (const Instruction& ins = code[m_ip]; ins.op) {
            case OpCode::PUSH_INT: {
                m_stack.push((ins.argInt));
                advanceIP();
                break;
            }
            case OpCode::PUSH_FLOAT: {
                const auto idx = ins.argIndex;
                if (idx < 0 || static_cast<std::size_t>(idx) >= m_program.constants.size()) {
                    throw fail("[VM]: Invalid constant index for PUSH_FLOAT");
                }

                const StackValue& v = m_program.constants[static_cast<std::size_t>(idx)];
                m_stack.push(v);   // pushes the real double
                advanceIP();
                break;
            }
            case OpCode::PUSH_BOOL: {
                const auto idx = ins.argIndex;
                if (idx < 0 || static_cast<std::size_t>(idx) >= m_program.constants.size()) {
                    throw fail("[VM]: Invalid constant index for PUSH_BOOL");
                }

                m_stack.push(m_program.constants[static_cast<std::size_t>(idx)]);
                advanceIP();
                break;
            }
            case OpCode::PUSH_NIL: {
                m_stack.push(StackValue{});
                advanceIP();
                break;
            }
            case OpCode::PUSH_STRING: {
                const auto idx = ins.argIndex;
                if (idx < 0 || static_cast<std::size_t>(idx) >= m_program.constants.size()) {
                    throw fail("[VM]: Invalid constant index for PUSH_STRING");
                }

                const StackValue& v = m_program.constants[static_cast<std::size_t>(idx)];
                if (const auto* text = std::get_if<std::string>(&v)) {
                    ensureStringBytes(text->size(), "string value");
                }
                m_stack.push(v);
                advanceIP();
                break;
            }
            // ---------------- Stack shuffling --------------------
            //
            // The interpreter's own words, so a script that shuffles the stack
            // behaves the same on both engines. Each one fails with the
            // interpreter's message when the stack is too short.
            case OpCode::DUP:
            case OpCode::SWAP:
            case OpCode::DROP:
            case OpCode::OVER:
            case OpCode::TUCK:
            case OpCode::NIP: {
                try {
                    switch (ins.op) {
                        case OpCode::DUP:  m_stack.dup();  break;
                        case OpCode::SWAP: m_stack.swap(); break;
                        case OpCode::DROP: m_stack.drop(); break;
                        case OpCode::OVER: m_stack.over(); break;
                        case OpCode::TUCK: m_stack.tuck(); break;
                        default: {
                            // `nip` removes the second value, keeping the top:
                            // the interpreter has no Stack method for it.
                            if (m_stack.size() < 2) {
                                throw std::runtime_error("[ERROR]: Stack underflow for nip operation");
                            }
                            const StackValue top = m_stack.pop();
                            m_stack.pop();
                            m_stack.push(top);
                            break;
                        }
                    }
                }
                catch (const std::exception& e) {
                    throw fail(e.what());
                }
                advanceIP();
                break;
            }
            // Truthiness is the interpreter's isTruly, so both engines agree on
            // what counts as true.
            case OpCode::AND:
            case OpCode::OR: {
                if (m_stack.size() < 2) {
                    throw fail(ins.op == OpCode::AND ? "[VM]: Stack underflow for AND"
                                                     : "[VM]: Stack underflow for OR");
                }
                const bool b = isTruly(m_stack.pop());
                const bool a = isTruly(m_stack.pop());
                const bool result = ins.op == OpCode::AND ? (a && b) : (a || b);
                m_stack.push(result ? StackValue(1) : StackValue(0));
                advanceIP();
                break;
            }
            case OpCode::NOT: {
                if (m_stack.empty()) {
                    throw fail("[VM]: Stack underflow for NOT");
                }
                const bool a = isTruly(m_stack.pop());
                m_stack.push(!a ? StackValue(1) : StackValue(0));
                advanceIP();
                break;
            }
            // `?` pushes 1 when the value it consumes is zero-like, 0 otherwise
            // - the interpreter's isTruly, so both engines agree on what counts
            // as zero.
            case OpCode::ZERO_CHECK: {
                if (m_stack.empty()) {
                    throw fail("[VM]: Stack underflow for zero-check");
                }
                const StackValue v = m_stack.pop();
                m_stack.push(!isTruly(v) ? StackValue(1) : StackValue(0));
                advanceIP();
                break;
            }
            case OpCode::FOR_SETUP: {
                if (m_stack.size() < 2) {
                    throw fail("[ERROR]: 'for' needs a start and a limit on the stack");
                }
                const StackValue limitValue = m_stack.pop();
                const StackValue startValue = m_stack.pop();
                if (!std::holds_alternative<int>(startValue) ||
                    !std::holds_alternative<int>(limitValue)) {
                    throw fail("[ERROR]: 'for' start and limit must be ints");
                }
                m_stack.push(startValue);
                m_stack.push(limitValue);
                advanceIP();
                break;
            }
            // --------------------- Blocks ------------------------
            //
            // A block is a frame, as in the interpreter: a `let` inside one
            // belongs to it, is gone when it is left, and is fresh the next
            // time round a loop. The frame that owns it is carried in the
            // instruction, so leaving the block can drop exactly one frame and
            // no further.
            case OpCode::BLOCK_ENTER: {
                m_frames.emplace_back();
                m_frames.back().isBlock = true;
                // A block runs in the module of the code that opened it, and
                // global reads inside it need that module, not the default.
                if (m_frames.size() > 1) {
                    m_frames.back().module = m_frames[m_frames.size() - 2].module;
                }
                m_blockFrameIndex.push_back(m_frames.size() - 1);
                m_blockOwners.push_back(static_cast<std::size_t>(ins.argInt));
                advanceIP();
                break;
            }

            case OpCode::BLOCK_LEAVE: {
                leaveBlockFrame();
                advanceIP();
                break;
            }
            case OpCode::TRY_PUSH: {
                if (ins.argInt <= 0 ||
                    static_cast<std::size_t>(static_cast<std::int64_t>(m_ip) + ins.argInt) >= code.size()) {
                    throw fail("[VM]: Invalid catch target for TRY_PUSH");
                }
                m_exceptionHandlers.push_back(ExceptionHandler{
                    .catchIp = static_cast<std::size_t>(static_cast<std::int64_t>(m_ip) + ins.argInt),
                    .stackDepth = m_stack.size(),
                    .frameDepth = m_frames.size(),
                    .blockFrameDepth = m_blockFrameIndex.size(),
                    .callDepth = m_callDepth,
                    .arrayMarkDepth = m_arrayMarks.size(),
                    .structMarkDepth = m_structMarks.size(),
                    .bodyBlockDepth = m_blockFrameIndex.size() + 1
                });
                advanceIP();
                break;
            }
            case OpCode::TRY_POP: {
                if (m_exceptionHandlers.empty()) {
                    throw fail("[VM]: TRY_POP without active try handler");
                }
                m_exceptionHandlers.pop_back();
                advanceIP();
                break;
            }
            case OpCode::THROW_VALUE: {
                if (m_stack.empty()) {
                    throw fail("[ERROR]: throw: stack underflow");
                }
                StackValue value = m_stack.pop();
                throw EzThrownValue(std::move(value), locationAt(m_ip));
            }
            // ------------------- Table literals ------------------
            //
            // A literal is a mark and a collection: `[` records how tall the
            // stack is, `]` takes everything above that mark into a new table.
            // A value already on the stack below the mark is left alone, which
            // is what `99 [ ] table-len print` relies on.
            case OpCode::ARRAY_START:
                m_arrayMarks.push_back(m_stack.size());
                advanceIP();
                break;

            case OpCode::ARRAY_END: {
                if (m_arrayMarks.empty()) {
                    throw fail("[ERROR]: Unmatched ']' with no '['");
                }
                const std::size_t start = m_arrayMarks.back();
                m_arrayMarks.pop_back();
                if (m_stack.size() < start) {
                    throw fail("[ERROR]: Internal: stack smaller than array start mark");
                }

                const std::size_t count = m_stack.size() - start;
                ensureTableCapacity(0, count, "array literal");
                chargeAllocation(count, "array literal");
                std::vector<StackValue> elements;
                elements.reserve(count);
                for (std::size_t i = 0; i < count; ++i) {
                    elements.push_back(m_stack.pop());
                }
                // Popping reverses the literal, so put it back in written order.
                std::reverse(elements.begin(), elements.end());

                m_stack.push(std::make_shared<EzTable>(std::move(elements)));
                advanceIP();
                break;
            }

            case OpCode::STRUCT_START:
                m_structMarks.push_back(m_stack.size());
                advanceIP();
                break;

            case OpCode::STRUCT_END: {
                if (m_structMarks.empty()) {
                    throw fail("[ERROR]: Unmatched '}' with no '{'");
                }
                const std::size_t start = m_structMarks.back();
                m_structMarks.pop_back();
                if (m_stack.size() < start) {
                    throw fail("[ERROR]: Internal: stack smaller than struct start mark");
                }

                const std::size_t count = m_stack.size() - start;
                if (count % 2 != 0) {
                    throw fail("[ERROR]: Struct literal expects key/value pairs (even number of stack items)");
                }
                ensureTableCapacity(0, count / 2, "struct literal");
                chargeAllocation(count / 2, "struct literal");

                EzTable object;
                object.kind = EzTableKind::Object;
                for (std::size_t i = 0; i < count / 2; ++i) {
                    StackValue value = m_stack.pop();
                    StackValue key = m_stack.pop();
                    if (!std::holds_alternative<std::string>(key)) {
                        throw fail("[ERROR]: Struct keys must be strings");
                    }
                    object.entries.emplace(EzTableKey{std::get<std::string>(std::move(key))},
                                           std::make_shared<StackValue>(std::move(value)));
                }

                m_stack.push(std::make_shared<EzTable>(std::move(object)));
                advanceIP();
                break;
            }
            // ------------------ Table accessors ------------------
            //
            // The interpreter's own rules, message for message: an accessor
            // that disagrees with it is worse than one that does not exist,
            // because the two engines would diverge silently.
            case OpCode::ARRAY_LEN: {
                if (m_stack.empty()) {
                    throw fail("[ERROR]: array-len: stack underflow");
                }
                const StackValue value = m_stack.pop();
                const EzTable& array = expectTableFor(value, "[ERROR]: array-len: expected table on stack");
                m_stack.push(static_cast<int>(array.arrayEntryCount()));
                advanceIP();
                break;
            }

            case OpCode::ARRAY_GET: {
                if (m_stack.size() < 2) {
                    throw fail("[ERROR]: array-get requires array and index");
                }
                const StackValue indexValue = m_stack.pop();
                const StackValue arrayValue = m_stack.pop();

                if (!std::holds_alternative<int>(indexValue)) {
                    throw fail("[ERROR]: Expected int value on stack");
                }
                const int index = std::get<int>(indexValue);

                const EzTable& array = expectTableFor(arrayValue, "[ERROR]: array-get expects table under index");
                const auto it = array.entries.find(EzTableKey{index});
                if (index < 0 || it == array.entries.end()) {
                    throw fail("[ERROR]: array-get index out of range");
                }
                m_stack.push(*it->second);
                advanceIP();
                break;
            }

            case OpCode::ARRAY_SET: {
                if (m_stack.size() < 3) {
                    throw fail("[ERROR]: array-set requires array, index, value");
                }
                const StackValue value = m_stack.pop();
                const StackValue indexValue = m_stack.pop();
                StackValue arrayValue = m_stack.pop();

                if (!std::holds_alternative<int>(indexValue)) {
                    throw fail("[ERROR]: Expected int value on stack");
                }
                const int index = std::get<int>(indexValue);

                EzTable& array = expectTableFor(arrayValue, "[ERROR]: array-set expects table under index/value");
                if (!array.entries.contains(EzTableKey{index})) {
                    ensureTableCapacity(array.entries.size(), 1, "array-set");
                    chargeAllocation(1, "array-set");
                }
                array.entries[EzTableKey{index}] = std::make_shared<StackValue>(value);

                // array-set leaves the table it changed, as the interpreter does.
                m_stack.push(arrayValue);
                advanceIP();
                break;
            }

            case OpCode::STRUCT_GET: {
                if (m_stack.size() < 2) {
                    throw fail("[ERROR]: struct-get requires struct and key");
                }
                const StackValue keyValue = m_stack.pop();
                const StackValue objectValue = m_stack.pop();

                if (!std::holds_alternative<std::string>(keyValue)) {
                    throw fail("[ERROR]: struct-get expects string key");
                }
                const EzTable& object = expectTableFor(objectValue, "[ERROR]: struct-get expects table under key");

                const auto it = object.entries.find(EzTableKey{std::get<std::string>(keyValue)});
                if (it == object.entries.end()) {
                    // A missing key is nil, not an error: the interpreter's rule.
                    m_stack.push(StackValue{std::monostate{}});
                } else {
                    m_stack.push(*it->second);
                }
                advanceIP();
                break;
            }

            case OpCode::STRUCT_ACCESS: {
                if (m_stack.size() < 2) {
                    throw fail("[ERROR]: '.' requires struct and key on stack");
                }
                const StackValue keyValue = m_stack.pop();
                const StackValue objectValue = m_stack.pop();
                if (!std::holds_alternative<std::string>(keyValue)) {
                    throw fail("[ERROR]: '.' expects string key on top");
                }
                const EzTable& object = expectTableFor(objectValue, "[ERROR]: '.' expects table under key");
                const auto it = object.entries.find(EzTableKey{std::get<std::string>(keyValue)});
                m_stack.push(it == object.entries.end() ? StackValue{std::monostate{}} : *it->second);
                advanceIP();
                break;
            }

            case OpCode::STRUCT_SET: {
                if (m_stack.size() < 3) {
                    throw fail("[ERROR]: struct-set requires struct, key, value");
                }
                const StackValue value = m_stack.pop();
                const StackValue keyValue = m_stack.pop();
                StackValue objectValue = m_stack.pop();

                if (!std::holds_alternative<std::string>(keyValue)) {
                    throw fail("[ERROR]: struct-set expects string key");
                }
                EzTable& object = expectTableFor(objectValue, "[ERROR]: struct-set expects table under key/value");
                if (!object.entries.contains(EzTableKey{std::get<std::string>(keyValue)})) {
                    ensureTableCapacity(object.entries.size(), 1, "struct-set");
                    chargeAllocation(1, "struct-set");
                }
                object.entries[EzTableKey{std::get<std::string>(keyValue)}] =
                    std::make_shared<StackValue>(value);

                m_stack.push(objectValue);
                advanceIP();
                break;
            }
            // --------------------- Natives -----------------------
            //
            // A native's body runs against the interpreter the host set up, so
            // its stack is that interpreter's. What is on the VM's stack when
            // the call is made is moved over, and the result moved back, which
            // keeps a native's arguments and return values where both engines
            // expect them.
            case OpCode::NATIVE_CALL: {
                const std::string& name = nameAt(ins, "NATIVE_CALL");

                if (!m_nativeLookup || m_nativeHost == nullptr) {
                    throw fail("[VM]: No native words are available to the VM, so '" + name +
                               "' cannot be called");
                }

                // Everything the program has pushed so far belongs to the
                // native, in order: the bottom of the VM's stack is the
                // interpreter's bottom too.
                const std::size_t before = m_nativeHost->stack().size();
                std::vector<StackValue> carried;
                carried.reserve(m_stack.size());
                while (!m_stack.empty()) {
                    carried.push_back(m_stack.pop());
                }
                for (auto it = carried.rbegin(); it != carried.rend(); ++it) {
                    m_nativeHost->stack().push(*it);
                }

                try {
                    m_nativeLookup(*m_nativeHost, name);
                } catch (const EzException&) {
                    throw;
                } catch (const std::exception& e) {
                    throw fail(e.what());
                }

                // The interpreter's stack is the VM's again: whatever the
                // native left there is what the program sees next. Taking the
                // whole stack and putting it back in order keeps the values the
                // native did not touch, and any it pushed, in place.
                std::vector<StackValue> left;
                while (!m_nativeHost->stack().empty()) {
                    left.push_back(m_nativeHost->stack().pop());
                }
                m_stack.clear();
                for (auto it = left.rbegin(); it != left.rend(); ++it) {
                    m_stack.push(*it);
                }

                advanceIP();
                break;
            }
            // ------------------ Comparisons ----------------------
            //
            // `=` compares two strings as strings and anything else as a
            // number, like the interpreter; the ordering comparisons are
            // numeric only. The result is an int, 1 or 0, which is what the
            // interpreter pushes and what `isTruly` reads.
            case OpCode::EQ:
            case OpCode::NE:
            case OpCode::LT:
            case OpCode::LE:
            case OpCode::GT:
            case OpCode::GE: {
                const StackValue r_value = m_stack.pop(); // TOP
                const StackValue l_value = m_stack.pop(); // Below TOP

                bool result = false;
                if (ins.op == OpCode::EQ || ins.op == OpCode::NE) {
                    const bool bothStrings = std::holds_alternative<std::string>(l_value) &&
                                             std::holds_alternative<std::string>(r_value);
                    if (bothStrings) {
                        const bool equal = std::get<std::string>(l_value) == std::get<std::string>(r_value);
                        result = (ins.op == OpCode::EQ) ? equal : !equal;
                    }
                    else if ((Utils::isNumber(l_value) || std::holds_alternative<bool>(l_value)) &&
                             (Utils::isNumber(r_value) || std::holds_alternative<bool>(r_value))) {
                        const bool equal = Utils::toDouble(l_value) == Utils::toDouble(r_value);
                        result = (ins.op == OpCode::EQ) ? equal : !equal;
                    }
                    else {
                        throw fail(std::string("[VM]: Mismatched types for '") + toString(ins.op) +
                                   "' operation");
                    }
                }
                else if ((Utils::isNumber(l_value) || std::holds_alternative<bool>(l_value)) &&
                         (Utils::isNumber(r_value) || std::holds_alternative<bool>(r_value))) {
                    const double l = Utils::toDouble(l_value);
                    const double r = Utils::toDouble(r_value);
                    switch (ins.op) {
                        case OpCode::LT: result = l < r; break;
                        case OpCode::LE: result = l <= r; break;
                        case OpCode::GT: result = l > r; break;
                        default:         result = l >= r; break;
                    }
                }
                else {
                    throw fail(std::string("[VM]: Mismatched types for '") + toString(ins.op) +
                               "' operation");
                }

                m_stack.push(result ? 1 : 0);
                advanceIP();
                break;
            }
            // -------------------- Maths -------------------------
            case OpCode::ADD: {
                const StackValue r_value = m_stack.pop(); // TOP
                const StackValue l_value = m_stack.pop(); // Below TOP

                if (std::holds_alternative<std::string>(l_value) &&
                    std::holds_alternative<std::string>(r_value)) {
                    const auto& left = std::get<std::string>(l_value);
                    const auto& right = std::get<std::string>(r_value);
                    if (left.size() > m_limits.maxStringBytes ||
                        right.size() > m_limits.maxStringBytes - left.size()) {
                        throw fail("[ERROR]: +: string size limit exceeded (max " +
                                   std::to_string(m_limits.maxStringBytes) + " bytes)");
                    }
                    chargeAllocation(left.size() + right.size(), "+");
                    m_stack.push(left + right);
                }
                else if (Utils::isNumber(l_value) && Utils::isNumber(r_value)) {
                    if (Utils::bothInt(l_value, r_value)) {
                        const int ia = std::get<int>(l_value);
                        const int ib = std::get<int>(r_value);
                        m_stack.push(ia + ib);
                    }
                    else {
                        const double la = Utils::toDouble(l_value);
                        const double ra = Utils::toDouble(r_value);

                        m_stack.push(la + ra);
                    }
                }
                else {
                    throw fail("[ERROR]: Mismatched types for + operation");
                }

                advanceIP();
                break;
            }
            case OpCode::SUB: {
                StackValue r_value = m_stack.pop(); // TOP
                StackValue l_value = m_stack.pop(); // Below TOP

                if (!Utils::isNumber(l_value) && !Utils::isNumber(r_value)) {
                    throw fail("[ERROR]: Mismatched types for - operation");
                }
                if (Utils::bothInt(l_value, r_value)) {
                    const int ia = std::get<int>(l_value);
                    const int ib = std::get<int>(r_value);
                    m_stack.push(ia - ib);
                }
                else {
                    const double la = numberOrFail(l_value);
                    const double ra = numberOrFail(r_value);
                    m_stack.push(la - ra);
                }

                advanceIP();
                break;
            }
            case OpCode::MUL: {
                StackValue r_value = m_stack.pop(); // TOP
                StackValue l_value = m_stack.pop(); // Below TOP

                if (!Utils::isNumber(l_value) && !Utils::isNumber(r_value)) {
                    throw fail("[ERROR]: Mismatched types for * operation");
                }
                if (Utils::bothInt(l_value, r_value)) {
                    const int ia = std::get<int>(l_value);
                    const int ib = std::get<int>(r_value);
                    m_stack.push(ia * ib);
                }
                else {
                    const double la = numberOrFail(l_value);
                    const double ra = numberOrFail(r_value);
                    m_stack.push(la * ra);
                }

                advanceIP();
                break;
            }
            case OpCode::DIV: {
                StackValue r_value = m_stack.pop();
                StackValue l_value = m_stack.pop();

                if (!Utils::isNumber(l_value) && !Utils::isNumber(r_value)) {
                    throw fail("[ERROR]: Mismatched types for / operation");
                }

                const double la = numberOrFail(l_value);
                const double ra = numberOrFail(r_value);
                if (ra == 0.0) {
                    throw fail("[ERROR]: Division by zero");
                }

                if (Utils::bothInt(l_value, r_value)) {
                    const int ia = std::get<int>(l_value);
                    const int ib = std::get<int>(r_value);
                    m_stack.push(ia / ib);
                } else {
                    m_stack.push(la / ra);
                }

                advanceIP();
                break;
            }
            case OpCode::MOD: {
                StackValue r_value = m_stack.pop();
                StackValue l_value = m_stack.pop();

                // Modulo only for ints, checked before zero test, as in the interpreter
                if (!Utils::bothInt(l_value, r_value)) {
                    throw fail("[ERROR]: Modulo only supported for INT types");
                }

                const int ia = std::get<int>(l_value);
                const int ib = std::get<int>(r_value);
                if (ib == 0) {
                    throw fail("[ERROR]: Modulo by zero");
                }
                m_stack.push(ia % ib);

                advanceIP();
                break;
            }
            // -------------------- Locals ------------------------
            //
            // `let` binds into the call's own frame and refuses to rebind, so a
            // local and a global of the same name never quietly become the
            // other one. `set` writes the innermost frame that already holds
            // the name.
            case OpCode::LOCAL_LET: {
                const std::string& name = nameAt(ins, "LOCAL_LET");
                if (m_stack.empty()) {
                    throw fail("[VM]: Stack underflow on 'let " + name + "'");
                }

                Frame& frame = m_frames.back();
                if (frame.locals.contains(name)) {
                    throw fail("[VM]: 'let " + name + "': already a local in this frame; "
                               "use 'set " + name + "' to change it");
                }

                frame.locals.emplace(name, m_stack.pop());
                advanceIP();
                break;
            }
            case OpCode::LOCAL_SET: {
                const std::string& name = nameAt(ins, "LOCAL_SET");
                StackValue* local = findWritableLocal(name);
                if (local == nullptr) {
                    throw fail("[VM]: 'set " + name + "': local not defined in this frame");
                }
                if (m_stack.empty()) {
                    throw fail("[VM]: Stack underflow on 'set " + name + "'");
                }

                *local = m_stack.pop();
                advanceIP();
                break;
            }
            case OpCode::LOCAL_GET: {
                const std::string& name = nameAt(ins, "LOCAL_GET");
                const StackValue* local = findLocal(name);
                if (local == nullptr) {
                    throw fail("[ERROR]: Unknown word '" + name + "'");
                }

                m_stack.push(*local);
                advanceIP();
                break;
            }
            // -------------------- Globals -----------------------
            //
            // Globals are reachable only through their explicit syntax, so a
            // bare name is never an implicit global read.
            case OpCode::GLOBAL_GET: {
                const std::string& name = nameAt(ins, "GLOBAL_GET");
                // Inside a call the definition's module is the frame's. The
                // program's own frame is a frame too, and it is told the root
                // module when the VM is built; an include can put another
                // module first, so index 0 is not the root by default. A read
                // compiled as `resolvedAtRun` carries no index of its own,
                // which is why the frame has to answer.
                std::size_t here = 0;
                if (!m_frames.empty()) {
                    here = static_cast<std::size_t>(m_frames.back().module);
                } else if (ins.argModule >= 0) {
                    here = static_cast<std::size_t>(ins.argModule);
                }
                try {
                    if (const StackValue* value = findVisibleGlobal(here, name)) {
                        m_stack.push(*value);
                        advanceIP();
                        break;
                    }
                } catch (const std::exception& e) {
                    throw fail(e.what());
                }
                if (m_nativeHost && m_nativeHost->hasGlobal(name)) {
                    m_stack.push(m_nativeHost->getGlobal(name));
                    advanceIP();
                    break;
                }
                throw fail("[VM]: Undefined variable '" + name + "'");
            }
            case OpCode::GLOBAL_SET: {
                if (m_stack.empty()) {
                    throw fail("[VM]: Cannot store variable: Stack is empty");
                }

                const std::string& name = nameAt(ins, "GLOBAL_SET");
                const std::size_t from =
                    ins.argModule < 0 ? 0 : static_cast<std::size_t>(ins.argModule);

                std::optional<std::size_t> owner;
                try {
                    owner = findVisibleGlobalOwners(from, name);
                } catch (const std::exception& e) {
                    throw fail(e.what());
                }

                if (!owner) {
                    if (m_nativeHost && m_nativeHost->hasGlobal(name)) {
                        m_nativeHost->setGlobal(name, m_stack.pop(), false);
                        advanceIP();
                        break;
                    }
                    throw fail("[VM]: Undefined variable '" + name + "'");
                }

                if (m_moduleConstNames[*owner].contains(name)) {
                    throw fail("[VM]: Cannot assign to const '" + name + "'");
                }

                auto target = m_moduleGlobals[*owner].find(name);
                if (target == m_moduleGlobals[*owner].end()) {
                    if (m_nativeHost && m_nativeHost->hasGlobal(name)) {
                        m_nativeHost->setGlobal(name, m_stack.pop(), false);
                        advanceIP();
                        break;
                    }
                    throw fail("[VM]: Undefined variable '" + name + "'");
                }

                target->second = m_stack.pop();
                advanceIP();
                break;
            }
            case OpCode::GLOBAL_DEFINE: {
                const std::string& name = nameAt(ins, "GLOBAL_DEFINE");
                auto& globals = globalsFor(ins);
                if (globals.contains(name)) {
                    throw fail("[VM]: Variable '" + name + "' has already been defined");
                }
                if (m_stack.empty()) {
                    throw fail("[VM]: Cannot define a variable: expected an initial value on the stack before 'var'");
                }

                globals.emplace(name, m_stack.pop());
                advanceIP();
                break;
            }
            case OpCode::GLOBAL_DEFINE_CONST: {
                const std::string& name = nameAt(ins, "GLOBAL_DEFINE_CONST");
                auto& globals = globalsFor(ins);
                if (globals.contains(name)) {
                    throw fail("[VM]: Variable '" + name + "' has already been defined");
                }
                if (m_stack.empty()) {
                    throw fail("[VM]: Cannot define a variable: expected an initial value on the stack before 'const'");
                }

                globals.emplace(name, m_stack.pop());
                // Remember the name so `value ! name` can refuse it later.
                constNamesFor(ins).insert(name);
                advanceIP();
                break;
            }
            // ---------------------- Words ----------------------
            case OpCode::JUMP: {
                // A break drops the loop body's frame on its way out; an
                // ordinary jump over an if branch has no frame of its own to
                // drop, and leaves its count at zero.
                for (int32_t i = 0; i < ins.argIndex; ++i) {
                    leaveBlockFrame();
                }
                m_ip += static_cast<std::size_t>(ins.argInt);
                break;
            }
            case OpCode::JUMP_IF_FALSE:
            case OpCode::JUMP_IF_FALSE_WHILE: {
                // The condition is consumed, like the interpreter's `if`. The
                // two tests differ only in what a missing condition is called,
                // which is how the interpreter names them too.
                if (m_stack.empty()) {
                    throw fail(ins.op == OpCode::JUMP_IF_FALSE_WHILE
                                   ? "[VM]: WHILE condition stack underflow"
                                   : "[VM]: Stack underflow: IF condition");
                }
                const bool taken = isTruly(m_stack.pop());
                if (taken) {
                    advanceIP();
                } else {
                    m_ip += static_cast<std::size_t>(ins.argInt);
                }
                break;
            }
            case OpCode::JUMP_FORWARD: {
                // A definition is skipped when the program reaches it.
                m_ip += static_cast<std::size_t>(ins.argInt);
                break;
            }
            case OpCode::WORD_DEF: {
                const std::string& name = nameAt(ins, "WORD_DEF");
                if (ins.argInt < 0 ||
                    static_cast<std::size_t>(ins.argInt) >= m_program.words.size()) {
                    throw fail("[VM]: Invalid word index for WORD_DEF");
                }

                // The definition belongs to the call, not to the block the
                // statement happens to sit in, so find the nearest call frame.
                for (auto frame = m_frames.rbegin(); frame != m_frames.rend(); ++frame) {
                    if (!frame->isBlock) {
                        frame->localWords[name] = ins.argInt;
                        break;
                    }
                }
                advanceIP();
                break;
            }
            case OpCode::PUSH_BLOCK: {
                const auto index = static_cast<std::size_t>(ins.argInt);
                if (index >= m_program.blocks.size() || !m_program.blocks[index].value) {
                    throw fail("[VM]: Invalid block index for PUSH_BLOCK");
                }
                chargeAllocation(1, "quote");
                m_stack.push(m_program.blocks[index].value);
                advanceIP();
                break;
            }
            case OpCode::CALL_BLOCK: {
                if (m_stack.empty()) {
                    throw fail("[ERROR]: call: stack underflow");
                }
                const StackValue value = m_stack.pop();
                const auto* blockPtr = std::get_if<EzBlockPtr>(&value);
                if (blockPtr == nullptr || !*blockPtr) {
                    throw fail("[ERROR]: call: expected block");
                }
                const auto& block = **blockPtr;
                const auto blockIndex = static_cast<std::size_t>(block.codeIndex);
                if (block.codeIndex < 0 || blockIndex >= m_program.blocks.size() ||
                    m_program.blocks[blockIndex].value.get() != blockPtr->get()) {
                    throw fail("[VM]: Cannot call an uncompiled block");
                }

                if (m_callDepth >= m_limits.maxCallDepth) {
                    throw fail("[ERROR]: Maximum call depth exceeded");
                }

                const BytecodeBlock& compiled = m_program.blocks[blockIndex];
                if (compiled.length == 0) {
                    advanceIP();
                    break;
                }

                Frame frame;
                frame.returnIp = m_ip + 1;
                frame.word = "<block>";
                frame.blockBase = m_blockFrameIndex.size();
                int32_t module = 0;
                const auto moduleIt = std::find(m_program.modules.begin(), m_program.modules.end(),
                                                block.moduleName);
                if (moduleIt != m_program.modules.end()) {
                    module = static_cast<int32_t>(moduleIt - m_program.modules.begin());
                } else if (!m_frames.empty()) {
                    module = m_frames.back().module;
                }
                frame.module = module;
                m_frames.push_back(std::move(frame));
                ++m_callDepth;
                m_ip = compiled.entry;
                break;
            }
            case OpCode::CALL: {
                const BytecodeWord* found = nullptr;
                if (ins.argIndex >= 0) {
                    // A call the compiler could not bind where it was written:
                    // the name is resolved here, which is where the interpreter
                    // resolves it too. A word defined by a call that is still
                    // running comes first, because it shadows the module's own.
                    //
                    // The interpreter searches the running module's own call
                    // scopes, not every module's: a word one module defines
                    // inside a call is not visible to a word another module is
                    // running at the time.
                    const std::string& name = nameAt(ins, "CALL");
                    const int32_t here = static_cast<int32_t>(m_frames.back().module);
                    int32_t localIndex = -1;
                    for (auto frame = m_frames.rbegin(); frame != m_frames.rend(); ++frame) {
                        if (frame->module != here) {
                            continue;
                        }
                        const auto it = frame->localWords.find(name);
                        if (it != frame->localWords.end()) {
                            localIndex = it->second;
                            break;
                        }
                    }

                    if (localIndex >= 0) {
                        if (static_cast<std::size_t>(localIndex) >= m_program.words.size()) {
                            throw fail("[VM]: Invalid word index for CALL");
                        }
                        found = &m_program.words[static_cast<std::size_t>(localIndex)];
                    } else {
                        const auto single = m_program.namedWords.find(name);
                        const auto many = m_program.wordDefinitions.find(name);
                        if (single == m_program.namedWords.end() &&
                            (many == m_program.wordDefinitions.end() || many->second.empty())) {
                            throw fail("[ERROR]: Unknown word '" + name + "'");
                        }
                        if (many != m_program.wordDefinitions.end() && !many->second.empty()) {
                            // A name two modules both define: the running module's
                            // own definition first, since a body reaches its own
                            // module's words and never another module's word that
                            // happens to share the name. A module without one of its
                            // own falls back to the first definition anywhere.
                            const auto& definitions = many->second;
                            const int32_t here = static_cast<int32_t>(m_frames.back().module);
                            const auto own = std::find_if(
                                definitions.begin(), definitions.end(),
                                [this, here](const int32_t index) {
                                    return m_program.words[static_cast<std::size_t>(index)].module == here;
                                });
                            const int32_t chosen = own != definitions.end() ? *own : definitions.front();
                            found = &m_program.words[static_cast<std::size_t>(chosen)];
                        } else {
                            found = &m_program.words[static_cast<std::size_t>(single->second)];
                        }
                    }
                } else {
                    const auto index = static_cast<std::size_t>(ins.argInt);
                    if (index >= m_program.words.size()) {
                        throw fail("[VM]: Invalid word index for CALL");
                    }
                    found = &m_program.words[index];
                }
                const BytecodeWord& word = *found;

                // Arity is checked at the call, like the interpreter: the
                // caller is responsible for leaving the arguments on the stack.
                if (word.arity > 0 && static_cast<int>(m_stack.size()) < word.arity) {
                    throw fail("[ERROR]: Word '" + word.name + "' expects " +
                               std::to_string(word.arity) + " argument(s) on the stack, but only " +
                               std::to_string(m_stack.size()) + " present");
                }

                // Depth counts calls, not every VM frame: a block has a frame
                // of its own, and counting those would make a script fail at
                // the call-depth limit for nesting blocks the interpreter
                // accepts. The interpreter checks before entering the call,
                // so an empty body is checked too.
                if (m_callDepth >= m_limits.maxCallDepth) {
                    throw fail("[ERROR]: Maximum call depth exceeded");
                }

                // A call whose body is empty has nowhere to go: return at once
                // instead of entering a frame that would fall through the body.
                if (word.length == 0) {
                    m_ip += 1;
                    break;
                }

                Frame frame;
                frame.returnIp = m_ip + 1;
                frame.word = word.name;
                frame.blockBase = m_blockFrameIndex.size();
                frame.module = word.module;
                m_frames.push_back(std::move(frame));
                ++m_callDepth;

                m_ip = word.entry;
                break;
            }
            case OpCode::RET: {
                if (m_frames.size() <= 1) {
                    // A return with no call to return from ends the program,
                    // which is what a top-level `return` means.
                    return;
                }

                // Blocks a return jumped out of are still open; the call's own
                // frame goes with them. Everything back to the caller, then.
                while (m_frames.size() > 1) {
                    if (m_blockFrameIndex.empty() ||
                        m_blockFrameIndex.size() <= m_frames.back().blockBase) {
                        break;
                    }
                    leaveBlockFrame();
                }
                const std::size_t returnIp = m_frames.back().returnIp;
                m_frames.pop_back();
                if (m_callDepth > 0) {
                    --m_callDepth;
                }
                m_ip = returnIp;
                break;
            }
            // --------------------- PRINT ---------------------
            case OpCode::PRINT: {
                if (m_stack.empty()) {
                    throw fail("[VM]: Stack underflow on PRINT");
                }

                const auto v = m_stack.pop();
                m_hostIo.tryWrite(Utils::toDisplayString(v) + "\n");
                ++m_ip;
                break;
            }
            // The debug dump: same text as the interpreter's `trace`, from the
            // shared formatter, written to the host sink.
            case OpCode::TRACE: {
                m_hostIo.tryWrite(Utils::traceText(m_stack.getContents()));
                ++m_ip;
                break;
            }
            case OpCode::HLT: {
                return;
            }
            default: {
                throw fail(
                    std::string("[VM]: Unimplemented opcode: ") + toString(ins.op)
                );
            }
        }
        } catch (const EzThrownValue& thrown) {
            if (m_exceptionHandlers.empty()) {
                throw fail("[ERROR]: Uncaught throw: " +
                           Utils::toDisplayString(thrown.value(), true));
            }

            const ExceptionHandler handler = m_exceptionHandlers.back();
            m_exceptionHandlers.pop_back();

            while (m_stack.size() > handler.stackDepth) {
                m_stack.pop();
            }
            m_arrayMarks.resize(handler.arrayMarkDepth);
            m_structMarks.resize(handler.structMarkDepth);
            m_frames.resize(handler.frameDepth);
            m_blockFrameIndex.resize(handler.blockFrameDepth);
            m_blockOwners.resize(handler.blockFrameDepth);
            m_callDepth = handler.callDepth;
            m_ip = handler.catchIp;
            m_stack.push(thrown.value());
        }
    }
}

bool VM::hasNamedWord(const std::string& name) const {
    if (m_program.namedWords.contains(name)) {
        return true;
    }
    const auto many = m_program.wordDefinitions.find(name);
    return many != m_program.wordDefinitions.end() && !many->second.empty();
}

void VM::resetForCall() {
    m_stack.clear();
    m_frames.assign(1, Frame{});
    // Keep the root module on the top-level frame, same as constructor.
    if (!m_program.modules.empty()) {
        const auto root = std::find(m_program.modules.begin(), m_program.modules.end(), m_moduleName);
        if (root != m_program.modules.end()) {
            m_frames.front().module = static_cast<int32_t>(root - m_program.modules.begin());
        }
    }
    m_arrayMarks.clear();
    m_structMarks.clear();
    m_blockFrameIndex.clear();
    m_blockOwners.clear();
    m_exceptionHandlers.clear();
    m_callDepth = 0;
    m_inWhileCondition = false;
    m_instructionCount = 0;
    m_allocationUsed = 0;
}

std::vector<StackValue> VM::callWord(const std::string& name, const std::vector<StackValue>& args) {
    resetForCall();
    for (const auto& arg : args) {
        m_stack.push(arg);
    }

    const BytecodeWord* found = nullptr;
    // Prefer root module definition like interpreter callWord does (root module context).
    const int32_t here = static_cast<int32_t>(m_frames.back().module);
    const auto many = m_program.wordDefinitions.find(name);
    if (many != m_program.wordDefinitions.end() && !many->second.empty()) {
        const auto& definitions = many->second;
        const auto own = std::find_if(definitions.begin(), definitions.end(), [this, here](const int32_t index) {
            return m_program.words[static_cast<std::size_t>(index)].module == here;
        });
        const int32_t chosen = own != definitions.end() ? *own : definitions.front();
        found = &m_program.words[static_cast<std::size_t>(chosen)];
    } else {
        const auto single = m_program.namedWords.find(name);
        if (single == m_program.namedWords.end()) {
            throw fail("[ERROR]: Unknown word '" + name + "'");
        }
        found = &m_program.words[static_cast<std::size_t>(single->second)];
    }

    const BytecodeWord& word = *found;
    if (word.arity > 0 && static_cast<int>(m_stack.size()) < word.arity) {
        throw fail("[ERROR]: Word '" + word.name + "' expects " +
                   std::to_string(word.arity) + " argument(s) on the stack, but only " +
                   std::to_string(m_stack.size()) + " present");
    }

    if (m_callDepth >= m_limits.maxCallDepth) {
        throw fail("[ERROR]: Maximum call depth exceeded");
    }

    // If body is empty, return args/stack as-is.
    if (word.length == 0) {
        std::vector<StackValue> result;
        while (!m_stack.empty()) {
            result.push_back(m_stack.pop());
        }
        std::reverse(result.begin(), result.end());
        return result;
    }

    Frame frame;
    frame.returnIp = m_program.code.size(); // RET from top-level call will return from run()
    frame.word = word.name;
    frame.blockBase = m_blockFrameIndex.size();
    frame.module = word.module;
    m_frames.push_back(std::move(frame));
    ++m_callDepth;
    m_ip = word.entry;

    run();

    std::vector<StackValue> result;
    result.reserve(m_stack.size());
    while (!m_stack.empty()) {
        result.push_back(m_stack.pop());
    }
    std::reverse(result.begin(), result.end());
    return result;
}

std::vector<StackValue> VM::callWordInModule(const std::string& moduleName, const std::string& name, const std::vector<StackValue>& args) {
    resetForCall();
    for (const auto& arg : args) {
        m_stack.push(arg);
    }

    int32_t targetModule = -1;
    for (std::size_t i = 0; i < m_program.modules.size(); ++i) {
        if (m_program.modules[i] == moduleName) { targetModule = static_cast<int32_t>(i); break; }
    }
    if (targetModule < 0) {
        throw fail("[ERROR]: Unknown module '" + moduleName + "'");
    }

    const BytecodeWord* found = nullptr;
    const auto many = m_program.wordDefinitions.find(name);
    if (many != m_program.wordDefinitions.end()) {
        for (const int32_t idx : many->second) {
            const auto& w = m_program.words[static_cast<std::size_t>(idx)];
            if (w.module == targetModule) { found = &w; break; }
        }
    }
    if (!found) {
        const auto single = m_program.namedWords.find(name);
        if (single != m_program.namedWords.end()) {
            const auto& w = m_program.words[static_cast<std::size_t>(single->second)];
            if (w.module == targetModule) {
                found = &w;
            }
        }
    }
    if (!found) {
        throw fail("[ERROR]: Unknown word '" + name + "' in module '" + moduleName + "'");
    }
    const BytecodeWord& word = *found;
    if (word.arity > 0 && static_cast<int>(m_stack.size()) < word.arity) {
        throw fail("[ERROR]: Word '" + word.name + "' expects " +
                   std::to_string(word.arity) + " argument(s) on the stack, but only " +
                   std::to_string(m_stack.size()) + " present");
    }
    if (m_callDepth >= m_limits.maxCallDepth) {
        throw fail("[ERROR]: Maximum call depth exceeded");
    }
    if (word.length == 0) {
        std::vector<StackValue> result;
        while (!m_stack.empty()) { result.push_back(m_stack.pop()); }
        std::reverse(result.begin(), result.end());
        return result;
    }

    Frame frame;
    frame.returnIp = m_program.code.size();
    frame.word = word.name;
    frame.blockBase = m_blockFrameIndex.size();
    frame.module = word.module;
    m_frames.back().module = targetModule;
    m_frames.push_back(std::move(frame));
    ++m_callDepth;
    m_ip = word.entry;
    run();

    std::vector<StackValue> result;
    result.reserve(m_stack.size());
    while (!m_stack.empty()) { result.push_back(m_stack.pop()); }
    std::reverse(result.begin(), result.end());
    return result;
}

bool VM::hasNamedWordInModule(const std::string& moduleName, const std::string& name) const {
    int32_t targetModule = -1;
    for (std::size_t i = 0; i < m_program.modules.size(); ++i) {
        if (m_program.modules[i] == moduleName) { targetModule = static_cast<int32_t>(i); break; }
    }
    if (targetModule < 0) return false;
    const auto many = m_program.wordDefinitions.find(name);
    if (many != m_program.wordDefinitions.end()) {
        for (const int32_t idx : many->second) {
            const auto& w = m_program.words[static_cast<std::size_t>(idx)];
            if (w.module == targetModule) return true;
        }
    }
    const auto single = m_program.namedWords.find(name);
    if (single != m_program.namedWords.end()) {
        const auto& w = m_program.words[static_cast<std::size_t>(single->second)];
        if (w.module == targetModule) return true;
    }
    return false;
}

