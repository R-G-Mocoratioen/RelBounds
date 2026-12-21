#include "relbounds/ir/ContainerModel.h"

namespace relbounds {

ContainerKind ContainerModel::classifyTypeName(const std::string& qname) {
    if (qname.find("std::vector") != std::string::npos ||
        qname.find("std::__1::vector") != std::string::npos ||
        qname.find("std::__debug::vector") != std::string::npos) {
        return ContainerKind::StdVector;
    }
    if (qname.find("std::array") != std::string::npos ||
        qname.find("std::__1::array") != std::string::npos) {
        return ContainerKind::StdArray;
    }
    if (qname.find("std::span") != std::string::npos ||
        qname.find("std::__1::span") != std::string::npos) {
        return ContainerKind::StdSpan;
    }
    if (qname.find("std::basic_string_view") != std::string::npos ||
        qname.find("std::string_view") != std::string::npos ||
        qname.find("std::__1::basic_string_view") != std::string::npos) {
        return ContainerKind::StdStringView;
    }
    if (qname.find("std::basic_string") != std::string::npos ||
        qname.find("std::string") != std::string::npos ||
        qname.find("std::__cxx11::basic_string") != std::string::npos ||
        qname.find("std::__1::basic_string") != std::string::npos) {
        return ContainerKind::StdString;
    }
    return ContainerKind::None;
}

ContainerGhosts& ContainerModel::ensureGhosts(IRFunction& fn, VarId containerVar,
                                              const std::string& containerName,
                                              ContainerKind kind,
                                              std::optional<int64_t> fixedLen) {
    auto it = fn.containerGhosts.find(containerVar);
    if (it != fn.containerGhosts.end()) {
        return it->second;
    }
    ContainerGhosts g;
    g.kind = kind;
    switch (kind) {
        case ContainerKind::StdVector:
        case ContainerKind::StdString:
            g.sizeVar = fn.addVar("size(" + containerName + ")", VarKind::GhostSize,
                                  false, false, kind, containerVar);
            g.capVar = fn.addVar("cap(" + containerName + ")", VarKind::GhostCap,
                                 false, false, kind, containerVar);
            break;
        case ContainerKind::RawArray:
        case ContainerKind::StdArray:
            g.lenVar = fn.addVar("len(" + containerName + ")", VarKind::GhostLen,
                                 false, false, kind, containerVar);
            if (fixedLen) fn.vars[g.lenVar].fixedLength = fixedLen;
            break;
        case ContainerKind::StdSpan:
        case ContainerKind::StdStringView:
            g.lenVar = fn.addVar("len(" + containerName + ")", VarKind::GhostLen,
                                 false, false, kind, containerVar);
            if (fixedLen) fn.vars[g.lenVar].fixedLength = fixedLen;
            break;
        case ContainerKind::HeapPointer:
            g.allocVar = fn.addVar("alloc(" + containerName + ")", VarKind::GhostAlloc,
                                   false, false, kind, containerVar);
            g.offsetVar = fn.addVar("offset(" + containerName + ")", VarKind::GhostOffset,
                                    false, false, kind, containerVar);
            break;
        case ContainerKind::None:
            break;
    }
    auto [insIt, _] = fn.containerGhosts.emplace(containerVar, g);
    return insIt->second;
}

VarId ContainerModel::primaryLengthVar(const ContainerGhosts& g) {
    switch (g.kind) {
        case ContainerKind::StdVector:
        case ContainerKind::StdString:
            return g.sizeVar;
        case ContainerKind::RawArray:
        case ContainerKind::StdArray:
        case ContainerKind::StdSpan:
        case ContainerKind::StdStringView:
            return g.lenVar;
        case ContainerKind::HeapPointer:
            return g.allocVar;
        case ContainerKind::None:
            return kInvalidVar;
    }
    return kInvalidVar;
}

void ContainerModel::emitConstruct(IRFunction& fn, BasicBlock& bb, const SourceLoc& loc,
                                   VarId containerVar, const std::optional<LinExpr>& initialSize,
                                   bool isCopyFromOther, VarId otherContainer) {
    auto it = fn.containerGhosts.find(containerVar);
    if (it == fn.containerGhosts.end()) return;
    auto& g = it->second;

    if (isCopyFromOther && otherContainer != kInvalidVar) {
        auto oit = fn.containerGhosts.find(otherContainer);
        if (oit != fn.containerGhosts.end()) {
            VarId srcLen = primaryLengthVar(oit->second);
            VarId dstLen = primaryLengthVar(g);
            if (srcLen != kInvalidVar && dstLen != kInvalidVar) {
                bb.stmts.push_back(Stmt{loc, AssignLinearStmt{dstLen, LinExpr::var(srcLen)}});
                if (g.capVar != kInvalidVar) {
                    bb.stmts.push_back(Stmt{loc, AssignRangeStmt{g.capVar, 0, std::nullopt}});
                    Condition c;
                    c.expr = LinExpr::var(g.capVar) - LinExpr::var(dstLen);
                    c.op = CmpOp::GE;
                    bb.stmts.push_back(Stmt{loc, AssumeStmt{c}});
                }
                return;
            }
        }
    }

    if (g.kind == ContainerKind::StdVector || g.kind == ContainerKind::StdString) {
        if (initialSize) {
            bb.stmts.push_back(Stmt{loc, AssignLinearStmt{g.sizeVar, *initialSize}});
            bb.stmts.push_back(Stmt{loc, AssumeStmt{Condition{LinExpr::var(g.sizeVar), CmpOp::GE, std::nullopt}}});
        } else {
            // Unknown initial size (e.g. returned from function call or unmodeled constructor):
            // soundly initialize to [0, +inf], NEVER 0!
            bb.stmts.push_back(Stmt{loc, AssignRangeStmt{g.sizeVar, 0, std::nullopt}});
        }
    } else if (g.kind == ContainerKind::RawArray || g.kind == ContainerKind::StdArray ||
               g.kind == ContainerKind::StdSpan || g.kind == ContainerKind::StdStringView) {
        if (initialSize) {
            bb.stmts.push_back(Stmt{loc, AssignLinearStmt{g.lenVar, *initialSize}});
        } else if (fn.vars[g.lenVar].fixedLength) {
            bb.stmts.push_back(Stmt{loc, AssignLinearStmt{g.lenVar, LinExpr(*fn.vars[g.lenVar].fixedLength)}});
        } else {
            bb.stmts.push_back(Stmt{loc, AssignRangeStmt{g.lenVar, 0, std::nullopt}});
        }
        bb.stmts.push_back(Stmt{loc, AssumeStmt{Condition{LinExpr::var(g.lenVar), CmpOp::GE, std::nullopt}}});
    } else if (g.kind == ContainerKind::HeapPointer) {
        if (initialSize) {
            bb.stmts.push_back(Stmt{loc, AssignLinearStmt{g.allocVar, *initialSize}});
        } else {
            bb.stmts.push_back(Stmt{loc, AssignRangeStmt{g.allocVar, 0, std::nullopt}});
        }
        bb.stmts.push_back(Stmt{loc, AssignLinearStmt{g.offsetVar, LinExpr(0)}});
    }
}

bool ContainerModel::emitMethodEffect(IRFunction& fn, BasicBlock& bb, const SourceLoc& loc,
                                      VarId containerVar, const std::string& methodName,
                                      const std::vector<LinExpr>& argExprs,
                                      uint32_t& nextCheckId) {
    auto it = fn.containerGhosts.find(containerVar);
    if (it == fn.containerGhosts.end()) return false;
    auto& g = it->second;

    if (g.kind == ContainerKind::StdVector || g.kind == ContainerKind::StdString) {
        if (methodName == "push_back" || methodName == "emplace_back") {
            bb.stmts.push_back(Stmt{loc, AssignLinearStmt{g.sizeVar, LinExpr::var(g.sizeVar) + LinExpr(1)}});
            bb.stmts.push_back(Stmt{loc, AssumeStmt{Condition{LinExpr::var(g.capVar) - LinExpr::var(g.sizeVar), CmpOp::GE, std::nullopt}}});
            g.sawReserveWithoutResize = false;
            return true;
        }
        if (methodName == "pop_back") {
            CheckBoundsStmt chk;
            chk.checkId = nextCheckId++;
            chk.loc = loc;
            chk.kind = CheckKind::VectorSubscript;
            chk.containerName = fn.vars[containerVar].name;
            chk.exprText = chk.containerName + ".pop_back()";
            chk.indexExpr = LinExpr(0);
            chk.lengthExpr = LinExpr::var(g.sizeVar);
            bb.stmts.push_back(Stmt{loc, chk});
            bb.stmts.push_back(Stmt{loc, AssignLinearStmt{g.sizeVar, LinExpr::var(g.sizeVar) - LinExpr(1)}});
            return true;
        }
        if (methodName == "resize" && !argExprs.empty()) {
            bb.stmts.push_back(Stmt{loc, AssignLinearStmt{g.sizeVar, argExprs[0]}});
            bb.stmts.push_back(Stmt{loc, AssumeStmt{Condition{LinExpr::var(g.sizeVar), CmpOp::GE, std::nullopt}}});
            bb.stmts.push_back(Stmt{loc, AssumeStmt{Condition{LinExpr::var(g.capVar) - LinExpr::var(g.sizeVar), CmpOp::GE, std::nullopt}}});
            g.sawReserveWithoutResize = false;
            return true;
        }
        if (methodName == "assign" && !argExprs.empty()) {
            bb.stmts.push_back(Stmt{loc, AssignLinearStmt{g.sizeVar, argExprs[0]}});
            bb.stmts.push_back(Stmt{loc, AssumeStmt{Condition{LinExpr::var(g.sizeVar), CmpOp::GE, std::nullopt}}});
            bb.stmts.push_back(Stmt{loc, AssumeStmt{Condition{LinExpr::var(g.capVar) - LinExpr::var(g.sizeVar), CmpOp::GE, std::nullopt}}});
            g.sawReserveWithoutResize = false;
            return true;
        }
        if (methodName == "reserve" && !argExprs.empty()) {
            // Crucial: reserve() increases capacity WITHOUT changing size!
            bb.stmts.push_back(Stmt{loc, AssignRangeStmt{g.capVar, 0, std::nullopt}});
            bb.stmts.push_back(Stmt{loc, AssumeStmt{Condition{LinExpr::var(g.capVar) - argExprs[0], CmpOp::GE, std::nullopt}}});
            bb.stmts.push_back(Stmt{loc, AssumeStmt{Condition{LinExpr::var(g.capVar) - LinExpr::var(g.sizeVar), CmpOp::GE, std::nullopt}}});
            g.sawReserveWithoutResize = true;
            return true;
        }
        if (methodName == "clear") {
            bb.stmts.push_back(Stmt{loc, AssignLinearStmt{g.sizeVar, LinExpr(0)}});
            return true;
        }
        if (methodName == "shrink_to_fit") {
            bb.stmts.push_back(Stmt{loc, AssignLinearStmt{g.capVar, LinExpr::var(g.sizeVar)}});
            return true;
        }
    }
    return false;
}

} // namespace relbounds
