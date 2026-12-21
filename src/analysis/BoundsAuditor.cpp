#include "relbounds/analysis/BoundsAuditor.h"

#include <algorithm>
#include <set>
#include <sstream>

namespace relbounds {

std::string verdictStr(Verdict v) {
    switch (v) {
        case Verdict::ProvedSafe: return "PROVED_SAFE";
        case Verdict::ProvedOOB: return "PROVED_OOB";
        case Verdict::PotentialOOB: return "POTENTIAL_OOB";
        case Verdict::Unproven: return "UNPROVEN";
    }
    return "UNPROVEN";
}

namespace {

bool stateImpliesSafe(const AbstractDomain& st, const LinExpr& idx, const LinExpr& len) {
    if (st.isBottom()) return true;
    Interval idxIv = st.evalExpr(idx);
    Interval diffIv = st.evalExpr(idx - len);
    bool loOk = idxIv.lo >= Bound::finite(0);
    bool hiOk = diffIv.hi.isFinite() && diffIv.hi.value <= -1;
    if (loOk && hiOk) return true;

    // Also verify via contradiction: both (idx < 0) and (idx >= len) must yield bottom
    auto testNeg = st.clone();
    testNeg->assume(Condition{idx, CmpOp::LT, std::nullopt});
    if (!testNeg->isBottom()) return false;

    auto testHi = st.clone();
    testHi->assume(Condition{idx - len, CmpOp::GE, std::nullopt});
    return testHi->isBottom();
}

bool stateImpliesDefiniteOOB(const AbstractDomain& st, const LinExpr& idx, const LinExpr& len) {
    if (st.isBottom()) return false;
    auto testSafe = st.clone();
    testSafe->assume(Condition{idx, CmpOp::GE, std::nullopt});
    testSafe->assume(Condition{idx - len, CmpOp::LT, std::nullopt});
    return testSafe->isBottom();
}

std::vector<VarId> collectFocusVars(const CheckBoundsStmt& chk) {
    std::set<VarId> s;
    for (const auto& [v, _] : chk.indexExpr.terms) s.insert(v);
    for (const auto& [v, _] : chk.lengthExpr.terms) s.insert(v);
    return std::vector<VarId>(s.begin(), s.end());
}

} // namespace

AuditReport BoundsAuditor::audit(const IRProgram& prog, const ProgramAnalysisResult& analysis,
                                 const SummaryManager* summaries, bool auditRedundant) const {
    AuditReport report;
    report.callWarnings = analysis.callPrecondWarnings;
    if (summaries) {
        for (const auto& fn : prog.functions) {
            if (const auto* s = summaries->getSummary(fn.name)) {
                report.summaryStrings.push_back(s->format());
            }
        }
    }

    for (size_t fi = 0; fi < prog.functions.size(); ++fi) {
        const IRFunction& fn = prog.functions[fi];
        if (fi >= analysis.funcResults.size()) continue;
        const auto& fres = analysis.funcResults[fi];

        for (const auto& bb : fn.blocks) {
            for (const auto& st : bb.stmts) {
                const auto* chk = std::get_if<CheckBoundsStmt>(&st.payload);
                if (!chk) continue;
                if (chk->kind == CheckKind::ExplicitGuard && !auditRedundant) continue;

                auto sit = fres.checkStates.find(chk->checkId);
                if (sit == fres.checkStates.end() || sit->second.empty()) {
                    continue; // Unreachable check point (dead code)
                }

                const auto& partitions = sit->second;
                bool allPartitionsSafe = true;
                bool anyDefiniteOob = false;
                bool anyPotentialEvidence = false;
                std::string bestDetail;

                // Check first un-widened reach state for definite first-iteration OOB
                auto frit = fres.firstReachCheckStates.find(chk->checkId);
                if (frit != fres.firstReachCheckStates.end() && frit->second &&
                    !frit->second->isBottom()) {
                    if (stateImpliesDefiniteOOB(*frit->second, chk->indexExpr, chk->lengthExpr)) {
                        anyDefiniteOob = true;
                        Interval idxIv = frit->second->evalExpr(chk->indexExpr);
                        Interval lenIv = frit->second->evalExpr(chk->lengthExpr);
                        Interval diffIv = frit->second->evalExpr(chk->indexExpr - chk->lengthExpr);
                        if (idxIv.hi <= Bound::finite(-1)) {
                            bestDetail = "index is definitely negative (" + idxIv.str() + ") on a must-execute loop iteration";
                        } else if (lenIv.isConstant() && *lenIv.asConstant() == 0) {
                            bestDetail = "container size is 0 while index is " + idxIv.str();
                        } else if (diffIv.lo >= Bound::finite(0)) {
                            bestDetail = "index - length is definitely >= " + diffIv.lo.str() + " on a must-execute loop iteration";
                        } else {
                            bestDetail = "index " + idxIv.str() + " definitely exceeds length " + lenIv.str();
                        }
                    }
                }

                // Evaluate every trace partition at the converged fixpoint
                std::unique_ptr<AbstractDomain> joinedDisplay;
                for (const auto& part : partitions) {
                    if (!part || part->isBottom()) continue;
                    if (!joinedDisplay) joinedDisplay = part->clone();
                    else joinedDisplay->joinWith(*part);

                    if (!stateImpliesSafe(*part, chk->indexExpr, chk->lengthExpr)) {
                        allPartitionsSafe = false;
                        if (stateImpliesDefiniteOOB(*part, chk->indexExpr, chk->lengthExpr)) {
                            anyDefiniteOob = true;
                        }
                        Interval idxIv = part->evalExpr(chk->indexExpr);
                        Interval diffIv = part->evalExpr(chk->indexExpr - chk->lengthExpr);
                        if (idxIv.lo.isFinite() && idxIv.lo.value < 0) {
                            anyPotentialEvidence = true;
                            if (bestDetail.empty()) {
                                bestDetail = "index lower bound reaches " + std::to_string(idxIv.lo.value) + " (< 0)";
                            }
                        } else if (diffIv.hi.isFinite() && diffIv.hi.value >= 0) {
                            anyPotentialEvidence = true;
                            if (bestDetail.empty()) {
                                bestDetail = "index - length upper bound reaches " + std::to_string(diffIv.hi.value) + " (>= 0)";
                            }
                        }
                    }
                }

                AuditFinding f;
                f.checkId = chk->checkId;
                f.loc = chk->loc;
                f.functionName = fn.name;
                f.kind = chk->kind;
                f.containerName = chk->containerName;
                f.exprText = chk->exprText.empty() ? chk->containerName : chk->exprText;

                auto focus = collectFocusVars(*chk);
                if (anyDefiniteOob && frit != fres.firstReachCheckStates.end() && frit->second) {
                    f.invariantsStr = frit->second->formatInvariants(fn.vars, &focus);
                } else if (joinedDisplay) {
                    f.invariantsStr = joinedDisplay->formatInvariants(fn.vars, &focus);
                }

                if (allPartitionsSafe) {
                    f.verdict = Verdict::ProvedSafe;
                } else if (anyDefiniteOob) {
                    f.verdict = Verdict::ProvedOOB;
                } else if (anyPotentialEvidence) {
                    f.verdict = Verdict::PotentialOOB;
                } else {
                    f.verdict = Verdict::Unproven;
                }

                f.detail = bestDetail;
                if (chk->hintTag == "reserve_without_resize" && f.verdict != Verdict::ProvedSafe) {
                    f.suggestion = "reserve() increases capacity without changing container size; use resize() or push_back() before indexing.";
                }

                if (auditRedundant && chk->isRedundantCheckCandidate) {
                    ++report.totalBoundsChecks;
                    if (allPartitionsSafe) {
                        f.redundancy = RedundancyStatus::RedundantCheck;
                        ++report.redundantCheckCount;
                        if (chk->kind == CheckKind::VectorAt) {
                            f.suggestion = "runtime bounds check in .at() is provably redundant; operator[] is safe here.";
                        } else {
                            f.suggestion = "explicit bounds guard is provably always satisfied at this program point.";
                        }
                    } else {
                        f.redundancy = RedundancyStatus::NecessaryCheck;
                        ++report.necessaryCheckCount;
                    }
                }

                if (chk->kind == CheckKind::ExplicitGuard) {
                    // Explicit `if (idx < v.size())` guards are NOT memory accesses;
                    // only emit a finding if the guard is provably redundant!
                    if (f.redundancy == RedundancyStatus::RedundantCheck) {
                        report.findings.push_back(std::move(f));
                    }
                    continue;
                }

                ++report.totalAccessChecks;
                switch (f.verdict) {
                    case Verdict::ProvedSafe: ++report.provedSafeCount; break;
                    case Verdict::ProvedOOB: ++report.provedOobCount; break;
                    case Verdict::PotentialOOB: ++report.potentialOobCount; break;
                    case Verdict::Unproven: ++report.unprovenCount; break;
                }

                report.findings.push_back(std::move(f));
            }
        }
    }

    // Sort findings cleanly by file and line number
    std::sort(report.findings.begin(), report.findings.end(),
              [](const AuditFinding& a, const AuditFinding& b) {
                  if (a.loc.file != b.loc.file) return a.loc.file < b.loc.file;
                  if (a.loc.line != b.loc.line) return a.loc.line < b.loc.line;
                  return a.loc.column < b.loc.column;
              });

    return report;
}

} // namespace relbounds
