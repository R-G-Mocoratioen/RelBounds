#include "relbounds/analysis/SummaryManager.h"
#include "relbounds/domain/ReducedProduct.h"

#include <algorithm>
#include <sstream>
#include <unordered_set>

namespace relbounds {

namespace {
constexpr VarId kParamInVarBase = 200000;
constexpr VarId kCallTempVarBase = 500000;
} // namespace

std::string FunctionSummary::format() const {
    std::ostringstream oss;
    oss << "[Summary] " << funcName << " -> { ";
    bool first = true;
    for (const auto& lc : linearConstraints) {
        if (lc.v1 < 0 || static_cast<size_t>(lc.v1) >= slotNames.size()) continue;
        if (lc.v2 != kInvalidVar && (lc.v2 < 0 || static_cast<size_t>(lc.v2) >= slotNames.size())) continue;
        if (!first) oss << ", ";
        first = false;
        if (lc.v2 == kInvalidVar) {
            if (lc.a == 1) oss << slotNames[lc.v1] << " <= " << lc.c;
            else if (lc.a == -1) oss << slotNames[lc.v1] << " >= " << -lc.c;
            else oss << lc.a << "*" << slotNames[lc.v1] << " <= " << lc.c;
        } else {
            oss << (lc.a == 1 ? "" : (lc.a == -1 ? "-" : std::to_string(lc.a) + "*"))
                << slotNames[lc.v1];
            oss << (lc.b >= 0 ? " + " : " - ");
            int64_t ab = lc.b >= 0 ? lc.b : -lc.b;
            if (ab != 1) oss << ab << "*";
            oss << slotNames[lc.v2] << " <= " << lc.c;
        }
    }
    for (const auto& cc : congruenceConstraints) {
        if (cc.var < 0 || static_cast<size_t>(cc.var) >= slotNames.size()) continue;
        if (cc.mod <= 1) continue;
        if (!first) oss << ", ";
        first = false;
        oss << slotNames[cc.var] << " == " << cc.rem << " (mod " << cc.mod << ")";
    }
    if (!preconditions.empty()) {
        for (const auto& pre : preconditions) {
            if (!first) oss << ", ";
            first = false;
            oss << "req: 0 <= param#" << pre.idxParamIndex
                << (pre.idxOffset != 0 ? (" + " + std::to_string(pre.idxOffset)) : "")
                << " < size(" << pre.containerName << ")";
        }
    }
    oss << " }";
    return oss.str();
}

const FunctionSummary* SummaryManager::getSummary(const std::string& calleeName) const {
    auto it = summaries_.find(calleeName);
    if (it != summaries_.end()) return &it->second;
    return nullptr;
}

FunctionSummary SummaryManager::summarizeFunction(const IRFunction& fn) const {
    FunctionSummary sum;
    sum.funcName = fn.name;

    // 0. Collect which variables are actually modified in fn (to avoid redundant out-slots for read-only refs).
    //    For CallStmts, consult already-computed callee summaries; ignore self-recursive calls that don't
    //    directly mutate container sizes.
    std::unordered_set<VarId> modifiedVars;
    for (const auto& bb : fn.blocks) {
        for (const auto& st : bb.stmts) {
            if (const auto* a = std::get_if<AssignLinearStmt>(&st.payload)) modifiedVars.insert(a->dst);
            else if (const auto* b = std::get_if<AssignBinaryStmt>(&st.payload)) modifiedVars.insert(b->dst);
            else if (const auto* r = std::get_if<AssignRangeStmt>(&st.payload)) modifiedVars.insert(r->dst);
            else if (const auto* call = std::get_if<CallStmt>(&st.payload)) {
                if (call->retDst != kInvalidVar) modifiedVars.insert(call->retDst);
                if (call->calleeName == fn.name || call->calleeName == fn.qualifiedName) {
                    continue; // Self-recursion only mutates what fn itself mutates directly
                }
                const FunctionSummary* csum = getSummary(call->calleeName);
                for (size_t ai = 0; ai < call->args.size(); ++ai) {
                    const auto& arg = call->args[ai];
                    if (!arg.isRef) continue;
                    if (csum && ai < csum->paramSlots.size()) {
                        const auto& ps = csum->paramSlots[ai];
                        if (ps.scalarOut >= 0 && arg.callerVar != kInvalidVar) modifiedVars.insert(arg.callerVar);
                        if (ps.sizeOut >= 0 && arg.callerGhostSize != kInvalidVar) modifiedVars.insert(arg.callerGhostSize);
                        if (ps.capOut >= 0 && arg.callerGhostCap != kInvalidVar) modifiedVars.insert(arg.callerGhostCap);
                        if (ps.lenOut >= 0 && arg.callerGhostLen != kInvalidVar) modifiedVars.insert(arg.callerGhostLen);
                        if (ps.allocOut >= 0 && arg.callerGhostAlloc != kInvalidVar) modifiedVars.insert(arg.callerGhostAlloc);
                    } else {
                        if (arg.callerVar != kInvalidVar) modifiedVars.insert(arg.callerVar);
                        if (arg.callerGhostSize != kInvalidVar) modifiedVars.insert(arg.callerGhostSize);
                        if (arg.callerGhostCap != kInvalidVar) modifiedVars.insert(arg.callerGhostCap);
                        if (arg.callerGhostLen != kInvalidVar) modifiedVars.insert(arg.callerGhostLen);
                        if (arg.callerGhostAlloc != kInvalidVar) modifiedVars.insert(arg.callerGhostAlloc);
                    }
                }
            }
        }
    }

    // 1. Allocate slot indices for each parameter's entry & modified-exit values + ghost vars
    int nextSlot = 0;
    auto allocSlot = [&](const std::string& sname) -> int {
        int s = nextSlot++;
        sum.slotNames.push_back(sname);
        return s;
    };

    // Map callee entry-copy VarId (kParamInVarBase + slot) -> slot
    std::unordered_map<VarId, int> analysisVarToSlot;
    auto entryState = makeDomain(cfg_.domainKind);

    sum.paramSlots.resize(fn.params.size());
    for (size_t i = 0; i < fn.params.size(); ++i) {
        const auto& pd = fn.params[i];
        auto& ps = sum.paramSlots[i];
        ps.isRef = pd.isRef;
        const std::string& pname = fn.vars[pd.var].name;

        if (pd.containerKind == ContainerKind::None) {
            ps.scalarIn = allocSlot(pname + "_in");
            VarId inVar = kParamInVarBase + ps.scalarIn;
            analysisVarToSlot[inVar] = ps.scalarIn;
            sum.paramInSlot[pd.var] = ps.scalarIn;
            entryState->assume(Condition{LinExpr::var(pd.var) - LinExpr::var(inVar), CmpOp::EQ, std::nullopt});
            if (fn.vars[pd.var].isUnsigned) {
                entryState->assume(Condition{LinExpr::var(inVar), CmpOp::GE, std::nullopt});
            }
            if (pd.isRef && modifiedVars.count(pd.var)) {
                ps.scalarOut = allocSlot(pname + "_out");
                analysisVarToSlot[pd.var] = ps.scalarOut;
                sum.paramOutSlot[pd.var] = ps.scalarOut;
            }
        } else {
            auto bindGhost = [&](VarId gv, const std::string& suffix, int& inSlot, int& outSlot) {
                if (gv == kInvalidVar) return;
                bool isMod = pd.isRef && modifiedVars.count(gv);
                // Only track cap in summary if modified; always track primary length if needed
                if (suffix == "cap" && !isMod) return;
                inSlot = allocSlot(suffix + "_in(" + pname + ")");
                VarId inVar = kParamInVarBase + inSlot;
                analysisVarToSlot[inVar] = inSlot;
                sum.paramInSlot[gv] = inSlot;
                entryState->assume(Condition{LinExpr::var(gv) - LinExpr::var(inVar), CmpOp::EQ, std::nullopt});
                entryState->assume(Condition{LinExpr::var(inVar), CmpOp::GE, std::nullopt});
                if (isMod) {
                    outSlot = allocSlot(suffix + "_out(" + pname + ")");
                    analysisVarToSlot[gv] = outSlot;
                    sum.paramOutSlot[gv] = outSlot;
                }
            };
            bindGhost(pd.ghostSize, "size", ps.sizeIn, ps.sizeOut);
            bindGhost(pd.ghostCap, "cap", ps.capIn, ps.capOut);
            bindGhost(pd.ghostLen, "len", ps.lenIn, ps.lenOut);
            bindGhost(pd.ghostAlloc, "alloc", ps.allocIn, ps.allocOut);
            if (pd.ghostSize != kInvalidVar && pd.ghostCap != kInvalidVar) {
                entryState->assume(Condition{LinExpr::var(pd.ghostCap) - LinExpr::var(pd.ghostSize), CmpOp::GE, std::nullopt});
            }
        }
    }

    if (fn.retVar != kInvalidVar) {
        sum.retSlot = allocSlot("ret");
        analysisVarToSlot[fn.retVar] = sum.retSlot;
    }
    sum.numInterfaceSlots = static_cast<size_t>(nextSlot);

    // Fast path: if function returns void and modifies zero ref/container-size params,
    // it has no relational output effects to summarize (avoid redundant full fixpoint on giant void functions!)
    bool hasAnyOutput = (sum.retSlot >= 0) || !sum.paramOutSlot.empty();
    if (!hasAnyOutput && fn.blocks.size() > 25) {
        sum.reachableExit = true;
        return sum;
    }

    // 2. Run intraprocedural FixpointEngine with current summaries for callees
    FixpointEngine engine(cfg_);
    auto res = engine.analyze(fn, entryState.get(), makeCallTransfer());

    // 3. Project exitState onto interface slots ONLY (pure relational projection, zero SMT!)
    if (res.exitState && !res.exitState->isBottom()) {
        sum.reachableExit = true;
        auto projected = res.exitState->clone();
        std::unordered_map<VarId, VarId> renameMap;
        for (const auto& [av, slot] : analysisVarToSlot) {
            renameMap[av] = static_cast<VarId>(slot);
        }
        projected->renameAndProject(renameMap);
        sum.linearConstraints = projected->exportLinearConstraints();
        sum.congruenceConstraints = projected->exportCongruences();
    }

    // 4. Extract lightweight entry preconditions from direct parameter bounds checks
    //    (e.g., inside `add_edge(u, v, tot, head, to, nxt)`: `to[tot]` => 0 <= tot < size(to))
    std::unordered_map<VarId, int> varToParamIdx;
    std::unordered_map<VarId, int> lenVarToParamIdx;
    for (size_t i = 0; i < fn.params.size(); ++i) {
        varToParamIdx[fn.params[i].var] = static_cast<int>(i);
        VarId lenV = fn.params[i].ghostSize != kInvalidVar
                         ? fn.params[i].ghostSize
                         : (fn.params[i].ghostLen != kInvalidVar ? fn.params[i].ghostLen
                                                                 : fn.params[i].ghostAlloc);
        if (lenV != kInvalidVar) lenVarToParamIdx[lenV] = static_cast<int>(i);
    }

    for (const auto& bb : fn.blocks) {
        for (const auto& st : bb.stmts) {
            const auto* chk = std::get_if<CheckBoundsStmt>(&st.payload);
            if (!chk || chk->kind == CheckKind::ExplicitGuard) continue;
            // Check if indexExpr is `param + const` and lengthExpr is `ghostLen(containerParam)`
            if (chk->indexExpr.terms.size() == 1 && chk->indexExpr.terms[0].second == 1 &&
                chk->lengthExpr.terms.size() == 1 && chk->lengthExpr.terms[0].second == 1 &&
                chk->lengthExpr.constant == 0) {
                auto iit = varToParamIdx.find(chk->indexExpr.terms[0].first);
                auto lit = lenVarToParamIdx.find(chk->lengthExpr.terms[0].first);
                if (iit != varToParamIdx.end() && lit != lenVarToParamIdx.end()) {
                    // Only add if NOT already unconditionally proved safe inside the callee
                    bool alreadySafe = false;
                    auto sit = res.checkStates.find(chk->checkId);
                    if (sit != res.checkStates.end() && !sit->second.empty()) {
                        alreadySafe = true;
                        for (const auto& cs : sit->second) {
                            Interval loCheck = cs->evalExpr(chk->indexExpr);
                            Interval diffCheck = cs->evalExpr(chk->indexExpr - chk->lengthExpr);
                            if (!(loCheck.lo >= Bound::finite(0) &&
                                  diffCheck.hi.isFinite() && diffCheck.hi.value <= -1)) {
                                alreadySafe = false;
                                break;
                            }
                        }
                    }
                    if (!alreadySafe) {
                        CalleePrecondition pre;
                        pre.calleeCheckLoc = chk->loc;
                        pre.containerName = chk->containerName;
                        pre.exprText = chk->exprText;
                        pre.idxParamIndex = iit->second;
                        pre.idxOffset = chk->indexExpr.constant;
                        pre.lenContainerParamIndex = lit->second;
                        sum.preconditions.push_back(std::move(pre));
                    }
                }
            }
        }
    }

    return sum;
}

void SummaryManager::computeSummaries(const IRProgram& prog, const CallGraph& cg) {
    summaries_.clear();
    for (size_t sccIdx = 0; sccIdx < cg.sccsBottomUp.size(); ++sccIdx) {
        const auto& comp = cg.sccsBottomUp[sccIdx];
        bool isRec = cg.isRecursiveSCC[sccIdx];
        int maxRounds = isRec ? 3 : 1;

        for (int round = 0; round < maxRounds; ++round) {
            bool anyChanged = false;
            for (size_t fnIdx : comp) {
                const IRFunction& fn = prog.functions[fnIdx];
                FunctionSummary nextSum = summarizeFunction(fn);
                auto prevIt = summaries_.find(fn.name);
                if (prevIt == summaries_.end()) {
                    summaries_[fn.name] = nextSum;
                    if (!fn.qualifiedName.empty()) summaries_[fn.qualifiedName] = nextSum;
                    anyChanged = true;
                } else if (isRec) {
                    // Join/widen summary constraints across recursive rounds
                    auto dPrev = makeDomain(cfg_.domainKind);
                    for (const auto& lc : prevIt->second.linearConstraints) dPrev->addLinearConstraint(lc);
                    for (const auto& cc : prevIt->second.congruenceConstraints) dPrev->addCongruenceConstraint(cc);
                    auto dNext = makeDomain(cfg_.domainKind);
                    for (const auto& lc : nextSum.linearConstraints) dNext->addLinearConstraint(lc);
                    for (const auto& cc : nextSum.congruenceConstraints) dNext->addCongruenceConstraint(cc);
                    if (!dNext->leq(*dPrev)) {
                        dPrev->joinWith(*dNext);
                        if (round >= 1) dPrev->widenWith(*dNext, fn.thresholds);
                        nextSum.linearConstraints = dPrev->exportLinearConstraints();
                        nextSum.congruenceConstraints = dPrev->exportCongruences();
                        summaries_[fn.name] = nextSum;
                        if (!fn.qualifiedName.empty()) summaries_[fn.qualifiedName] = nextSum;
                        anyChanged = true;
                    }
                }
            }
            if (!anyChanged) break;
        }
    }
}

void SummaryManager::applySummary(AbstractDomain& callerState, const CallStmt& call,
                                  const IRFunction& caller,
                                  std::vector<CallPrecondWarning>* outWarnings) const {
    if (callerState.isBottom()) return;
    const FunctionSummary* sum = getSummary(call.calleeName);
    if (!sum || !sum->reachableExit) {
        // Unknown or non-returning callee: sound over-approximation
        for (const auto& arg : call.args) {
            if (arg.isRef && arg.callerVar != kInvalidVar) {
                callerState.forget(arg.callerVar);
                if (arg.callerGhostSize != kInvalidVar) {
                    callerState.assignRange(arg.callerGhostSize, 0, std::nullopt);
                }
            }
        }
        if (call.retDst != kInvalidVar) {
            bool isU = caller.vars[call.retDst].isUnsigned;
            bool isB = caller.vars[call.retDst].isBool;
            callerState.assignRange(call.retDst,
                                    (isU || isB) ? std::optional<int64_t>(0) : std::nullopt,
                                    isB ? std::optional<int64_t>(1) : std::nullopt);
        }
        return;
    }

    // 1. Check callee entry preconditions at this call site!
    if (outWarnings) {
        for (const auto& pre : sum->preconditions) {
            if (pre.idxParamIndex < 0 || pre.lenContainerParamIndex < 0) continue;
            if (static_cast<size_t>(pre.idxParamIndex) >= call.args.size() ||
                static_cast<size_t>(pre.lenContainerParamIndex) >= call.args.size()) {
                continue;
            }
            const auto& idxArg = call.args[pre.idxParamIndex];
            const auto& lenArg = call.args[pre.lenContainerParamIndex];
            VarId callerLen = lenArg.callerGhostSize != kInvalidVar
                                  ? lenArg.callerGhostSize
                                  : (lenArg.callerGhostLen != kInvalidVar ? lenArg.callerGhostLen
                                                                          : lenArg.callerGhostAlloc);
            if (callerLen == kInvalidVar) continue;
            LinExpr effIdx = idxArg.callerExpr + LinExpr(pre.idxOffset);
            Interval idxIv = callerState.evalExpr(effIdx);
            Interval diffIv = callerState.evalExpr(effIdx - LinExpr::var(callerLen));

            bool safeLo = idxIv.lo >= Bound::finite(0);
            bool safeHi = diffIv.hi.isFinite() && diffIv.hi.value <= -1;
            if (!safeLo || !safeHi) {
                CallPrecondWarning w;
                w.callLoc = call.loc;
                w.callerName = caller.name;
                w.calleeName = sum->funcName;
                w.containerName = (lenArg.callerVar != kInvalidVar)
                                      ? caller.vars[lenArg.callerVar].name
                                      : pre.containerName;
                std::ostringstream msg;
                msg << "call to " << sum->funcName << " may violate bounds on "
                    << w.containerName << " (callee checks " << pre.exprText << ")";
                if (!safeHi && diffIv.hi.isFinite()) {
                    msg << "; upper bound of index - length reaches " << diffIv.hi.value;
                } else if (!safeLo && idxIv.lo.isFinite()) {
                    msg << "; lower bound of index reaches " << idxIv.lo.value;
                }
                w.message = msg.str();
                std::vector<VarId> focus;
                for (const auto& [v, _] : effIdx.terms) focus.push_back(v);
                focus.push_back(callerLen);
                w.invariantsStr = callerState.formatInvariants(caller.vars, &focus);
                outWarnings->push_back(std::move(w));
            }
        }
    }

    // 2. Bind ONLY active summary slots (slots involved in output/return relations) to keep clusters tiny!
    std::unordered_set<int> usedSlots;
    for (const auto& lc : sum->linearConstraints) {
        if (lc.v2 != kInvalidVar) {
            usedSlots.insert(lc.v1);
            usedSlots.insert(lc.v2);
        } else if (lc.v1 == sum->retSlot) {
            usedSlots.insert(lc.v1);
        } else {
            for (const auto& ps : sum->paramSlots) {
                if (lc.v1 == ps.scalarOut || lc.v1 == ps.sizeOut || lc.v1 == ps.capOut ||
                    lc.v1 == ps.lenOut || lc.v1 == ps.allocOut) {
                    usedSlots.insert(lc.v1);
                }
            }
        }
    }
    for (const auto& cc : sum->congruenceConstraints) {
        if (cc.var == sum->retSlot) usedSlots.insert(cc.var);
    }

    auto slotVar = [](int slot) -> VarId { return kCallTempVarBase + slot; };
    std::vector<VarId> tempVars;
    for (int s : usedSlots) tempVars.push_back(slotVar(s));

    const size_t nArgs = std::min(call.args.size(), sum->paramSlots.size());
    for (size_t i = 0; i < nArgs; ++i) {
        const auto& arg = call.args[i];
        const auto& ps = sum->paramSlots[i];
        if (ps.scalarIn >= 0 && usedSlots.count(ps.scalarIn)) {
            callerState.assignLinear(slotVar(ps.scalarIn), arg.callerExpr);
        }
        if (ps.sizeIn >= 0 && usedSlots.count(ps.sizeIn) && arg.callerGhostSize != kInvalidVar) {
            callerState.assignLinear(slotVar(ps.sizeIn), LinExpr::var(arg.callerGhostSize));
        }
        if (ps.capIn >= 0 && usedSlots.count(ps.capIn) && arg.callerGhostCap != kInvalidVar) {
            callerState.assignLinear(slotVar(ps.capIn), LinExpr::var(arg.callerGhostCap));
        }
        if (ps.lenIn >= 0 && usedSlots.count(ps.lenIn) && arg.callerGhostLen != kInvalidVar) {
            callerState.assignLinear(slotVar(ps.lenIn), LinExpr::var(arg.callerGhostLen));
        }
        if (ps.allocIn >= 0 && usedSlots.count(ps.allocIn) && arg.callerGhostAlloc != kInvalidVar) {
            callerState.assignLinear(slotVar(ps.allocIn), LinExpr::var(arg.callerGhostAlloc));
        }
    }

    // 3. Inject only relevant summary relational & congruence constraints on tempVars
    for (const auto& lc : sum->linearConstraints) {
        if (!usedSlots.count(lc.v1)) continue;
        if (lc.v2 != kInvalidVar && !usedSlots.count(lc.v2)) continue;
        LinearConstraint shifted = lc;
        shifted.v1 = slotVar(shifted.v1);
        if (shifted.v2 != kInvalidVar) shifted.v2 = slotVar(shifted.v2);
        callerState.addLinearConstraint(shifted);
        if (callerState.isBottom()) break;
    }
    if (!callerState.isBottom()) {
        for (const auto& cc : sum->congruenceConstraints) {
            if (!usedSlots.count(cc.var)) continue;
            CongruenceConstraint shifted = cc;
            shifted.var = slotVar(shifted.var);
            callerState.addCongruenceConstraint(shifted);
            if (callerState.isBottom()) break;
        }
    }

    // 4. Write back modified ref arguments, container ghosts, and return value
    if (!callerState.isBottom()) {
        for (size_t i = 0; i < nArgs; ++i) {
            const auto& arg = call.args[i];
            const auto& ps = sum->paramSlots[i];
            if (!ps.isRef) continue;
            if (ps.scalarOut >= 0 && usedSlots.count(ps.scalarOut) && arg.callerVar != kInvalidVar) {
                callerState.assignLinear(arg.callerVar, LinExpr::var(slotVar(ps.scalarOut)));
            }
            if (ps.sizeOut >= 0 && usedSlots.count(ps.sizeOut) && arg.callerGhostSize != kInvalidVar) {
                callerState.assignLinear(arg.callerGhostSize, LinExpr::var(slotVar(ps.sizeOut)));
            }
            if (ps.capOut >= 0 && usedSlots.count(ps.capOut) && arg.callerGhostCap != kInvalidVar) {
                callerState.assignLinear(arg.callerGhostCap, LinExpr::var(slotVar(ps.capOut)));
            }
            if (ps.lenOut >= 0 && usedSlots.count(ps.lenOut) && arg.callerGhostLen != kInvalidVar) {
                callerState.assignLinear(arg.callerGhostLen, LinExpr::var(slotVar(ps.lenOut)));
            }
            if (ps.allocOut >= 0 && usedSlots.count(ps.allocOut) && arg.callerGhostAlloc != kInvalidVar) {
                callerState.assignLinear(arg.callerGhostAlloc, LinExpr::var(slotVar(ps.allocOut)));
            }
        }
        if (call.retDst != kInvalidVar && sum->retSlot >= 0 && usedSlots.count(sum->retSlot)) {
            callerState.assignLinear(call.retDst, LinExpr::var(slotVar(sum->retSlot)));
        }
    }

    // 5. Project out temporary summary variables
    for (VarId tv : tempVars) {
        callerState.forget(tv);
    }
}

CallTransferFn SummaryManager::makeCallTransfer(std::vector<CallPrecondWarning>* outWarnings) const {
    return [this, outWarnings](AbstractDomain& st, const CallStmt& call, const IRFunction& caller) {
        this->applySummary(st, call, caller, outWarnings);
    };
}

} // namespace relbounds
