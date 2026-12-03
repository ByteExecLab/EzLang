//
// Created by marek on 11/24/2025.
//

#include "EzError.h"
#include "compiler.h"

#include <stdexcept>
#include <string>
#include <unordered_map>
#include <variant>

namespace {
    /**
     * Compiles a token stream into `program`, appending to whatever is there.
     *
     * The program's body and a word's body are the same kind of thing, so both
     * go through this. `words` maps a name to its index in `program.words`, so a
     * call can be emitted before the word it names is compiled.
     */
    void compileInto(BytecodeProgram& program,
                     const std::vector<Token>& tokens,
                     std::unordered_map<std::string, int32_t>& nameConstants,
                     const std::unordered_map<std::string, int32_t>& words);

    /**
     * Finds the index of the `end` that closes the block starting at `from`.
     *
     * The token stream already nests, so counting openers is enough.
     */
    std::size_t matchingEnd(const std::vector<Token>& tokens, const std::size_t from) {
        int depth = 0;
        for (std::size_t i = from; i < tokens.size(); ++i) {
            switch (tokens[i].type) {
                case TokenType::WORD:
                case TokenType::IF:
                case TokenType::WHILE:
                    ++depth;
                    break;
                case TokenType::END:
                    --depth;
                    if (depth == 0) {
                        return i;
                    }
                    break;
                default:
                    break;
            }
        }
        return tokens.size();
    }
}

BytecodeProgram compiler::compileToBytecode(const std::vector<Token> &tokens) {
    BytecodeProgram program;
    std::unordered_map<std::string, int32_t> nameConstants;

    // Words are declared before anything runs, so a call may appear above the
    // definition it names.
    std::unordered_map<std::string, int32_t> words;
    for (std::size_t i = 0; i + 1 < tokens.size(); ++i) {
        if (tokens[i].type != TokenType::WORD || tokens[i + 1].type != TokenType::IDENTIFIER) {
            continue;
        }
        const auto& name = std::get<std::string>(tokens[i + 1].value);
        if (words.contains(name)) {
            continue;
        }
        words.emplace(name, static_cast<int32_t>(program.words.size()));
        program.words.push_back(BytecodeWord{.name = name});
    }

    compileInto(program, tokens, nameConstants, words);

    // The trailing halt belongs to no token.
    program.code.emplace_back(OpCode::HLT);
    program.tokenIndex.push_back(0);
    program.tokens = tokens;
    return program;
}

namespace {
    void compileInto(BytecodeProgram& program,
                     const std::vector<Token>& tokens,
                     std::unordered_map<std::string, int32_t>& nameConstants,
                     const std::unordered_map<std::string, int32_t>& words) {
        // Each instruction remembers which token produced it, so the VM can
        // report a failure at the source position instead of only an opcode
        // name.
        const auto emit = [&program](Instruction ins, const std::size_t tokenIndex) {
            program.code.push_back(std::move(ins));
            program.tokenIndex.push_back(tokenIndex);
        };

        // Names live in the constant table next to the literals, so one spelling
        // of a name is stored once however many times the program mentions it.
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
        // (`let x`, `var x`) also consumes that token.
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
            // The header of a body being compiled in place: it declares
            // nothing, because the word was declared by the program's own pass.
            case TokenType::WORD_BODY_OPEN: {
                break;
            }
            // ---------------------- Words ---------------------
            //
            // A definition is declared up front, so a call may appear before the
            // word it names: the body is reached by jumping over it, and CALL
            // indexes the program's word table rather than a code position.
            case TokenType::WORD: {
                if (tokenIndex + 1 >= tokens.size() ||
                    tokens[tokenIndex + 1].type != TokenType::IDENTIFIER) {
                    throw EzException(EzError{
                        .phase = EzErrorPhase::Runtime,
                        .message = "compileToBytecode: expected a word name after 'word'",
                        .module = token.module, .line = token.line, .column = token.column,
                        .snippet = {}
                    });
                }

                const std::string& name = std::get<std::string>(tokens[tokenIndex + 1].value);
                int arity = 0;
                if (tokenIndex + 2 < tokens.size() && tokens[tokenIndex + 2].type == TokenType::INT_LITERAL) {
                    arity = std::get<int>(tokens[tokenIndex + 2].value);
                }

                // The body is everything up to the matching `end`, which the
                // token stream already nests.
                const std::size_t end = matchingEnd(tokens, tokenIndex);

                // The declaration pass already reserved this word's slot, so a
                // call compiled earlier points at the right entry.
                const auto wordIndex = words.at(name);
                program.words[static_cast<std::size_t>(wordIndex)].arity = arity;

                // Skip the body while walking the program: a definition is not
                // a statement. Patched once the body's length is known.
                const std::size_t skipAt = program.code.size();
                emit(Instruction(OpCode::JUMP_FORWARD), tokenIndex);

                // The body starts at the first instruction after the jump:
                // the header emits nothing of its own.
                const std::size_t bodyStart = program.code.size();
                program.words[static_cast<std::size_t>(wordIndex)].entry = bodyStart;

                // A body is ordinary code, so it goes through the same routine.
                // It is compiled from the tokens after the header, and its
                // token positions are rebased so they still index the program's
                // own token list: the VM reports failures with them.
                const std::vector<Token> bodyTokens(tokens.begin() + static_cast<long>(tokenIndex + 3),
                                                    tokens.begin() + static_cast<long>(end));
                const std::size_t firstInstruction = program.code.size();
                compileInto(program, bodyTokens, nameConstants, words);

                // Every body ends with a return, so a call can never fall out of
                // the end of its own body into the code that follows.
                emit(Instruction(OpCode::RET), end);
                for (std::size_t i = firstInstruction; i < program.code.size(); ++i) {
                    program.tokenIndex[i] += tokenIndex + 3;
                }

                program.words[static_cast<std::size_t>(wordIndex)].length = program.code.size() - bodyStart;

                // The jump must land on the first body instruction, or a call
                // would skip the body and jump over the definition again.
                if (program.words[static_cast<std::size_t>(wordIndex)].entry != skipAt + 1) {
                    throw EzException(EzError{
                        .phase = EzErrorPhase::Runtime,
                        .message = "compileToBytecode: word '" + name + "' has a broken body entry",
                        .module = token.module, .line = token.line, .column = token.column,
                        .snippet = {}
                    });
                }
                program.code[skipAt].argInt = static_cast<int32_t>(program.code.size() - skipAt);

                tokenIndex = end; // the `end` belongs to the definition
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
            // A bare name: a word call, or a local read.
            //
            // The interpreter tries the call's locals first and falls back to a
            // word. The VM decides at compile time instead - a name the program
            // defines as a word is a call, anything else is a local read - which
            // is why a local and a word cannot share a name on this backend.
            case TokenType::IDENTIFIER: {
                const auto& name = std::get<std::string>(token.value);
                if (const auto word = words.find(name); word != words.end()) {
                    emit(Instruction(OpCode::CALL, word->second), tokenIndex);
                    break;
                }
                emit(Instruction(OpCode::LOCAL_GET, 0, nameConstant(name)), tokenIndex);
                break;
            }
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
    }
}
