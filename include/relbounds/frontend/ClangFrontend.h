#pragma once

#include "relbounds/ir/RelIR.h"

#include <clang/Tooling/CompilationDatabase.h>
#include <string>
#include <vector>

namespace relbounds {

struct FrontendOptions {
    bool auditExplicitGuards = true;
    bool skipSystemHeaders = true;
};

// Runs Clang LibTooling on the given source files and translates all user-defined
// C++ functions into RelIR (preserving container ghost semantics and source locations).
bool runClangFrontend(clang::tooling::CompilationDatabase& compDb,
                      const std::vector<std::string>& sourcePaths,
                      IRProgram& outProgram,
                      const FrontendOptions& opts = {});

} // namespace relbounds
