//
// Created by marek on 11/24/2025.
//

#include "EzError.h"
#include "compiler.h"
#include "WhileSyntax.h"

#include <stdexcept>
#include <string>
#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <variant>

namespace {
    struct LoopPatch {
        /** Block depth outside the loop. A break drops back to here */
        int entryBlockDepth = 0;

        /** Block depth continue keeps: the loop's own frame, if any. */
        int continueKeepDepth = 0;
    };

    /** Which index in `program.modules` a module name has. */
    static int32_t moduleIndex(const BytecodeProgram& program, const std::string& module) {
        const auto it = std::find(program.modules.begin(), program.modules.end(), module);
        if (it == program.modules.end()) {
            return 0; // the program's own module
        }
        return static_cast<int32_t>(it - program.modules.begin());
    }

    /** One `word` definition: its index in `BytecodeProgram::words`, and its module. */
    struct WordSite {
        int32_t index = 0;
        std::string module;
        /** Where the `word` token sits, so a header finds its own slot. */
        std::size_t header = 0;
    };

    /** Every definition in the program, in definition order. */
    std::vector<WordSite> wordSites;

    /** Where each name was first defined, so a header can find its own site. */
    std::unordered_map<std::string, std::size_t> firstSiteByName;

    /**
     * Names that have a definition nested inside a call.
     *
     * A call to one of these cannot be bound when the program is compiled: the
     * interpreter looks in the running call's word table first, and a nested
     * definition only exists while that call is running. The bytecode keeps
     * the name and resolves it at run time.
     */
    std::unordered_set<std::string> namesWithNested;

    /** Where the running word's own frame was opened, innermost last. */
    std::vector<std::size_t> wordFrames;

    /**
     * The instruction that opened the frame enclosing the code being compiled.
     *
     * A block records this when it opens, so that a `break` or a `return` from
     * inside it can drop every frame back to the word and no further.
     */
    std::size_t wordFrameStart(const int wordDepth) {
        return wordFrames.empty() ? 0 : wordFrames.back();
    }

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
                     const std::unordered_map<std::string, int32_t>& words,
                     const std::unordered_set<std::string>& natives,
                     const std::unordered_set<std::string>& wordsElsewhere,
                     const std::unordered_set<std::string>& globalsHere,
                     const std::unordered_set<std::string>& globalsElsewhere,
                     std::vector<LoopPatch>& loops,
                     int wordDepth,
                     int blockDepth,
                     std::size_t tokenOffset = 0);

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
                case TokenType::FOR:
                case TokenType::QUOTE:
                case TokenType::TRY:
                    ++depth;
                    break;
                case TokenType::END:
                case TokenType::ENDIF:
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

    /** Where an `if`'s branches start and end. */
    struct IfBranches {
        std::size_t ifEnd = 0;      // first token after the if branch: `else` or `endif`
        bool hasElse = false;
        std::size_t elseToken = 0;  // index of the `else`, when there is one
        std::size_t endToken = 0;   // index of the `endif`
    };

    struct TryParts {
        std::size_t catchToken = 0;
        std::size_t nameToken = 0;
        std::size_t endToken = 0;
    };

    /** Finds the catch binding and matching `end` for a `try` block. */
    TryParts findTryParts(const std::vector<Token>& tokens, const std::size_t from) {
        TryParts result;
        int depth = 0;
        bool sawCatch = false;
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
                case TokenType::ENDIF:
                    --depth;
                    break;
                case TokenType::CATCH:
                    if (depth == 0 && !sawCatch) {
                        if (i + 1 >= tokens.size() || tokens[i + 1].type != TokenType::IDENTIFIER) {
                            throw EzException(EzError{
                                .phase = EzErrorPhase::Parse,
                                .message = "[ERROR]: Expected a name after 'catch'",
                                .module = tokens[i].module, .line = tokens[i].line,
                                .column = tokens[i].column, .snippet = {}
                            });
                        }
                        result.catchToken = i;
                        result.nameToken = i + 1;
                        sawCatch = true;
                        ++i; // the binding name is part of the header, not a nested block
                    }
                    break;
                case TokenType::END:
                    if (depth == 0) {
                        if (!sawCatch) {
                            const Token& open = tokens[from];
                            throw EzException(EzError{
                                .phase = EzErrorPhase::Parse,
                                .message = "[ERROR]: 'try' requires a 'catch' clause",
                                .module = open.module, .line = open.line,
                                .column = open.column, .snippet = {}
                            });
                        }
                        result.endToken = i;
                        return result;
                    }
                    --depth;
                    break;
                default:
                    break;
            }
        }

        const Token& open = tokens[from];
        throw EzException(EzError{
            .phase = EzErrorPhase::Parse,
            .message = "[ERROR]: Unclosed try block",
            .module = open.module, .line = open.line, .column = open.column, .snippet = {}
        });
    }

    /**
     * The jumps emitted for `break` since the innermost loop opened.
     *
     * A break's target is only known when its loop ends, so the loop patches
     * the ones it owns and leaves the outer ones alone.
     */
    std::vector<std::size_t> loopBreaks;
    std::vector<std::size_t> loopContinues;

    /** Where a `while`'s condition ends and its body starts. */
    struct WhileParts {
        std::size_t doToken = 0;   // index of the `do`
        std::size_t endToken = 0;  // index of the `end`
    };

    /**
     * Finds the `do` and `end` of the `while` at `from`.
     *
     * The `do` at this nesting level belongs to this loop; a nested loop or
     * `if` brings its own.
     */
    WhileParts findWhileParts(const std::vector<Token>& tokens, const std::size_t from) {
        WhileParts result;
        int depth = 0;
        bool sawDo = false;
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
                    if (depth == 0 && !sawDo) {
                        result.doToken = i;
                        sawDo = true;
                    }
                    break;
                case TokenType::ENDIF:
                    --depth;
                    break;
                case TokenType::END:
                    if (depth == 0) {
                        result.endToken = i;
                        return result;
                    }
                    --depth;
                    break;
                default:
                    break;
            }
        }
        result.endToken = tokens.size();
        if (!sawDo) {
            result.doToken = tokens.size();
        }
        return result;
    }

    /** Where a `for`'s loop variable, body and closing `end` are. */
    struct ForParts {
        std::size_t nameToken = 0;  // index of the loop variable
        std::size_t bodyStart = 0;  // first token after the loop variable
        std::size_t endToken = 0;   // index of the closing `end`
    };

    /**
     * Finds the loop variable, body and `end` of the `for` at `from`.
     *
     * The syntax is `start limit for name <body> end`: the operands are already
     * on the stack, so the tokens after `for` are just the name and the body.
     * A nested block brings its own `end`, which is why nesting is counted.
     */
    ForParts findForParts(const std::vector<Token>& tokens, const std::size_t from) {
        ForParts result;
        result.nameToken = from + 1;

        if (result.nameToken >= tokens.size() ||
            tokens[result.nameToken].type != TokenType::IDENTIFIER) {
            const Token& open = tokens[from];
            throw EzException(EzError{
                .phase = EzErrorPhase::Parse,
                .message = "[ERROR]: Expected a loop variable after 'for'",
                .module = open.module, .line = open.line, .column = open.column, .snippet = {}
            });
        }

        result.bodyStart = result.nameToken + 1;

        int depth = 0;
        for (std::size_t i = result.bodyStart; i < tokens.size(); ++i) {
            switch (tokens[i].type) {
                case TokenType::WORD:
                case TokenType::IF:
                case TokenType::WHILE:
                case TokenType::FOR:
                case TokenType::QUOTE:
                case TokenType::TRY:
                    ++depth;
                    break;
                case TokenType::ENDIF:
                    --depth;
                    break;
                case TokenType::END:
                    if (depth == 0) {
                        result.endToken = i;
                        return result;
                    }
                    --depth;
                    break;
                default:
                    break;
            }
        }

        const Token& open = tokens[from];
        throw EzException(EzError{
            .phase = EzErrorPhase::Parse,
            .message = "[ERROR]: Unclosed for block",
            .module = open.module, .line = open.line, .column = open.column, .snippet = {}
        });
    }

    /**
     * Finds the branches of the `if` at `from`.
     *
     * The `else` that belongs to this `if` is the first one at this nesting
     * level; a nested `if` has its own. The `endif` closes it, and nesting is
     * counted through both `endif` and `end` so an `if` inside a word body
     * closes on its own `endif`.
     */
    IfBranches findIfBranches(const std::vector<Token>& tokens, const std::size_t from) {
        IfBranches result;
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
                case TokenType::ELSE:
                    if (depth == 0 && !result.hasElse) {
                        result.ifEnd = i;
                        result.hasElse = true;
                        result.elseToken = i;
                    }
                    break;
                case TokenType::ENDIF:
                    if (depth == 0) {
                        result.endToken = i;
                        if (!result.hasElse) {
                            result.ifEnd = i;
                        }
                        return result;
                    }
                    --depth;
                    break;
                case TokenType::END:
                    --depth;
                    break;
                default:
                    break;
            }
        }
        // Unterminated: the branches end with the tokens, which the parse phase
        // has already rejected, so this only keeps the compiler total.
        result.endToken = tokens.size();
        if (!result.hasElse) {
            result.ifEnd = tokens.size();
        }
        return result;
    }
}

BytecodeProgram compiler::compileToBytecode(const std::vector<Token> &tokens,
                                            const std::vector<std::string> &nativeNames,
                                            const std::vector<EzModuleLink>& moduleImports,
                                            const std::vector<EzModuleExport>& moduleExports) {
    BytecodeProgram program;
    std::unordered_map<std::string, int32_t> nameConstants;

    // Every module the tokens mention, the program's own first: an instruction
    // that names no module means that one.
    if (!tokens.empty()) {
        program.modules.push_back(tokens.front().module);
    }
    for (const Token& token : tokens) {
        if (std::find(program.modules.begin(), program.modules.end(), token.module) ==
            program.modules.end()) {
            program.modules.push_back(token.module);
        }
    }

    // Words declared by a module other than the program's own. A bare name in
    // this set is a call the interpreter resolves at run time, so the VM keeps
    // the name and resolves it the same way.
    std::unordered_set<std::string> wordsElsewhere;

    // Every `word` the program defines, in definition order. A module can
    // define a name another module defines too, so the declaration pass keeps
    // the list rather than one index per name: `words` alone cannot say which
    // definition a given `word` header belongs to.
    wordSites.clear();
    firstSiteByName.clear();

    // The same for globals: a name this module never declares may belong to
    // another module, and only that module's table has its value.
    std::unordered_set<std::string> globalsElsewhere;
    std::unordered_set<std::string> globalsHere;

    // Words are declared before anything runs, so a call may appear above the
    // definition it names.
    //
    std::unordered_map<std::string, int32_t> words;

    namesWithNested.clear();

    // A word body is a lexical scope, so a definition inside one is found by
    // the calls that run while it is open, not by the module. The token stream
    // already nests, so a stack of open word ends gives each header its depth.
    // A `quote ... end` is also a lexical scope: words defined inside it are
    // nested and only visible while that quote body runs.
    std::vector<std::size_t> openWordEnds;
    std::vector<int32_t> openWordSites;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        while (!openWordEnds.empty() && i >= openWordEnds.back()) {
            openWordEnds.pop_back();
            openWordSites.pop_back();
        }
        if (tokens[i].type == TokenType::QUOTE) {
            openWordEnds.push_back(matchingEnd(tokens, i));
            openWordSites.push_back(-1); // lexical scope, not a word
            continue;
        }
        if (tokens[i].type != TokenType::WORD || i + 1 >= tokens.size() ||
            tokens[i + 1].type != TokenType::IDENTIFIER) {
            continue;
        }
        const auto& name = std::get<std::string>(tokens[i + 1].value);
        const int depth = static_cast<int>(openWordSites.size());
        const auto site = WordSite{
            .index = static_cast<int32_t>(program.words.size()),
            .module = tokens[i].module,
            .header = i
        };
        wordSites.push_back(site);

        // Every definition gets a slot: two modules can define the same name,
        // and each header has to compile its own body into its own entry.
        program.words.push_back(BytecodeWord{
            .name = name,
            .nestingDepth = depth,
            .module = moduleIndex(program, tokens[i].module)
        });
        const bool nested = depth > 0;
        program.nestedWords.push_back(nested);

        if (nested) {
            // A nested definition is not a module word. Its name still has to
            // be resolved at run time, because the call that can see it is the
            // call that defined it.
            namesWithNested.insert(name);
        } else {
            firstSiteByName.emplace(name, wordSites.size() - 1);

            if (!words.contains(name)) {
                words.emplace(name, site.index);
            }

            if (!program.modules.empty() && tokens[i].module != program.modules.front()) {
                wordsElsewhere.insert(name);
            }
        }

        openWordEnds.push_back(matchingEnd(tokens, i));
        openWordSites.push_back(site.index);
    }

    // A call written in a module that defines the name itself is bound to that
    // module's definition. Every other module has to resolve it by name, which
    // is what the interpreter does too: a body reaches its own module's words,
    // never another module's word of the same name.
    //
    // Only a name two modules both define can tell the two apart, so only those
    // are collected here: leaving every imported word to run time would bind
    // nothing, and the bytecode would stop saying what it means.
    std::unordered_map<std::string, int32_t> ambiguous;
    for (const auto& site : wordSites) {
        if (program.nestedWords[static_cast<std::size_t>(site.index)]) {
            continue;
        }
        const std::string& name = program.words[static_cast<std::size_t>(site.index)].name;
        if (!ambiguous.contains(name) && !firstSiteByName.contains(name)) {
            continue;
        }
        if (ambiguous.contains(name)) {
            words.erase(name);
            continue;
        }
        const WordSite& first = wordSites[firstSiteByName.at(name)];
        if (first.module == site.module) {
            words[name] = site.index;
        } else {
            words.erase(name);
            ambiguous.emplace(name, site.index);
        }
    }

    // A name any module defines more than once has no single definition a call
    // could bind to, so it is resolved by name at run time as well.
    for (const auto& [name, site] : ambiguous) {
        (void) site;
        wordsElsewhere.insert(name);
    }

    // A bare name that is neither a word the program defines nor a native is a
    // local read, which is why the compiler has to be told about the natives.
    std::unordered_set<std::string> natives(nativeNames.begin(), nativeNames.end());

    // Which globals each module declares, from the `var` and `const` forms the
    // tokens spell.
    for (std::size_t i = 0; i + 1 < tokens.size(); ++i) {
        if ((tokens[i].type != TokenType::VAR && tokens[i].type != TokenType::CONST) ||
            tokens[i + 1].type != TokenType::IDENTIFIER) {
            continue;
        }
        // A global is a module's own: the same name in two modules is two
        // globals, so a name only counts as "here" if this program's own module
        // declares it.
        const auto& name = std::get<std::string>(tokens[i + 1].value);
        if (!program.modules.empty() && tokens[i].module == program.modules.front()) {
            globalsHere.insert(name);
        } else {
            globalsElsewhere.insert(name);
        }
    }

    std::vector<LoopPatch> loops;
    compileInto(program, tokens, nameConstants, words, natives, wordsElsewhere, globalsHere,
                globalsElsewhere, loops, 0, 0);

    // A call the compiler left unresolved carries the bare name, so every
    // definition has to be reachable by name at run time. The VM picks the
    // running module's own definition where there is one.
    for (const auto& site : wordSites) {
        if (program.nestedWords[static_cast<std::size_t>(site.index)]) {
            continue;
        }
        const std::string& name = program.words[static_cast<std::size_t>(site.index)].name;
        program.namedWords.emplace(name, site.index);
    }

    // Only a name two modules both define needs the whole list: every other
    // name has one definition, which `namedWords` already holds.
    for (const auto& [name, index] : ambiguous) {
        (void) index;
        for (const auto& site : wordSites) {
            if (program.nestedWords[static_cast<std::size_t>(site.index)]) {
                continue;
            }
            if (program.words[static_cast<std::size_t>(site.index)].name == name) {
                program.wordDefinitions[name].push_back(site.index);
            }
        }
    }

    // The trailing halt belongs to no token.
    program.code.emplace_back(OpCode::HLT);
    program.tokenIndex.push_back(0);
    program.tokens = tokens;
    program.moduleImports = moduleImports;
    program.moduleExports = moduleExports;
    return program;
}

namespace {
    void compileInto(BytecodeProgram& program,
                     const std::vector<Token>& tokens,
                     std::unordered_map<std::string, int32_t>& nameConstants,
                     const std::unordered_map<std::string, int32_t>& words,
                     const std::unordered_set<std::string>& natives,
                     const std::unordered_set<std::string>& wordsElsewhere,
                     const std::unordered_set<std::string>& globalsHere,
                     const std::unordered_set<std::string>& globalsElsewhere,
                     std::vector<LoopPatch>& loops,
                     int wordDepth,
                     int blockDepth,
                     const std::size_t tokenOffset) {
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
                // `true` and `false` are the integers 1 and 0 throughout the
                // language. The tokenizer stores the value as an int, the
                // interpreter pushes it unchanged, and the VM pushes the same
                // int: a real boolean here would print `true`/`false` and would
                // not take part in arithmetic the way the interpreter's does.
                int value = 0;
                if (const auto* flag = std::get_if<bool>(&token.value)) {
                    value = *flag ? 1 : 0;
                } else {
                    value = std::get<int>(token.value) != 0 ? 1 : 0;
                }

                emit(Instruction(OpCode::PUSH_INT, value), tokenIndex);
                break;
            }
            case TokenType::NIL_LITERAL: {
                emit(Instruction(OpCode::PUSH_NIL, 0), tokenIndex);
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
            // `return` leaves the word: the same RET that ends every body, so a
            // return in the middle of one needs nothing extra. At the top level
            // there is no word to return from, which the interpreter refuses
            // too, so the VM refuses it with the same words.
            case TokenType::RETURN: {
                if (wordDepth == 0) {
                    throw EzException(EzError{
                        .phase = EzErrorPhase::Runtime,
                        .message = "[ERROR]: 'return' used outside of a word",
                        .module = token.module, .line = token.line, .column = token.column,
                        .snippet = {}
                    });
                }
                // A return from inside blocks leaves the frames they opened on
                // its way out. The word's own frame is not dropped here: RET
                // takes the whole call with it.
                for (int depth = 0; depth < blockDepth; ++depth) {
                    emit(Instruction(OpCode::BLOCK_LEAVE), tokenIndex);
                }
                emit(Instruction(OpCode::RET), tokenIndex);
                break;
            }
            // `break` leaves the innermost loop; `continue` goes back to its
            // next iteration (a `while`'s condition, a `for`'s counter step).
            // Both are jumps, so the VM needs no loop state at all.
            case TokenType::BREAK: {
                if (loops.empty()) {
                    throw EzException(EzError{
                        .phase = EzErrorPhase::Runtime,
                        .message = "[ERROR]: 'break' used outside of the loop",
                        .module = token.module, .line = token.line, .column = token.column,
                        .snippet = {}
                    });
                }

                // Leave every frame opened since the loop began, then jump past it
                const int leaves = blockDepth - loops.back().entryBlockDepth;
                for (int i = 0; i < leaves; ++i) {
                    emit(Instruction(OpCode::BLOCK_LEAVE), tokenIndex);
                }

                emit(Instruction(OpCode::JUMP, 0), tokenIndex);
                loopBreaks.push_back(program.code.size() - 1);
                break;
            }
            case TokenType::CONTINUE: {
                if (loops.empty()) {
                    throw EzException(EzError{
                        .phase = EzErrorPhase::Runtime,
                        .message = "[ERROR]: 'continue' used outside of the loop",
                        .module = token.module, .line = token.line, .column = token.column,
                        .snippet = {}
                    });
                }

                // Leave the frames inside the body, but keep the loop's own frame (`for`).
                const int leaves = blockDepth - loops.back().continueKeepDepth;
                for (int i = 0; i < leaves; ++i) {
                    emit(Instruction(OpCode::BLOCK_LEAVE), tokenIndex);
                }
                emit(Instruction(OpCode::JUMP, 0), tokenIndex);
                loopContinues.push_back(program.code.size() - 1);
                break;
            }
            // ------------------ Stack shuffling -----------------
            case TokenType::DUP:  emit(Instruction(OpCode::DUP), tokenIndex); break;
            case TokenType::SWAP: emit(Instruction(OpCode::SWAP), tokenIndex); break;
            case TokenType::DROP: emit(Instruction(OpCode::DROP), tokenIndex); break;
            case TokenType::OVER: emit(Instruction(OpCode::OVER), tokenIndex); break;
            case TokenType::TUCK: emit(Instruction(OpCode::TUCK), tokenIndex); break;
            case TokenType::NIP:  emit(Instruction(OpCode::NIP), tokenIndex); break;
            // `?` is the interpreter's zero-check: 1 when the value is
            // zero-like, 0 otherwise.
            case TokenType::ZERO_CHECK: emit(Instruction(OpCode::ZERO_CHECK), tokenIndex); break;
            case TokenType::AND: emit(Instruction(OpCode::AND), tokenIndex); break;
            case TokenType::OR:  emit(Instruction(OpCode::OR), tokenIndex); break;
            case TokenType::NOT: emit(Instruction(OpCode::NOT), tokenIndex); break;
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
            // ------------------ Comparisons ------------------
            //
            // `=` and the orderings push 1 or 0, the same int the interpreter
            // pushes, so a condition reads the same on both engines.
            case TokenType::EQUALS: {
                emit(Instruction(OpCode::EQ), tokenIndex);
                break;
            }
            case TokenType::NOT_EQUALS: {
                emit(Instruction(OpCode::NE), tokenIndex);
                break;
            }
            case TokenType::LESS_THAN: {
                emit(Instruction(OpCode::LT), tokenIndex);
                break;
            }
            case TokenType::LESS_THAN_EQUALS: {
                emit(Instruction(OpCode::LE), tokenIndex);
                break;
            }
            case TokenType::GREATER_THAN: {
                emit(Instruction(OpCode::GT), tokenIndex);
                break;
            }
            case TokenType::GREATER_THAN_EQUALS: {
                emit(Instruction(OpCode::GE), tokenIndex);
                break;
            }
            // ------------------- Control flow ------------------
            //
            // `cond if ... endif`: the condition is already on the stack, so it
            // is tested in place and the false branch is skipped. Both branches
            // are compiled inline, one after the other, and the `if` branch
            // jumps over the `else` branch once it has run.
            case TokenType::IF: {
                // Each branch is a block with a frame of its own, entered where
                // it is written and left at its end. The two openings are emitted
                // first so the branch bodies, which are compiled in place, land
                // after them.
                const std::size_t falseJump = program.code.size();
                emit(Instruction(OpCode::JUMP_IF_FALSE, 0), tokenIndex);

                const auto branches = findIfBranches(tokens, tokenIndex);

                // The `if` branch: everything up to `else` or `endif`.
                const std::vector<Token> ifBranch(
                    tokens.begin() + static_cast<long>(tokenIndex + 1),
                    tokens.begin() + static_cast<long>(branches.ifEnd));
                const std::size_t ifEnter = program.code.size();
                emit(Instruction(OpCode::BLOCK_ENTER, 0), tokenIndex);
                const std::size_t ifBodyStart = program.code.size();
                compileInto(program, ifBranch, nameConstants, words, natives, wordsElsewhere,
                            globalsHere, globalsElsewhere, loops, wordDepth,
                            blockDepth + 1, tokenOffset);
                for (std::size_t i = ifBodyStart; i < program.code.size(); ++i) {
                    program.tokenIndex[i] += tokenIndex + 1;
                }
                const std::size_t ifLeave = program.code.size();
                emit(Instruction(OpCode::BLOCK_LEAVE), branches.endToken);

                std::size_t endJump = 0;
                if (branches.hasElse) {
                    endJump = program.code.size();
                    emit(Instruction(OpCode::JUMP, 0), branches.elseToken);
                }

                // The `else` branch: empty when there is none.
                const std::size_t elseStart = branches.hasElse ? branches.elseToken + 1 : branches.endToken;
                const std::vector<Token> elseBranch(
                    tokens.begin() + static_cast<long>(elseStart),
                    tokens.begin() + static_cast<long>(branches.endToken));
                const std::size_t elseEnter = program.code.size();
                emit(Instruction(OpCode::BLOCK_ENTER, 0), branches.elseToken);
                const std::size_t firstInstruction = program.code.size();
                compileInto(program, elseBranch, nameConstants, words, natives, wordsElsewhere,
                            globalsHere, globalsElsewhere, loops, wordDepth,
                            blockDepth + 1, tokenOffset);
                for (std::size_t i = firstInstruction; i < program.code.size(); ++i) {
                    program.tokenIndex[i] += elseStart;
                }
                const std::size_t elseLeave = program.code.size();
                emit(Instruction(OpCode::BLOCK_LEAVE), branches.endToken);

                // A false condition lands on the else branch, which is the
                // instruction after everything compiled so far when there is
                // no else.
                program.code[falseJump].argInt =
                    static_cast<int32_t>((branches.hasElse ? endJump + 1 : program.code.size()) - falseJump);
                if (branches.hasElse) {
                    // Over the else branch, and over its frame's own leave: a
                    // branch that never ran must not drop a frame it never took.
                    program.code[endJump].argInt =
                        static_cast<int32_t>(elseLeave + 1 - endJump);
                }

                // Both frames are filled in once their leave instructions exist:
                // how far back the owning word's frame is, and where the body
                // ends. A `break` or `return` from inside reads them.
                for (const std::size_t enter : {ifEnter, elseEnter}) {
                    program.code[enter].argInt = static_cast<int32_t>(enter - wordFrameStart(wordDepth));
                    program.code[enter].argIndex = static_cast<int32_t>(enter < elseEnter ? ifLeave : elseLeave);
                }

                tokenIndex = branches.endToken; // the `endif` is not a statement
                break;
            }
            case TokenType::WHILE: {
                const auto loop = findWhileSyntax(tokens, tokenIndex);
                if (loop.doToken == tokens.size() || loop.endToken == tokens.size()) {
                    throw std::runtime_error("compileToBytecode: unterminated while loop");
                }
                const std::size_t conditionTokenStart =
                    loop.conditionFirst ? loop.conditionStart : tokenIndex + 1;
                const std::size_t conditionTokenEnd =
                    loop.conditionFirst ? tokenIndex : loop.doToken;
                const std::size_t bodyTokenStart =
                    loop.conditionFirst ? tokenIndex + 1 : loop.doToken + 1;
                const std::size_t bodyTokenEnd =
                    loop.conditionFirst ? loop.doToken : loop.endToken;

                const std::size_t conditionStart = program.code.size();
                const std::vector<Token> condition(
                    tokens.begin() + static_cast<long>(conditionTokenStart),
                    tokens.begin() + static_cast<long>(conditionTokenEnd));
                compileInto(program, condition, nameConstants, words, natives, wordsElsewhere,
                            globalsHere, globalsElsewhere, loops, wordDepth,
                            blockDepth, tokenOffset);
                for (std::size_t i = conditionStart; i < program.code.size(); ++i) {
                    program.tokenIndex[i] += conditionTokenStart;
                }

                const std::size_t exitJump = program.code.size();
                emit(Instruction(OpCode::JUMP_IF_FALSE_WHILE, 0), loop.doToken);

                // The loop body is one block, so a `let` in it is gone once the
                // loop is: the interpreter gives the body a frame too, and it
                // must not outlive the loop.
                const std::size_t loopEnter = program.code.size();
                emit(Instruction(OpCode::BLOCK_ENTER, 0), loop.doToken);

                // `break` and `continue` leave every frame opened since the loop
                // began, then jump. Their targets are only known once the body is
                // compiled, so both leave placeholders the loop patches. `while`
                // has no persistent loop frame to keep, so a `continue` drops the
                // body frame and nothing else.
                const std::size_t breaksBefore = loopBreaks.size();
                const std::size_t continuesBefore = loopContinues.size();
                loops.push_back(LoopPatch{.entryBlockDepth = blockDepth,
                                          .continueKeepDepth = blockDepth});

                const std::size_t bodyStart = program.code.size();
                const std::vector<Token> body(
                    tokens.begin() + static_cast<long>(bodyTokenStart),
                    tokens.begin() + static_cast<long>(bodyTokenEnd));
                compileInto(program, body, nameConstants, words, natives, wordsElsewhere,
                            globalsHere, globalsElsewhere, loops, wordDepth,
                            blockDepth + 1, tokenOffset + bodyTokenStart);
                for (std::size_t i = bodyStart; i < program.code.size(); ++i) {
                    program.tokenIndex[i] += bodyTokenStart;
                }
                loops.pop_back();

                // Leave the body's frame before the loop goes round again.
                emit(Instruction(OpCode::BLOCK_LEAVE), loop.endToken);

                // Back to the condition, then past the loop when it is false.
                emit(Instruction(OpCode::JUMP, static_cast<int32_t>(conditionStart) -
                                                           static_cast<int32_t>(program.code.size())),
                     loop.endToken);
                const std::size_t loopEnd = program.code.size();
                program.code[exitJump].argInt = static_cast<int32_t>(loopEnd - exitJump);

                // Every break/continue compiled since this loop opened belongs
                // to it. The frames were already left where the statement was,
                // so the jump itself must not drop any more.
                for (std::size_t i = breaksBefore; i < loopBreaks.size(); ++i) {
                    const std::size_t at = loopBreaks[i];
                    program.code[at].argInt = static_cast<int32_t>(loopEnd - at);
                    program.code[at].argIndex = 0; // frames were already left explicitly
                }
                loopBreaks.resize(breaksBefore);

                for (std::size_t i = continuesBefore; i < loopContinues.size(); ++i) {
                    const std::size_t at = loopContinues[i];
                    program.code[at].argInt = static_cast<int32_t>(conditionStart - at);
                    program.code[at].argIndex = 0;
                }
                loopContinues.resize(continuesBefore);

                program.code[loopEnter].argInt =
                    static_cast<int32_t>(loopEnter - wordFrameStart(wordDepth));
                program.code[loopEnter].argIndex = static_cast<int32_t>(loopEnd);

                tokenIndex = loop.endToken;
                break;
            }
            // `start limit for name <body> end`: a counted loop that leaves the
            // body's frame fresh each time round. The counter and limit live in
            // a frame of the loop's own, so `continue` can keep it while still
            // dropping the body's frame.
            case TokenType::FOR: {
                const ForParts parts = findForParts(tokens, tokenIndex);
                const std::string& loopName = std::get<std::string>(tokens[parts.nameToken].value);

                // Names a program cannot spell, unique per loop site.
                const std::string serial = std::to_string(program.code.size());
                const std::string hiddenPrefix(1, '\x01');
                const std::string counterName = hiddenPrefix + "for.counter." + serial;
                const std::string limitName   = hiddenPrefix + "for.limit." + serial;

                const int entryDepth = blockDepth;
                const std::size_t breaksBefore = loopBreaks.size();
                const std::size_t continuesBefore = loopContinues.size();

                // Validate start/limit while they are still on the value stack,
                // then drop them into the loop's own frame.
                emit(Instruction(OpCode::FOR_SETUP), tokenIndex);
                const std::size_t loopEnter = program.code.size();
                emit(Instruction(OpCode::BLOCK_ENTER, 0), tokenIndex);
                emit(Instruction(OpCode::LOCAL_LET, 0, nameConstant(limitName)), tokenIndex);
                emit(Instruction(OpCode::LOCAL_LET, 0, nameConstant(counterName)), tokenIndex);

                // The condition, then a jump out when the counter reaches the
                // limit. A false condition still has to leave the loop's frame.
                const std::size_t conditionStart = program.code.size();
                emit(Instruction(OpCode::LOCAL_GET, 0, nameConstant(counterName)), tokenIndex);
                emit(Instruction(OpCode::LOCAL_GET, 0, nameConstant(limitName)), tokenIndex);
                emit(Instruction(OpCode::LT), tokenIndex);

                const std::size_t exitJump = program.code.size();
                emit(Instruction(OpCode::JUMP_IF_FALSE_WHILE, 0), tokenIndex);

                // The body's frame, fresh each iteration, holding a copy of the
                // counter under the name the program wrote.
                const std::size_t bodyEnter = program.code.size();
                emit(Instruction(OpCode::BLOCK_ENTER, 0), parts.endToken);
                emit(Instruction(OpCode::LOCAL_GET, 0, nameConstant(counterName)), parts.endToken);
                emit(Instruction(OpCode::LOCAL_LET, 0, nameConstant(loopName)), parts.endToken);

                loops.push_back(LoopPatch{
                    .entryBlockDepth = entryDepth,
                    .continueKeepDepth = entryDepth + 1, // keep the counter frame
                });

                const std::size_t bodyCodeStart = program.code.size();
                const std::vector<Token> body(
                    tokens.begin() + static_cast<long>(parts.bodyStart),
                    tokens.begin() + static_cast<long>(parts.endToken));
                compileInto(program, body, nameConstants, words, natives, wordsElsewhere,
                            globalsHere, globalsElsewhere, loops, wordDepth,
                            blockDepth + 2, tokenOffset + parts.bodyStart);
                for (std::size_t i = bodyCodeStart; i < program.code.size(); ++i) {
                    program.tokenIndex[i] += parts.bodyStart;
                }
                loops.pop_back();

                // Leave the body's frame, advance the counter, go round again.
                emit(Instruction(OpCode::BLOCK_LEAVE), parts.endToken);
                const std::size_t incrementStart = program.code.size();
                emit(Instruction(OpCode::LOCAL_GET, 0, nameConstant(counterName)), parts.endToken);
                emit(Instruction(OpCode::PUSH_INT, 1), parts.endToken);
                emit(Instruction(OpCode::ADD), parts.endToken);
                emit(Instruction(OpCode::LOCAL_SET, 0, nameConstant(counterName)), parts.endToken);
                emit(Instruction(OpCode::JUMP,
                                 static_cast<int32_t>(conditionStart) -
                                 static_cast<int32_t>(program.code.size())),
                     parts.endToken);

                // A false condition lands here and leaves the counter frame; a
                // break has already left the frames it needed to.
                const std::size_t exitLeave = program.code.size();
                emit(Instruction(OpCode::BLOCK_LEAVE), parts.endToken);
                const std::size_t loopEnd = program.code.size();

                program.code[exitJump].argInt = static_cast<int32_t>(exitLeave - exitJump);

                for (std::size_t i = breaksBefore; i < loopBreaks.size(); ++i) {
                    const std::size_t at = loopBreaks[i];
                    program.code[at].argInt = static_cast<int32_t>(loopEnd - at);
                    program.code[at].argIndex = 0;
                }
                loopBreaks.resize(breaksBefore);

                for (std::size_t i = continuesBefore; i < loopContinues.size(); ++i) {
                    const std::size_t at = loopContinues[i];
                    program.code[at].argInt = static_cast<int32_t>(incrementStart - at);
                    program.code[at].argIndex = 0;
                }
                loopContinues.resize(continuesBefore);

                program.code[loopEnter].argInt =
                    static_cast<int32_t>(loopEnter - wordFrameStart(wordDepth));
                program.code[loopEnter].argIndex = static_cast<int32_t>(loopEnd);
                program.code[bodyEnter].argInt =
                    static_cast<int32_t>(bodyEnter - wordFrameStart(wordDepth));
                program.code[bodyEnter].argIndex = static_cast<int32_t>(loopEnd);

                tokenIndex = parts.endToken;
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
            // The debug dump: the VM renders it with the same helper as the
            // interpreter, so both write identical text to the host sink.
            case TokenType::TRACE: {
                emit(Instruction(OpCode::TRACE), tokenIndex);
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
                // call compiled earlier points at the right entry. `words` holds
                // only names that are unambiguous, so find this definition among
                // the sites the pass recorded.
                //
                // Bodies are compiled depth-first, so a module's second
                // definition of a name is compiled while its first is still
                // open. Matching on the name alone would land on the first
                // every time; the header's own token position is what tells
                // them apart.
                int32_t wordIndex = -1;
                for (const auto& site : wordSites) {
                    if (site.module != token.module || site.header != tokenOffset + tokenIndex) {
                        continue;
                    }
                    wordIndex = site.index;
                    break;
                }
                if (wordIndex < 0) {
                    throw EzException(EzError{
                        .phase = EzErrorPhase::Runtime,
                        .message = "compileToBytecode: no declaration for word '" + name + "'",
                        .module = token.module, .line = token.line, .column = token.column,
                        .snippet = {}
                    });
                }
                program.words[static_cast<std::size_t>(wordIndex)].arity = arity;
                program.words[static_cast<std::size_t>(wordIndex)].nestingDepth = wordDepth;
                program.nestedWords[static_cast<std::size_t>(wordIndex)] = wordDepth > 0;

                // A nested definition is bound when the call reaches it, in
                // that call's own word table. The interpreter does the same, so
                // the word is visible to the call and gone when it returns.
                if (wordDepth > 0) {
                    emit(Instruction(OpCode::WORD_DEF, wordIndex, nameConstant(name)), tokenIndex);
                }

                // Skip the body while walking the program: a definition is not
                // a statement. Patched once the body's length is known.
                const std::size_t skipAt = program.code.size();
                emit(Instruction(OpCode::JUMP_FORWARD), tokenIndex);

                // The body starts at the first instruction after the jump: the
                // frame its locals live in. A block inside it needs to know
                // which frame belongs to the word, which is this one.
                const std::size_t bodyStart = program.code.size();
                program.words[static_cast<std::size_t>(wordIndex)].entry = bodyStart;
                wordFrames.push_back(bodyStart);
                emit(Instruction(OpCode::BLOCK_ENTER, 0), tokenIndex);

                // A body is ordinary code, so it goes through the same routine.
                // It is compiled from the tokens after the header, and its
                // token positions are rebased so they still index the program's
                // own token list: the VM reports failures with them.
                const std::vector<Token> bodyTokens(tokens.begin() + static_cast<long>(tokenIndex + 3),
                                                    tokens.begin() + static_cast<long>(end));
                const std::size_t firstInstruction = program.code.size();
                std::vector<LoopPatch> wordLoops; // a body starts outside any loop
                compileInto(program, bodyTokens, nameConstants, words, natives, wordsElsewhere,
                            globalsHere, globalsElsewhere, wordLoops, wordDepth + 1, 0,
                            tokenOffset + tokenIndex + 3);

                // Every body ends with a return, so a call can never fall out of
                // the end of its own body into the code that follows.
                emit(Instruction(OpCode::RET), end);
                for (std::size_t i = firstInstruction; i < program.code.size(); ++i) {
                    program.tokenIndex[i] += tokenIndex + 3;
                }

                program.words[static_cast<std::size_t>(wordIndex)].length = program.code.size() - bodyStart;
                wordFrames.pop_back();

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
                // A global this module does not declare: leave the module open
                // and let the VM find the module that has it.
                const bool elsewhere = !globalsHere.contains(name) && globalsElsewhere.contains(name);
                Instruction read(OpCode::GLOBAL_GET, 0, nameConstant(name));
                read.argModule = elsewhere ? -1 : moduleIndex(program, token.module);
                read.resolvedAtRun = elsewhere;

                // A name only some other module declares is not necessarily the
                // running module's own global: the word holding this instruction
                // can be called from a module that has its own `score`. Whether
                // that is so is known at run time, from the frame's module, so a
                // name declared anywhere but here is always resolved then.
                if (globalsElsewhere.contains(name) && !globalsHere.contains(name)) {
                    read.argModule = -1;
                    read.resolvedAtRun = true;
                }
                emit(read, tokenIndex);
                break;
            }
            case TokenType::STORE_VARIABLE: {
                const auto& name = std::get<std::string>(token.value);
                emit(Instruction::inModule(Instruction(OpCode::GLOBAL_SET, 0, nameConstant(name)),
                                           moduleIndex(program, token.module)),
                     tokenIndex);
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
                emit(Instruction::inModule(Instruction(OpCode::GLOBAL_DEFINE, 0, nameConstant(name)),
                                           moduleIndex(program, token.module)),
                     tokenIndex);
                ++tokenIndex; // the name is part of this instruction
                break;
            }
            case TokenType::CONST: {
                // `N const x` takes the name from the token that follows, the
                // same way the interpreter consumes it.
                if (tokenIndex + 1 >= tokens.size() ||
                    tokens[tokenIndex + 1].type != TokenType::IDENTIFIER) {
                    throw EzException(EzError{
                        .phase = EzErrorPhase::Runtime,
                        .message = "compileToBytecode: expected an identifier after 'const'",
                        .module = token.module, .line = token.line, .column = token.column,
                        .snippet = {}
                    });
                }
                const auto& name = std::get<std::string>(tokens[tokenIndex + 1].value);
                emit(Instruction::inModule(Instruction(OpCode::GLOBAL_DEFINE_CONST, 0, nameConstant(name)),
                                           moduleIndex(program, token.module)),
                     tokenIndex);
                ++tokenIndex; // the name is part of this instruction
                break;
            }
            // A bare name: a word call, or a local read.
            //
            // The interpreter tries the call's locals first and falls back to a
            // word. The VM decides at compile time instead - a name the program
            // defines as a word is a call, anything else is a local read - which
            // is why a local and a word cannot share a name on this backend.
            // A literal is a mark and a collection, exactly as the interpreter
            // runs it, so the items in between compile like any other code.
            case TokenType::ARRAY_START:
                emit(Instruction(OpCode::ARRAY_START), tokenIndex);
                break;

            case TokenType::ARRAY_END:
                emit(Instruction(OpCode::ARRAY_END), tokenIndex);
                break;

            case TokenType::STRUCT_START:
                emit(Instruction(OpCode::STRUCT_START), tokenIndex);
                break;

            case TokenType::STRUCT_END:
                emit(Instruction(OpCode::STRUCT_END), tokenIndex);
                break;

            case TokenType::ARRAY_LEN:
                emit(Instruction(OpCode::ARRAY_LEN), tokenIndex);
                break;

            case TokenType::ARRAY_GET:
                emit(Instruction(OpCode::ARRAY_GET), tokenIndex);
                break;

            case TokenType::ARRAY_SET:
                emit(Instruction(OpCode::ARRAY_SET), tokenIndex);
                break;

            case TokenType::STRUCT_GET:
                emit(Instruction(OpCode::STRUCT_GET), tokenIndex);
                break;

            case TokenType::STRUCT_SET:
                emit(Instruction(OpCode::STRUCT_SET), tokenIndex);
                break;

            case TokenType::STRUCT_ACCESS:
                emit(Instruction(OpCode::STRUCT_ACCESS), tokenIndex);
                break;

            // `try ... catch name ... end` installs a handler around a lexical
            // body frame. An explicit THROW_VALUE jumps to the catch entry with
            // its payload on the stack; runtime and resource failures remain
            // ordinary uncatchable VM failures.
            case TokenType::TRY: {
                const TryParts parts = findTryParts(tokens, tokenIndex);
                const std::string catchName =
                    std::get<std::string>(tokens[parts.nameToken].value);

                const std::size_t handlerAt = program.code.size();
                emit(Instruction(OpCode::TRY_PUSH, 0, nameConstant(catchName)), tokenIndex);

                const std::size_t tryEnter = program.code.size();
                emit(Instruction(OpCode::BLOCK_ENTER, 0), tokenIndex);
                const std::vector<Token> tryBody(
                    tokens.begin() + static_cast<long>(tokenIndex + 1),
                    tokens.begin() + static_cast<long>(parts.catchToken));
                const std::size_t tryBodyStart = program.code.size();
                compileInto(program, tryBody, nameConstants, words, natives, wordsElsewhere,
                            globalsHere, globalsElsewhere, loops, wordDepth,
                            blockDepth + 1, tokenOffset + tokenIndex + 1);
                for (std::size_t i = tryBodyStart; i < program.code.size(); ++i) {
                    program.tokenIndex[i] += tokenIndex + 1;
                }
                emit(Instruction(OpCode::TRY_POP), parts.endToken);
                emit(Instruction(OpCode::BLOCK_LEAVE), parts.endToken);

                const std::size_t skipCatch = program.code.size();
                emit(Instruction(OpCode::JUMP), parts.endToken);

                const std::size_t catchEntry = program.code.size();
                program.code[handlerAt].argInt =
                    static_cast<int32_t>(catchEntry - handlerAt);
                const std::size_t catchEnter = program.code.size();
                emit(Instruction(OpCode::BLOCK_ENTER, 0), parts.catchToken);
                emit(Instruction(OpCode::LOCAL_LET, 0, nameConstant(catchName)), parts.catchToken);

                const std::vector<Token> catchBody(
                    tokens.begin() + static_cast<long>(parts.nameToken + 1),
                    tokens.begin() + static_cast<long>(parts.endToken));
                const std::size_t catchBodyStart = program.code.size();
                compileInto(program, catchBody, nameConstants, words, natives, wordsElsewhere,
                            globalsHere, globalsElsewhere, loops, wordDepth,
                            blockDepth + 1, tokenOffset + parts.nameToken + 1);
                for (std::size_t i = catchBodyStart; i < program.code.size(); ++i) {
                    program.tokenIndex[i] += parts.nameToken + 1;
                }
                emit(Instruction(OpCode::BLOCK_LEAVE), parts.endToken);

                program.code[skipCatch].argInt =
                    static_cast<int32_t>(program.code.size() - skipCatch);
                for (const std::size_t enter : {tryEnter, catchEnter}) {
                    program.code[enter].argInt =
                        static_cast<int32_t>(enter - wordFrameStart(wordDepth));
                }
                tokenIndex = parts.endToken;
                break;
            }
            case TokenType::THROW:
                emit(Instruction(OpCode::THROW_VALUE), tokenIndex);
                break;

            // `quote ... end` is a first-class block value. Compile the body as an
            // anonymous word body, then emit PUSH_BLOCK so executing the quote
            // literal pushes the block rather than running the body.
            case TokenType::QUOTE: {
                const std::size_t end = matchingEnd(tokens, tokenIndex);
                if (end >= tokens.size()) {
                    throw EzException(EzError{
                        .phase = EzErrorPhase::Parse,
                        .message = "[ERROR]: Unclosed quote block",
                        .module = token.module, .line = token.line, .column = token.column,
                        .snippet = {}
                    });
                }

                // Jump over the body at run time: the body executes only when called.
                const std::size_t skipAt = program.code.size();
                emit(Instruction(OpCode::JUMP_FORWARD), tokenIndex);

                const std::size_t bodyStart = program.code.size();
                wordFrames.push_back(bodyStart);
                emit(Instruction(OpCode::BLOCK_ENTER, 0), tokenIndex);

                const std::vector<Token> bodyTokens(tokens.begin() + static_cast<long>(tokenIndex + 1),
                                                    tokens.begin() + static_cast<long>(end));
                const std::size_t firstInstruction = program.code.size();
                std::vector<LoopPatch> quoteLoops;
                compileInto(program, bodyTokens, nameConstants, words, natives, wordsElsewhere,
                            globalsHere, globalsElsewhere, quoteLoops, wordDepth + 1, 0,
                            tokenOffset + tokenIndex + 1);
                for (std::size_t i = firstInstruction; i < program.code.size(); ++i) {
                    program.tokenIndex[i] += tokenIndex + 1;
                }

                emit(Instruction(OpCode::RET), end);
                const std::size_t bodyLength = program.code.size() - bodyStart;
                wordFrames.pop_back();
                program.code[skipAt].argInt = static_cast<int32_t>(program.code.size() - skipAt);

                // Register the compiled block and push it when the quote is reached.
                auto blockValue = std::make_shared<EzBlock>();
                blockValue->body = bodyTokens;
                blockValue->moduleName = token.module;
                blockValue->line = token.line;
                blockValue->column = token.column;
                blockValue->codeIndex = static_cast<int32_t>(program.blocks.size());
                program.blocks.push_back(BytecodeBlock{
                    .value = blockValue,
                    .entry = bodyStart,
                    .length = bodyLength,
                });
                emit(Instruction(OpCode::PUSH_BLOCK, static_cast<int32_t>(program.blocks.size() - 1)), tokenIndex);

                tokenIndex = end;
                break;
            }
            case TokenType::CALL: {
                emit(Instruction(OpCode::CALL_BLOCK), tokenIndex);
                break;
            }
            case TokenType::IDENTIFIER: {
                const auto& name = std::get<std::string>(token.value);
                // A name some call defines lexically can shadow a module word
                // while that call runs, so the bytecode cannot bind it where it
                // is written. It keeps the name and the VM looks in the open
                // calls first, as the interpreter does.
                if (namesWithNested.contains(name)) {
                    emit(Instruction(OpCode::CALL, 0, nameConstant(name)), tokenIndex);
                    break;
                }
                if (const auto word = words.find(name); word != words.end()) {
                    emit(Instruction(OpCode::CALL, word->second), tokenIndex);
                    break;
                }
                // A native is a call too: the VM resolves the name against the
                // host's registry when it runs, so it can report a missing one
                // where it is called rather than where it was compiled.
                if (natives.contains(name)) {
                    emit(Instruction(OpCode::NATIVE_CALL, 0, nameConstant(name)), tokenIndex);
                    break;
                }
                // Not a word this module can see. The interpreter falls back to
                // a word from another module at run time - a module's own word
                // called from another module's body - so the VM keeps the name
                // and looks it up when the call is made. argIndex carries it.
                if (!name.empty() && wordsElsewhere.contains(name)) {
                    emit(Instruction(OpCode::CALL, 0, nameConstant(name)), tokenIndex);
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
