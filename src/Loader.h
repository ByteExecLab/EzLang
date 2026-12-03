//
// Created by marek on 11/23/2025.
//

#ifndef EZLANG_LOADER_H
#define EZLANG_LOADER_H
#include <cstddef>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

struct EzLoadedModule {
    std::string moduleName;
    std::string source;
};

using EzImportResolver = std::function<EzLoadedModule(const std::string& fromModule, const std::string& importPath)>;

struct EzModuleImport {
    size_t line = 0;
    size_t moduleIndex = 0;
    std::string importPath;
    bool importAll = false;
    std::vector<std::string> importedNames;
};

struct EzModuleLink {
    std::string fromModule;
    std::string importPath;
    std::string toModule;
    bool importAll = false;
    std::vector<std::string> importedNames;
};

struct EzModuleNode {
    std::string moduleName;
    std::string source;
    std::vector<EzModuleImport> imports;
    size_t exportLine = 0;
    std::vector<std::string> exports;
};

struct EzModuleExport {
    std::string moduleName;
    std::vector<std::string> names;
};

struct EzModuleGraph {
    std::vector<EzModuleNode> modules;
    size_t rootIndex = 0;
};

/**
 * Resolves the full import graph for a root module.
 *
 * Each resolved module name is visited once, so diamond includes do not run a
 * module body twice. Recursive include chains still produce a load error.
 */
EzModuleGraph resolveModuleGraph(const EzLoadedModule& root, const EzImportResolver& resolver);

/**
 * Flattens a module graph into one source string, preserving textual include
 * order while emitting each module body at most once.
 */
std::string expandIncludes(const EzLoadedModule& root, const EzImportResolver& resolver);

/**
 * The absolute path an import path names, resolved against the importing
 * module's directory.
 *
 * A convenience for a host whose modules are files: it still has to read the
 * file itself. The engine never opens anything, so a host can serve imports
 * from memory, a bundle, a sandbox or the network instead.
 */
std::string resolveImportPath(const std::string& fromModule, const std::string& importPath);

#endif //EZLANG_LOADER_H
