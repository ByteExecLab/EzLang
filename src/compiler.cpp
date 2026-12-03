//
// Created by marek on 11/24/2025.
//

#include "EzError.h"
#include "compiler.h"

#include <stdexcept>

BytecodeProgram compiler::compileToBytecode(const std::vector<Token> &tokens) {
    BytecodeProgram program;

    // Each instruction remembers which token produced it, so the VM can report
    // a failure at the source position instead of only an opcode name.
    const auto emit = [&program, &tokens](Instruction ins, const std::size_t tokenIndex) {
        program.code.push_back(std::move(ins));
        program.tokenIndex.push_back(tokenIndex);
    };

    std::size_t tokenIndex = 0;
    for (const auto & token : tokens) {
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
            default: {
                throw EzException(EzError{
                    .phase = EzErrorPhase::Runtime,
                    .message = "compileToBytecode: unsupported token " + tokenTypeToString(token.type),
                    .location = EzSourceLocation{token.module, token.line, token.column},
                    .snippet = {}
                });
            }
        }

        ++tokenIndex;
    }

    // The trailing halt belongs to no token.
    program.code.emplace_back(OpCode::HLT);
    program.tokenIndex.push_back(0);
    program.tokens = tokens;
    return program;
}
