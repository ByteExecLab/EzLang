#ifndef EZLANG_WHILE_SYNTAX_H
#define EZLANG_WHILE_SYNTAX_H

#include <cstddef>
#include <vector>

#include "Tokenizer.h"

/**
 * The two loop layouts share their delimiters but put their bodies in
 * different places:
 *
 *     while <condition> do <body> end
 *     <condition> while <body> do end
 *
 * The second form has no body after `do`; that is what distinguishes it from
 * a counted loop such as `5 while dup 0 > do ... end`, whose `5` is setup.
 * A condition-first loop starts at the first token on its source line.
 */
struct EzWhileSyntax {
    std::size_t conditionStart = 0;
    std::size_t doToken = 0;
    std::size_t endToken = 0;
    bool conditionFirst = false;
};

inline EzWhileSyntax findWhileSyntax(const std::vector<Token>& tokens, const std::size_t from) {
    EzWhileSyntax result;
    result.conditionStart = from;
    result.doToken = tokens.size();
    result.endToken = tokens.size();

    while (result.conditionStart > 0) {
        const Token& previous = tokens[result.conditionStart - 1];
        const Token& current = tokens[result.conditionStart];
        if (previous.line != current.line || previous.module != current.module) {
            break;
        }
        --result.conditionStart;
    }

    int depth = 0;
    for (std::size_t i = from + 1; i < tokens.size(); ++i) {
        switch (tokens[i].type) {
            case TokenType::WORD:
            case TokenType::IF:
            case TokenType::WHILE:
            case TokenType::FOR:
            case TokenType::QUOTE:
            case TokenType::TRY:
                ++depth;
                break;
            case TokenType::DO:
                if (depth == 0 && result.doToken == tokens.size()) {
                    result.doToken = i;
                }
                break;
            case TokenType::ENDIF:
                --depth;
                break;
            case TokenType::END:
                if (depth == 0) {
                    result.endToken = i;
                    result.conditionFirst = result.conditionStart < from &&
                                            result.doToken + 1 == result.endToken;
                    return result;
                }
                --depth;
                break;
            default:
                break;
        }
    }

    return result;
}

#endif // EZLANG_WHILE_SYNTAX_H
