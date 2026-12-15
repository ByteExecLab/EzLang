//
// Created by marek on 11/24/2025.
//

#ifndef EZLANG_VM_H
#define EZLANG_VM_H
#include "bytecode.h"
#include "EzError.h"
#include "EzHostIo.h"
#include "EzRuntimeLimits.h"
#include "Stack.h"
#include "Utils.h"

#include <algorithm>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class Interpreter;

/**
 * What a word's body asked the engine to do next.
 *
 * Declared here because the VM's native hook returns it; the definition lives
 * with the interpreter, which is the only thing that acts on it.
 */
enum class ControlSignal;

class VM {
public:
    explicit VM(BytecodeProgram program,
                EzHostIo hostIo = {},
                std::string moduleName = "<memory>")
    : m_program(std::move(program)), m_hostIo(std::move(hostIo)), m_moduleName(std::move(moduleName)) {
        // One set of globals per module the program was built from, so an
        // instruction's module index is all the VM needs to tell them apart.
        m_moduleGlobals.resize(m_program.modules.empty() ? 1 : m_program.modules.size());
        // The names each module declared with `const`, kept beside its globals
        // so a write to one can be refused.
        m_moduleConstNames.resize(m_program.modules.empty() ? 1 : m_program.modules.size());

        // The frame the program's own code runs in. Its module is the root,
        // which is not necessarily index 0: a program that starts with an
        // include has that module's tokens first.
        if (!m_program.modules.empty()) {
            const auto root = std::find(m_program.modules.begin(), m_program.modules.end(),
                                        m_moduleName);
            if (root != m_program.modules.end()) {
                m_frames.front().module =
                    static_cast<int32_t>(root - m_program.modules.begin());
            }
        }
    }

    /**
     * How a native word is reached.
     *
     * The VM does not own the natives: they belong to the interpreter the host
     * set up, and their bodies run against it. A host passes this in so a
     * script using `sys-write-line` or a table helper runs on either engine.
     */
    using NativeLookup = std::function<ControlSignal(Interpreter&, const std::string&)>;

    void setNativeLookup(NativeLookup lookup) { m_nativeLookup = std::move(lookup); }

    /** The interpreter a native runs against. Unused when there are no natives. */
    void setNativeHost(Interpreter& host) { m_nativeHost = &host; }

    void setRuntimeLimits(const EzRuntimeLimits& limits) {
        m_limits = limits;
        m_stack.setMaxDepth(limits.maxStackDepth);
    }

    void setHostIo(EzHostIo hostIo) { m_hostIo = std::move(hostIo); }

    void ensureTableCapacity(std::size_t current, std::size_t additional,
                             const std::string& operation) const;
    void ensureStringBytes(std::size_t bytes, const std::string& operation) const;
    void chargeAllocation(std::size_t units, const std::string& operation);
    void checkRuntime();

    std::optional<std::size_t> findVisibleGlobalOwners(std::size_t from, const std::string& name) const;
    void collectVisibleGlobalOwners(std::size_t from, const std::string& name, std::unordered_set<std::size_t>& visited, std::vector<std::size_t>& found) const;

    // Runs until HALT or end of code.
    //
    // Failures are thrown as EzException carrying the module, line and column
    // of the token that produced the failing instruction.
    void run();

    std::vector<StackValue> callWord(const std::string& name, const std::vector<StackValue>& args = {});
    std::vector<StackValue> callWordInModule(const std::string& moduleName, const std::string& name, const std::vector<StackValue>& args = {});

    Stack& stack() { return m_stack; }
    const Stack& stack() const { return m_stack; }

    [[nodiscard]] const std::vector<std::string>& modules() const { return m_program.modules; }
    [[nodiscard]] std::unordered_map<std::string, StackValue>& moduleGlobals(std::size_t module) { return m_moduleGlobals.at(module); }
    [[nodiscard]] const std::unordered_map<std::string, StackValue>& moduleGlobals(std::size_t module) const { return m_moduleGlobals.at(module); }
    [[nodiscard]] std::unordered_set<std::string>& moduleConstNames(std::size_t module) { return m_moduleConstNames.at(module); }
    [[nodiscard]] const std::unordered_set<std::string>& moduleConstNames(std::size_t module) const { return m_moduleConstNames.at(module); }
    [[nodiscard]] bool hasNamedWord(const std::string& name) const;
    [[nodiscard]] bool hasNamedWordInModule(const std::string& moduleName, const std::string& name) const;
    [[nodiscard]] std::size_t instructionPointer() const { return m_ip; }
    void resetForCall();
    void resetRuntimeCounters() { m_instructionCount = 0; m_allocationUsed = 0; }

private:
    void advanceIP();

    /**
     * Where the instruction at `ip` came from.
     *
     * A failure is usually raised after the operands are consumed, so the
     * position of an earlier instruction is kept as a fallback.
     */
    [[nodiscard]] EzError locationAt(std::size_t ip) const;

    /**
     * The structured error for a failure at the instruction being executed.
     *
     * Called from the failure sites; returns rather than throws so the message
     * and position are built in one place.
     */
    [[nodiscard]] EzException fail(const std::string& message) const;
    [[nodiscard]] double numberOrFail(const StackValue& value) const;

    /**
     * One running call, and the locals bound in it.
     *
     * The top-level frame is always there, so `let` at the top level binds into
     * the program itself and `set` never reaches past a call boundary.
     */
    struct ExceptionHandler {
        std::size_t catchIp = 0;
        std::size_t stackDepth = 0;
        std::size_t frameDepth = 0;
        std::size_t blockFrameDepth = 0;
        std::size_t callDepth = 0;
        std::size_t arrayMarkDepth = 0;
        std::size_t structMarkDepth = 0;
        std::size_t bodyBlockDepth = 0;
    };

    struct Frame {
        std::unordered_map<std::string, StackValue> locals;

        /**
         * Words this call defined, by name.
         *
         * A `word` inside a call is lexical: the calls it makes see it, the
         * module never does, and it goes away when the call returns. Only call
         * frames and the program frame hold these; a block keeps the table of
         * the call it belongs to.
         */
        std::unordered_map<std::string, int32_t> localWords;

        /** Whether this frame is a block, not a call of its own. */
        bool isBlock = false;

        /** Where RET goes back to. Unused by the program's own frame. */
        std::size_t returnIp = 0;

        /** The word this frame is running, for a failure's message. */
        std::string word;

        /**
         * How many block frames were open when the call was made.
         *
         * A block cannot be left past this: those frames belong to the caller,
         * and a body that dropped one would be reaching into its caller's
         * locals.
         */
        std::size_t blockBase = 0;

        /**
         * The module this frame's code came from, as an index into the
         * program's modules.
         *
         * A bare word call resolves to the running module's own definition, so
         * the frame has to know which module is running.
         */
        int32_t module = 0;
    };

    /**
     * Whether a value counts as true in a condition.
     *
     * The interpreter's rule, so a condition decides the same way on both
     * engines: nil and an empty string are false, numbers are true when
     * non-zero, and a table or user data is always true.
     */
    [[nodiscard]] static bool isTruly(const StackValue& value);

    /** A name from the constant table, or a failure naming the instruction. */
    [[nodiscard]] const std::string& nameAt(const Instruction& ins, const char* opcode) const;

    /** Reads a binding the call can see, walking its frames innermost first. */
    [[nodiscard]] const StackValue* findLocal(const std::string& name) const;

    /** The frame a `set` may write to, or null when no visible frame holds the name. */
    [[nodiscard]] StackValue* findWritableLocal(const std::string& name);

    /**
     * Whether the condition being tested belongs to a `while`.
     *
     * A loop's condition fails to find a value differently from an `if`'s, and
     * the interpreter names them differently, so the VM's two tests do too.
     */
    bool m_inWhileCondition = false;

    /** Where each open `[` and `{` began, so a literal can collect its own items. */
    std::vector<std::size_t> m_arrayMarks;
    std::vector<std::size_t> m_structMarks;

    /**
     * The block frames open right now, one entry per frame the VM holds: where
     * the frame sits in `m_frames`, and which instruction opened it. They nest,
     * so they are a stack, kept in step with the frames they describe.
     *
     * The frame's index is recorded rather than assumed to be the top: a frame
     * push and the stack are maintained separately, and a mismatch here showed
     * up as the VM popping the program's own frame and losing its place.
     */
    std::vector<std::size_t> m_blockFrameIndex;
    std::vector<std::size_t> m_blockOwners;
    std::vector<ExceptionHandler> m_exceptionHandlers;

    /** Drops the innermost block frame, unless it belongs to a caller. */
    void leaveBlockFrame();

    NativeLookup m_nativeLookup;
    Interpreter* m_nativeHost = nullptr;

    BytecodeProgram m_program;
    Stack m_stack;
    EzHostIo m_hostIo;
    std::string m_moduleName;
    std::size_t m_ip = 0; // instruction pointer

    std::vector<Frame> m_frames{Frame{}};

    /**
     * Each module's globals, indexed the way the program's instructions index
     * them. Two modules may each have their own `score`, and an instruction's
     * module index says which one it means; index 0 is the program's own.
     */
    std::vector<std::unordered_map<std::string, StackValue>> m_moduleGlobals;

    /**
     * Each module's `const` names, parallel to `m_moduleGlobals`.
     *
     * A `const` is a global that `value ! name` may not overwrite, so the
     * defining module remembers the name and `GLOBAL_SET` checks it.
     */
    std::vector<std::unordered_set<std::string>> m_moduleConstNames;

    /** The globals an instruction with this module index reads and writes. */
    [[nodiscard]] std::unordered_map<std::string, StackValue>& globalsFor(const Instruction& ins);

    /** The `const` names of the module an instruction means. */
    [[nodiscard]] std::unordered_set<std::string>& constNamesFor(const Instruction& ins);
    [[nodiscard]] const StackValue* findVisibleGlobal(std::size_t from, const std::string& name) const;
    void collectVisibleGlobals(std::size_t from, const std::string& name,
                               std::unordered_set<std::size_t>& visited,
                               std::vector<const StackValue*>& found) const;
    [[nodiscard]] bool isImportAllowed(const EzModuleLink& link, const std::string& name) const;
    [[nodiscard]] bool isExported(std::size_t module, const std::string& name) const;

    EzRuntimeLimits m_limits;
    std::size_t m_instructionCount = 0;

    /**
     * How many word calls are open. Blocks have their own frames but are not
     * calls, so they are not counted; the interpreter's limit counts calls
     * too, and a limit that meant something else on the VM would reject
     * scripts the interpreter runs.
     */
    std::size_t m_callDepth = 0;

    std::size_t m_allocationUsed = 0;
};

#endif //EZLANG_VM_H