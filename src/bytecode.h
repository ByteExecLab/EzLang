//
// Created by marek on 11/24/2025.
//

#ifndef EZLANG_BYTECODE_H
#define EZLANG_BYTECODE_H
#include <cstdint>
#include <string>
#include <vector>

#include "Common.h"
#include "Tokenizer.h"

// Low-level instructions the VM understands
enum class OpCode {
    // Stack / literals
    PUSH_INT,
    PUSH_FLOAT,
    PUSH_STRING,
    PUSH_BOOL,

    // Arithmetic
    ADD,
    SUB,
    MUL,
    DIV,
    MOD,

    // Print
    PRINT,

    // Control Flow
    JUMP,
    JUMP_IF_FALSE,

    // Call / return
    //
    // CALL carries the word's index in BytecodeProgram::words; RET returns to
    // the instruction after the CALL. A definition is skipped when the program
    // reaches it, so a word body runs only when it is called.
    CALL,
    RET,

    // Jump over a word body when the program reaches its definition.
    JUMP_FORWARD,

    // The `word name arity` header of a definition: declares nothing at run
    // time, but keeps the arity check and the name in one place.
    WORD_DEF,

    // Locals: `let` binds, `set` rebinds an existing local.
    //
    // The name travels in the constant table as a string, so a name is stored
    // once however many times a program mentions it.
    LOCAL_LET,
    LOCAL_SET,

    // A bare name that is not a word: read it from the call's locals.
    LOCAL_GET,

    // Globals, reached only through their explicit syntax: `@name` reads,
    // `value ! name` writes, `value var name` declares.
    GLOBAL_GET,
    GLOBAL_SET,
    GLOBAL_DEFINE,

    // End program
    HLT,
};

// Simple instruction format.
// For now: 1 opcode + optional integer/string indices.
struct Instruction {
    OpCode op;

    // A generic integer field (offset, constant index, etc.)
    int32_t argInt = 0;

    // Optional index into constant table (for strings later)
    int32_t argIndex = -1;

    Instruction() = default;
    explicit Instruction(OpCode o) : op(o) {}
    Instruction(OpCode o, int32_t a) : op(o), argInt(a) {}
    Instruction(OpCode o, int32_t a, int32_t idx) : op(o), argInt(a), argIndex(idx) {}

};

/**
 * One word a program defines.
 *
 * The body is a slice of the program's code, so a call is a jump to `entry`
 * and a return is the instruction after `entry + length`.
 */
struct BytecodeWord {
    std::string name;
    int arity = 0;
    std::size_t entry = 0;   // first instruction of the body
    std::size_t length = 0;  // how many instructions the body spans
};

struct BytecodeProgram {
    std::vector<Instruction> code;
    std::vector<StackValue>  constants;  // for strings/floats later

    /** Every word the program defines, in definition order. CALL indexes this. */
    std::vector<BytecodeWord> words;

    /**
     * The source tokens the code was compiled from.
     *
     * The VM only uses them to report failures: a thrown error carries the
     * module, line and column of the token that produced the failing
     * instruction, which the bytecode itself does not record.
     */
    std::vector<Token> tokens;

    /**
     * Source position of each instruction, parallel to `code`. An entry is 0
     * when the instruction has no token of its own (the trailing HLT).
     */
    std::vector<std::size_t> tokenIndex;
};

// Optional: stringify opcodes for debugging / errors
inline const char* toString(OpCode op) {
    switch (op) {
        case OpCode::PUSH_INT:      return "PUSH_INT";
        case OpCode::PUSH_FLOAT:    return "PUSH_FLOAT";
        case OpCode::PUSH_STRING:   return "PUSH_STRING";
        case OpCode::PUSH_BOOL:     return "PUSH_BOOL";
        case OpCode::ADD:           return "ADD";
        case OpCode::SUB:           return "SUB";
        case OpCode::MUL:           return "MUL";
        case OpCode::DIV:           return "DIV";
        case OpCode::MOD:           return "MOD";
        case OpCode::PRINT:         return "PRINT";
        case OpCode::JUMP:          return "JUMP";
        case OpCode::JUMP_IF_FALSE: return "JUMP_IF_FALSE";
        case OpCode::CALL:          return "CALL";
        case OpCode::RET:           return "RET";
        case OpCode::JUMP_FORWARD:  return "JUMP_FORWARD";
        case OpCode::WORD_DEF:      return "WORD_DEF";
        case OpCode::LOCAL_LET:     return "LOCAL_LET";
        case OpCode::LOCAL_SET:     return "LOCAL_SET";
        case OpCode::LOCAL_GET:     return "LOCAL_GET";
        case OpCode::GLOBAL_GET:    return "GLOBAL_GET";
        case OpCode::GLOBAL_SET:    return "GLOBAL_SET";
        case OpCode::GLOBAL_DEFINE: return "GLOBAL_DEFINE";
        case OpCode::HLT:           return "HLT";
    }
    return "<unknown-opcode>";
}

#endif //EZLANG_BYTECODE_H