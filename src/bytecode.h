//
// Created by marek on 11/24/2025.
//

#ifndef EZLANG_BYTECODE_H
#define EZLANG_BYTECODE_H
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "Common.h"
#include "EzBlock.h"
#include "Loader.h"
#include "Tokenizer.h"

// Low-level instructions the VM understands
enum class OpCode {
    // Stack / literals
    PUSH_INT,
    PUSH_FLOAT,
    PUSH_STRING,
    PUSH_BOOL,
    PUSH_NIL,

    // Arithmetic
    ADD,
    SUB,
    MUL,
    DIV,
    MOD,

    // Stack shuffling, spelled the same as the interpreter's words.
    DUP, SWAP, DROP, OVER, TUCK, NIP, AND, OR, NOT, ZERO_CHECK,

    // Print
    PRINT,

    // Debug: dump the stack, as the interpreter's `trace` word does.
    TRACE,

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

    // First-class blocks (quotes): PUSH_BLOCK pushes a block value; CALL_BLOCK
    // calls the block value on top of the stack.
    PUSH_BLOCK,
    CALL_BLOCK,

    // Script throws are distinct from runtime/sandbox failures. TRY_PUSH records
    // a handler; TRY_POP removes it on normal completion; THROW_VALUE transfers
    // the stack's top value to the nearest handler.
    TRY_PUSH,
    TRY_POP,
    THROW_VALUE,

    // Jump over a word body when the program reaches its definition.
    JUMP_FORWARD,

    // The `word name` header of a definition reached at run time. A top-level
    // definition is declared before the program runs; a nested one is bound in
    // the current call's word table when this instruction executes, so it is
    // lexical to that call and gone when the call returns.
    WORD_DEF,

    /**
     * A call to a word the host registered, e.g. `sys-write-line`.
     *
     * The name travels in the constant table: the VM looks it up in the
     * interpreter's registry when it runs, so a native added after compiling
     * is still found and one that is missing fails where it is called.
     */
    NATIVE_CALL,

    /**
     * Table literals.
     *
     * `ARRAY_START` records how tall the stack is; `ARRAY_END` collects what was
     * pushed above that mark into a new table. The count is kept in the VM
     * rather than in the instruction because literals nest.
     *
     * `STRUCT_START`/`STRUCT_END` do the same for key/value pairs. Both need a
     * depth of their own: a `[` with no `]` must be refused, not guessed at.
     */
    ARRAY_START,
    ARRAY_END,
    STRUCT_START,
    STRUCT_END,

    /**
     * The built-in array and struct accessors.
     *
     * They are opcodes rather than natives because the tokenizer gives them
     * their own token types: `array-get` is not an identifier, so nothing can
     * look it up in the host's registry.
     */
    /**
     * A block's frame: pushed when a body is entered, dropped when it is left.
     *
     * `BLOCK_ENTER` also carries how many frames are left to the word that owns
     * the block, so that leaving a loop from inside it - by `break`, `return`
     * or an error - can put every frame it opened back. `BLOCK_LEAVE` drops
     * the innermost, and leaves the word's own frame alone if there is none.
     */
    BLOCK_ENTER,
    BLOCK_LEAVE,

    ARRAY_LEN,
    ARRAY_GET,
    ARRAY_SET,
    STRUCT_GET,
    STRUCT_SET,
    STRUCT_ACCESS,

    // `for` operands: validate that start and limit are ints, then put them back
    FOR_SETUP,

    // A loop's condition test: the same as JUMP_IF_FALSE, but a failure to find
    // a condition names the loop, as the interpreter's message does.
    JUMP_IF_FALSE_WHILE,

    // Comparison: pops two, pushes 1 or 0. The interpreter pushes an int too,
    // so a condition can be read by either engine's `isTruly`.
    EQ, NE, LT, LE, GT, GE,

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
    GLOBAL_DEFINE_CONST,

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

    /**
     * Which module's globals this instruction means, as an index into
     * `BytecodeProgram.modules`.
     *
     * `@name`, `! name` and `var name` reach the globals of the module they are
     * written in, and two modules may each have their own `score`. The index is
     * resolved when the instruction is emitted, from the token's module, so the
     * VM never has to know what a module name is.
     *
     * -1 means the program's own module, which is what a single-module program
     * gets.
     */
    int32_t argModule = -1;

    /**
     * Whether a global read names a module this program's own code cannot see.
     *
     * `@score` written where `score` belongs to another module is not a mistake:
     * the name is found in that module's table. The instruction keeps no module
     * index and is resolved when it runs.
     */
    bool resolvedAtRun = false;

    Instruction() = default;
    explicit Instruction(OpCode o) : op(o) {}
    Instruction(OpCode o, int32_t a) : op(o), argInt(a) {}
    Instruction(OpCode o, int32_t a, int32_t idx) : op(o), argInt(a), argIndex(idx) {}

    /** The same instruction, in a named module. */
    static Instruction inModule(Instruction ins, int32_t module) {
        ins.argModule = module;
        return ins;
    }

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

    /** Zero for a module word; nonzero for a lexical definition in a call. */
    int nestingDepth = 0;

    /**
     * The module the definition sits in, as an index into `BytecodeProgram::modules`.
     *
     * A call resolves the bare name to the running module's own definition
     * first, and only then to a definition from anywhere else, so the body has
     * to know which module's is which.
     */
    int32_t module = 0;
};

struct BytecodeBlock {
    EzBlockPtr value;
    std::size_t entry = 0;
    std::size_t length = 0;
};

struct BytecodeProgram {
    std::vector<Instruction> code;
    std::vector<StackValue>  constants;  // for strings/floats later

    /** Every word the program defines, in definition order. CALL indexes this. */
    std::vector<BytecodeWord> words;

    /** Compiled quote/block bodies, indexed by PUSH_BLOCK. */
    std::vector<BytecodeBlock> blocks;

    /**
     * Every module the program was built from, in the order they were linked.
     *
     * Each has its own globals: an instruction's `argModule` indexes this, and
     * `modules[0]` is the program's own module, which is where an instruction
     * with no module index points.
     */
    std::vector<std::string> modules;

    /**
     * Every word by name, across every module.
     *
     * A call is compiled as an index into `words` when the word is visible
     * where it is called. When it is not - a module's own word called from
     * another module's body, which the interpreter resolves by name at run
     * time - the VM looks the name up here instead, and fails where the call is
     * if nothing defines it.
     */
    std::unordered_map<std::string, int32_t> namedWords;

    /**
     * Every definition, by name: one entry per `word` in the program, in
     * definition order, as indices into `words`.
     *
     * A bare name resolves to the running module's own definition first, so a
     * call needs the whole list rather than one index per name.
     */
    std::unordered_map<std::string, std::vector<int32_t>> wordDefinitions;

    /** Visibility rules shared with the interpreter's module graph. */
    std::vector<EzModuleLink> moduleImports;
    std::vector<EzModuleExport> moduleExports;

    /** Whether a definition is nested and therefore visible only to its call. */
    std::vector<bool> nestedWords;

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
        case OpCode::PUSH_NIL:      return "PUSH_NIL";
        case OpCode::ADD:           return "ADD";
        case OpCode::SUB:           return "SUB";
        case OpCode::MUL:           return "MUL";
        case OpCode::DIV:           return "DIV";
        case OpCode::MOD:           return "MOD";
        case OpCode::EQ:            return "EQ";
        case OpCode::NE:            return "NE";
        case OpCode::LT:            return "LT";
        case OpCode::LE:            return "LE";
        case OpCode::GT:            return "GT";
        case OpCode::GE:            return "GE";
        case OpCode::DUP:           return "DUP";
        case OpCode::SWAP:          return "SWAP";
        case OpCode::DROP:          return "DROP";
        case OpCode::OVER:          return "OVER";
        case OpCode::TUCK:          return "TUCK";
        case OpCode::NIP:           return "NIP";
        case OpCode::AND:           return "AND";
        case OpCode::OR:            return "OR";
        case OpCode::NOT:           return "NOT";
        case OpCode::ZERO_CHECK:    return "ZERO_CHECK";
        case OpCode::PRINT:         return "PRINT";
        case OpCode::TRACE:         return "TRACE";
        case OpCode::JUMP:          return "JUMP";
        case OpCode::JUMP_IF_FALSE: return "JUMP_IF_FALSE";
        case OpCode::NATIVE_CALL:   return "NATIVE_CALL";
        case OpCode::ARRAY_START:   return "ARRAY_START";
        case OpCode::ARRAY_END:     return "ARRAY_END";
        case OpCode::STRUCT_START:  return "STRUCT_START";
        case OpCode::STRUCT_END:    return "STRUCT_END";
        case OpCode::BLOCK_ENTER:   return "BLOCK_ENTER";
        case OpCode::BLOCK_LEAVE:   return "BLOCK_LEAVE";
        case OpCode::ARRAY_LEN:     return "ARRAY_LEN";
        case OpCode::ARRAY_GET:     return "ARRAY_GET";
        case OpCode::ARRAY_SET:     return "ARRAY_SET";
        case OpCode::STRUCT_GET:    return "STRUCT_GET";
        case OpCode::STRUCT_SET:    return "STRUCT_SET";
        case OpCode::STRUCT_ACCESS: return "STRUCT_ACCESS";
        case OpCode::JUMP_IF_FALSE_WHILE: return "JUMP_IF_FALSE_WHILE";
        case OpCode::FOR_SETUP:    return "FOR_SETUP";
        case OpCode::CALL:          return "CALL";
        case OpCode::RET:           return "RET";
        case OpCode::PUSH_BLOCK:    return "PUSH_BLOCK";
        case OpCode::CALL_BLOCK:    return "CALL_BLOCK";
        case OpCode::TRY_PUSH:      return "TRY_PUSH";
        case OpCode::TRY_POP:       return "TRY_POP";
        case OpCode::THROW_VALUE:   return "THROW_VALUE";
        case OpCode::JUMP_FORWARD:  return "JUMP_FORWARD";
        case OpCode::WORD_DEF:      return "WORD_DEF";
        case OpCode::LOCAL_LET:     return "LOCAL_LET";
        case OpCode::LOCAL_SET:     return "LOCAL_SET";
        case OpCode::LOCAL_GET:     return "LOCAL_GET";
        case OpCode::GLOBAL_GET:    return "GLOBAL_GET";
        case OpCode::GLOBAL_SET:    return "GLOBAL_SET";
        case OpCode::GLOBAL_DEFINE: return "GLOBAL_DEFINE";
        case OpCode::GLOBAL_DEFINE_CONST: return "GLOBAL_DEFINE_CONST";
        case OpCode::HLT:           return "HLT";
    }
    return "<unknown-opcode>";
}

#endif //EZLANG_BYTECODE_H