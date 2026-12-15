//
// Created by marek on 12/14/2026.
//

#ifndef EZLANG_EZBLOCK_H
#define EZLANG_EZBLOCK_H
#include "Tokenizer.h"

struct EzBlock {
    std::vector<Token> body;
    std::string moduleName; // Where the quote was written
    std::size_t line = 0, column = 0;
    int32_t codeIndex = -1; // VM block-table entry; -1 = interpreter only
};

#endif //EZLANG_EZBLOCK_H
