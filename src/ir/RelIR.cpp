#include "relbounds/ir/RelIR.h"

#include <algorithm>
#include <functional>
#include <set>
#include <sstream>

namespace relbounds {

std::string SourceLoc::str() const {
    if (!valid()) return "<unknown>";
    return file + ":" + std::to_string(line) + ":" + std::to_string(column);
}

LinExpr LinExpr::var(VarId v, int64_t coeff) {
    LinExpr e;
    if (v != kInvalidVar && coeff != 0) {
        e.terms.emplace_back(v, coeff);
    }
    return e;
}

void LinExpr::canonicalize() {
    if (terms.size() <= 1) {
        if (terms.size() == 1 && terms[0].second == 0) terms.clear();
        return;
    }
    std::sort(terms.begin(), terms.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<std::pair<VarId, int64_t>> merged;
    merged.reserve(terms.size());
    for (const auto& [v, c] : terms) {
        if (c == 0) continue;
        if (!merged.empty() && merged.back().first == v) {
            merged.back().second += c;
            if (merged.back().second == 0) merged.pop_back();
        } else {
            merged.emplace_back(v, c);
        }
    }
    terms = std::move(merged);
}

std::optional<VarId> LinExpr::asSingleVar() const {
    if (isSingleVar()) return terms[0].first;
    return std::nullopt;
}

LinExpr LinExpr::operator+(const LinExpr& rhs) const {
    LinExpr res;
    res.constant = constant + rhs.constant;
    res.terms.reserve(terms.size() + rhs.terms.size());
    res.terms.insert(res.terms.end(), terms.begin(), terms.end());
    res.terms.insert(res.terms.end(), rhs.terms.begin(), rhs.terms.end());
    res.canonicalize();
    return res;
}

LinExpr LinExpr::operator-(const LinExpr& rhs) const {
    return *this + (-rhs);
}

LinExpr LinExpr::operator-() const {
    LinExpr res;
    res.constant = -constant;
    res.terms.reserve(terms.size());
    for (const auto& [v, c] : terms) {
        res.terms.emplace_back(v, -c);
    }
    return res;
}

LinExpr LinExpr::operator*(int64_t scale) const {
    if (scale == 0) return LinExpr(0);
    LinExpr res;
    res.constant = constant * scale;
    res.terms.reserve(terms.size());
    for (const auto& [v, c] : terms) {
        res.terms.emplace_back(v, c * scale);
    }
    res.canonicalize();
    return res;
}

std::string LinExpr::str(const std::vector<VarInfo>* vars) const {
    std::ostringstream oss;
    bool first = true;
    for (const auto& [v, c] : terms) {
        std::string vname = (vars && v >= 0 && static_cast<size_t>(v) < vars->size())
                                ? (*vars)[v].name
                                : ("v" + std::to_string(v));
        if (!first) {
            oss << (c >= 0 ? " + " : " - ");
            int64_t ac = c >= 0 ? c : -c;
            if (ac != 1) oss << ac << "*";
            oss << vname;
        } else {
            if (c == -1) oss << "-" << vname;
            else if (c == 1) oss << vname;
            else oss << c << "*" << vname;
            first = false;
        }
    }
    if (constant != 0 || first) {
        if (!first) {
            oss << (constant > 0 ? " + " : " - ");
            oss << (constant > 0 ? constant : -constant);
        } else {
            oss << constant;
        }
    }
    return oss.str();
}

CmpOp negateCmp(CmpOp op) {
    switch (op) {
        case CmpOp::LE: return CmpOp::GT;
        case CmpOp::LT: return CmpOp::GE;
        case CmpOp::GE: return CmpOp::LT;
        case CmpOp::GT: return CmpOp::LE;
        case CmpOp::EQ: return CmpOp::NE;
        case CmpOp::NE: return CmpOp::EQ;
    }
    return CmpOp::NE;
}

std::string cmpOpStr(CmpOp op) {
    switch (op) {
        case CmpOp::LE: return "<=";
        case CmpOp::LT: return "<";
        case CmpOp::GE: return ">=";
        case CmpOp::GT: return ">";
        case CmpOp::EQ: return "==";
        case CmpOp::NE: return "!=";
    }
    return "?";
}

Condition Condition::negated() const {
    Condition res;
    res.expr = expr;
    res.op = negateCmp(op);
    res.boolVar = boolVar;
    return res;
}

std::string Condition::str(const std::vector<VarInfo>* vars) const {
    return expr.str(vars) + " " + cmpOpStr(op) + " 0";
}

std::string checkKindStr(CheckKind kind) {
    switch (kind) {
        case CheckKind::ArraySubscript: return "array[]";
        case CheckKind::VectorSubscript: return "vector[]";
        case CheckKind::VectorAt: return "vector.at()";
        case CheckKind::SpanSubscript: return "span[]";
        case CheckKind::StringSubscript: return "string[]";
        case CheckKind::PtrOffset: return "ptr[offset]";
        case CheckKind::ExplicitGuard: return "bounds-guard";
    }
    return "access";
}

VarId IRFunction::addVar(const std::string& vname, VarKind kind,
                         bool isUnsigned, bool isBool,
                         ContainerKind ckind, VarId parentContainer) {
    VarId id = static_cast<VarId>(vars.size());
    VarInfo info;
    info.id = id;
    info.name = vname;
    info.kind = kind;
    info.isUnsigned = isUnsigned;
    info.isBool = isBool;
    info.containerKind = ckind;
    info.parentContainer = parentContainer;
    vars.push_back(std::move(info));
    return id;
}

BlockId IRFunction::addBlock() {
    BlockId id = static_cast<BlockId>(blocks.size());
    BasicBlock bb;
    bb.id = id;
    blocks.push_back(std::move(bb));
    return id;
}

void IRFunction::addEdge(BlockId from, BlockId to,
                         std::optional<Condition> guard, bool isTrueBranch) {
    if (from < 0 || to < 0 ||
        static_cast<size_t>(from) >= blocks.size() ||
        static_cast<size_t>(to) >= blocks.size()) {
        return;
    }
    CFGEdge edge;
    edge.target = to;
    edge.guard = std::move(guard);
    edge.isTrueBranch = isTrueBranch;
    blocks[from].succs.push_back(std::move(edge));
    blocks[to].preds.push_back(from);
}

void IRFunction::computeLoopHeaders() {
    const size_t n = blocks.size();
    if (n == 0) return;
    for (auto& bb : blocks) {
        bb.isLoopHeader = false;
        for (auto& e : bb.succs) e.isBackEdge = false;
    }
    // 0 = unvisited, 1 = on stack, 2 = finished
    std::vector<int> state(n, 0);
    std::function<void(BlockId)> dfs = [&](BlockId u) {
        state[u] = 1;
        for (auto& e : blocks[u].succs) {
            BlockId v = e.target;
            if (state[v] == 1) {
                e.isBackEdge = true;
                blocks[v].isLoopHeader = true;
            } else if (state[v] == 0) {
                dfs(v);
            }
        }
        state[u] = 2;
    };
    if (entryBlock >= 0 && static_cast<size_t>(entryBlock) < n) {
        dfs(entryBlock);
    }
}

void IRFunction::collectThresholds() {
    std::set<int64_t> ts = {-2, -1, 0, 1, 2};
    auto addConst = [&](int64_t c) {
        ts.insert(c);
        if (c > INT64_MIN + 1) ts.insert(c - 1);
        if (c < INT64_MAX - 1) ts.insert(c + 1);
    };
    for (const auto& v : vars) {
        if (v.fixedLength) addConst(*v.fixedLength);
    }
    for (const auto& bb : blocks) {
        for (const auto& st : bb.stmts) {
            if (const auto* a = std::get_if<AssignLinearStmt>(&st.payload)) {
                addConst(a->expr.constant);
            } else if (const auto* as = std::get_if<AssumeStmt>(&st.payload)) {
                addConst(as->cond.expr.constant);
                addConst(-as->cond.expr.constant);
            } else if (const auto* chk = std::get_if<CheckBoundsStmt>(&st.payload)) {
                addConst(chk->indexExpr.constant);
                addConst(chk->lengthExpr.constant);
            }
        }
        for (const auto& e : bb.succs) {
            if (e.guard) {
                addConst(e.guard->expr.constant);
                addConst(-e.guard->expr.constant);
            }
        }
    }
    thresholds.assign(ts.begin(), ts.end());
}

std::string IRFunction::dump() const {
    std::ostringstream oss;
    oss << "function " << name << " (entry=B" << entryBlock << ", exit=B" << exitBlock << "):\n";
    for (const auto& bb : blocks) {
        oss << "  B" << bb.id << (bb.isLoopHeader ? " [loop-header]" : "") << ":\n";
        for (const auto& st : bb.stmts) {
            oss << "    ";
            if (const auto* a = std::get_if<AssignLinearStmt>(&st.payload)) {
                oss << vars[a->dst].name << " := " << a->expr.str(&vars);
            } else if (const auto* b = std::get_if<AssignBinaryStmt>(&st.payload)) {
                oss << vars[b->dst].name << " := " << b->lhs.str(&vars) << " op " << b->rhs.str(&vars);
            } else if (const auto* r = std::get_if<AssignRangeStmt>(&st.payload)) {
                oss << vars[r->dst].name << " := ["
                    << (r->minVal ? std::to_string(*r->minVal) : "-inf") << ", "
                    << (r->maxVal ? std::to_string(*r->maxVal) : "+inf") << "]";
            } else if (const auto* as = std::get_if<AssumeStmt>(&st.payload)) {
                oss << "assume(" << as->cond.str(&vars) << ")";
            } else if (const auto* chk = std::get_if<CheckBoundsStmt>(&st.payload)) {
                oss << "check(" << chk->containerName << ": 0 <= " << chk->indexExpr.str(&vars)
                    << " < " << chk->lengthExpr.str(&vars) << ") @" << chk->loc.line;
            } else if (const auto* call = std::get_if<CallStmt>(&st.payload)) {
                if (call->retDst != kInvalidVar) oss << vars[call->retDst].name << " := ";
                oss << "call " << call->calleeName << "(...)";
            } else if (const auto* ret = std::get_if<ReturnStmt>(&st.payload)) {
                oss << "return";
                if (ret->value) oss << " " << ret->value->str(&vars);
            }
            oss << "\n";
        }
        for (const auto& e : bb.succs) {
            oss << "    -> B" << e.target;
            if (e.guard) oss << " [" << e.guard->str(&vars) << "]";
            if (e.isBackEdge) oss << " (back)";
            oss << "\n";
        }
    }
    return oss.str();
}

IRFunction* IRProgram::findFunction(const std::string& name) {
    auto it = funcByName.find(name);
    if (it == funcByName.end()) return nullptr;
    return &functions[it->second];
}

const IRFunction* IRProgram::findFunction(const std::string& name) const {
    auto it = funcByName.find(name);
    if (it == funcByName.end()) return nullptr;
    return &functions[it->second];
}

void IRProgram::rebuildIndex() {
    funcByName.clear();
    for (size_t i = 0; i < functions.size(); ++i) {
        funcByName[functions[i].name] = i;
        if (!functions[i].qualifiedName.empty()) {
            funcByName[functions[i].qualifiedName] = i;
        }
    }
}

} // namespace relbounds
