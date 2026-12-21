#include "relbounds/analysis/FixpointEngine.h"
#include "relbounds/domain/ReducedProduct.h"

#include <algorithm>
#include <deque>
#include <unordered_set>

namespace relbounds {

FixpointEngine::TraceKey FixpointEngine::computeTraceKey(const AbstractDomain& st,
                                                         const std::vector<VarId>& boolVars) {
    TraceKey key = 0;
    for (size_t i = 0; i < boolVars.size(); ++i) {
        Interval iv = st.getInterval(boolVars[i]);
        uint64_t code = 0; // 0 = unknown, 1 = false(0), 2 = true(1)
        if (auto c = iv.asConstant()) {
            code = (*c == 0) ? 1ULL : 2ULL;
        }
        key |= (code << (2 * i));
    }
    return key;
}

void FixpointEngine::insertOrJoin(PartitionMap& map, TraceKey key,
                                  std::unique_ptr<AbstractDomain> st) {
    if (!st || st->isBottom()) return;
    auto it = map.find(key);
    if (it == map.end()) {
        map.emplace(key, std::move(st));
    } else {
        it->second->joinWith(*st);
    }
}

std::unique_ptr<AbstractDomain> FixpointEngine::collapsePartitions(const PartitionMap& map,
                                                                   DomainKind kind) {
    auto res = makeDomain(kind);
    res->setBottom();
    for (const auto& [_, st] : map) {
        if (st && !st->isBottom()) {
            res->joinWith(*st);
        }
    }
    return res;
}

void FixpointEngine::applyStmt(AbstractDomain& st, const Stmt& stmt, const IRFunction& fn,
                               const CallTransferFn& callTransfer) const {
    if (st.isBottom()) return;
    if (const auto* a = std::get_if<AssignLinearStmt>(&stmt.payload)) {
        st.assignLinear(a->dst, a->expr);
    } else if (const auto* b = std::get_if<AssignBinaryStmt>(&stmt.payload)) {
        st.assignBinary(*b);
    } else if (const auto* r = std::get_if<AssignRangeStmt>(&stmt.payload)) {
        st.assignRange(r->dst, r->minVal, r->maxVal);
    } else if (const auto* as = std::get_if<AssumeStmt>(&stmt.payload)) {
        st.assume(as->cond);
    } else if (const auto* call = std::get_if<CallStmt>(&stmt.payload)) {
        if (callTransfer) {
            callTransfer(st, *call, fn);
        } else {
            // Sound intraprocedural fallback: forget ref args and assign top/unsigned to retDst
            for (const auto& arg : call->args) {
                if (arg.isRef && arg.callerVar != kInvalidVar) {
                    st.forget(arg.callerVar);
                    if (arg.callerGhostSize != kInvalidVar) {
                        st.assignRange(arg.callerGhostSize, 0, std::nullopt);
                    }
                }
            }
            if (call->retDst != kInvalidVar) {
                bool isU = fn.vars[call->retDst].isUnsigned;
                bool isB = fn.vars[call->retDst].isBool;
                st.assignRange(call->retDst,
                               (isU || isB) ? std::optional<int64_t>(0) : std::nullopt,
                               isB ? std::optional<int64_t>(1) : std::nullopt);
            }
        }
    } else if (const auto* ret = std::get_if<ReturnStmt>(&stmt.payload)) {
        (void)ret; // retVar already assigned right before ReturnStmt by frontend
    }
}

FunctionAnalysisResult FixpointEngine::analyze(const IRFunction& fn,
                                               const AbstractDomain* entryContext,
                                               const CallTransferFn& callTransfer) const {
    FunctionAnalysisResult result;
    const size_t numBlocks = fn.blocks.size();
    result.blockEntryStates.resize(numBlocks);
    if (numBlocks == 0) {
        result.exitState = makeDomain(cfg_.domainKind);
        result.exitState->setBottom();
        return result;
    }

    // Collect up to cfg_.traceDepth local boolean variables for bounded trace partitioning
    std::vector<VarId> boolVars;
    if (cfg_.traceDepth > 0) {
        for (const auto& v : fn.vars) {
            if (v.isBool && (v.kind == VarKind::Local || v.kind == VarKind::Param)) {
                boolVars.push_back(v.id);
                if (static_cast<int>(boolVars.size()) >= cfg_.traceDepth) break;
            }
        }
    }

    std::vector<PartitionMap> inStates(numBlocks);
    std::vector<int> visitCount(numBlocks, 0);

    // Initialize entry state
    auto initState = entryContext ? entryContext->clone() : makeDomain(cfg_.domainKind);
    if (initState->isBottom()) {
        for (size_t i = 0; i < numBlocks; ++i) {
            result.blockEntryStates[i] = makeDomain(cfg_.domainKind);
            result.blockEntryStates[i]->setBottom();
        }
        result.exitState = makeDomain(cfg_.domainKind);
        result.exitState->setBottom();
        return result;
    }
    TraceKey initKey = computeTraceKey(*initState, boolVars);
    inStates[fn.entryBlock].emplace(initKey, std::move(initState));

    // Worklist ascending iteration (with delayed threshold widening)
    std::deque<BlockId> worklist;
    std::vector<bool> inQueue(numBlocks, false);
    worklist.push_back(fn.entryBlock);
    inQueue[fn.entryBlock] = true;

    std::unordered_set<uint32_t> recordedFirstReach;

    int totalSteps = 0;
    const int maxTotalSteps = static_cast<int>(numBlocks) * cfg_.maxIterations + 64;

    while (!worklist.empty() && totalSteps < maxTotalSteps) {
        BlockId bid = worklist.front();
        worklist.pop_front();
        inQueue[bid] = false;
        ++totalSteps;

        if (inStates[bid].empty()) continue;
        const BasicBlock& bb = fn.blocks[bid];

        // Snapshot current partitions and propagate through block statements
        PartitionMap outParts;
        for (const auto& [tkey, stPtr] : inStates[bid]) {
            if (!stPtr || stPtr->isBottom()) continue;
            auto cur = stPtr->clone();
            for (const auto& st : bb.stmts) {
                if (cur->isBottom()) break;
                if (const auto* chk = std::get_if<CheckBoundsStmt>(&st.payload)) {
                    // Record first un-widened reach state for definite first-iter OOB detection
                    if (recordedFirstReach.find(chk->checkId) == recordedFirstReach.end()) {
                        recordedFirstReach.insert(chk->checkId);
                        result.firstReachCheckStates[chk->checkId] = cur->clone();
                    }
                }
                applyStmt(*cur, st, fn, callTransfer);
            }
            if (!cur->isBottom()) {
                TraceKey outKey = computeTraceKey(*cur, boolVars);
                insertOrJoin(outParts, outKey, std::move(cur));
            }
        }

        // Propagate along outgoing CFG edges
        for (const auto& edge : bb.succs) {
            BlockId succ = edge.target;
            PartitionMap edgeParts;
            for (const auto& [_, stPtr] : outParts) {
                if (!stPtr || stPtr->isBottom()) continue;
                auto edgeSt = stPtr->clone();
                if (edge.guard) {
                    edgeSt->assume(*edge.guard);
                }
                if (!edgeSt->isBottom()) {
                    TraceKey ek = computeTraceKey(*edgeSt, boolVars);
                    insertOrJoin(edgeParts, ek, std::move(edgeSt));
                }
            }
            if (edgeParts.empty()) continue;

            // Merge edgeParts into inStates[succ] (widening if succ is a loop header & past delay)
            bool changed = false;
            bool doWiden = (fn.blocks[succ].isLoopHeader || edge.isBackEdge) &&
                           (visitCount[succ] >= cfg_.widenDelay);

            for (auto& [ek, incoming] : edgeParts) {
                auto it = inStates[succ].find(ek);
                if (it == inStates[succ].end()) {
                    inStates[succ].emplace(ek, std::move(incoming));
                    changed = true;
                } else {
                    if (!incoming->leq(*it->second)) {
                        if (doWiden) {
                            auto joined = it->second->clone();
                            joined->joinWith(*incoming);
                            auto widened = it->second->clone();
                            widened->widenWith(*joined, fn.thresholds);
                            if (!widened->leq(*it->second)) {
                                it->second = std::move(widened);
                                changed = true;
                            }
                        } else {
                            it->second->joinWith(*incoming);
                            changed = true;
                        }
                    }
                }
            }
            if (changed) {
                ++visitCount[succ];
                if (!inQueue[succ]) {
                    worklist.push_back(succ);
                    inQueue[succ] = true;
                }
            }
        }
    }

    // Descending narrowing rounds to tighten over-widened loop bounds
    for (int round = 0; round < cfg_.narrowRounds; ++round) {
        std::vector<PartitionMap> nextIn(numBlocks);
        nextIn[fn.entryBlock].clear();
        for (const auto& [k, s] : inStates[fn.entryBlock]) {
            nextIn[fn.entryBlock].emplace(k, s->clone());
        }
        for (BlockId bid = 0; bid < static_cast<BlockId>(numBlocks); ++bid) {
            if (inStates[bid].empty()) continue;
            const BasicBlock& bb = fn.blocks[bid];
            PartitionMap outParts;
            for (const auto& [_, stPtr] : inStates[bid]) {
                if (!stPtr || stPtr->isBottom()) continue;
                auto cur = stPtr->clone();
                for (const auto& st : bb.stmts) {
                    if (cur->isBottom()) break;
                    applyStmt(*cur, st, fn, callTransfer);
                }
                if (!cur->isBottom()) {
                    insertOrJoin(outParts, computeTraceKey(*cur, boolVars), std::move(cur));
                }
            }
            for (const auto& edge : bb.succs) {
                BlockId succ = edge.target;
                for (const auto& [_, stPtr] : outParts) {
                    auto edgeSt = stPtr->clone();
                    if (edge.guard) edgeSt->assume(*edge.guard);
                    if (!edgeSt->isBottom()) {
                        insertOrJoin(nextIn[succ], computeTraceKey(*edgeSt, boolVars), std::move(edgeSt));
                    }
                }
            }
        }
        for (size_t bid = 0; bid < numBlocks; ++bid) {
            if (bid == static_cast<size_t>(fn.entryBlock)) continue;
            for (auto& [k, prevSt] : inStates[bid]) {
                auto nit = nextIn[bid].find(k);
                if (nit != nextIn[bid].end()) {
                    prevSt->narrowWith(*nit->second);
                }
            }
        }
    }

    // Final collection pass: capture exact converged states at each CheckBoundsStmt & CallStmt
    for (BlockId bid = 0; bid < static_cast<BlockId>(numBlocks); ++bid) {
        result.blockEntryStates[bid] = collapsePartitions(inStates[bid], cfg_.domainKind);
        const BasicBlock& bb = fn.blocks[bid];
        for (const auto& [_, stPtr] : inStates[bid]) {
            if (!stPtr || stPtr->isBottom()) continue;
            auto cur = stPtr->clone();
            for (const auto& st : bb.stmts) {
                if (cur->isBottom()) break;
                if (const auto* chk = std::get_if<CheckBoundsStmt>(&st.payload)) {
                    result.checkStates[chk->checkId].push_back(cur->clone());
                } else if (const auto* call = std::get_if<CallStmt>(&st.payload)) {
                    result.callSiteStates.emplace_back(*call, cur->clone());
                }
                applyStmt(*cur, st, fn, callTransfer);
            }
        }
    }

    if (fn.exitBlock >= 0 && static_cast<size_t>(fn.exitBlock) < numBlocks) {
        result.exitState = collapsePartitions(inStates[fn.exitBlock], cfg_.domainKind);
    } else {
        result.exitState = makeDomain(cfg_.domainKind);
        result.exitState->setTop();
    }

    return result;
}

} // namespace relbounds
