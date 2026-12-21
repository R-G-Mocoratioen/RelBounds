#pragma once

#include "relbounds/analysis/FixpointEngine.h"
#include "relbounds/analysis/SummaryManager.h"
#include "relbounds/frontend/CallGraphBuilder.h"
#include "relbounds/ir/RelIR.h"

#include <memory>
#include <vector>

namespace relbounds {

struct ProgramAnalysisResult {
    std::vector<FunctionAnalysisResult> funcResults;
    std::vector<CallPrecondWarning> callPrecondWarnings;
};

// Top-down context propagation pass:
// Propagates calling contexts from callers down to callees (joining across all call sites,
// including recursive self-calls) so helper functions are verified under actual caller invariants.
class TopDownRefiner {
public:
    explicit TopDownRefiner(FixpointConfig cfg = {}) : cfg_(cfg) {}

    ProgramAnalysisResult analyzeProgram(const IRProgram& prog, const CallGraph& cg,
                                         const SummaryManager* summaries) const;

private:
    FixpointConfig cfg_;

    std::unique_ptr<AbstractDomain> projectCallSiteToCallee(
        const AbstractDomain& callerState, const CallStmt& call,
        const IRFunction& callee) const;
};

} // namespace relbounds
