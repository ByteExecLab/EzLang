//
// Created by marek on 11/24/2025.
//

#ifndef EZLANG_COMPILER_H
#define EZLANG_COMPILER_H
#include "bytecode.h"
#include "Loader.h"


class compiler {
public:
    /**
     * Compiles a program to bytecode.
     *
     * `nativeNames` is every word the host registered. The compiler needs it
     * because a bare name could be a word the program defines, a native, or a
     * local, and only the first two are calls. Empty by default, which is right
     * for a program that uses no natives.
     */
    static BytecodeProgram compileToBytecode(const std::vector<Token>& tokens,
                                             const std::vector<std::string>& nativeNames = {},
                                             const std::vector<EzModuleLink>& moduleImports = {},
                                             const std::vector<EzModuleExport>& moduleExports = {});
};


#endif //EZLANG_COMPILER_H