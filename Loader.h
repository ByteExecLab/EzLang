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
};

struct EzModuleNode {
    std::string moduleName;
    std::string source;
    std::vector<EzModuleImport> imports;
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

EzLoadedModule loadModuleFromFilesystem(const std::filesystem::path& path);

EzLoadedModule resolveModuleFromFilesystem(const std::string& fromModule, const std::string& importPath);

#endif //EZLANG_LOADER_H
