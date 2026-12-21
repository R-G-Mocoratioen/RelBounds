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

    int totalSteps = 0;
    const int maxTotalSteps = std::min(static_cast<int>(numBlocks) * 24 + 64, 1500);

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
    int effNarrowRounds = (numBlocks > 40) ? std::min(cfg_.narrowRounds, 1) : cfg_.narrowRounds;
    for (int round = 0; round < effNarrowRounds; ++round) {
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

    // Sound Post-Fixpoint Must-Reach Iteration-0 Analysis:
    // For each loop header H, take the CONVERGED state arriving from non-back-edge predecessors,
    // enter H's true (body) branch, and follow ONLY deterministic (single feasible successor)
    // blocks inside the loop body. Checks reached along this must-execute iter-0 path are
    // guaranteed to execute with this state whenever the loop runs at least once.
    for (BlockId hdr = 0; hdr < static_cast<BlockId>(numBlocks); ++hdr) {
        if (!fn.blocks[hdr].isLoopHeader) continue;
        // Gather converged pre-header state from all non-back-edge predecessors of hdr
        auto preSt = makeDomain(cfg_.domainKind);
        preSt->setBottom();
        for (BlockId p = 0; p < static_cast<BlockId>(numBlocks); ++p) {
            if (!result.blockEntryStates[p] || result.blockEntryStates[p]->isBottom()) continue;
            for (const auto& e : fn.blocks[p].succs) {
                if (e.target != hdr || e.isBackEdge) continue;
                auto tmp = result.blockEntryStates[p]->clone();
                for (const auto& st : fn.blocks[p].stmts) {
                    if (tmp->isBottom()) break;
                    applyStmt(*tmp, st, fn, callTransfer);
                }
                if (e.guard && !tmp->isBottom()) tmp->assume(*e.guard);
                if (!tmp->isBottom()) preSt->joinWith(*tmp);
            }
        }
        if (preSt->isBottom()) continue;

        // Execute header statements, then enter the true (loop body) edge ONLY
        for (const auto& st : fn.blocks[hdr].stmts) {
            if (preSt->isBottom()) break;
            applyStmt(*preSt, st, fn, callTransfer);
        }
        if (preSt->isBottom()) continue;

        BlockId bodyStart = kInvalidBlock;
        std::unique_ptr<AbstractDomain> cur;
        for (const auto& e : fn.blocks[hdr].succs) {
            if (e.isTrueBranch && !e.isBackEdge && e.target != hdr) {
                auto cand = preSt->clone();
                if (e.guard) cand->assume(*e.guard);
                if (!cand->isBottom()) {
                    bodyStart = e.target;
                    cur = std::move(cand);
                    break;
                }
            }
        }
        if (bodyStart == kInvalidBlock || !cur || cur->isBottom()) continue;

        // Track the deterministic loop-body path & step of any unit-step induction variable
        std::vector<BlockId> detPath;
        bool reachesBackEdge = false;
        std::unordered_map<VarId, int64_t> stepDelta;
        std::unordered_set<VarId> nonUnitModified;

        // Follow deterministic single-feasible-successor chain within this loop body
        std::unordered_set<BlockId> seen = {hdr};
        BlockId b = bodyStart;
        int steps = 0;
        while (b != kInvalidBlock && !seen.count(b) && steps < 16 && !cur->isBottom()) {
            seen.insert(b);
            detPath.push_back(b);
            ++steps;
            const BasicBlock& bb = fn.blocks[b];
            for (const auto& st : bb.stmts) {
                if (cur->isBottom()) break;
                if (const auto* chk = std::get_if<CheckBoundsStmt>(&st.payload)) {
                    auto it = result.firstReachCheckStates.find(chk->checkId);
                    if (it == result.firstReachCheckStates.end()) {
                        result.firstReachCheckStates[chk->checkId] = cur->clone();
                    } else {
                        it->second->joinWith(*cur);
                    }
                } else if (const auto* a = std::get_if<AssignLinearStmt>(&st.payload)) {
                    if (a->expr.terms.size() == 1 && a->expr.terms[0].first == a->dst &&
                        a->expr.terms[0].second == 1) {
                        stepDelta[a->dst] += a->expr.constant;
                    } else {
                        nonUnitModified.insert(a->dst);
                    }
                } else if (const auto* bn = std::get_if<AssignBinaryStmt>(&st.payload)) {
                    nonUnitModified.insert(bn->dst);
                } else if (const auto* rn = std::get_if<AssignRangeStmt>(&st.payload)) {
                    nonUnitModified.insert(rn->dst);
                } else if (const auto* call = std::get_if<CallStmt>(&st.payload)) {
                    if (call->retDst != kInvalidVar) nonUnitModified.insert(call->retDst);
                    for (const auto& arg : call->args) {
                        if (arg.isRef && arg.callerVar != kInvalidVar) nonUnitModified.insert(arg.callerVar);
                    }
                }
                applyStmt(*cur, st, fn, callTransfer);
            }
            if (cur->isBottom()) break;

            // Advance ONLY if there is a UNIQUE feasible outgoing successor (no unmodeled branch!)
            BlockId nextB = kInvalidBlock;
            std::unique_ptr<AbstractDomain> nextSt;
            int feasibleCount = 0;
            bool hitBackEdge = false;
            for (const auto& e : bb.succs) {
                auto cand = cur->clone();
                if (e.guard) cand->assume(*e.guard);
                if (!cand->isBottom()) {
                    ++feasibleCount;
                    if (e.isBackEdge && e.target == hdr) {
                        hitBackEdge = true;
                        nextB = kInvalidBlock;
                    } else {
                        nextB = e.target;
                    }
                    nextSt = std::move(cand);
                }
            }
            if (feasibleCount != 1) break;
            if (hitBackEdge) {
                reachesBackEdge = true;
                break;
            }
            if (nextB == kInvalidBlock) break;
            b = nextB;
            cur = std::move(nextSt);
        }

        // Sound Unit-Step Final-Iteration Must-Reach (Discrete Intermediate Value Theorem):
        // If the loop body is a deterministic single path back to `hdr` updating `iv` by exact +1/-1,
        // and the continuation guard is `iv <= U` (for +1) or `iv >= L` (for -1) with `U`/`L`
        // loop-invariant, and the converged pre-header strictly entails `iv_0 <= U` (or `iv_0 >= L`),
        // then the loop MUST execute a final iteration with `iv == U` (or `iv == L`).
        if (reachesBackEdge && !detPath.empty() && result.blockEntryStates[hdr] &&
            !result.blockEntryStates[hdr]->isBottom()) {
            const CFGEdge* bodyEdge = nullptr;
            for (const auto& e : fn.blocks[hdr].succs) {
                if (e.isTrueBranch && !e.isBackEdge && e.target == bodyStart && e.guard) {
                    bodyEdge = &e;
                    break;
                }
            }
            if (bodyEdge) {
                // Normalize guard `expr <= 0` (for LE/LT) or `-expr <= 0` (for GE/GT)
                LinExpr leqExpr;
                bool validBoundGuard = false;
                if (bodyEdge->guard->op == CmpOp::LE) {
                    leqExpr = bodyEdge->guard->expr;
                    validBoundGuard = true;
                } else if (bodyEdge->guard->op == CmpOp::LT) {
                    leqExpr = bodyEdge->guard->expr + LinExpr(1);
                    validBoundGuard = true;
                } else if (bodyEdge->guard->op == CmpOp::GE) {
                    leqExpr = -bodyEdge->guard->expr;
                    validBoundGuard = true;
                } else if (bodyEdge->guard->op == CmpOp::GT) {
                    leqExpr = -bodyEdge->guard->expr + LinExpr(1);
                    validBoundGuard = true;
                }
                if (validBoundGuard) {
                    // Check if preSt strictly entails `leqExpr <= 0` (loop MUST enter!)
                    auto preNeg = preSt->clone();
                    preNeg->assume(Condition{leqExpr, CmpOp::GT, std::nullopt});
                    bool mustEnter = preNeg->isBottom();

                    // Find unique unit-step induction variable in leqExpr whose coeff matches step sign
                    VarId indVar = kInvalidVar;
                    bool allOtherInv = true;
                    for (const auto& [v, coeff] : leqExpr.terms) {
                        bool isNonUnit = nonUnitModified.count(v) > 0;
                        auto sit = stepDelta.find(v);
                        if (!isNonUnit && sit != stepDelta.end() && sit->second != 0) {
                            // Need coeff == +1 with delta == +1 (iv <= U) OR coeff == -1 with delta == -1 (-iv <= -L)
                            if (indVar == kInvalidVar &&
                                ((coeff == 1 && sit->second == 1) || (coeff == -1 && sit->second == -1))) {
                                indVar = v;
                            } else {
                                allOtherInv = false;
                                break;
                            }
                        } else if (isNonUnit) {
                            allOtherInv = false;
                            break;
                        }
                    }

                    if (mustEnter && indVar != kInvalidVar && allOtherInv) {
                        // Construct exact final-iteration state: converged header state with `leqExpr == 0`!
                        auto finalSt = result.blockEntryStates[hdr]->clone();
                        for (const auto& st : fn.blocks[hdr].stmts) {
                            if (finalSt->isBottom()) break;
                            applyStmt(*finalSt, st, fn, callTransfer);
                        }
                        finalSt->assume(Condition{leqExpr, CmpOp::EQ, std::nullopt});
                        if (!finalSt->isBottom()) {
                            for (BlockId db : detPath) {
                                if (finalSt->isBottom()) break;
                                for (const auto& st : fn.blocks[db].stmts) {
                                    if (finalSt->isBottom()) break;
                                    if (const auto* chk = std::get_if<CheckBoundsStmt>(&st.payload)) {
                                        // Only replace firstReachCheckStates if final-iteration check is definitely OOB!
                                        auto testSafe = finalSt->clone();
                                        testSafe->assume(Condition{chk->indexExpr, CmpOp::GE, std::nullopt});
                                        testSafe->assume(Condition{chk->indexExpr - chk->lengthExpr, CmpOp::LT, std::nullopt});
                                        if (testSafe->isBottom()) {
                                            result.firstReachCheckStates[chk->checkId] = finalSt->clone();
                                        }
                                    }
                                    applyStmt(*finalSt, st, fn, callTransfer);
                                }
                            }
                        }
                    }
                }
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
