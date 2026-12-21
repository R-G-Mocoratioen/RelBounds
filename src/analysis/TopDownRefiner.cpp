#include "relbounds/analysis/TopDownRefiner.h"
#include "relbounds/domain/ReducedProduct.h"

#include <algorithm>
#include <unordered_map>

namespace relbounds {

std::unique_ptr<AbstractDomain> TopDownRefiner::projectCallSiteToCallee(
    const AbstractDomain& callerState, const CallStmt& call,
    const IRFunction& callee) const {
    if (callerState.isBottom()) {
        auto bot = makeDomain(cfg_.domainKind);
        bot->setBottom();
        return bot;
    }

    // Bind caller actual expressions to temporary slots, then rename to callee param VarIds
    constexpr VarId kMapBase = 700000;
    auto st = callerState.clone();
    std::unordered_map<VarId, VarId> renameMap;

    const size_t nArgs = std::min(call.args.size(), callee.params.size());
    int slot = 0;
    for (size_t i = 0; i < nArgs; ++i) {
        const auto& arg = call.args[i];
        const auto& pd = callee.params[i];
        if (pd.containerKind == ContainerKind::None) {
            VarId tmp = kMapBase + slot++;
            st->assignLinear(tmp, arg.callerExpr);
            renameMap[tmp] = pd.var;
        } else {
            auto mapGhost = [&](VarId callerG, VarId calleeG) {
                if (callerG != kInvalidVar && calleeG != kInvalidVar) {
                    VarId tmp = kMapBase + slot++;
                    st->assignLinear(tmp, LinExpr::var(callerG));
                    renameMap[tmp] = calleeG;
                }
            };
            mapGhost(arg.callerGhostSize, pd.ghostSize);
            mapGhost(arg.callerGhostCap, pd.ghostCap);
            mapGhost(arg.callerGhostLen, pd.ghostLen);
            mapGhost(arg.callerGhostAlloc, pd.ghostAlloc);
            mapGhost(arg.callerGhostOffset, pd.ghostOffset);
        }
    }

    st->renameAndProject(renameMap);
    return st;
}

ProgramAnalysisResult TopDownRefiner::analyzeProgram(const IRProgram& prog, const CallGraph& cg,
                                                     const SummaryManager* summaries) const {
    ProgramAnalysisResult out;
    const size_t n = prog.functions.size();
    out.funcResults.resize(n);
    if (n == 0) return out;

    FixpointEngine engine(cfg_);
    CallTransferFn callTransfer = summaries ? summaries->makeCallTransfer(&out.callPrecondWarnings)
                                            : nullptr;

    // Entry contexts accumulated for each callee (nullptr means unconstrained entry = TOP)
    std::vector<std::unique_ptr<AbstractDomain>> entryCtx(n);

    // Traverse SCCs in TOP-DOWN order (reverse of sccsBottomUp: callers first, callees after!)
    for (auto rit = cg.sccsBottomUp.rbegin(); rit != cg.sccsBottomUp.rend(); ++rit) {
        const auto& comp = *rit;
        size_t sccIdx = static_cast<size_t>(std::distance(rit, cg.sccsBottomUp.rend()) - 1);
        bool isRec = cg.isRecursiveSCC[sccIdx];

        // For recursive SCCs (e.g., merge_sort calling itself), iterate entry contexts to fixpoint
        int maxRounds = isRec ? 3 : 1;
        for (int round = 0; round < maxRounds; ++round) {
            bool anyEntryExpanded = false;
            for (size_t fnIdx : comp) {
                const IRFunction& fn = prog.functions[fnIdx];
                CallTransferFn roundTransfer =
                    summaries ? summaries->makeCallTransfer(nullptr) : nullptr;
                out.funcResults[fnIdx] = engine.analyze(fn, entryCtx[fnIdx].get(), roundTransfer);

                // Propagate call-site states to callees
                for (const auto& [callStmt, siteState] : out.funcResults[fnIdx].callSiteStates) {
                    auto it = prog.funcByName.find(callStmt.calleeName);
                    if (it == prog.funcByName.end()) continue;
                    size_t calleeIdx = it->second;
                    auto projected = projectCallSiteToCallee(*siteState, callStmt, prog.functions[calleeIdx]);
                    if (projected->isBottom()) continue;

                    if (!entryCtx[calleeIdx]) {
                        entryCtx[calleeIdx] = std::move(projected);
                        if (calleeIdx == fnIdx || isRec) anyEntryExpanded = true;
                    } else if (!projected->leq(*entryCtx[calleeIdx])) {
                        if (round >= 1 && (calleeIdx == fnIdx || isRec)) {
                            entryCtx[calleeIdx]->widenWith(*projected, prog.functions[calleeIdx].thresholds);
                        } else {
                            entryCtx[calleeIdx]->joinWith(*projected);
                        }
                        if (calleeIdx == fnIdx || isRec) anyEntryExpanded = true;
                    }
                }
            }
            if (!anyEntryExpanded) break;
        }
    }

    // Evaluate callee preconditions ONLY against the final converged call-site states!
    if (summaries) {
        for (size_t fnIdx = 0; fnIdx < n; ++fnIdx) {
            const IRFunction& fn = prog.functions[fnIdx];
            for (const auto& [callStmt, siteState] : out.funcResults[fnIdx].callSiteStates) {
                if (!siteState || siteState->isBottom()) continue;
                auto copySt = siteState->clone();
                summaries->applySummary(*copySt, callStmt, fn, &out.callPrecondWarnings);
            }
        }
    }

    // Deduplicate callPrecondWarnings by location + message
    std::vector<CallPrecondWarning> uniq;
    for (auto& w : out.callPrecondWarnings) {
        bool dup = false;
        for (const auto& e : uniq) {
            if (e.callLoc.file == w.callLoc.file && e.callLoc.line == w.callLoc.line &&
                e.calleeName == w.calleeName && e.containerName == w.containerName) {
                dup = true;
                break;
            }
        }
        if (!dup) uniq.push_back(std::move(w));
    }
    out.callPrecondWarnings = std::move(uniq);

    return out;
}

} // namespace relbounds
