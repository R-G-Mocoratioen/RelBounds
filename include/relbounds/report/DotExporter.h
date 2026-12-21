#pragma once

#include "relbounds/analysis/TopDownRefiner.h"
#include "relbounds/ir/RelIR.h"

#include <string>

namespace relbounds {

class DotExporter {
public:
    static std::string exportProgramCfg(const IRProgram& prog,
                                        const ProgramAnalysisResult& analysis);
};

} // namespace relbounds
