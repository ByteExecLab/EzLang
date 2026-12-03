//
// Created by marek on 11/24/2025.
//

#ifndef EZLANG_VM_H
#define EZLANG_VM_H
#include "bytecode.h"
#include "EzHostIo.h"
#include "Stack.h"
#include "Utils.h"

class VM {
public:
    explicit VM(BytecodeProgram program, EzHostIo hostIo = {})
    : m_program(std::move(program)), m_hostIo(std::move(hostIo)) {}

    // Runs until HALT or end of code.
    void run();

    Stack& stack() { return m_stack; }

private:
    void advanceIP();
    
    BytecodeProgram m_program;
    Stack m_stack;
    EzHostIo m_hostIo;
    std::size_t m_ip = 0; // instruction pointer
};

#endif //EZLANG_VM_H