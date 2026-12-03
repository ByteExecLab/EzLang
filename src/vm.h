//
// Created by marek on 11/24/2025.
//

#ifndef EZLANG_VM_H
#define EZLANG_VM_H
#include "bytecode.h"
#include "EzError.h"
#include "EzHostIo.h"
#include "Stack.h"
#include "Utils.h"

#include <string>
#include <unordered_map>
#include <vector>

class VM {
public:
    explicit VM(BytecodeProgram program,
                EzHostIo hostIo = {},
                std::string moduleName = "<memory>")
    : m_program(std::move(program)), m_hostIo(std::move(hostIo)), m_moduleName(std::move(moduleName)) {}

    // Runs until HALT or end of code.
    //
    // Failures are thrown as EzException carrying the module, line and column
    // of the token that produced the failing instruction.
    void run();

    Stack& stack() { return m_stack; }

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

    /**
     * One running call, and the locals bound in it.
     *
     * The top-level frame is always there, so `let` at the top level binds into
     * the program itself and `set` never reaches past a call boundary.
     */
    struct Frame {
        std::unordered_map<std::string, StackValue> locals;

        /** Where RET goes back to. Unused by the program's own frame. */
        std::size_t returnIp = 0;

        /** The word this frame is running, for a failure's message. */
        std::string word;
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
     * A loop the program is inside, so `break` and `continue` know where to go.
     *
     * A break is compiled as a jump to just past the loop; a continue as a jump
     * to the loop's condition, which is the instruction the loop jumps back to.
     */
    /** Whether the condition being tested belongs to an `if` or a `while`. */
    bool m_inWhileCondition = false;

    struct LoopContext {
        std::size_t breakJump = 0;     // the instruction to patch once the loop ends
        std::size_t continueTarget = 0; // where a `continue` goes
    };

    std::vector<LoopContext> m_loops;

    BytecodeProgram m_program;
    Stack m_stack;
    EzHostIo m_hostIo;
    std::string m_moduleName;
    std::size_t m_ip = 0; // instruction pointer

    std::vector<Frame> m_frames{Frame{}};
    std::unordered_map<std::string, StackValue> m_globals;

    /** How many calls deep the program may go, matching the interpreter. */
    static constexpr std::size_t kMaxCallDepth = 256;
};

#endif //EZLANG_VM_H