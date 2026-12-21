#pragma once

#include "relbounds/domain/AbstractDomain.h"
#include "relbounds/ir/RelIR.h"

#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

namespace relbounds {

struct FixpointConfig {
    DomainKind domainKind = DomainKind::Product;
    int widenDelay = 2;
    int narrowRounds = 2;
    int maxIterations = 64;
    int traceDepth = 2; // max boolean flags tracked for trace partitioning
};

// Callback invoked when FixpointEngine encounters a user function call
using CallTransferFn = std::function<void(AbstractDomain& state, const CallStmt& call,
                                          const IRFunction& caller)>;

struct FunctionAnalysisResult {
    // Converged joined state at entry of each BasicBlock
    std::vector<std::unique_ptr<AbstractDomain>> blockEntryStates;
    // Converged state at function exit
    std::unique_ptr<AbstractDomain> exitState;
    // Converged abstract states (one per active trace partition) right before each CheckBoundsStmt
    std::unordered_map<uint32_t, std::vector<std::unique_ptr<AbstractDomain>>> checkStates;
    // State on the first un-widened reach of each CheckBoundsStmt (catches definite iter-0 OOB)
    std::unordered_map<uint32_t, std::unique_ptr<AbstractDomain>> firstReachCheckStates;
    // Abstract state right before each CallStmt (for top-down context propagation & precondition checks)
    std::vector<std::pair<CallStmt, std::unique_ptr<AbstractDomain>>> callSiteStates;
};

class FixpointEngine {
public:
    explicit FixpointEngine(FixpointConfig cfg = {}) : cfg_(cfg) {}

    FunctionAnalysisResult analyze(const IRFunction& fn,
                                   const AbstractDomain* entryContext = nullptr,
                                   const CallTransferFn& callTransfer = nullptr) const;

private:
    FixpointConfig cfg_;

    using TraceKey = uint64_t;
    using PartitionMap = std::unordered_map<TraceKey, std::unique_ptr<AbstractDomain>>;

    static TraceKey computeTraceKey(const AbstractDomain& st,
                                    const std::vector<VarId>& boolVars);
    static void insertOrJoin(PartitionMap& map, TraceKey key,
                             std::unique_ptr<AbstractDomain> st);
    static std::unique_ptr<AbstractDomain> collapsePartitions(const PartitionMap& map,
                                                              DomainKind kind);
    void applyStmt(AbstractDomain& st, const Stmt& stmt, const IRFunction& fn,
                   const CallTransferFn& callTransfer) const;
};

} // namespace relbounds
