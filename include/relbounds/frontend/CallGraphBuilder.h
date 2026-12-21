#pragma once

#include "relbounds/ir/RelIR.h"

#include <string>
#include <unordered_map>
#include <vector>

namespace relbounds {

struct CallGraph {
    // Function indices into IRProgram::functions
    size_t numFunctions = 0;
    std::vector<std::vector<size_t>> callees;
    std::vector<std::vector<size_t>> callers;
    // Strongly Connected Components in bottom-up topological order
    // (callees appear BEFORE callers so bottom-up summarization runs in order!)
    std::vector<std::vector<size_t>> sccsBottomUp;
    std::vector<bool> isRecursiveSCC;

    static CallGraph build(const IRProgram& prog);
    std::string dumpDot(const IRProgram& prog) const;
};

} // namespace relbounds
