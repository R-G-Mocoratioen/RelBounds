#include "relbounds/frontend/ClangFrontend.h"
#include "relbounds/ir/ContainerModel.h"

#include <clang/AST/ASTConsumer.h>
#include <clang/AST/ASTContext.h>
#include <clang/AST/DeclCXX.h>
#include <clang/AST/Expr.h>
#include <clang/AST/ExprCXX.h>
#include <clang/AST/RecursiveASTVisitor.h>
#include <clang/AST/Stmt.h>
#include <clang/Analysis/CFG.h>
#include <clang/Basic/SourceManager.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Frontend/FrontendAction.h>
#include <clang/Lex/Lexer.h>
#include <clang/Tooling/Tooling.h>

#include <algorithm>
#include <map>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace relbounds {

namespace {

using namespace clang;

SourceLoc makeSourceLoc(const SourceManager& sm, const LangOptions& lo, SourceLocation sloc,
                        const clang::Stmt* snippetStmt = nullptr) {
    SourceLoc res;
    if (sloc.isInvalid()) return res;
    PresumedLoc ploc = sm.getPresumedLoc(sm.getExpansionLoc(sloc));
    if (ploc.isInvalid()) return res;
    res.file = ploc.getFilename() ? ploc.getFilename() : "";
    res.line = ploc.getLine();
    res.column = ploc.getColumn();
    if (snippetStmt) {
        CharSourceRange range = CharSourceRange::getTokenRange(snippetStmt->getSourceRange());
        if (range.isValid()) {
            llvm::StringRef text = Lexer::getSourceText(range, sm, lo);
            if (!text.empty() && text.size() <= 160) {
                res.snippet = text.str();
            }
        }
    }
    return res;
}

std::string getExprText(const SourceManager& sm, const LangOptions& lo, const Expr* e) {
    if (!e) return "";
    CharSourceRange range = CharSourceRange::getTokenRange(e->getSourceRange());
    if (!range.isValid()) return "";
    llvm::StringRef text = Lexer::getSourceText(range, sm, lo);
    if (text.size() > 80) return text.take_front(77).str() + "...";
    return text.str();
}

const Expr* stripCasts(const Expr* e) {
    while (e) {
        e = e->IgnoreParens();
        if (const auto* ice = dyn_cast<ImplicitCastExpr>(e)) {
            e = ice->getSubExpr();
        } else if (const auto* ewc = dyn_cast<ExprWithCleanups>(e)) {
            e = ewc->getSubExpr();
        } else if (const auto* mte = dyn_cast<MaterializeTemporaryExpr>(e)) {
            e = mte->getSubExpr();
        } else if (const auto* bte = dyn_cast<CXXBindTemporaryExpr>(e)) {
            e = bte->getSubExpr();
        } else if (const auto* ce = dyn_cast<ExplicitCastExpr>(e)) {
            // Preserve integer/size_t casts transparently
            if (ce->getType()->isIntegralOrEnumerationType()) {
                e = ce->getSubExpr();
            } else {
                break;
            }
        } else {
            break;
        }
    }
    return e;
}

bool isIntegerLike(QualType qt) {
    qt = qt.getNonReferenceType().getCanonicalType();
    return qt->isIntegralOrEnumerationType();
}

// Translates a single Clang FunctionDecl into an IRFunction.
class FunctionTranslator {
public:
    FunctionTranslator(ASTContext& ctx, const FunctionDecl* fd,
                       const FrontendOptions& opts, uint32_t& nextCheckId)
        : ctx_(ctx), sm_(ctx.getSourceManager()), lo_(ctx.getLangOpts()),
          fd_(fd), opts_(opts), nextCheckId_(nextCheckId) {}

    std::optional<IRFunction> translate() {
        if (!fd_->hasBody()) return std::nullopt;
        CFG::BuildOptions cfgOpts;
        cfgOpts.AddImplicitDtors = false;
        cfgOpts.AddTemporaryDtors = false;
        cfgOpts.PruneTriviallyFalseEdges = false;
        std::unique_ptr<CFG> cfg = CFG::buildCFG(fd_, fd_->getBody(), &ctx_, cfgOpts);
        if (!cfg) return std::nullopt;

        fn_.name = fd_->getNameAsString();
        fn_.qualifiedName = fd_->getQualifiedNameAsString();
        fn_.loc = makeSourceLoc(sm_, lo_, fd_->getLocation());

        // Register return variable if integer-like
        if (isIntegerLike(fd_->getReturnType())) {
            fn_.retVar = fn_.addVar("ret", VarKind::Ret,
                                    fd_->getReturnType()->isUnsignedIntegerType(),
                                    fd_->getReturnType()->isBooleanType());
        }

        // Pre-allocate RelIR basic blocks matching Clang CFGBlock IDs
        // Clang CFGBlock IDs are dense 0..getNumBlockIDs()-1.
        const unsigned numBlocks = cfg->getNumBlockIDs();
        for (unsigned i = 0; i < numBlocks; ++i) fn_.addBlock();
        fn_.entryBlock = static_cast<BlockId>(cfg->getEntry().getBlockID());
        fn_.exitBlock = static_cast<BlockId>(cfg->getExit().getBlockID());

        // Register parameters & emit entry invariants (unsigned >= 0, container size >= 0, cap >= size)
        BasicBlock& entryBB = fn_.blocks[fn_.entryBlock];
        for (const ParmVarDecl* p : fd_->parameters()) {
            registerParam(p, entryBB);
        }
        // Standard C++ main(int argc, char** argv): bind alloc(argv) == argc
        if (fn_.name == "main" && fn_.params.size() >= 2 &&
            fn_.params[0].containerKind == ContainerKind::None &&
            fn_.params[1].ghostAlloc != kInvalidVar) {
            entryBB.stmts.push_back(Stmt{fn_.loc, AssignLinearStmt{fn_.params[1].ghostAlloc, LinExpr::var(fn_.params[0].var)}});
            entryBB.stmts.push_back(Stmt{fn_.loc, AssumeStmt{Condition{LinExpr::var(fn_.params[0].var) - LinExpr(1), CmpOp::GE, std::nullopt}}});
        }

        // Translate CFGBlocks in BFS order starting from entryBlock so loop headers
        // and guards are translated before loop bodies (enabling aux expression reuse).
        std::vector<const CFGBlock*> idToBlock(numBlocks, nullptr);
        for (const CFGBlock* cbb : *cfg) {
            if (cbb) idToBlock[cbb->getBlockID()] = cbb;
        }
        std::vector<bool> visitedB(numBlocks, false);
        std::vector<BlockId> order;
        order.reserve(numBlocks);
        auto bfsFrom = [&](BlockId start) {
            if (start < 0 || static_cast<size_t>(start) >= numBlocks || visitedB[start] || !idToBlock[start]) return;
            size_t head = order.size();
            visitedB[start] = true;
            order.push_back(start);
            while (head < order.size()) {
                BlockId cur = order[head++];
                const CFGBlock* cb = idToBlock[cur];
                for (const CFGBlock::AdjacentBlock& adj : cb->succs()) {
                    if (const CFGBlock* sb = adj.getReachableBlock()) {
                        BlockId sid = static_cast<BlockId>(sb->getBlockID());
                        if (!visitedB[sid]) {
                            visitedB[sid] = true;
                            order.push_back(sid);
                        }
                    }
                }
            }
        };
        bfsFrom(fn_.entryBlock);
        for (BlockId bid = 0; bid < static_cast<BlockId>(numBlocks); ++bid) bfsFrom(bid);
        for (BlockId bid : order) {
            translateBlock(idToBlock[bid], bid);
        }

        fn_.computeLoopHeaders();
        fn_.collectThresholds();
        return std::move(fn_);
    }

private:
    ASTContext& ctx_;
    const SourceManager& sm_;
    const LangOptions& lo_;
    const FunctionDecl* fd_;
    const FrontendOptions& opts_;
    uint32_t& nextCheckId_;

    IRFunction fn_;
    std::unordered_map<const ValueDecl*, VarId> declToVar_;
    // Map normalized 2-term linear sums (e.g. l + len) to auxiliary VarIds
    std::map<std::vector<std::pair<VarId, int64_t>>, VarId> auxSumVars_;
    // Track per-block evaluated expressions & side-effect deduplication
    std::unordered_map<const Expr*, LinExpr> exprValues_;
    std::unordered_set<const clang::Stmt*> visitedSideEffects_;
    std::unordered_set<const clang::Stmt*> emittedChecks_;
    // Track boolean variable -> underlying condition (for `bool ok = (i < n);`)
    std::unordered_map<VarId, Condition> boolVarCond_;
    // Track pointer/container aliasing (simple local `auto& ref = v;` or `p = arr;`)
    std::unordered_map<VarId, VarId> aliasTarget_;
    // Track variables captured by reference by local lambda closures (`auto dfs = [&](...)`)
    std::unordered_map<VarId, std::vector<VarId>> lambdaRefCaptures_;
    std::unordered_set<VarId> lambdaHasDefaultRefCapture_;
    int tempCounter_ = 0;

    VarId makeTemp(const std::string& prefix = "_t") {
        return fn_.addVar(prefix + std::to_string(tempCounter_++), VarKind::Temp);
    }

    ContainerKind detectContainer(QualType qt, std::optional<int64_t>& fixedLen,
                                  std::optional<int64_t>& innerFixedLen) {
        qt = qt.getNonReferenceType();
        if (const auto* cat = ctx_.getAsConstantArrayType(qt)) {
            fixedLen = static_cast<int64_t>(cat->getSize().getZExtValue());
            if (const auto* innerCat = ctx_.getAsConstantArrayType(cat->getElementType())) {
                innerFixedLen = static_cast<int64_t>(innerCat->getSize().getZExtValue());
            }
            return ContainerKind::RawArray;
        }
        QualType canon = qt.getCanonicalType();
        std::string qname = qt.getAsString();
        std::string cname = canon.getAsString();
        ContainerKind ck = ContainerModel::classifyTypeName(qname);
        if (ck == ContainerKind::None) ck = ContainerModel::classifyTypeName(cname);
        if (ck == ContainerKind::StdArray) {
            if (const auto* rty = canon->getAs<RecordType>()) {
                if (const auto* cts = dyn_cast<ClassTemplateSpecializationDecl>(rty->getDecl())) {
                    const auto& targs = cts->getTemplateArgs();
                    if (targs.size() >= 2 && targs[1].getKind() == TemplateArgument::Integral) {
                        fixedLen = targs[1].getAsIntegral().getExtValue();
                    }
                }
            }
        }
        if (ck == ContainerKind::None && canon->isPointerType()) {
            return ContainerKind::HeapPointer;
        }
        return ck;
    }

    bool isNestedVectorType(QualType qt) {
        qt = qt.getNonReferenceType().getCanonicalType();
        if (const auto* rty = qt->getAs<RecordType>()) {
            if (const auto* cts = dyn_cast<ClassTemplateSpecializationDecl>(rty->getDecl())) {
                if (ContainerModel::classifyTypeName(cts->getQualifiedNameAsString()) == ContainerKind::StdVector &&
                    cts->getTemplateArgs().size() >= 1 &&
                    cts->getTemplateArgs()[0].getKind() == TemplateArgument::Type) {
                    QualType elem = cts->getTemplateArgs()[0].getAsType();
                    return ContainerModel::classifyTypeName(elem.getCanonicalType().getAsString()) ==
                           ContainerKind::StdVector;
                }
            }
        }
        return false;
    }

    VarId getOrRegisterDecl(const ValueDecl* vd) {
        auto it = declToVar_.find(vd);
        if (it != declToVar_.end()) return it->second;
        QualType qt = vd->getType();
        std::optional<int64_t> fixedLen, innerFixedLen;
        ContainerKind ck = detectContainer(qt, fixedLen, innerFixedLen);
        bool isUnsigned = qt.getNonReferenceType()->isUnsignedIntegerType();
        bool isBool = qt.getNonReferenceType()->isBooleanType();
        std::string vname = vd->getNameAsString();
        if (vname.empty()) vname = "_anon" + std::to_string(tempCounter_++);
        VarId id = fn_.addVar(vname, VarKind::Local, isUnsigned, isBool, ck);
        fn_.vars[id].isRefParam = qt->isReferenceType();
        if (fixedLen) fn_.vars[id].fixedLength = fixedLen;
        declToVar_[vd] = id;
        if (ck != ContainerKind::None) {
            auto& g = ContainerModel::ensureGhosts(fn_, id, vname, ck, fixedLen);
            if (innerFixedLen || isNestedVectorType(qt)) {
                g.innerLenVar = fn_.addVar("inner_len(" + vname + ")", VarKind::GhostLen,
                                           false, false, ck, id);
                if (innerFixedLen) fn_.vars[g.innerLenVar].fixedLength = innerFixedLen;
            }
            // For global/file-scope variables or class member fields (not initialized via local DeclStmt),
            // emit their known compile-time lengths or non-negative size invariants at function entry!
            bool isField = isa<FieldDecl>(vd);
            const auto* varD = dyn_cast<VarDecl>(vd);
            if (isField || (varD && !varD->isLocalVarDeclOrParm())) {
                BasicBlock& entryBB = fn_.blocks[fn_.entryBlock];
                SourceLoc dloc = makeSourceLoc(sm_, lo_, vd->getLocation());
                if (g.lenVar != kInvalidVar) {
                    if (fixedLen) {
                        entryBB.stmts.push_back(Stmt{dloc, AssignLinearStmt{g.lenVar, LinExpr(*fixedLen)}});
                    } else {
                        entryBB.stmts.push_back(Stmt{dloc, AssumeStmt{Condition{LinExpr::var(g.lenVar), CmpOp::GE, std::nullopt}}});
                    }
                }
                if (g.sizeVar != kInvalidVar) {
                    entryBB.stmts.push_back(Stmt{dloc, AssumeStmt{Condition{LinExpr::var(g.sizeVar), CmpOp::GE, std::nullopt}}});
                }
                if (g.innerLenVar != kInvalidVar) {
                    if (innerFixedLen) {
                        entryBB.stmts.push_back(Stmt{dloc, AssignLinearStmt{g.innerLenVar, LinExpr(*innerFixedLen)}});
                    } else {
                        entryBB.stmts.push_back(Stmt{dloc, AssumeStmt{Condition{LinExpr::var(g.innerLenVar), CmpOp::GE, std::nullopt}}});
                    }
                }
            }
        }
        return id;
    }

    void registerParam(const ParmVarDecl* p, BasicBlock& entryBB) {
        QualType qt = p->getType();
        std::optional<int64_t> fixedLen, innerFixedLen;
        ContainerKind ck = detectContainer(qt, fixedLen, innerFixedLen);
        bool isUnsigned = qt.getNonReferenceType()->isUnsignedIntegerType();
        bool isBool = qt.getNonReferenceType()->isBooleanType();
        std::string pname = p->getNameAsString();
        if (pname.empty()) pname = "_arg" + std::to_string(fn_.params.size());

        VarId id = fn_.addVar(pname, VarKind::Param, isUnsigned, isBool, ck);
        fn_.vars[id].isRefParam = qt->isReferenceType();
        if (fixedLen) fn_.vars[id].fixedLength = fixedLen;
        declToVar_[p] = id;

        SourceLoc ploc = makeSourceLoc(sm_, lo_, p->getLocation());
        ParamDesc pd;
        pd.var = id;
        pd.isRef = qt->isReferenceType();
        pd.containerKind = ck;

        if (isBool) {
            entryBB.stmts.push_back(Stmt{ploc, AssignRangeStmt{id, 0, 1}});
        } else if (isUnsigned) {
            entryBB.stmts.push_back(Stmt{ploc, AssumeStmt{Condition{LinExpr::var(id), CmpOp::GE, std::nullopt}}});
        }

        if (ck != ContainerKind::None) {
            auto& g = ContainerModel::ensureGhosts(fn_, id, pname, ck, fixedLen);
            if (innerFixedLen || isNestedVectorType(qt)) {
                g.innerLenVar = fn_.addVar("inner_len(" + pname + ")", VarKind::GhostLen,
                                           false, false, ck, id);
                if (innerFixedLen) fn_.vars[g.innerLenVar].fixedLength = innerFixedLen;
            }
            pd.ghostSize = g.sizeVar;
            pd.ghostCap = g.capVar;
            pd.ghostLen = g.lenVar;
            pd.ghostAlloc = g.allocVar;
            pd.ghostOffset = g.offsetVar;

            // Entry invariants for container parameters
            if (g.sizeVar != kInvalidVar) {
                entryBB.stmts.push_back(Stmt{ploc, AssumeStmt{Condition{LinExpr::var(g.sizeVar), CmpOp::GE, std::nullopt}}});
            }
            if (g.lenVar != kInvalidVar) {
                if (fixedLen) {
                    entryBB.stmts.push_back(Stmt{ploc, AssignLinearStmt{g.lenVar, LinExpr(*fixedLen)}});
                } else {
                    entryBB.stmts.push_back(Stmt{ploc, AssumeStmt{Condition{LinExpr::var(g.lenVar), CmpOp::GE, std::nullopt}}});
                }
            }
            if (g.allocVar != kInvalidVar) {
                entryBB.stmts.push_back(Stmt{ploc, AssumeStmt{Condition{LinExpr::var(g.allocVar), CmpOp::GE, std::nullopt}}});
                entryBB.stmts.push_back(Stmt{ploc, AssignLinearStmt{g.offsetVar, LinExpr(0)}});
            }
            if (g.innerLenVar != kInvalidVar) {
                if (innerFixedLen) {
                    entryBB.stmts.push_back(Stmt{ploc, AssignLinearStmt{g.innerLenVar, LinExpr(*innerFixedLen)}});
                } else {
                    entryBB.stmts.push_back(Stmt{ploc, AssumeStmt{Condition{LinExpr::var(g.innerLenVar), CmpOp::GE, std::nullopt}}});
                }
            }
        }
        fn_.params.push_back(pd);
    }

    VarId resolveAlias(VarId v) const {
        auto it = aliasTarget_.find(v);
        return (it != aliasTarget_.end()) ? it->second : v;
    }

    // Invalidate auxiliary expressions referencing modified variable `v`
    void invalidateAuxDependingOn(VarId v, BasicBlock& bb, const SourceLoc& loc) {
        for (const auto& [terms, auxId] : auxSumVars_) {
            for (const auto& [tv, _] : terms) {
                if (tv == v) {
                    // Recompute aux = sum(terms) whenever one of its constituents changes!
                    LinExpr e;
                    e.terms = terms;
                    e.canonicalize();
                    bb.stmts.push_back(Stmt{loc, AssignLinearStmt{auxId, e}});
                    break;
                }
            }
        }
    }

    VarId getOrCreateAuxSum(const LinExpr& twoTermExpr, BasicBlock& bb, const SourceLoc& loc) {
        auto it = auxSumVars_.find(twoTermExpr.terms);
        if (it != auxSumVars_.end()) return it->second;
        VarId aux = fn_.addVar("aux(" + twoTermExpr.str(&fn_.vars) + ")", VarKind::AuxExpr);
        auxSumVars_[twoTermExpr.terms] = aux;
        LinExpr pure;
        pure.terms = twoTermExpr.terms;
        pure.canonicalize();
        bb.stmts.push_back(Stmt{loc, AssignLinearStmt{aux, pure}});
        return aux;
    }

    // Attempt to lift 3-term linear expressions (like l + len - n <= 0) into 2-var via aux var,
    // and reuse already-tracked 2-term aux sums inside 2-term assignments (like r = l + len - 1).
    LinExpr liftThreeVarIfHelpful(const LinExpr& e, BasicBlock& bb, const SourceLoc& loc) {
        if (e.terms.size() == 2) {
            auto it = auxSumVars_.find(e.terms);
            if (it != auxSumVars_.end()) {
                return LinExpr::var(it->second) + LinExpr(e.constant);
            }
            LinExpr neg = -e;
            auto nit = auxSumVars_.find(neg.terms);
            if (nit != auxSumVars_.end()) {
                return LinExpr::var(nit->second, -1) + LinExpr(e.constant);
            }
            return e;
        }
        if (e.terms.size() != 3) return e;
        // Look for an already-tracked 2-term sub-sum inside e!
        for (const auto& [terms, auxId] : auxSumVars_) {
            if (terms.size() != 2) continue;
            // Check if terms (or -terms) appear inside e.terms
            int sign = 0;
            int matched = 0;
            for (const auto& [av, ac] : terms) {
                for (const auto& [ev, ec] : e.terms) {
                    if (ev == av) {
                        if (ec == ac && (sign == 0 || sign == 1)) {
                            sign = 1;
                            ++matched;
                        } else if (ec == -ac && (sign == 0 || sign == -1)) {
                            sign = -1;
                            ++matched;
                        }
                    }
                }
            }
            if (matched == 2) {
                LinExpr res(e.constant);
                res.terms.emplace_back(auxId, sign);
                for (const auto& [ev, ec] : e.terms) {
                    if (ev != terms[0].first && ev != terms[1].first) {
                        res.terms.emplace_back(ev, ec);
                    }
                }
                res.canonicalize();
                return res;
            }
        }
        // Otherwise create a new aux variable for the two terms with identical sign (e.g. l + len)
        for (size_t i = 0; i < 3; ++i) {
            for (size_t j = i + 1; j < 3; ++j) {
                if (e.terms[i].second == e.terms[j].second && std::abs(e.terms[i].second) == 1) {
                    LinExpr sub;
                    sub.terms.emplace_back(e.terms[i].first, 1);
                    sub.terms.emplace_back(e.terms[j].first, 1);
                    sub.canonicalize();
                    VarId aux = getOrCreateAuxSum(sub, bb, loc);
                    int64_t sign = e.terms[i].second;
                    LinExpr res(e.constant);
                    res.terms.emplace_back(aux, sign);
                    for (size_t k = 0; k < 3; ++k) {
                        if (k != i && k != j) res.terms.push_back(e.terms[k]);
                    }
                    res.canonicalize();
                    return res;
                }
            }
        }
        return e;
    }

    // Try to extract the underlying container VarId from an expression
    VarId extractContainerVar(const Expr* e) {
        e = stripCasts(e);
        if (!e) return kInvalidVar;
        if (const auto* dre = dyn_cast<DeclRefExpr>(e)) {
            if (const auto* vd = dyn_cast<ValueDecl>(dre->getDecl())) {
                VarId id = getOrRegisterDecl(vd);
                return resolveAlias(id);
            }
        }
        // Member field access on `this` (`this->heavy`, `child`, `power`, etc.)
        if (const auto* me = dyn_cast<MemberExpr>(e)) {
            if (isa<CXXThisExpr>(stripCasts(me->getBase()))) {
                if (const auto* fd = dyn_cast<FieldDecl>(me->getMemberDecl())) {
                    return resolveAlias(getOrRegisterDecl(fd));
                }
            }
        }
        return kInvalidVar;
    }

    // Soundly havoc variables captured by reference when a lambda closure is invoked
    void havocLambdaRefCaptures(const std::vector<VarId>& caps, bool defaultRefCapture,
                                BasicBlock& bb, const SourceLoc& loc) {
        std::unordered_set<VarId> targets(caps.begin(), caps.end());
        if (defaultRefCapture) {
            // If lambda has `[&]` and generic body might capture additional locals,
            // include all currently registered non-const local variables/containers!
            for (const auto& [vd, vid] : declToVar_) {
                if (const auto* varD = dyn_cast<VarDecl>(vd)) {
                    if (varD->isLocalVarDeclOrParm() && !varD->getType().getNonReferenceType().isConstQualified()) {
                        targets.insert(resolveAlias(vid));
                    }
                }
            }
        }
        for (VarId v : targets) {
            auto git = fn_.containerGhosts.find(v);
            if (git != fn_.containerGhosts.end()) {
                if (git->second.sizeVar != kInvalidVar) {
                    bb.stmts.push_back(Stmt{loc, AssignRangeStmt{git->second.sizeVar, 0, std::nullopt}});
                    invalidateAuxDependingOn(git->second.sizeVar, bb, loc);
                }
                if (git->second.capVar != kInvalidVar) {
                    bb.stmts.push_back(Stmt{loc, AssignRangeStmt{git->second.capVar, 0, std::nullopt}});
                }
                if (git->second.innerLenVar != kInvalidVar && !fn_.vars[git->second.innerLenVar].fixedLength) {
                    bb.stmts.push_back(Stmt{loc, AssignRangeStmt{git->second.innerLenVar, 0, std::nullopt}});
                }
                git->second.sawReserveWithoutResize = false;
            } else if (v >= 0 && static_cast<size_t>(v) < fn_.vars.size() &&
                       fn_.vars[v].kind == VarKind::Local &&
                       fn_.vars[v].containerKind == ContainerKind::None) {
                std::optional<int64_t> minV = fn_.vars[v].isUnsigned ? std::optional<int64_t>(0) : std::nullopt;
                std::optional<int64_t> maxV = fn_.vars[v].isBool ? std::optional<int64_t>(1) : std::nullopt;
                bb.stmts.push_back(Stmt{loc, AssignRangeStmt{v, minV, maxV}});
                invalidateAuxDependingOn(v, bb, loc);
            }
        }
    }

    const LambdaExpr* findLambdaExpr(const Expr* e) {
        while (e) {
            e = stripCasts(e);
            if (!e) return nullptr;
            if (const auto* le = dyn_cast<LambdaExpr>(e)) return le;
            if (const auto* cce = dyn_cast<CXXConstructExpr>(e)) {
                if (cce->getNumArgs() == 1) {
                    e = cce->getArg(0);
                    continue;
                }
            }
            break;
        }
        return nullptr;
    }

    // Evaluate a Clang Expr into a RelIR LinExpr, emitting statements & bounds checks as needed
    std::optional<LinExpr> evalExpr(const Expr* e, BasicBlock& bb) {
        if (!e) return std::nullopt;
        const Expr* orig = e;
        e = stripCasts(e);
        if (!e) return std::nullopt;

        auto cached = exprValues_.find(e);
        if (cached != exprValues_.end()) return cached->second;

        SourceLoc loc = makeSourceLoc(sm_, lo_, e->getExprLoc(), e);

        // Integer / Bool / Char literal
        if (const auto* il = dyn_cast<IntegerLiteral>(e)) {
            int64_t val = static_cast<int64_t>(il->getValue().getSExtValue());
            return LinExpr(val);
        }
        if (const auto* bl = dyn_cast<CXXBoolLiteralExpr>(e)) {
            return LinExpr(bl->getValue() ? 1 : 0);
        }
        if (const auto* cl = dyn_cast<CharacterLiteral>(e)) {
            return LinExpr(static_cast<int64_t>(cl->getValue()));
        }

        // Compile-time constant expression (e.g. constexpr N, sizeof)
        Expr::EvalResult evalRes;
        if (!isa<DeclRefExpr>(e) && !isa<ArraySubscriptExpr>(e) &&
            !isa<CXXOperatorCallExpr>(e) && !isa<CallExpr>(e) &&
            e->EvaluateAsInt(evalRes, ctx_)) {
            return LinExpr(evalRes.Val.getInt().getSExtValue());
        }

        // Member field read on `this` (`this->n`, `this->cap`, etc.)
        if (const auto* me = dyn_cast<MemberExpr>(e)) {
            if (isa<CXXThisExpr>(stripCasts(me->getBase()))) {
                if (const auto* fd = dyn_cast<FieldDecl>(me->getMemberDecl())) {
                    if (isIntegerLike(fd->getType())) {
                        return LinExpr::var(resolveAlias(getOrRegisterDecl(fd)));
                    }
                }
            }
        }

        // Variable reference
        if (const auto* dre = dyn_cast<DeclRefExpr>(e)) {
            if (const auto* ecd = dyn_cast<EnumConstantDecl>(dre->getDecl())) {
                return LinExpr(ecd->getInitVal().getSExtValue());
            }
            if (const auto* vd = dyn_cast<VarDecl>(dre->getDecl())) {
                // Constexpr / const integer global or local with known constant init
                if (vd->isConstexpr() || (vd->getType().isConstQualified() && isIntegerLike(vd->getType()) && vd->hasInit())) {
                    if (const APValue* apv = vd->evaluateValue()) {
                        if (apv->isInt()) return LinExpr(apv->getInt().getSExtValue());
                    }
                }
                VarId id = resolveAlias(getOrRegisterDecl(vd));
                return LinExpr::var(id);
            }
        }

        // Unary operators
        if (const auto* uo = dyn_cast<UnaryOperator>(e)) {
            auto op = uo->getOpcode();
            if (op == UO_Plus) return evalExpr(uo->getSubExpr(), bb);
            if (op == UO_Minus) {
                if (auto sub = evalExpr(uo->getSubExpr(), bb)) return -(*sub);
                return std::nullopt;
            }
            if (op == UO_PreInc || op == UO_PreDec || op == UO_PostInc || op == UO_PostDec) {
                return emitIncDec(uo, bb);
            }
            if (op == UO_Deref) {
                // Evaluate subexpression so any subscript inside (*dp[prev]) is checked!
                evalExpr(uo->getSubExpr(), bb);
                return std::nullopt;
            }
            if (op == UO_LNot) {
                if (auto cond = evalCondition(uo->getSubExpr(), bb)) {
                    VarId t = makeTemp("_not");
                    bb.stmts.push_back(Stmt{loc, AssignRangeStmt{t, 0, 1}});
                    boolVarCond_[t] = cond->negated();
                    exprValues_[e] = LinExpr::var(t);
                    return LinExpr::var(t);
                }
            }
            return std::nullopt;
        }

        // Binary operators
        if (const auto* bo = dyn_cast<BinaryOperator>(e)) {
            if (bo->isAssignmentOp()) {
                return emitAssignment(bo, bb);
            }
            auto op = bo->getOpcode();
            if (op == BO_Add || op == BO_Sub) {
                auto l = evalExpr(bo->getLHS(), bb);
                auto r = evalExpr(bo->getRHS(), bb);
                if (l && r) {
                    LinExpr res = (op == BO_Add) ? (*l + *r) : (*l - *r);
                    // If this forms a 2-var sum that matches a tracked aux sum, expose it
                    return res;
                }
                return std::nullopt;
            }
            if (op == BO_Mul) {
                auto l = evalExpr(bo->getLHS(), bb);
                auto r = evalExpr(bo->getRHS(), bb);
                if (l && r) {
                    if (l->isConstant()) return (*r) * l->constant;
                    if (r->isConstant()) return (*l) * r->constant;
                    VarId t = makeTemp("_mul");
                    bb.stmts.push_back(Stmt{loc, AssignBinaryStmt{t, AssignBinaryStmt::Op::Mul, *l, *r}});
                    exprValues_[e] = LinExpr::var(t);
                    return LinExpr::var(t);
                }
                return std::nullopt;
            }
            if (op == BO_Div || op == BO_Rem || op == BO_And || op == BO_Xor || op == BO_Shl || op == BO_Shr) {
                auto l = evalExpr(bo->getLHS(), bb);
                auto r = evalExpr(bo->getRHS(), bb);
                if (l && r) {
                    // Detect BIT lowbit idiom: `x & -x` or `(-x) & x`
                    if (op == BO_And) {
                        if (*l == -(*r) && l->asSingleVar()) {
                            VarId t = makeTemp("_lowbit");
                            bb.stmts.push_back(Stmt{loc, AssignBinaryStmt{t, AssignBinaryStmt::Op::LowBit, *l, *l}});
                            exprValues_[e] = LinExpr::var(t);
                            return LinExpr::var(t);
                        }
                    }
                    // Constant shift left -> exact linear scaling!
                    if (op == BO_Shl && r->isConstant() && r->constant >= 0 && r->constant < 10) {
                        return (*l) * (int64_t(1) << r->constant);
                    }
                    AssignBinaryStmt::Op bop = AssignBinaryStmt::Op::Div;
                    if (op == BO_Rem) bop = AssignBinaryStmt::Op::Mod;
                    else if (op == BO_And) bop = AssignBinaryStmt::Op::BitAnd;
                    else if (op == BO_Xor) bop = AssignBinaryStmt::Op::BitXor;
                    else if (op == BO_Shl) bop = AssignBinaryStmt::Op::ShiftLeft;
                    else if (op == BO_Shr) bop = AssignBinaryStmt::Op::ShiftRight;
                    VarId t = makeTemp("_bin");
                    bb.stmts.push_back(Stmt{loc, AssignBinaryStmt{t, bop, *l, *r}});
                    exprValues_[e] = LinExpr::var(t);
                    return LinExpr::var(t);
                }
                return std::nullopt;
            }
            if (bo->isComparisonOp()) {
                if (auto cond = evalCondition(bo, bb)) {
                    VarId t = makeTemp("_cmp");
                    bb.stmts.push_back(Stmt{loc, AssignRangeStmt{t, 0, 1}});
                    boolVarCond_[t] = *cond;
                    exprValues_[e] = LinExpr::var(t);
                    return LinExpr::var(t);
                }
            }
            return std::nullopt;
        }

        // Raw array / pointer subscript `base[idx]`
        if (const auto* ase = dyn_cast<ArraySubscriptExpr>(e)) {
            return emitArraySubscript(ase, bb);
        }

        // Overloaded operator calls (`v[i]`, `a = b`, etc.)
        if (const auto* oce = dyn_cast<CXXOperatorCallExpr>(e)) {
            return emitOperatorCall(oce, bb);
        }

        // Member calls (`v.size()`, `v.at(i)`, `v.push_back(x)`, etc.)
        if (const auto* mce = dyn_cast<CXXMemberCallExpr>(e)) {
            return emitMemberCall(mce, bb);
        }

        // Regular function calls
        if (const auto* ce = dyn_cast<CallExpr>(e)) {
            return emitFunctionCall(ce, bb);
        }

        // Conditional operator `cond ? a : b` (already split in CFG when control-flow; fallback range)
        if (const auto* co = dyn_cast<ConditionalOperator>(e)) {
            evalExpr(co->getCond(), bb);
            evalExpr(co->getTrueExpr(), bb);
            evalExpr(co->getFalseExpr(), bb);
            return std::nullopt;
        }

        (void)orig;
        return std::nullopt;
    }

    std::optional<LinExpr> emitIncDec(const UnaryOperator* uo, BasicBlock& bb) {
        if (visitedSideEffects_.count(uo)) {
            auto it = exprValues_.find(uo);
            if (it != exprValues_.end()) return it->second;
            return std::nullopt;
        }
        visitedSideEffects_.insert(uo);
        SourceLoc loc = makeSourceLoc(sm_, lo_, uo->getOperatorLoc(), uo);

        const Expr* sub = stripCasts(uo->getSubExpr());
        const auto* dre = dyn_cast_or_null<DeclRefExpr>(sub);
        if (!dre) return std::nullopt;
        const auto* vd = dyn_cast<ValueDecl>(dre->getDecl());
        if (!vd) return std::nullopt;
        VarId v = resolveAlias(getOrRegisterDecl(vd));

        int64_t delta = (uo->getOpcode() == UO_PreInc || uo->getOpcode() == UO_PostInc) ? 1 : -1;
        bool isPost = (uo->getOpcode() == UO_PostInc || uo->getOpcode() == UO_PostDec);

        // Pointer increment/decrement adjusts ghost offset!
        auto git = fn_.containerGhosts.find(v);
        if (git != fn_.containerGhosts.end() && git->second.offsetVar != kInvalidVar) {
            VarId off = git->second.offsetVar;
            bb.stmts.push_back(Stmt{loc, AssignLinearStmt{off, LinExpr::var(off) + LinExpr(delta)}});
            return std::nullopt;
        }

        if (isPost) {
            VarId oldTmp = makeTemp("_old");
            bb.stmts.push_back(Stmt{loc, AssignLinearStmt{oldTmp, LinExpr::var(v)}});
            bb.stmts.push_back(Stmt{loc, AssignLinearStmt{v, LinExpr::var(v) + LinExpr(delta)}});
            invalidateAuxDependingOn(v, bb, loc);
            exprValues_[uo] = LinExpr::var(oldTmp);
            return LinExpr::var(oldTmp);
        } else {
            bb.stmts.push_back(Stmt{loc, AssignLinearStmt{v, LinExpr::var(v) + LinExpr(delta)}});
            invalidateAuxDependingOn(v, bb, loc);
            exprValues_[uo] = LinExpr::var(v);
            return LinExpr::var(v);
        }
    }

    std::optional<LinExpr> emitAssignment(const BinaryOperator* bo, BasicBlock& bb) {
        if (visitedSideEffects_.count(bo)) {
            auto it = exprValues_.find(bo);
            if (it != exprValues_.end()) return it->second;
            return std::nullopt;
        }
        visitedSideEffects_.insert(bo);
        SourceLoc loc = makeSourceLoc(sm_, lo_, bo->getOperatorLoc(), bo);

        const Expr* lhs = stripCasts(bo->getLHS());
        const Expr* rhs = bo->getRHS();

        // Always evaluate RHS first (emits any bounds checks / calls on RHS)
        auto rhsVal = evalExpr(rhs, bb);

        // If LHS is a subscript (e.g. a[i] = val or (*dp[prev])[0] = ...), emit its bounds check!
        if (isa<ArraySubscriptExpr>(lhs) || isa<CXXOperatorCallExpr>(lhs) || isa<UnaryOperator>(lhs)) {
            evalExpr(lhs, bb);
            return rhsVal;
        }

        const auto* dre = dyn_cast<DeclRefExpr>(lhs);
        if (!dre) return rhsVal;
        const auto* vd = dyn_cast<ValueDecl>(dre->getDecl());
        if (!vd) return rhsVal;
        VarId dst = resolveAlias(getOrRegisterDecl(vd));

        auto op = bo->getOpcode();
        if (op == BO_Assign) {
            // Check pointer arithmetic assignment p = q + k
            if (fn_.vars[dst].containerKind == ContainerKind::HeapPointer) {
                emitPointerInit(dst, rhs, bb, loc);
                return std::nullopt;
            }
            if (rhsVal) {
                // Propagate boolVarCond if assigning boolean expression
                if (fn_.vars[dst].isBool) {
                    if (auto sv = rhsVal->asSingleVar(); sv && boolVarCond_.count(*sv)) {
                        boolVarCond_[dst] = boolVarCond_[*sv];
                    } else if (rhsVal->isConstant()) {
                        boolVarCond_.erase(dst);
                    }
                }
                LinExpr lifted = liftThreeVarIfHelpful(*rhsVal, bb, loc);
                bb.stmts.push_back(Stmt{loc, AssignLinearStmt{dst, lifted}});
            } else {
                std::optional<int64_t> minV = fn_.vars[dst].isUnsigned ? std::optional<int64_t>(0) : std::nullopt;
                std::optional<int64_t> maxV = fn_.vars[dst].isBool ? std::optional<int64_t>(1) : std::nullopt;
                bb.stmts.push_back(Stmt{loc, AssignRangeStmt{dst, minV, maxV}});
            }
            invalidateAuxDependingOn(dst, bb, loc);
            exprValues_[bo] = LinExpr::var(dst);
            return LinExpr::var(dst);
        }

        // Compound assignments (+=, -=, *=, /=, %=, >>=, <<=)
        if (!rhsVal) {
            bb.stmts.push_back(Stmt{loc, AssignRangeStmt{dst, std::nullopt, std::nullopt}});
            invalidateAuxDependingOn(dst, bb, loc);
            return LinExpr::var(dst);
        }
        if (op == BO_AddAssign) {
            bb.stmts.push_back(Stmt{loc, AssignLinearStmt{dst, LinExpr::var(dst) + *rhsVal}});
        } else if (op == BO_SubAssign) {
            bb.stmts.push_back(Stmt{loc, AssignLinearStmt{dst, LinExpr::var(dst) - *rhsVal}});
        } else if (op == BO_MulAssign) {
            if (rhsVal->isConstant()) {
                bb.stmts.push_back(Stmt{loc, AssignLinearStmt{dst, LinExpr::var(dst) * rhsVal->constant}});
            } else {
                bb.stmts.push_back(Stmt{loc, AssignBinaryStmt{dst, AssignBinaryStmt::Op::Mul, LinExpr::var(dst), *rhsVal}});
            }
        } else if (op == BO_ShlAssign) {
            bb.stmts.push_back(Stmt{loc, AssignBinaryStmt{dst, AssignBinaryStmt::Op::ShiftLeft, LinExpr::var(dst), *rhsVal}});
        } else if (op == BO_ShrAssign) {
            bb.stmts.push_back(Stmt{loc, AssignBinaryStmt{dst, AssignBinaryStmt::Op::ShiftRight, LinExpr::var(dst), *rhsVal}});
        } else if (op == BO_DivAssign) {
            bb.stmts.push_back(Stmt{loc, AssignBinaryStmt{dst, AssignBinaryStmt::Op::Div, LinExpr::var(dst), *rhsVal}});
        } else if (op == BO_RemAssign) {
            bb.stmts.push_back(Stmt{loc, AssignBinaryStmt{dst, AssignBinaryStmt::Op::Mod, LinExpr::var(dst), *rhsVal}});
        } else {
            bb.stmts.push_back(Stmt{loc, AssignRangeStmt{dst, std::nullopt, std::nullopt}});
        }
        invalidateAuxDependingOn(dst, bb, loc);
        exprValues_[bo] = LinExpr::var(dst);
        return LinExpr::var(dst);
    }

    std::optional<LinExpr> emitArraySubscript(const ArraySubscriptExpr* ase, BasicBlock& bb) {
        if (emittedChecks_.count(ase)) {
            auto it = exprValues_.find(ase);
            if (it != exprValues_.end()) return it->second;
            return std::nullopt;
        }
        emittedChecks_.insert(ase);
        SourceLoc loc = makeSourceLoc(sm_, lo_, ase->getExprLoc(), ase);

        const Expr* base = stripCasts(ase->getBase());
        auto idxOpt = evalExpr(ase->getIdx(), bb);

        // Handle 2D raw array `a[i][j]`
        if (const auto* innerAse = dyn_cast<ArraySubscriptExpr>(base)) {
            evalExpr(innerAse, bb); // checks outer subscript `a[i]`
            VarId rootVar = extractContainerVar(innerAse->getBase());
            if (rootVar != kInvalidVar && idxOpt) {
                auto git = fn_.containerGhosts.find(rootVar);
                if (git != fn_.containerGhosts.end() && git->second.innerLenVar != kInvalidVar) {
                    CheckBoundsStmt chk;
                    chk.checkId = nextCheckId_++;
                    chk.loc = loc;
                    chk.kind = CheckKind::ArraySubscript;
                    chk.containerName = fn_.vars[rootVar].name;
                    chk.exprText = getExprText(sm_, lo_, ase);
                    chk.indexExpr = liftThreeVarIfHelpful(*idxOpt, bb, loc);
                    chk.lengthExpr = LinExpr::var(git->second.innerLenVar);
                    bb.stmts.push_back(Stmt{loc, chk});
                }
            }
            return std::nullopt;
        }

        VarId baseVar = extractContainerVar(base);
        if (baseVar != kInvalidVar && idxOpt) {
            auto git = fn_.containerGhosts.find(baseVar);
            if (git != fn_.containerGhosts.end()) {
                VarId lenVar = ContainerModel::primaryLengthVar(git->second);
                if (lenVar != kInvalidVar) {
                    CheckBoundsStmt chk;
                    chk.checkId = nextCheckId_++;
                    chk.loc = loc;
                    chk.kind = (git->second.kind == ContainerKind::HeapPointer)
                                   ? CheckKind::PtrOffset
                                   : CheckKind::ArraySubscript;
                    chk.containerName = fn_.vars[baseVar].name;
                    chk.exprText = getExprText(sm_, lo_, ase);
                    LinExpr effIdx = *idxOpt;
                    if (git->second.offsetVar != kInvalidVar) {
                        effIdx = effIdx + LinExpr::var(git->second.offsetVar);
                    }
                    chk.indexExpr = liftThreeVarIfHelpful(effIdx, bb, loc);
                    chk.lengthExpr = LinExpr::var(lenVar);
                    bb.stmts.push_back(Stmt{loc, chk});
                }
            }
            // If this is a small constant array (e.g., dx[4] = {-1, 1, 0, 0}), return its element range!
            if (fn_.vars[baseVar].hasConstElemBounds) {
                VarId t = makeTemp("_elem");
                bb.stmts.push_back(Stmt{loc, AssignRangeStmt{t, fn_.vars[baseVar].constElemMin,
                                                             fn_.vars[baseVar].constElemMax}});
                exprValues_[ase] = LinExpr::var(t);
                return LinExpr::var(t);
            }
        }
        return std::nullopt;
    }

    std::optional<LinExpr> emitOperatorCall(const CXXOperatorCallExpr* oce, BasicBlock& bb) {
        if (emittedChecks_.count(oce)) {
            auto it = exprValues_.find(oce);
            if (it != exprValues_.end()) return it->second;
            return std::nullopt;
        }
        emittedChecks_.insert(oce);
        SourceLoc loc = makeSourceLoc(sm_, lo_, oce->getExprLoc(), oce);

        if (oce->getOperator() == OO_Subscript && oce->getNumArgs() >= 2) {
            const Expr* base = stripCasts(oce->getArg(0));
            auto idxOpt = evalExpr(oce->getArg(1), bb);

            // Handle `(*dp[prev])[0]` where base is UnaryOperator `*` on an ArraySubscriptExpr!
            if (const auto* uo = dyn_cast<UnaryOperator>(base); uo && uo->getOpcode() == UO_Deref) {
                evalExpr(uo->getSubExpr(), bb);
                return std::nullopt;
            }

            // Handle 2D `grid[i][j]` where base is another CXXOperatorCallExpr `grid[i]`
            if (const auto* innerOce = dyn_cast<CXXOperatorCallExpr>(base);
                innerOce && innerOce->getOperator() == OO_Subscript && innerOce->getNumArgs() >= 2) {
                evalExpr(innerOce, bb); // checks outer `grid[i]`
                VarId rootVar = extractContainerVar(innerOce->getArg(0));
                if (rootVar != kInvalidVar && idxOpt) {
                    auto git = fn_.containerGhosts.find(rootVar);
                    if (git != fn_.containerGhosts.end() && git->second.innerLenVar != kInvalidVar) {
                        CheckBoundsStmt chk;
                        chk.checkId = nextCheckId_++;
                        chk.loc = loc;
                        chk.kind = CheckKind::VectorSubscript;
                        chk.containerName = fn_.vars[rootVar].name;
                        chk.exprText = getExprText(sm_, lo_, oce);
                        chk.indexExpr = liftThreeVarIfHelpful(*idxOpt, bb, loc);
                        chk.lengthExpr = LinExpr::var(git->second.innerLenVar);
                        bb.stmts.push_back(Stmt{loc, chk});
                    }
                }
                return std::nullopt;
            }

            VarId baseVar = extractContainerVar(base);
            if (baseVar != kInvalidVar && idxOpt) {
                auto git = fn_.containerGhosts.find(baseVar);
                if (git != fn_.containerGhosts.end()) {
                    VarId lenVar = ContainerModel::primaryLengthVar(git->second);
                    if (lenVar != kInvalidVar) {
                        CheckBoundsStmt chk;
                        chk.checkId = nextCheckId_++;
                        chk.loc = loc;
                        chk.kind = (git->second.kind == ContainerKind::StdSpan)
                                       ? CheckKind::SpanSubscript
                                       : ((git->second.kind == ContainerKind::StdString ||
                                           git->second.kind == ContainerKind::StdStringView)
                                              ? CheckKind::StringSubscript
                                              : CheckKind::VectorSubscript);
                        chk.containerName = fn_.vars[baseVar].name;
                        chk.exprText = getExprText(sm_, lo_, oce);
                        chk.indexExpr = liftThreeVarIfHelpful(*idxOpt, bb, loc);
                        chk.lengthExpr = LinExpr::var(lenVar);
                        if (git->second.sawReserveWithoutResize) {
                            chk.hintTag = "reserve_without_resize";
                        }
                        bb.stmts.push_back(Stmt{loc, chk});
                    }
                }
            }
            return std::nullopt;
        }

        // Container copy assignment `dst = src`
        if (oce->getOperator() == OO_Equal && oce->getNumArgs() >= 2) {
            VarId dstVar = extractContainerVar(oce->getArg(0));
            VarId srcVar = extractContainerVar(oce->getArg(1));
            if (dstVar != kInvalidVar && srcVar != kInvalidVar) {
                auto dgit = fn_.containerGhosts.find(dstVar);
                auto sgit = fn_.containerGhosts.find(srcVar);
                if (dgit != fn_.containerGhosts.end() && sgit != fn_.containerGhosts.end()) {
                    VarId dlen = ContainerModel::primaryLengthVar(dgit->second);
                    VarId slen = ContainerModel::primaryLengthVar(sgit->second);
                    if (dlen != kInvalidVar && slen != kInvalidVar) {
                        bb.stmts.push_back(Stmt{loc, AssignLinearStmt{dlen, LinExpr::var(slen)}});
                    }
                }
            }
            return std::nullopt;
        }

        // Lambda closure invocation (`dfs(dfs, 0)` or `[&]() { ... }()`)
        if (oce->getOperator() == OO_Call && oce->getNumArgs() >= 1) {
            for (unsigned i = 1; i < oce->getNumArgs(); ++i) evalExpr(oce->getArg(i), bb);
            const Expr* calleeObj = stripCasts(oce->getArg(0));
            if (const LambdaExpr* le = findLambdaExpr(calleeObj)) {
                std::vector<VarId> caps;
                for (const auto& cap : le->captures()) {
                    if (cap.capturesVariable() && cap.getCaptureKind() == LCK_ByRef) {
                        if (const auto* cvd = dyn_cast_or_null<ValueDecl>(cap.getCapturedVar())) {
                            caps.push_back(resolveAlias(getOrRegisterDecl(cvd)));
                        }
                    }
                }
                havocLambdaRefCaptures(caps, le->getCaptureDefault() == LCD_ByRef, bb, loc);
            } else {
                VarId closureVar = extractContainerVar(calleeObj);
                if (closureVar != kInvalidVar) {
                    auto it = lambdaRefCaptures_.find(closureVar);
                    bool defRef = lambdaHasDefaultRefCapture_.count(closureVar) > 0;
                    if (it != lambdaRefCaptures_.end() || defRef) {
                        static const std::vector<VarId> kEmpty;
                        havocLambdaRefCaptures(it != lambdaRefCaptures_.end() ? it->second : kEmpty,
                                               defRef, bb, loc);
                    }
                }
            }
            return std::nullopt;
        }

        // Evaluate arguments for any nested side effects / checks
        for (unsigned i = 0; i < oce->getNumArgs(); ++i) evalExpr(oce->getArg(i), bb);
        return std::nullopt;
    }

    std::optional<LinExpr> emitMemberCall(const CXXMemberCallExpr* mce, BasicBlock& bb) {
        const CXXMethodDecl* md = mce->getMethodDecl();
        if (!md) return std::nullopt;
        std::string mname = md->getNameAsString();

        // Read-only container queries: never suppress re-evaluation!
        const Expr* objExpr = stripCasts(mce->getImplicitObjectArgument());
        if (mname == "size" || mname == "length" || mname == "capacity" || mname == "empty") {
            VarId bv = extractContainerVar(objExpr);
            if (bv != kInvalidVar) {
                auto git = fn_.containerGhosts.find(bv);
                if (git != fn_.containerGhosts.end()) {
                    VarId lenVar = ContainerModel::primaryLengthVar(git->second);
                    if ((mname == "size" || mname == "length") && lenVar != kInvalidVar) {
                        LinExpr res = LinExpr::var(lenVar);
                        exprValues_[mce] = res;
                        return res;
                    }
                    if (mname == "capacity" && git->second.capVar != kInvalidVar) {
                        LinExpr res = LinExpr::var(git->second.capVar);
                        exprValues_[mce] = res;
                        return res;
                    }
                    if (mname == "empty" && lenVar != kInvalidVar) {
                        if (auto it = exprValues_.find(mce); it != exprValues_.end()) return it->second;
                        SourceLoc loc = makeSourceLoc(sm_, lo_, mce->getExprLoc(), mce);
                        VarId t = makeTemp("_empty");
                        bb.stmts.push_back(Stmt{loc, AssignRangeStmt{t, 0, 1}});
                        boolVarCond_[t] = Condition{LinExpr::var(lenVar), CmpOp::EQ, std::nullopt};
                        exprValues_[mce] = LinExpr::var(t);
                        return LinExpr::var(t);
                    }
                }
            }
        }

        if (emittedChecks_.count(mce)) {
            auto it = exprValues_.find(mce);
            if (it != exprValues_.end()) return it->second;
            return std::nullopt;
        }
        emittedChecks_.insert(mce);
        SourceLoc loc = makeSourceLoc(sm_, lo_, mce->getExprLoc(), mce);

        // Handle 2D `grid.at(i).at(j)`
        if (mname == "at" && mce->getNumArgs() >= 1) {
            auto idxOpt = evalExpr(mce->getArg(0), bb);
            if (const auto* innerMce = dyn_cast_or_null<CXXMemberCallExpr>(objExpr);
                innerMce && innerMce->getMethodDecl() && innerMce->getMethodDecl()->getNameAsString() == "at") {
                evalExpr(innerMce, bb);
                VarId rootVar = extractContainerVar(innerMce->getImplicitObjectArgument());
                if (rootVar != kInvalidVar && idxOpt) {
                    auto git = fn_.containerGhosts.find(rootVar);
                    if (git != fn_.containerGhosts.end() && git->second.innerLenVar != kInvalidVar) {
                        CheckBoundsStmt chk;
                        chk.checkId = nextCheckId_++;
                        chk.loc = loc;
                        chk.kind = CheckKind::VectorAt;
                        chk.containerName = fn_.vars[rootVar].name;
                        chk.exprText = getExprText(sm_, lo_, mce);
                        chk.indexExpr = liftThreeVarIfHelpful(*idxOpt, bb, loc);
                        chk.lengthExpr = LinExpr::var(git->second.innerLenVar);
                        chk.isRedundantCheckCandidate = true;
                        bb.stmts.push_back(Stmt{loc, chk});
                    }
                }
                return std::nullopt;
            }
            VarId baseVar = extractContainerVar(objExpr);
            if (baseVar != kInvalidVar && idxOpt) {
                auto git = fn_.containerGhosts.find(baseVar);
                if (git != fn_.containerGhosts.end()) {
                    VarId lenVar = ContainerModel::primaryLengthVar(git->second);
                    if (lenVar != kInvalidVar) {
                        CheckBoundsStmt chk;
                        chk.checkId = nextCheckId_++;
                        chk.loc = loc;
                        chk.kind = CheckKind::VectorAt;
                        chk.containerName = fn_.vars[baseVar].name;
                        chk.exprText = getExprText(sm_, lo_, mce);
                        chk.indexExpr = liftThreeVarIfHelpful(*idxOpt, bb, loc);
                        chk.lengthExpr = LinExpr::var(lenVar);
                        chk.isRedundantCheckCandidate = true;
                        if (git->second.sawReserveWithoutResize) {
                            chk.hintTag = "reserve_without_resize";
                        }
                        bb.stmts.push_back(Stmt{loc, chk});
                    }
                }
            }
            return std::nullopt;
        }

        VarId baseVar = extractContainerVar(objExpr);
        if (baseVar != kInvalidVar) {
            auto git = fn_.containerGhosts.find(baseVar);
            if (git != fn_.containerGhosts.end()) {
                VarId lenVar = ContainerModel::primaryLengthVar(git->second);
                if ((mname == "size" || mname == "length") && lenVar != kInvalidVar) {
                    return LinExpr::var(lenVar);
                }
                if (mname == "capacity" && git->second.capVar != kInvalidVar) {
                    return LinExpr::var(git->second.capVar);
                }
                if (mname == "empty" && lenVar != kInvalidVar) {
                    VarId t = makeTemp("_empty");
                    bb.stmts.push_back(Stmt{loc, AssignRangeStmt{t, 0, 1}});
                    boolVarCond_[t] = Condition{LinExpr::var(lenVar), CmpOp::EQ, std::nullopt};
                    exprValues_[mce] = LinExpr::var(t);
                    return LinExpr::var(t);
                }
                if (mname == "front" && lenVar != kInvalidVar) {
                    CheckBoundsStmt chk;
                    chk.checkId = nextCheckId_++;
                    chk.loc = loc;
                    chk.kind = CheckKind::VectorSubscript;
                    chk.containerName = fn_.vars[baseVar].name;
                    chk.exprText = getExprText(sm_, lo_, mce);
                    chk.indexExpr = LinExpr(0);
                    chk.lengthExpr = LinExpr::var(lenVar);
                    bb.stmts.push_back(Stmt{loc, chk});
                    return std::nullopt;
                }
                if (mname == "back" && lenVar != kInvalidVar) {
                    CheckBoundsStmt chk;
                    chk.checkId = nextCheckId_++;
                    chk.loc = loc;
                    chk.kind = CheckKind::VectorSubscript;
                    chk.containerName = fn_.vars[baseVar].name;
                    chk.exprText = getExprText(sm_, lo_, mce);
                    chk.indexExpr = LinExpr::var(lenVar) - LinExpr(1);
                    chk.lengthExpr = LinExpr::var(lenVar);
                    bb.stmts.push_back(Stmt{loc, chk});
                    return std::nullopt;
                }

                // Mutating methods (push_back, resize, reserve, clear, pop_back, ...)
                std::vector<LinExpr> argExprs;
                for (unsigned i = 0; i < mce->getNumArgs(); ++i) {
                    if (auto ae = evalExpr(mce->getArg(i), bb)) argExprs.push_back(*ae);
                }
                if (ContainerModel::emitMethodEffect(fn_, bb, loc, baseVar, mname, argExprs, nextCheckId_)) {
                    return std::nullopt;
                }
            }
        }

        // Evaluate arguments of unknown member calls
        for (unsigned i = 0; i < mce->getNumArgs(); ++i) evalExpr(mce->getArg(i), bb);
        return std::nullopt;
    }

    std::optional<LinExpr> emitFunctionCall(const CallExpr* ce, BasicBlock& bb) {
        if (visitedSideEffects_.count(ce)) {
            auto it = exprValues_.find(ce);
            if (it != exprValues_.end()) return it->second;
            return std::nullopt;
        }
        visitedSideEffects_.insert(ce);
        SourceLoc loc = makeSourceLoc(sm_, lo_, ce->getExprLoc(), ce);

        const FunctionDecl* callee = ce->getDirectCallee();
        if (!callee) {
            for (unsigned i = 0; i < ce->getNumArgs(); ++i) evalExpr(ce->getArg(i), bb);
            return std::nullopt;
        }
        std::string cname = callee->getNameAsString();

        // Recognize std::min / std::max / std::swap cleanly!
        if (cname == "min" && ce->getNumArgs() == 2) {
            auto a = evalExpr(ce->getArg(0), bb);
            auto b = evalExpr(ce->getArg(1), bb);
            if (a && b) {
                VarId t = makeTemp("_min");
                bb.stmts.push_back(Stmt{loc, AssignRangeStmt{t, std::nullopt, std::nullopt}});
                bb.stmts.push_back(Stmt{loc, AssumeStmt{Condition{LinExpr::var(t) - *a, CmpOp::LE, std::nullopt}}});
                bb.stmts.push_back(Stmt{loc, AssumeStmt{Condition{LinExpr::var(t) - *b, CmpOp::LE, std::nullopt}}});
                exprValues_[ce] = LinExpr::var(t);
                return LinExpr::var(t);
            }
        }
        if (cname == "max" && ce->getNumArgs() == 2) {
            auto a = evalExpr(ce->getArg(0), bb);
            auto b = evalExpr(ce->getArg(1), bb);
            if (a && b) {
                VarId t = makeTemp("_max");
                bb.stmts.push_back(Stmt{loc, AssignRangeStmt{t, std::nullopt, std::nullopt}});
                bb.stmts.push_back(Stmt{loc, AssumeStmt{Condition{LinExpr::var(t) - *a, CmpOp::GE, std::nullopt}}});
                bb.stmts.push_back(Stmt{loc, AssumeStmt{Condition{LinExpr::var(t) - *b, CmpOp::GE, std::nullopt}}});
                exprValues_[ce] = LinExpr::var(t);
                return LinExpr::var(t);
            }
        }
        if (cname == "swap" && ce->getNumArgs() == 2) {
            evalExpr(ce->getArg(0), bb);
            evalExpr(ce->getArg(1), bb);
            return std::nullopt;
        }

        // User-defined function call: emit CallStmt for interprocedural summary instantiation!
        CallStmt call;
        call.loc = loc;
        call.calleeName = callee->getQualifiedNameAsString();
        if (call.calleeName.empty()) call.calleeName = cname;

        for (unsigned i = 0; i < ce->getNumArgs(); ++i) {
            const Expr* arg = ce->getArg(i);
            CallArgBinding binding;
            if (i < callee->getNumParams()) {
                QualType pt = callee->getParamDecl(i)->getType();
                binding.isRef = pt->isReferenceType() && !pt.getNonReferenceType().isConstQualified();
            }
            VarId cvar = extractContainerVar(arg);
            if (cvar != kInvalidVar) {
                binding.callerVar = cvar;
                auto git = fn_.containerGhosts.find(cvar);
                if (git != fn_.containerGhosts.end()) {
                    binding.callerGhostSize = git->second.sizeVar;
                    binding.callerGhostCap = git->second.capVar;
                    binding.callerGhostLen = git->second.lenVar;
                    binding.callerGhostAlloc = git->second.allocVar;
                    binding.callerGhostOffset = git->second.offsetVar;
                }
            }
            if (auto aval = evalExpr(arg, bb)) {
                binding.callerExpr = *aval;
                if (auto sv = aval->asSingleVar(); sv && binding.callerVar == kInvalidVar) {
                    binding.callerVar = *sv;
                }
            }
            call.args.push_back(std::move(binding));
        }

        if (isIntegerLike(ce->getType())) {
            call.retDst = makeTemp("_callret");
            fn_.vars[call.retDst].isUnsigned = ce->getType()->isUnsignedIntegerType();
            fn_.vars[call.retDst].isBool = ce->getType()->isBooleanType();
            bb.stmts.push_back(Stmt{loc, call});
            exprValues_[ce] = LinExpr::var(call.retDst);
            return LinExpr::var(call.retDst);
        } else {
            bb.stmts.push_back(Stmt{loc, call});
            return std::nullopt;
        }
    }

    void emitPointerInit(VarId dst, const Expr* init, BasicBlock& bb, const SourceLoc& loc) {
        init = stripCasts(init);
        if (!init) return;
        auto& g = ContainerModel::ensureGhosts(fn_, dst, fn_.vars[dst].name, ContainerKind::HeapPointer);
        // `new T[n]`
        if (const auto* ne = dyn_cast<CXXNewExpr>(init)) {
            if (ne->isArray() && ne->getArraySize()) {
                if (auto sz = evalExpr(*ne->getArraySize(), bb)) {
                    ContainerModel::emitConstruct(fn_, bb, loc, dst, *sz);
                    return;
                }
            }
            ContainerModel::emitConstruct(fn_, bb, loc, dst, LinExpr(1));
            return;
        }
        // `malloc(n * sizeof(T))`
        if (const auto* ce = dyn_cast<CallExpr>(init)) {
            if (const FunctionDecl* cal = ce->getDirectCallee();
                cal && (cal->getNameAsString() == "malloc" || cal->getNameAsString() == "calloc")) {
                if (cal->getNameAsString() == "calloc" && ce->getNumArgs() >= 2) {
                    if (auto cnt = evalExpr(ce->getArg(0), bb)) {
                        ContainerModel::emitConstruct(fn_, bb, loc, dst, *cnt);
                        return;
                    }
                }
                if (ce->getNumArgs() >= 1) {
                    const Expr* szArg = stripCasts(ce->getArg(0));
                    // Detect `n * sizeof(T)`
                    if (const auto* bo = dyn_cast<BinaryOperator>(szArg); bo && bo->getOpcode() == BO_Mul) {
                        if (isa<UnaryExprOrTypeTraitExpr>(stripCasts(bo->getRHS()))) {
                            if (auto n = evalExpr(bo->getLHS(), bb)) {
                                ContainerModel::emitConstruct(fn_, bb, loc, dst, *n);
                                return;
                            }
                        }
                        if (isa<UnaryExprOrTypeTraitExpr>(stripCasts(bo->getLHS()))) {
                            if (auto n = evalExpr(bo->getRHS(), bb)) {
                                ContainerModel::emitConstruct(fn_, bb, loc, dst, *n);
                                return;
                            }
                        }
                    }
                    if (auto bytes = evalExpr(szArg, bb)) {
                        ContainerModel::emitConstruct(fn_, bb, loc, dst, *bytes);
                        return;
                    }
                }
            }
        }
        // `p = q + k` or `p = arr + k`
        if (const auto* bo = dyn_cast<BinaryOperator>(init);
            bo && (bo->getOpcode() == BO_Add || bo->getOpcode() == BO_Sub)) {
            VarId baseV = extractContainerVar(bo->getLHS());
            auto off = evalExpr(bo->getRHS(), bb);
            if (baseV != kInvalidVar && off) {
                auto bgit = fn_.containerGhosts.find(baseV);
                if (bgit != fn_.containerGhosts.end()) {
                    VarId blen = ContainerModel::primaryLengthVar(bgit->second);
                    if (blen != kInvalidVar) {
                        bb.stmts.push_back(Stmt{loc, AssignLinearStmt{g.allocVar, LinExpr::var(blen)}});
                        LinExpr baseOff = (bgit->second.offsetVar != kInvalidVar)
                                              ? LinExpr::var(bgit->second.offsetVar)
                                              : LinExpr(0);
                        LinExpr newOff = (bo->getOpcode() == BO_Add) ? (baseOff + *off) : (baseOff - *off);
                        bb.stmts.push_back(Stmt{loc, AssignLinearStmt{g.offsetVar, newOff}});
                        return;
                    }
                }
            }
        }
        // `p = arr` or `p = v.data()`
        if (const auto* mce = dyn_cast<CXXMemberCallExpr>(init);
            mce && mce->getMethodDecl() && mce->getMethodDecl()->getNameAsString() == "data") {
            VarId baseV = extractContainerVar(mce->getImplicitObjectArgument());
            if (baseV != kInvalidVar && fn_.containerGhosts.count(baseV)) {
                VarId blen = ContainerModel::primaryLengthVar(fn_.containerGhosts[baseV]);
                if (blen != kInvalidVar) {
                    bb.stmts.push_back(Stmt{loc, AssignLinearStmt{g.allocVar, LinExpr::var(blen)}});
                    bb.stmts.push_back(Stmt{loc, AssignLinearStmt{g.offsetVar, LinExpr(0)}});
                    return;
                }
            }
        }
        VarId baseV = extractContainerVar(init);
        if (baseV != kInvalidVar && fn_.containerGhosts.count(baseV)) {
            VarId blen = ContainerModel::primaryLengthVar(fn_.containerGhosts[baseV]);
            if (blen != kInvalidVar) {
                bb.stmts.push_back(Stmt{loc, AssignLinearStmt{g.allocVar, LinExpr::var(blen)}});
                VarId boff = fn_.containerGhosts[baseV].offsetVar;
                bb.stmts.push_back(Stmt{loc, AssignLinearStmt{g.offsetVar,
                                                              boff != kInvalidVar ? LinExpr::var(boff) : LinExpr(0)}});
            }
        }
    }

    void emitVarDecl(const VarDecl* vd, BasicBlock& bb) {
        SourceLoc loc = makeSourceLoc(sm_, lo_, vd->getLocation());
        VarId id = getOrRegisterDecl(vd);
        const Expr* init = vd->getInit();

        // Reference aliasing (`auto& r = v;`)
        if (vd->getType()->isReferenceType() && init) {
            VarId target = extractContainerVar(init);
            if (target != kInvalidVar) {
                aliasTarget_[id] = target;
                return;
            }
        }

        // Lambda closure variable (`auto dfs = [&](...) { ... };`): record all by-ref captures!
        if (init) {
            if (const LambdaExpr* le = findLambdaExpr(init)) {
                std::vector<VarId> caps;
                for (const auto& cap : le->captures()) {
                    if (cap.capturesVariable() && cap.getCaptureKind() == LCK_ByRef) {
                        if (const auto* cvd = dyn_cast_or_null<ValueDecl>(cap.getCapturedVar())) {
                            caps.push_back(resolveAlias(getOrRegisterDecl(cvd)));
                        }
                    }
                }
                if (!caps.empty()) lambdaRefCaptures_[id] = std::move(caps);
                if (le->getCaptureDefault() == LCD_ByRef) lambdaHasDefaultRefCapture_.insert(id);
                return;
            }
        }

        // Container / array / pointer declaration
        ContainerKind ck = fn_.vars[id].containerKind;
        if (ck != ContainerKind::None) {
            if (ck == ContainerKind::HeapPointer) {
                if (init) emitPointerInit(id, init, bb, loc);
                else ContainerModel::emitConstruct(fn_, bb, loc, id, std::nullopt);
                return;
            }
            if (ck == ContainerKind::RawArray || ck == ContainerKind::StdArray) {
                ContainerModel::emitConstruct(fn_, bb, loc, id, std::nullopt);
                auto& g = fn_.containerGhosts[id];
                if (g.innerLenVar != kInvalidVar && fn_.vars[g.innerLenVar].fixedLength) {
                    bb.stmts.push_back(Stmt{loc, AssignLinearStmt{g.innerLenVar, LinExpr(*fn_.vars[g.innerLenVar].fixedLength)}});
                }
                // Detect small constant integer array initializer (e.g., dx[4] = {-1, 1, 0, 0})
                if (init) {
                    if (const auto* ile = dyn_cast<InitListExpr>(stripCasts(init))) {
                        bool allIntConst = (ile->getNumInits() > 0);
                        int64_t mn = INT64_MAX, mx = INT64_MIN;
                        for (unsigned i = 0; i < ile->getNumInits(); ++i) {
                            Expr::EvalResult er;
                            if (ile->getInit(i)->EvaluateAsInt(er, ctx_)) {
                                int64_t val = er.Val.getInt().getSExtValue();
                                mn = std::min(mn, val);
                                mx = std::max(mx, val);
                            } else {
                                allIntConst = false;
                                evalExpr(ile->getInit(i), bb);
                            }
                        }
                        if (allIntConst) {
                            fn_.vars[id].hasConstElemBounds = true;
                            fn_.vars[id].constElemMin = mn;
                            fn_.vars[id].constElemMax = mx;
                        }
                    }
                }
                return;
            }
            // STL container / view constructor
            if (!init) {
                ContainerModel::emitConstruct(fn_, bb, loc, id, LinExpr(0));
                return;
            }
            const Expr* stripped = stripCasts(init);
            if (const auto* cce = dyn_cast<CXXConstructExpr>(stripped)) {
                // Default constructor: vector<int> v; (or 1 defaulted allocator arg)
                bool isDefaultCtor = (cce->getNumArgs() == 0) ||
                                     (cce->getNumArgs() == 1 && isa<CXXDefaultArgExpr>(cce->getArg(0)));
                if (isDefaultCtor) {
                    ContainerModel::emitConstruct(fn_, bb, loc, id, LinExpr(0));
                    return;
                }
                // Copy/view constructor from another container: span s(v) or vector b(a)
                VarId otherC = extractContainerVar(cce->getArg(0));
                if (otherC != kInvalidVar && fn_.containerGhosts.count(otherC)) {
                    ContainerModel::emitConstruct(fn_, bb, loc, id, std::nullopt, true, otherC);
                    return;
                }
                // Initializer list constructor: vector<int> v{1, 2, 3}
                if (const auto* ilce = dyn_cast<CXXStdInitializerListExpr>(stripCasts(cce->getArg(0)))) {
                    if (const auto* ile = dyn_cast<InitListExpr>(stripCasts(ilce->getSubExpr()))) {
                        ContainerModel::emitConstruct(fn_, bb, loc, id, LinExpr(static_cast<int64_t>(ile->getNumInits())));
                        return;
                    }
                }
                // Size constructor: vector<int> v(n) or vector<int> v(n, val)
                if (isIntegerLike(cce->getArg(0)->getType())) {
                    if (auto sz = evalExpr(cce->getArg(0), bb)) {
                        ContainerModel::emitConstruct(fn_, bb, loc, id, *sz);
                        // Check 2D vector constructor: vector<vector<int>> dp(n, vector<int>(m))
                        if (cce->getNumArgs() >= 2 && fn_.containerGhosts[id].innerLenVar != kInvalidVar) {
                            const Expr* arg1 = stripCasts(cce->getArg(1));
                            if (const auto* fce = dyn_cast_or_null<CXXFunctionalCastExpr>(arg1)) {
                                arg1 = stripCasts(fce->getSubExpr());
                            }
                            if (const auto* innerCce = dyn_cast_or_null<CXXConstructExpr>(arg1)) {
                                if (innerCce->getNumArgs() >= 1 && isIntegerLike(innerCce->getArg(0)->getType())) {
                                    if (auto innerSz = evalExpr(innerCce->getArg(0), bb)) {
                                        bb.stmts.push_back(Stmt{loc, AssignLinearStmt{fn_.containerGhosts[id].innerLenVar, *innerSz}});
                                    }
                                }
                            }
                        }
                        return;
                    }
                }
            }
            // Copy/init from another container directly
            VarId otherC = extractContainerVar(stripped);
            if (otherC != kInvalidVar && fn_.containerGhosts.count(otherC)) {
                ContainerModel::emitConstruct(fn_, bb, loc, id, std::nullopt, true, otherC);
                return;
            }
            // Any other non-default initializer (e.g., returned from a function call, iterator range, etc.):
            // evaluate for side effects and soundly leave size as unknown [0, +inf]!
            evalExpr(init, bb);
            ContainerModel::emitConstruct(fn_, bb, loc, id, std::nullopt);
            return;
        }

        // Scalar variable declaration
        if (init) {
            if (auto val = evalExpr(init, bb)) {
                if (fn_.vars[id].isBool) {
                    if (auto sv = val->asSingleVar(); sv && boolVarCond_.count(*sv)) {
                        boolVarCond_[id] = boolVarCond_[*sv];
                    }
                }
                LinExpr lifted = liftThreeVarIfHelpful(*val, bb, loc);
                bb.stmts.push_back(Stmt{loc, AssignLinearStmt{id, lifted}});
                invalidateAuxDependingOn(id, bb, loc);
                return;
            }
        }
        std::optional<int64_t> minV = fn_.vars[id].isUnsigned ? std::optional<int64_t>(0) : std::nullopt;
        std::optional<int64_t> maxV = fn_.vars[id].isBool ? std::optional<int64_t>(1) : std::nullopt;
        bb.stmts.push_back(Stmt{loc, AssignRangeStmt{id, minV, maxV}});
    }

    std::optional<Condition> evalCondition(const Expr* e, BasicBlock& bb) {
        e = stripCasts(e);
        if (!e) return std::nullopt;
        // In Clang CFG, short-circuit && / || terminators evaluate the rightmost leaf at this block!
        while (const auto* lbo = dyn_cast<BinaryOperator>(e)) {
            if (lbo->getOpcode() == BO_LAnd || lbo->getOpcode() == BO_LOr) {
                e = stripCasts(lbo->getRHS());
                if (!e) return std::nullopt;
            } else {
                break;
            }
        }
        SourceLoc loc = makeSourceLoc(sm_, lo_, e->getExprLoc(), e);

        if (const auto* uo = dyn_cast<UnaryOperator>(e); uo && uo->getOpcode() == UO_LNot) {
            if (auto sub = evalCondition(uo->getSubExpr(), bb)) {
                return sub->negated();
            }
            return std::nullopt;
        }

        if (const auto* bo = dyn_cast<BinaryOperator>(e); bo && bo->isComparisonOp()) {
            auto l = evalExpr(bo->getLHS(), bb);
            auto r = evalExpr(bo->getRHS(), bb);
            if (!l || !r) return std::nullopt;
            LinExpr diff = liftThreeVarIfHelpful(*l - *r, bb, loc);
            CmpOp op = CmpOp::EQ;
            switch (bo->getOpcode()) {
                case BO_LT: op = CmpOp::LT; break;
                case BO_LE: op = CmpOp::LE; break;
                case BO_GT: op = CmpOp::GT; break;
                case BO_GE: op = CmpOp::GE; break;
                case BO_EQ: op = CmpOp::EQ; break;
                case BO_NE: op = CmpOp::NE; break;
                default: return std::nullopt;
            }
            return Condition{diff, op, std::nullopt};
        }

        // Member call `v.empty()`
        if (const auto* mce = dyn_cast<CXXMemberCallExpr>(e)) {
            if (const CXXMethodDecl* md = mce->getMethodDecl(); md && md->getNameAsString() == "empty") {
                VarId baseV = extractContainerVar(mce->getImplicitObjectArgument());
                if (baseV != kInvalidVar && fn_.containerGhosts.count(baseV)) {
                    VarId lenV = ContainerModel::primaryLengthVar(fn_.containerGhosts[baseV]);
                    if (lenV != kInvalidVar) {
                        return Condition{LinExpr::var(lenV), CmpOp::EQ, std::nullopt};
                    }
                }
            }
        }

        // Boolean or integer variable used directly as condition (`if (found)`)
        if (auto val = evalExpr(e, bb)) {
            if (auto sv = val->asSingleVar()) {
                Condition c{LinExpr::var(*sv), CmpOp::NE, *sv};
                return c;
            }
            return Condition{*val, CmpOp::NE, std::nullopt};
        }
        return std::nullopt;
    }

    // Detect explicit bounds guard `if (idx < v.size())` or `if (idx >= v.size())` for redundancy audit
    void maybeEmitExplicitBoundsGuard(const Expr* condExpr, BasicBlock& bb) {
        if (!opts_.auditExplicitGuards) return;
        condExpr = stripCasts(condExpr);
        const auto* bo = dyn_cast_or_null<BinaryOperator>(condExpr);
        if (!bo || (bo->getOpcode() != BO_LT && bo->getOpcode() != BO_GE)) return;

        // Check if RHS is `container.size()` or `container.length()`
        const Expr* rhs = stripCasts(bo->getRHS());
        const auto* mce = dyn_cast_or_null<CXXMemberCallExpr>(rhs);
        if (!mce || !mce->getMethodDecl()) return;
        std::string mname = mce->getMethodDecl()->getNameAsString();
        if (mname != "size" && mname != "length") return;
        VarId cvar = extractContainerVar(mce->getImplicitObjectArgument());
        if (cvar == kInvalidVar || !fn_.containerGhosts.count(cvar)) return;
        VarId lenVar = ContainerModel::primaryLengthVar(fn_.containerGhosts[cvar]);
        if (lenVar == kInvalidVar) return;

        auto idxOpt = evalExpr(bo->getLHS(), bb);
        if (!idxOpt) return;
        SourceLoc loc = makeSourceLoc(sm_, lo_, bo->getExprLoc(), bo);
        CheckBoundsStmt chk;
        chk.checkId = nextCheckId_++;
        chk.loc = loc;
        chk.kind = CheckKind::ExplicitGuard;
        chk.containerName = fn_.vars[cvar].name;
        chk.exprText = getExprText(sm_, lo_, bo);
        chk.indexExpr = *idxOpt;
        chk.lengthExpr = LinExpr::var(lenVar);
        chk.isRedundantCheckCandidate = true;
        bb.stmts.push_back(Stmt{loc, chk});
    }

    void translateBlock(const CFGBlock* cbb, BlockId bid) {
        BasicBlock& bb = fn_.blocks[bid];
        exprValues_.clear();
        visitedSideEffects_.clear();

        // Translate elements in execution order
        for (const CFGElement& elem : *cbb) {
            auto cs = elem.getAs<CFGStmt>();
            if (!cs) continue;
            const clang::Stmt* st = cs->getStmt();
            if (!st) continue;

            if (const auto* ds = dyn_cast<DeclStmt>(st)) {
                for (const Decl* d : ds->decls()) {
                    if (const auto* vd = dyn_cast<VarDecl>(d)) {
                        emitVarDecl(vd, bb);
                    }
                }
            } else if (const auto* rs = dyn_cast<clang::ReturnStmt>(st)) {
                SourceLoc loc = makeSourceLoc(sm_, lo_, rs->getReturnLoc(), rs);
                std::optional<LinExpr> rval;
                if (rs->getRetValue()) {
                    rval = evalExpr(rs->getRetValue(), bb);
                    if (rval && fn_.retVar != kInvalidVar) {
                        bb.stmts.push_back(Stmt{loc, AssignLinearStmt{fn_.retVar, *rval}});
                    }
                }
                bb.stmts.push_back(Stmt{loc, ReturnStmt{rval}});
            } else if (const auto* expr = dyn_cast<Expr>(st)) {
                // Only evaluate top-level side-effecting expressions or expressions needed by terminator
                if (isa<BinaryOperator>(expr) || isa<UnaryOperator>(expr) ||
                    isa<CallExpr>(expr) || isa<ArraySubscriptExpr>(expr) ||
                    isa<CXXOperatorCallExpr>(expr) || isa<CXXMemberCallExpr>(expr)) {
                    evalExpr(expr, bb);
                }
            }
        }

        // Translate terminator & outgoing CFG edges
        const clang::Stmt* term = cbb->getTerminatorStmt();
        const Expr* termCond = dyn_cast_or_null<Expr>(cbb->getTerminatorCondition(/*stripParens=*/true));

        std::vector<const CFGBlock*> succBlocks;
        for (const CFGBlock::AdjacentBlock& adj : cbb->succs()) {
            succBlocks.push_back(adj.getReachableBlock());
        }

        if (term && termCond && succBlocks.size() == 2) {
            // Check for explicit bounds guard on `if (i < v.size())` (only on IfStmt, not loop headers!)
            if (isa<IfStmt>(term)) {
                maybeEmitExplicitBoundsGuard(termCond, bb);
            }
            auto cond = evalCondition(termCond, bb);
            if (succBlocks[0]) {
                fn_.addEdge(bid, static_cast<BlockId>(succBlocks[0]->getBlockID()), cond, true);
            }
            if (succBlocks[1]) {
                std::optional<Condition> negCond = cond ? std::optional<Condition>(cond->negated()) : std::nullopt;
                fn_.addEdge(bid, static_cast<BlockId>(succBlocks[1]->getBlockID()), negCond, false);
            }
        } else {
            for (const CFGBlock* sb : succBlocks) {
                if (sb) {
                    fn_.addEdge(bid, static_cast<BlockId>(sb->getBlockID()), std::nullopt, true);
                }
            }
        }
    }
};

class RelBoundsASTVisitor : public RecursiveASTVisitor<RelBoundsASTVisitor> {
public:
    RelBoundsASTVisitor(ASTContext& ctx, IRProgram& prog, const FrontendOptions& opts,
                        uint32_t& nextCheckId)
        : ctx_(ctx), prog_(prog), opts_(opts), nextCheckId_(nextCheckId) {}

    bool VisitFunctionDecl(FunctionDecl* fd) {
        if (!fd || !fd->hasBody() || !fd->isThisDeclarationADefinition()) return true;
        if (fd->isImplicit() || fd->isDeleted() || fd->isDefaulted()) return true;
        if (fd->isTemplated() || fd->getDescribedFunctionTemplate()) return true;

        const SourceManager& sm = ctx_.getSourceManager();
        SourceLocation loc = sm.getExpansionLoc(fd->getLocation());
        if (loc.isInvalid()) return true;
        if (opts_.skipSystemHeaders && sm.isInSystemHeader(loc)) return true;

        FunctionTranslator translator(ctx_, fd, opts_, nextCheckId_);
        if (auto irFn = translator.translate()) {
            prog_.functions.push_back(std::move(*irFn));
        }
        return true;
    }

private:
    ASTContext& ctx_;
    IRProgram& prog_;
    const FrontendOptions& opts_;
    uint32_t& nextCheckId_;
};

class RelBoundsASTConsumer : public ASTConsumer {
public:
    RelBoundsASTConsumer(IRProgram& prog, const FrontendOptions& opts, uint32_t& nextCheckId)
        : prog_(prog), opts_(opts), nextCheckId_(nextCheckId) {}

    void HandleTranslationUnit(ASTContext& ctx) override {
        RelBoundsASTVisitor visitor(ctx, prog_, opts_, nextCheckId_);
        visitor.TraverseDecl(ctx.getTranslationUnitDecl());
    }

private:
    IRProgram& prog_;
    const FrontendOptions& opts_;
    uint32_t& nextCheckId_;
};

class RelBoundsFrontendAction : public ASTFrontendAction {
public:
    RelBoundsFrontendAction(IRProgram& prog, const FrontendOptions& opts, uint32_t& nextCheckId)
        : prog_(prog), opts_(opts), nextCheckId_(nextCheckId) {}

    std::unique_ptr<ASTConsumer> CreateASTConsumer(CompilerInstance& ci,
                                                   llvm::StringRef) override {
        return std::make_unique<RelBoundsASTConsumer>(prog_, opts_, nextCheckId_);
    }

private:
    IRProgram& prog_;
    const FrontendOptions& opts_;
    uint32_t& nextCheckId_;
};

class RelBoundsActionFactory : public clang::tooling::FrontendActionFactory {
public:
    RelBoundsActionFactory(IRProgram& prog, const FrontendOptions& opts, uint32_t& nextCheckId)
        : prog_(prog), opts_(opts), nextCheckId_(nextCheckId) {}

    std::unique_ptr<FrontendAction> create() override {
        return std::make_unique<RelBoundsFrontendAction>(prog_, opts_, nextCheckId_);
    }

private:
    IRProgram& prog_;
    const FrontendOptions& opts_;
    uint32_t& nextCheckId_;
};

} // namespace

bool runClangFrontend(clang::tooling::CompilationDatabase& compDb,
                      const std::vector<std::string>& sourcePaths,
                      IRProgram& outProgram,
                      const FrontendOptions& opts) {
    uint32_t nextCheckId = 1;
    clang::tooling::ClangTool tool(compDb, sourcePaths);
    RelBoundsActionFactory factory(outProgram, opts, nextCheckId);
    int rc = tool.run(&factory);
    outProgram.rebuildIndex();
    return rc == 0;
}

} // namespace relbounds
