//
// Command-line entry point.
//
// This file is deliberately tiny: it only forwards to ezcli::runMain. The
// reusable engine lives in ezlang_core and never includes this file, and the
// CLI's own policy (arguments, filesystem imports, stdio, error rendering)
// lives in EzCli.cpp so it can be tested without spawning a process.
//

#include "EzCli.h"

int main(const int argc, char** argv) {
    return ezcli::runMain(argc, argv);
}
