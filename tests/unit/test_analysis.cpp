#include <gtest/gtest.h>

#include "relbounds/analysis/BoundsAuditor.h"
#include "relbounds/analysis/FixpointEngine.h"
#include "relbounds/analysis/SummaryManager.h"
#include "relbounds/analysis/TopDownRefiner.h"
#include "relbounds/frontend/CallGraphBuilder.h"
#include "relbounds/ir/RelIR.h"

using namespace relbounds;

TEST(FixpointEngineTest, LoopInductionDiscoversTwoTimesRelation) {
    // for (i = 0, tot = 0; i < m; i += 1, tot += 2) { check(tot < 2*m); }
    IRFunction fn;
    fn.name = "loop_2m";
    VarId m = fn.addVar("m", VarKind::Param);
    VarId sz = fn.addVar("size(to)", VarKind::GhostSize);
    VarId i = fn.addVar("i", VarKind::Local);
    VarId tot = fn.addVar("tot", VarKind::Local);

    BlockId bEntry = fn.addBlock();
    BlockId bHdr = fn.addBlock();
    BlockId bBody = fn.addBlock();
    BlockId bExit = fn.addBlock();
    fn.entryBlock = bEntry;
    fn.exitBlock = bExit;

    // Entry: m >= 1, sz = 2*m, i = 0, tot = 0
    fn.blocks[bEntry].stmts.push_back(Stmt{{}, AssumeStmt{Condition{LinExpr::var(m) - LinExpr(1), CmpOp::GE, std::nullopt}}});
    fn.blocks[bEntry].stmts.push_back(Stmt{{}, AssignLinearStmt{sz, LinExpr::var(m, 2)}});
    fn.blocks[bEntry].stmts.push_back(Stmt{{}, AssignLinearStmt{i, LinExpr(0)}});
    fn.blocks[bEntry].stmts.push_back(Stmt{{}, AssignLinearStmt{tot, LinExpr(0)}});
    fn.addEdge(bEntry, bHdr);

    // Header: i < m -> bBody, i >= m -> bExit
    fn.addEdge(bHdr, bBody, Condition{LinExpr::var(i) - LinExpr::var(m), CmpOp::LT, std::nullopt}, true);
    fn.addEdge(bHdr, bExit, Condition{LinExpr::var(i) - LinExpr::var(m), CmpOp::GE, std::nullopt}, false);

    // Body: check(0 <= tot + 1 < sz); i = i + 1; tot = tot + 2
    CheckBoundsStmt chk;
    chk.checkId = 1;
    chk.containerName = "to";
    chk.exprText = "to[tot + 1]";
    chk.indexExpr = LinExpr::var(tot) + LinExpr(1);
    chk.lengthExpr = LinExpr::var(sz);
    fn.blocks[bBody].stmts.push_back(Stmt{{}, chk});
    fn.blocks[bBody].stmts.push_back(Stmt{{}, AssignLinearStmt{i, LinExpr::var(i) + LinExpr(1)}});
    fn.blocks[bBody].stmts.push_back(Stmt{{}, AssignLinearStmt{tot, LinExpr::var(tot) + LinExpr(2)}});
    fn.addEdge(bBody, bHdr);

    fn.computeLoopHeaders();
    fn.collectThresholds();

    IRProgram prog;
    prog.functions.push_back(std::move(fn));
    prog.rebuildIndex();

    FixpointConfig cfg;
    cfg.domainKind = DomainKind::Product;
    FixpointEngine eng(cfg);
    ProgramAnalysisResult pres;
    pres.funcResults.push_back(eng.analyze(prog.functions[0]));

    BoundsAuditor auditor;
    AuditReport rep = auditor.audit(prog, pres);
    ASSERT_EQ(rep.findings.size(), 1ULL);
    EXPECT_EQ(rep.findings[0].verdict, Verdict::ProvedSafe);
}

TEST(FixpointEngineTest, BooleanTracePartitioningPreservesCorrelation) {
    // bool found = false; int pos = -1;
    // if (cond) { found = true; pos = 0; }
    // if (found) { check(0 <= pos < n); }  (with n >= 1)
    IRFunction fn;
    fn.name = "trace_flag";
    VarId n = fn.addVar("n", VarKind::Param);
    VarId found = fn.addVar("found", VarKind::Local, false, true);
    VarId pos = fn.addVar("pos", VarKind::Local);

    BlockId bEntry = fn.addBlock();
    BlockId bSet = fn.addBlock();
    BlockId bMerge = fn.addBlock();
    BlockId bUse = fn.addBlock();
    BlockId bExit = fn.addBlock();
    fn.entryBlock = bEntry;
    fn.exitBlock = bExit;

    fn.blocks[bEntry].stmts.push_back(Stmt{{}, AssumeStmt{Condition{LinExpr::var(n) - LinExpr(1), CmpOp::GE, std::nullopt}}});
    fn.blocks[bEntry].stmts.push_back(Stmt{{}, AssignLinearStmt{found, LinExpr(0)}});
    fn.blocks[bEntry].stmts.push_back(Stmt{{}, AssignLinearStmt{pos, LinExpr(-1)}});
    fn.addEdge(bEntry, bSet);
    fn.addEdge(bEntry, bMerge);

    fn.blocks[bSet].stmts.push_back(Stmt{{}, AssignLinearStmt{found, LinExpr(1)}});
    fn.blocks[bSet].stmts.push_back(Stmt{{}, AssignLinearStmt{pos, LinExpr(0)}});
    fn.addEdge(bSet, bMerge);

    fn.addEdge(bMerge, bUse, Condition{LinExpr::var(found), CmpOp::NE, found}, true);
    fn.addEdge(bMerge, bExit, Condition{LinExpr::var(found), CmpOp::EQ, found}, false);

    CheckBoundsStmt chk;
    chk.checkId = 1;
    chk.containerName = "a";
    chk.exprText = "a[pos]";
    chk.indexExpr = LinExpr::var(pos);
    chk.lengthExpr = LinExpr::var(n);
    fn.blocks[bUse].stmts.push_back(Stmt{{}, chk});
    fn.addEdge(bUse, bExit);

    fn.computeLoopHeaders();
    fn.collectThresholds();

    IRProgram prog;
    prog.functions.push_back(std::move(fn));
    prog.rebuildIndex();

    FixpointConfig cfg;
    cfg.domainKind = DomainKind::Product;
    cfg.traceDepth = 2;
    FixpointEngine eng(cfg);
    ProgramAnalysisResult pres;
    pres.funcResults.push_back(eng.analyze(prog.functions[0]));

    BoundsAuditor auditor;
    AuditReport rep = auditor.audit(prog, pres);
    ASSERT_EQ(rep.findings.size(), 1ULL);
    EXPECT_EQ(rep.findings[0].verdict, Verdict::ProvedSafe);
}

TEST(InterprocSummaryTest, PureRelationalSummaryProvesClampedIndexSafe) {
    // Callee: int clamp(int i, int n) { if (i >= n) return n - 1; if (i < 0) return 0; return i; }
    IRFunction callee;
    callee.name = "clamp";
    callee.qualifiedName = "clamp";
    VarId ci = callee.addVar("i", VarKind::Param);
    VarId cn = callee.addVar("n", VarKind::Param);
    callee.retVar = callee.addVar("ret", VarKind::Ret);
    callee.params.push_back({ci, false, ContainerKind::None});
    callee.params.push_back({cn, false, ContainerKind::None});

    BlockId c0 = callee.addBlock();
    BlockId cHi = callee.addBlock();
    BlockId cMid = callee.addBlock();
    BlockId cLo = callee.addBlock();
    BlockId cOk = callee.addBlock();
    BlockId cExit = callee.addBlock();
    callee.entryBlock = c0;
    callee.exitBlock = cExit;

    // Require n >= 1 inside clamp (or caller provides it)
    callee.blocks[c0].stmts.push_back(Stmt{{}, AssumeStmt{Condition{LinExpr::var(cn) - LinExpr(1), CmpOp::GE, std::nullopt}}});
    callee.addEdge(c0, cHi, Condition{LinExpr::var(ci) - LinExpr::var(cn), CmpOp::GE, std::nullopt}, true);
    callee.addEdge(c0, cMid, Condition{LinExpr::var(ci) - LinExpr::var(cn), CmpOp::LT, std::nullopt}, false);

    callee.blocks[cHi].stmts.push_back(Stmt{{}, AssignLinearStmt{callee.retVar, LinExpr::var(cn) - LinExpr(1)}});
    callee.addEdge(cHi, cExit);

    callee.addEdge(cMid, cLo, Condition{LinExpr::var(ci), CmpOp::LT, std::nullopt}, true);
    callee.addEdge(cMid, cOk, Condition{LinExpr::var(ci), CmpOp::GE, std::nullopt}, false);

    callee.blocks[cLo].stmts.push_back(Stmt{{}, AssignLinearStmt{callee.retVar, LinExpr(0)}});
    callee.addEdge(cLo, cExit);

    callee.blocks[cOk].stmts.push_back(Stmt{{}, AssignLinearStmt{callee.retVar, LinExpr::var(ci)}});
    callee.addEdge(cOk, cExit);

    // Caller: if (n >= 1) { idx = clamp(q, n); check(0 <= idx < n); }
    IRFunction caller;
    caller.name = "caller";
    caller.qualifiedName = "caller";
    VarId q = caller.addVar("q", VarKind::Param);
    VarId n = caller.addVar("n", VarKind::Param);
    VarId idx = caller.addVar("idx", VarKind::Local);
    caller.params.push_back({q, false, ContainerKind::None});
    caller.params.push_back({n, false, ContainerKind::None});

    BlockId m0 = caller.addBlock();
    BlockId mExit = caller.addBlock();
    caller.entryBlock = m0;
    caller.exitBlock = mExit;

    caller.blocks[m0].stmts.push_back(Stmt{{}, AssumeStmt{Condition{LinExpr::var(n) - LinExpr(1), CmpOp::GE, std::nullopt}}});
    CallStmt call;
    call.calleeName = "clamp";
    call.args.push_back({kInvalidVar, LinExpr::var(q), q});
    call.args.push_back({kInvalidVar, LinExpr::var(n), n});
    call.retDst = idx;
    caller.blocks[m0].stmts.push_back(Stmt{{}, call});

    CheckBoundsStmt chk;
    chk.checkId = 10;
    chk.kind = CheckKind::VectorAt;
    chk.containerName = "a";
    chk.exprText = "a.at(idx)";
    chk.indexExpr = LinExpr::var(idx);
    chk.lengthExpr = LinExpr::var(n);
    chk.isRedundantCheckCandidate = true;
    caller.blocks[m0].stmts.push_back(Stmt{{}, chk});
    caller.addEdge(m0, mExit);

    IRProgram prog;
    prog.functions.push_back(std::move(callee));
    prog.functions.push_back(std::move(caller));
    prog.rebuildIndex();

    CallGraph cg = CallGraph::build(prog);
    FixpointConfig cfg;
    cfg.domainKind = DomainKind::Product;
    SummaryManager sm(cfg);
    sm.computeSummaries(prog, cg);

    TopDownRefiner refiner(cfg);
    ProgramAnalysisResult pres = refiner.analyzeProgram(prog, cg, &sm);
    BoundsAuditor auditor;
    AuditReport rep = auditor.audit(prog, pres, &sm, true);

    ASSERT_EQ(rep.findings.size(), 1ULL);
    EXPECT_EQ(rep.findings[0].verdict, Verdict::ProvedSafe);
    EXPECT_EQ(rep.findings[0].redundancy, RedundancyStatus::RedundantCheck);
}
