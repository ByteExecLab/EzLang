//
// Created by marek on 11/24/2025.
//

#include "EzError.h"
#include "compiler.h"

#include <stdexcept>
#include <string>
#include <unordered_map>
#include <variant>

BytecodeProgram compiler::compileToBytecode(const std::vector<Token> &tokens) {
    BytecodeProgram program;

    // Each instruction remembers which token produced it, so the VM can report
    // a failure at the source position instead of only an opcode name.
    const auto emit = [&program, &tokens](Instruction ins, const std::size_t tokenIndex) {
        program.code.push_back(std::move(ins));
        program.tokenIndex.push_back(tokenIndex);
    };

    // Names live in the constant table next to the literals, so one spelling of
    // a name is stored once however many times the program mentions it.
    std::unordered_map<std::string, int32_t> nameConstants;
    const auto nameConstant = [&program, &nameConstants](const std::string& name) {
        if (const auto it = nameConstants.find(name); it != nameConstants.end()) {
            return it->second;
        }
        program.constants.emplace_back(name);
        const auto index = static_cast<int32_t>(program.constants.size() - 1);
        nameConstants.emplace(name, index);
        return index;
    };

    // An indexed loop, because a case that reads a name from the next token
    // (`let x`, `var x`) also consumes that token: the compiler has already
    // taken what it needs from it, and the interpreter consumes it the same way.
    for (std::size_t tokenIndex = 0; tokenIndex < tokens.size(); ++tokenIndex) {
        const Token& token = tokens[tokenIndex];
        switch (token.type) {
            // ---------------- Literals -----------------------
            case TokenType::INT_LITERAL: {
                int v = std::get<int>(token.value);
                emit(Instruction(OpCode::PUSH_INT, v), tokenIndex);
                break;
            }
            case TokenType::FLOAT_LITERAL: {
                double v = std::get<double>(token.value);
                program.constants.emplace_back(v);
                const auto idx = static_cast<int32_t>(program.constants.size() - 1);

                emit(Instruction(OpCode::PUSH_FLOAT, 0, idx), tokenIndex);

                break;
            }
            case TokenType::BOOL_LITERAL: {
                int v = std::get<bool>(token.value);
                emit(Instruction(OpCode::PUSH_BOOL, v), tokenIndex);
                break;
            }
            case TokenType::STR_LITERAL: {
                const auto& v = std::get<std::string>(token.value);

                // Put string into a constant table
                program.constants.emplace_back(v);
                const auto idx = static_cast<int32_t>(program.constants.size() - 1);

                // encode only the constant index in the instruction
                emit(Instruction(OpCode::PUSH_STRING, /*argInt*/ 0, /*argIndex*/ idx), tokenIndex);
                break;
            }
            // ------------------- Maths -----------------------
            case TokenType::ADD: {
                emit(Instruction(OpCode::ADD), tokenIndex);
                break;
            }
            case TokenType::SUB: {
                emit(Instruction(OpCode::SUB), tokenIndex);
                break;
            }
            case TokenType::MUL: {
                emit(Instruction(OpCode::MUL), tokenIndex);
                break;
            }
            case TokenType::DIV: {
                emit(Instruction(OpCode::DIV), tokenIndex);
                break;
            }
            case TokenType::MOD: {
                emit(Instruction(OpCode::MOD), tokenIndex);
                break;
            }
            // --------------------- PRINT ---------------------
            case TokenType::PRINT: {
                emit(Instruction(OpCode::PRINT), tokenIndex);
                break;
            }
            // ------------------- Variables -------------------
            //
            // `let` and `set` are frame-scoped; `var`, `!` and `@` are the
            // global forms, which the language requires to be spelled out. The
            // name of a global write and of a read arrives on its own token, so
            // the compiler never has to guess which kind of name it is looking
            // at.
            //
            // `let` and `set` are keywords, so their name is the identifier
            // token that follows them, exactly as the interpreter reads it.
            case TokenType::LET:
            case TokenType::SET: {
                if (tokenIndex + 1 >= tokens.size() ||
                    tokens[tokenIndex + 1].type != TokenType::IDENTIFIER) {
                    throw EzException(EzError{
                        .phase = EzErrorPhase::Runtime,
                        .message = std::string("compileToBytecode: expected an identifier after '") +
                                   (token.type == TokenType::LET ? "let" : "set") + "'",
                        .module = token.module, .line = token.line, .column = token.column,
                        .snippet = {}
                    });
                }
                const auto& name = std::get<std::string>(tokens[tokenIndex + 1].value);
                const OpCode op = token.type == TokenType::LET ? OpCode::LOCAL_LET : OpCode::LOCAL_SET;
                emit(Instruction(op, 0, nameConstant(name)), tokenIndex);
                ++tokenIndex; // the name is part of this instruction
                break;
            }
            case TokenType::LOAD_VARIABLE: {
                const auto& name = std::get<std::string>(token.value);
                emit(Instruction(OpCode::GLOBAL_GET, 0, nameConstant(name)), tokenIndex);
                break;
            }
            case TokenType::STORE_VARIABLE: {
                const auto& name = std::get<std::string>(token.value);
                emit(Instruction(OpCode::GLOBAL_SET, 0, nameConstant(name)), tokenIndex);
                break;
            }
            case TokenType::VAR: {
                // `N var x` takes the name from the token that follows, the
                // same way the interpreter consumes it.
                if (tokenIndex + 1 >= tokens.size() ||
                    tokens[tokenIndex + 1].type != TokenType::IDENTIFIER) {
                    throw EzException(EzError{
                        .phase = EzErrorPhase::Runtime,
                        .message = "compileToBytecode: expected an identifier after 'var'",
                        .module = token.module, .line = token.line, .column = token.column,
                        .snippet = {}
                    });
                }
                const auto& name = std::get<std::string>(tokens[tokenIndex + 1].value);
                emit(Instruction(OpCode::GLOBAL_DEFINE, 0, nameConstant(name)), tokenIndex);
                ++tokenIndex; // the name is part of this instruction
                break;
            }
            // A bare name is deliberately still unsupported.
            //
            // The interpreter resolves it against the call's locals and falls
            // back to calling a word. This VM can do the first and not the
            // second, and compiling a name to "read a local" would quietly turn
            // a word call into an error, so the token stays refused until word
            // calls work here too.
            default: {
                throw EzException(EzError{
                    .phase = EzErrorPhase::Runtime,
                    .message = "compileToBytecode: unsupported token " + tokenTypeToString(token.type),
                    .module = token.module, .line = token.line, .column = token.column,
                    .snippet = {}
                });
            }
        }

    }

    // The trailing halt belongs to no token.
    program.code.emplace_back(OpCode::HLT);
    program.tokenIndex.push_back(0);
    program.tokens = tokens;
    return program;
}
