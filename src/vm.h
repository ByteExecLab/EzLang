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
    [[nodiscard]] EzSourceLocation locationAt(std::size_t ip) const;

    /**
     * The structured error for a failure at the instruction being executed.
     *
     * Called from the failure sites; returns rather than throws so the message
     * and position are built in one place.
     */
    [[nodiscard]] EzException fail(const std::string& message) const;

    BytecodeProgram m_program;
    Stack m_stack;
    EzHostIo m_hostIo;
    std::string m_moduleName;
    std::size_t m_ip = 0; // instruction pointer
};

#endif //EZLANG_VM_H