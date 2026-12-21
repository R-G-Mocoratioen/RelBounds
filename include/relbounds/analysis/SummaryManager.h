#pragma once

#include "relbounds/analysis/FixpointEngine.h"
#include "relbounds/domain/AbstractDomain.h"
#include "relbounds/frontend/CallGraphBuilder.h"
#include "relbounds/ir/RelIR.h"

#include <string>
#include <unordered_map>
#include <vector>

namespace relbounds {

// Precondition derived from a bounds check inside a callee (expressed in callee's ParamIn variables)
struct CalleePrecondition {
    SourceLoc calleeCheckLoc;
    std::string containerName;
    std::string exprText;
    // Required: 0 <= idxExpr < lenExpr where vars are callee VarIds (mapped to param indices)
    int idxParamIndex = -1;       // parameter index for scalar index (e.g. tot or u)
    int64_t idxOffset = 0;
    int lenContainerParamIndex = -1; // parameter index for container (e.g. to or head)
};

// Pure-relational interprocedural function summary (ZERO external SAT/SMT solvers!)
// Interface variable indexing inside a summary:
//   [0 .. N-1]       : ParamIn (scalar params + container ghost sizes/caps/lens/allocs/offsets)
//   [N .. 2N-1]      : ParamOut (post-call values for ref params and mutable container ghosts)
//   [2N]             : Return value (if function returns integer)
struct FunctionSummary {
    std::string funcName;
    size_t numInterfaceSlots = 0;
    // Map callee VarId -> slot index (entry slot in [0..N-1], exit slot in [N..2N-1], ret = 2N)
    std::unordered_map<VarId, int> paramInSlot;
    std::unordered_map<VarId, int> paramOutSlot;
    int retSlot = -1;
    // Map param index -> slot indices for fast caller instantiation
    struct ParamSlotInfo {
        int scalarIn = -1;
        int scalarOut = -1;
        int sizeIn = -1;
        int sizeOut = -1;
        int capIn = -1;
        int capOut = -1;
        int lenIn = -1;
        int lenOut = -1;
        int allocIn = -1;
        int allocOut = -1;
        bool isRef = false;
    };
    std::vector<ParamSlotInfo> paramSlots;
    std::vector<std::string> slotNames;

    // Projected relational constraints over slot VarIds
    std::vector<LinearConstraint> linearConstraints;
    std::vector<CongruenceConstraint> congruenceConstraints;
    std::vector<CalleePrecondition> preconditions;
    bool reachableExit = false;

    std::string format() const;
};

struct CallPrecondWarning {
    SourceLoc callLoc;
    std::string callerName;
    std::string calleeName;
    std::string containerName;
    std::string message;
    std::string invariantsStr;
};

class SummaryManager {
public:
    explicit SummaryManager(FixpointConfig cfg = {}) : cfg_(cfg) {}

    // Bottom-up SCC summarization over the entire program
    void computeSummaries(const IRProgram& prog, const CallGraph& cg);

    const FunctionSummary* getSummary(const std::string& calleeName) const;
    const std::unordered_map<std::string, FunctionSummary>& allSummaries() const { return summaries_; }

    // Instantiate callee summary at a call site inside caller's abstract state
    void applySummary(AbstractDomain& callerState, const CallStmt& call,
                      const IRFunction& caller,
                      std::vector<CallPrecondWarning>* outWarnings = nullptr) const;

    // Create a CallTransferFn bound to this SummaryManager
    CallTransferFn makeCallTransfer(std::vector<CallPrecondWarning>* outWarnings = nullptr) const;

private:
    FixpointConfig cfg_;
    std::unordered_map<std::string, FunctionSummary> summaries_;

    FunctionSummary summarizeFunction(const IRFunction& fn) const;
};

} // namespace relbounds
