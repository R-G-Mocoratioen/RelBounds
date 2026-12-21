#include "relbounds/domain/OctagonDBM.h"
#include "relbounds/domain/IntervalDomain.h"

#include <algorithm>
#include <set>
#include <sstream>
#include <unordered_set>

namespace relbounds {

std::unique_ptr<AbstractDomain> OctagonDBM::clone() const {
    return std::make_unique<OctagonDBM>(*this);
}

size_t OctagonDBM::ensureVar(VarId v) {
    auto it = varIdx_.find(v);
    if (it != varIdx_.end()) return it->second;
    size_t oldN = idxVar_.size();
    size_t newN = oldN + 1;
    size_t oldD = oldN * 2;
    size_t newD = newN * 2;
    std::vector<Bound> ndbm(newD * newD, Bound::posInf());
    for (size_t r = 0; r < oldD; ++r) {
        for (size_t c = 0; c < oldD; ++c) {
            ndbm[r * newD + c] = dbm_[r * oldD + c];
        }
    }
    ndbm[(newD - 2) * newD + (newD - 2)] = Bound::finite(0);
    ndbm[(newD - 1) * newD + (newD - 1)] = Bound::finite(0);
    dbm_ = std::move(ndbm);
    idxVar_.push_back(v);
    varIdx_[v] = oldN;
    return oldN;
}

void OctagonDBM::addOctConstraint(size_t r, size_t c, int64_t val) {
    if (bottom_) return;
    Bound b = Bound::finite(val);
    if (b < at(r, c)) at(r, c) = b;
    // Coherent mirror: (c^1, r^1)
    if (b < at(c ^ 1, r ^ 1)) at(c ^ 1, r ^ 1) = b;
}

void OctagonDBM::close() {
    if (bottom_) return;
    const size_t d = dim();
    if (d == 0) return;

    // 1. Shortest-path Floyd-Warshall
    for (size_t k = 0; k < d; ++k) {
        for (size_t i = 0; i < d; ++i) {
            const Bound ik = at(i, k);
            if (ik.isPosInf()) continue;
            for (size_t j = 0; j < d; ++j) {
                const Bound kj = at(k, j);
                if (kj.isPosInf()) continue;
                Bound sum = Bound::add(ik, kj);
                if (sum < at(i, j)) at(i, j) = sum;
            }
        }
    }

    // 2. Negative cycle check
    for (size_t i = 0; i < d; ++i) {
        if (at(i, i) < Bound::finite(0)) {
            setBottom();
            return;
        }
        at(i, i) = Bound::finite(0);
    }

    // 3. Integer tightening on unary bounds m(i^1, i) = 2 * floor(m(i^1, i) / 2)
    for (size_t i = 0; i < d; ++i) {
        Bound& b = at(i ^ 1, i);
        if (b.isFinite()) {
            int64_t half = clampToI64(floorDiv128(b.value, 2));
            b = Bound::finite(clampToI64(static_cast<Int128>(half) * 2));
        }
    }

    // 4. Strong closure: m(i, j) = min(m(i, j), floor(m(i, i^1)/2) + floor(m(j^1, j)/2))
    for (size_t i = 0; i < d; ++i) {
        const Bound hi = at(i, i ^ 1);
        if (!hi.isFinite()) continue;
        int64_t halfI = clampToI64(floorDiv128(hi.value, 2));
        for (size_t j = 0; j < d; ++j) {
            const Bound hj = at(j ^ 1, j);
            if (!hj.isFinite()) continue;
            int64_t halfJ = clampToI64(floorDiv128(hj.value, 2));
            Bound cand = Bound::add(Bound::finite(halfI), Bound::finite(halfJ));
            if (cand < at(i, j)) at(i, j) = cand;
        }
    }

    // Re-check diagonal consistency
    for (size_t i = 0; i < d; ++i) {
        if (at(i, i) < Bound::finite(0)) {
            setBottom();
            return;
        }
        at(i, i) = Bound::finite(0);
    }
}

void OctagonDBM::alignWith(const OctagonDBM& other, OctagonDBM& a, OctagonDBM& b) const {
    a = *this;
    b = other;
    a.close();
    b.close();
    std::set<VarId> all;
    for (VarId v : a.idxVar_) all.insert(v);
    for (VarId v : b.idxVar_) all.insert(v);
    for (VarId v : all) {
        a.ensureVar(v);
        b.ensureVar(v);
    }
    // Reorder b to match a's variable order if needed
    if (a.idxVar_ != b.idxVar_) {
        OctagonDBM nb;
        for (VarId v : a.idxVar_) nb.ensureVar(v);
        for (size_t i = 0; i < a.idxVar_.size(); ++i) {
            size_t bi = b.varIdx_[a.idxVar_[i]];
            for (size_t j = 0; j < a.idxVar_.size(); ++j) {
                size_t bj = b.varIdx_[a.idxVar_[j]];
                nb.at(2 * i, 2 * j) = b.at(2 * bi, 2 * bj);
                nb.at(2 * i, 2 * j + 1) = b.at(2 * bi, 2 * bj + 1);
                nb.at(2 * i + 1, 2 * j) = b.at(2 * bi + 1, 2 * bj);
                nb.at(2 * i + 1, 2 * j + 1) = b.at(2 * bi + 1, 2 * bj + 1);
            }
        }
        b = std::move(nb);
    }
}

bool OctagonDBM::leq(const AbstractDomain& other) const {
    const auto* o = dynamic_cast<const OctagonDBM*>(&other);
    if (!o) return false;
    if (bottom_) return true;
    if (o->bottom_) return false;
    OctagonDBM a, b;
    alignWith(*o, a, b);
    for (size_t i = 0; i < a.dbm_.size(); ++i) {
        if (a.dbm_[i] > b.dbm_[i]) return false;
    }
    return true;
}

void OctagonDBM::joinWith(const AbstractDomain& other) {
    const auto* o = dynamic_cast<const OctagonDBM*>(&other);
    if (!o || o->bottom_) return;
    if (bottom_) {
        *this = *o;
        return;
    }
    OctagonDBM a, b;
    alignWith(*o, a, b);
    for (size_t i = 0; i < a.dbm_.size(); ++i) {
        a.dbm_[i] = a.dbm_[i] > b.dbm_[i] ? a.dbm_[i] : b.dbm_[i];
    }
    *this = std::move(a);
}

void OctagonDBM::meetWith(const AbstractDomain& other) {
    const auto* o = dynamic_cast<const OctagonDBM*>(&other);
    if (!o || bottom_) return;
    if (o->bottom_) {
        setBottom();
        return;
    }
    OctagonDBM a, b;
    alignWith(*o, a, b);
    for (size_t i = 0; i < a.dbm_.size(); ++i) {
        a.dbm_[i] = a.dbm_[i] < b.dbm_[i] ? a.dbm_[i] : b.dbm_[i];
    }
    a.close();
    *this = std::move(a);
}

void OctagonDBM::widenWith(const AbstractDomain& next,
                           const std::vector<int64_t>& thresholds) {
    const auto* n = dynamic_cast<const OctagonDBM*>(&next);
    if (!n || n->bottom_) return;
    if (bottom_) {
        *this = *n;
        return;
    }
    OctagonDBM a, b;
    alignWith(*n, a, b);
    const size_t d = a.dim();
    for (size_t r = 0; r < d; ++r) {
        for (size_t c = 0; c < d; ++c) {
            if (b.at(r, c) > a.at(r, c)) {
                if (b.at(r, c).isFinite()) {
                    bool isUnary = ((r ^ 1) == c);
                    Bound chosen = Bound::posInf();
                    for (int64_t t : thresholds) {
                        int64_t scaled = isUnary ? clampToI64(static_cast<Int128>(t) * 2) : t;
                        if (scaled >= b.at(r, c).value) {
                            chosen = Bound::finite(scaled);
                            break;
                        }
                    }
                    a.at(r, c) = chosen;
                } else {
                    a.at(r, c) = Bound::posInf();
                }
            }
        }
    }
    *this = std::move(a);
}

void OctagonDBM::narrowWith(const AbstractDomain& next) {
    meetWith(next);
}

Interval OctagonDBM::getInterval(VarId v) const {
    if (bottom_) return Interval::bot();
    auto it = varIdx_.find(v);
    if (it == varIdx_.end()) return Interval::top();
    size_t i = it->second;
    // m(2i+1, 2i) bounds (+v) - (-v) = 2v <= c  =>  v <= floor(c/2)
    // m(2i, 2i+1) bounds (-v) - (+v) = -2v <= c =>  v >= -floor(c/2)
    Bound upper = at(2 * i + 1, 2 * i);
    Bound lowerNeg = at(2 * i, 2 * i + 1);
    Bound hi = upper.isFinite() ? Bound::finite(clampToI64(floorDiv128(upper.value, 2))) : Bound::posInf();
    Bound lo = lowerNeg.isFinite() ? Bound::finite(clampToI64(-floorDiv128(lowerNeg.value, 2))) : Bound::negInf();
    if (lo > hi) return Interval::bot();
    return {lo, hi, false};
}

Interval OctagonDBM::evalExpr(const LinExpr& expr) const {
    if (bottom_) return Interval::bot();
    if (expr.terms.empty()) return Interval::constant(expr.constant);
    if (expr.terms.size() == 1) {
        return IntervalDomain::add(
            IntervalDomain::mul(getInterval(expr.terms[0].first),
                                Interval::constant(expr.terms[0].second)),
            Interval::constant(expr.constant));
    }
    // Exact 2-var unit-coefficient octagon query (+/- x +/- y)
    if (expr.terms.size() == 2 &&
        std::abs(expr.terms[0].second) == 1 && std::abs(expr.terms[1].second) == 1) {
        auto it1 = varIdx_.find(expr.terms[0].first);
        auto it2 = varIdx_.find(expr.terms[1].first);
        if (it1 != varIdx_.end() && it2 != varIdx_.end()) {
            size_t i = it1->second;
            size_t j = it2->second;
            int64_t a = expr.terms[0].second;
            int64_t b = expr.terms[1].second;
            // Want bounds on a*v_i + b*v_j = (b*v_j) - (-a*v_i)
            size_t rowHi = (a == 1) ? (2 * i + 1) : (2 * i);
            size_t colHi = (b == 1) ? (2 * j) : (2 * j + 1);
            size_t rowLo = (a == 1) ? (2 * i) : (2 * i + 1);
            size_t colLo = (b == 1) ? (2 * j + 1) : (2 * j);
            Bound hi = at(rowHi, colHi);
            Bound lo = -at(rowLo, colLo);
            return IntervalDomain::add({lo, hi, lo > hi}, Interval::constant(expr.constant));
        }
    }
    Interval res = Interval::constant(expr.constant);
    for (const auto& [v, c] : expr.terms) {
        res = IntervalDomain::add(res, IntervalDomain::mul(getInterval(v), Interval::constant(c)));
    }
    return res;
}

void OctagonDBM::assignLinear(VarId dst, const LinExpr& expr) {
    if (bottom_) return;
    if (expr.terms.empty()) {
        forget(dst);
        size_t i = ensureVar(dst);
        addOctConstraint(2 * i + 1, 2 * i, clampToI64(static_cast<Int128>(expr.constant) * 2));
        addOctConstraint(2 * i, 2 * i + 1, clampToI64(-static_cast<Int128>(expr.constant) * 2));
        close();
        return;
    }
    // Exact unit-coefficient octagon assignment: dst = +/- x + c
    if (expr.terms.size() == 1 && std::abs(expr.terms[0].second) == 1) {
        VarId x = expr.terms[0].first;
        int64_t a = expr.terms[0].second;
        int64_t c = expr.constant;
        if (x == dst) {
            size_t i = ensureVar(dst);
            const size_t d = dim();
            if (a == 1) {
                // v_i' = v_i + c: shift all constraints touching 2*i (+v_i) and 2*i+1 (-v_i)
                for (size_t k = 0; k < d; ++k) {
                    if (k == 2 * i || k == 2 * i + 1) continue;
                    at(k, 2 * i) = Bound::add(at(k, 2 * i), Bound::finite(c));
                    at(2 * i, k) = Bound::add(at(2 * i, k), Bound::finite(-c));
                    at(k, 2 * i + 1) = Bound::add(at(k, 2 * i + 1), Bound::finite(-c));
                    at(2 * i + 1, k) = Bound::add(at(2 * i + 1, k), Bound::finite(c));
                }
                at(2 * i + 1, 2 * i) = Bound::add(at(2 * i + 1, 2 * i), Bound::finite(clampToI64(static_cast<Int128>(c) * 2)));
                at(2 * i, 2 * i + 1) = Bound::add(at(2 * i, 2 * i + 1), Bound::finite(clampToI64(-static_cast<Int128>(c) * 2)));
                close();
                return;
            }
        } else {
            forget(dst);
            size_t id = ensureVar(dst);
            size_t ix = ensureVar(x);
            if (a == 1) {
                // dst - x <= c and x - dst <= -c
                addOctConstraint(2 * ix, 2 * id, c);
                addOctConstraint(2 * id, 2 * ix, -c);
            } else {
                // dst + x <= c and -dst - x <= -c
                addOctConstraint(2 * ix + 1, 2 * id, c);
                addOctConstraint(2 * id, 2 * ix + 1, -c);
            }
            close();
            return;
        }
    }
    // Non-octagon assignment (e.g. 2*i + 1 or 2*n): falls back to interval bounds!
    // (This intentionally reflects Octagon's real limitation vs TVPI in ablation experiments!)
    Interval iv = evalExpr(expr);
    forget(dst);
    if (!iv.isTop()) {
        size_t i = ensureVar(dst);
        if (iv.hi.isFinite()) addOctConstraint(2 * i + 1, 2 * i, clampToI64(static_cast<Int128>(iv.hi.value) * 2));
        if (iv.lo.isFinite()) addOctConstraint(2 * i, 2 * i + 1, clampToI64(-static_cast<Int128>(iv.lo.value) * 2));
        close();
    }
}

void OctagonDBM::assignBinary(const AssignBinaryStmt& stmt) {
    if (bottom_) return;
    // Midpoint (a + b) >> 1 or / 2
    if (stmt.op == AssignBinaryStmt::Op::Div || stmt.op == AssignBinaryStmt::Op::ShiftRight) {
        Interval rv = evalExpr(stmt.rhs);
        int64_t div = (stmt.op == AssignBinaryStmt::Op::Div && rv.asConstant())
                          ? *rv.asConstant()
                          : (rv.asConstant() && *rv.asConstant() == 1 ? 2 : 0);
        if (div == 2 && stmt.lhs.terms.size() == 2 &&
            stmt.lhs.terms[0].second == 1 && stmt.lhs.terms[1].second == 1 &&
            stmt.lhs.constant == 0) {
            VarId a = stmt.lhs.terms[0].first;
            VarId b = stmt.lhs.terms[1].first;
            Interval diff = evalExpr(LinExpr::var(a) - LinExpr::var(b));
            Interval sumIv = evalExpr(stmt.lhs);
            Interval midIv = IntervalDomain::shiftRight(sumIv, Interval::constant(1));
            if (a != stmt.dst && b != stmt.dst) {
                forget(stmt.dst);
                size_t im = ensureVar(stmt.dst);
                size_t ia = ensureVar(a);
                size_t ib = ensureVar(b);
                if (midIv.hi.isFinite()) addOctConstraint(2 * im + 1, 2 * im, clampToI64(static_cast<Int128>(midIv.hi.value) * 2));
                if (midIv.lo.isFinite()) addOctConstraint(2 * im, 2 * im + 1, clampToI64(-static_cast<Int128>(midIv.lo.value) * 2));
                if (diff.hi.isFinite() && diff.hi.value <= -1) {
                    addOctConstraint(2 * im, 2 * ia, 0);      // a <= mid
                    addOctConstraint(2 * ib, 2 * im, -1);     // mid <= b - 1
                }
                close();
                return;
            }
        }
    }
    Interval lv = evalExpr(stmt.lhs);
    Interval rv = evalExpr(stmt.rhs);
    forget(stmt.dst);
    Interval res = Interval::top();
    switch (stmt.op) {
        case AssignBinaryStmt::Op::Mul: res = IntervalDomain::mul(lv, rv); break;
        case AssignBinaryStmt::Op::Div: res = IntervalDomain::divTrunc(lv, rv); break;
        case AssignBinaryStmt::Op::Mod: res = IntervalDomain::modTrunc(lv, rv); break;
        case AssignBinaryStmt::Op::BitAnd: res = IntervalDomain::bitAnd(lv, rv); break;
        case AssignBinaryStmt::Op::BitXor: res = IntervalDomain::bitXor(lv, rv); break;
        case AssignBinaryStmt::Op::ShiftLeft: res = IntervalDomain::shiftLeft(lv, rv); break;
        case AssignBinaryStmt::Op::ShiftRight: res = IntervalDomain::shiftRight(lv, rv); break;
        case AssignBinaryStmt::Op::LowBit:
            if (lv.lo >= Bound::finite(1)) res = {Bound::finite(1), lv.hi, false};
            break;
    }
    if (!res.isTop()) {
        size_t i = ensureVar(stmt.dst);
        if (res.hi.isFinite()) addOctConstraint(2 * i + 1, 2 * i, clampToI64(static_cast<Int128>(res.hi.value) * 2));
        if (res.lo.isFinite()) addOctConstraint(2 * i, 2 * i + 1, clampToI64(-static_cast<Int128>(res.lo.value) * 2));
        close();
    }
}

void OctagonDBM::assignRange(VarId dst, std::optional<int64_t> minVal,
                             std::optional<int64_t> maxVal) {
    if (bottom_) return;
    forget(dst);
    if (minVal && maxVal && *minVal > *maxVal) {
        setBottom();
        return;
    }
    if (!minVal && !maxVal) return;
    size_t i = ensureVar(dst);
    if (maxVal) addOctConstraint(2 * i + 1, 2 * i, clampToI64(static_cast<Int128>(*maxVal) * 2));
    if (minVal) addOctConstraint(2 * i, 2 * i + 1, clampToI64(-static_cast<Int128>(*minVal) * 2));
    close();
}

void OctagonDBM::assumeLeqZero(const LinExpr& expr) {
    if (bottom_) return;
    if (expr.terms.empty()) {
        if (expr.constant > 0) setBottom();
        return;
    }
    if (expr.terms.size() == 1) {
        VarId v = expr.terms[0].first;
        int64_t a = expr.terms[0].second;
        size_t i = ensureVar(v);
        if (a > 0) {
            int64_t ub = clampToI64(floorDiv128(-expr.constant, a));
            addOctConstraint(2 * i + 1, 2 * i, clampToI64(static_cast<Int128>(ub) * 2));
        } else {
            int64_t lb = clampToI64(ceilDiv128(expr.constant, -a));
            addOctConstraint(2 * i, 2 * i + 1, clampToI64(-static_cast<Int128>(lb) * 2));
        }
        close();
        return;
    }
    if (expr.terms.size() == 2 &&
        std::abs(expr.terms[0].second) == 1 && std::abs(expr.terms[1].second) == 1) {
        size_t i = ensureVar(expr.terms[0].first);
        size_t j = ensureVar(expr.terms[1].first);
        int64_t a = expr.terms[0].second;
        int64_t b = expr.terms[1].second;
        // a*v_i + b*v_j <= -constant  <=>  (b*v_j) - (-a*v_i) <= -constant
        size_t r = (a == 1) ? (2 * i + 1) : (2 * i);
        size_t c = (b == 1) ? (2 * j) : (2 * j + 1);
        addOctConstraint(r, c, -expr.constant);
        close();
        return;
    }
    // Non-octagon constraint: interval fallback
    IntervalDomain idom;
    for (const auto& [v, _] : expr.terms) idom.setInterval(v, getInterval(v));
    idom.assume(Condition{expr, CmpOp::LE, std::nullopt});
    if (idom.isBottom()) {
        setBottom();
        return;
    }
    for (const auto& [v, _] : expr.terms) {
        Interval iv = idom.getInterval(v);
        size_t i = ensureVar(v);
        if (iv.hi.isFinite()) addOctConstraint(2 * i + 1, 2 * i, clampToI64(static_cast<Int128>(iv.hi.value) * 2));
        if (iv.lo.isFinite()) addOctConstraint(2 * i, 2 * i + 1, clampToI64(-static_cast<Int128>(iv.lo.value) * 2));
    }
    close();
}

void OctagonDBM::assume(const Condition& cond) {
    if (bottom_) return;
    switch (cond.op) {
        case CmpOp::LE: assumeLeqZero(cond.expr); break;
        case CmpOp::LT: assumeLeqZero(cond.expr + LinExpr(1)); break;
        case CmpOp::GE: assumeLeqZero(-cond.expr); break;
        case CmpOp::GT: assumeLeqZero(-cond.expr + LinExpr(1)); break;
        case CmpOp::EQ:
            assumeLeqZero(cond.expr);
            assumeLeqZero(-cond.expr);
            break;
        case CmpOp::NE: {
            Interval ev = evalExpr(cond.expr);
            if (ev.isConstant() && *ev.asConstant() == 0) setBottom();
            break;
        }
    }
}

void OctagonDBM::forget(VarId v) {
    if (bottom_) return;
    auto it = varIdx_.find(v);
    if (it == varIdx_.end()) return;
    close();
    size_t i = it->second;
    const size_t d = dim();
    for (size_t k = 0; k < d; ++k) {
        if (k != 2 * i) {
            at(2 * i, k) = Bound::posInf();
            at(k, 2 * i) = Bound::posInf();
        }
        if (k != 2 * i + 1) {
            at(2 * i + 1, k) = Bound::posInf();
            at(k, 2 * i + 1) = Bound::posInf();
        }
    }
}

void OctagonDBM::renameAndProject(const std::unordered_map<VarId, VarId>& mapping) {
    if (bottom_) return;
    close();
    OctagonDBM res;
    for (const auto& lc : exportLinearConstraints()) {
        auto it1 = mapping.find(lc.v1);
        if (it1 == mapping.end()) continue;
        if (lc.v2 == kInvalidVar) {
            res.addLinearConstraint({it1->second, lc.a, kInvalidVar, 0, lc.c});
        } else {
            auto it2 = mapping.find(lc.v2);
            if (it2 == mapping.end()) continue;
            res.addLinearConstraint({it1->second, lc.a, it2->second, lc.b, lc.c});
        }
    }
    res.close();
    *this = std::move(res);
}

void OctagonDBM::projectTo(const std::vector<VarId>& keepVars) {
    if (bottom_) return;
    std::unordered_map<VarId, VarId> keepMap;
    for (VarId v : keepVars) keepMap[v] = v;
    renameAndProject(keepMap);
}

std::vector<LinearConstraint> OctagonDBM::exportLinearConstraints() const {
    std::vector<LinearConstraint> res;
    if (bottom_) return res;
    const size_t n = idxVar_.size();
    for (size_t i = 0; i < n; ++i) {
        Interval iv = getInterval(idxVar_[i]);
        if (iv.lo.isFinite()) res.push_back({idxVar_[i], -1, kInvalidVar, 0, -iv.lo.value});
        if (iv.hi.isFinite()) res.push_back({idxVar_[i], 1, kInvalidVar, 0, iv.hi.value});
    }
    for (size_t i = 0; i < n; ++i) {
        for (size_t j = i + 1; j < n; ++j) {
            VarId vi = idxVar_[i];
            VarId vj = idxVar_[j];
            if (at(2 * i, 2 * j).isFinite()) res.push_back({vj, 1, vi, -1, at(2 * i, 2 * j).value});
            if (at(2 * j, 2 * i).isFinite()) res.push_back({vi, 1, vj, -1, at(2 * j, 2 * i).value});
            if (at(2 * i + 1, 2 * j).isFinite()) res.push_back({vi, 1, vj, 1, at(2 * i + 1, 2 * j).value});
            if (at(2 * i, 2 * j + 1).isFinite()) res.push_back({vi, -1, vj, -1, at(2 * i, 2 * j + 1).value});
        }
    }
    return res;
}

void OctagonDBM::addLinearConstraint(const LinearConstraint& lc) {
    if (bottom_) return;
    LinExpr e(-lc.c);
    if (lc.v1 != kInvalidVar && lc.a != 0) e = e + LinExpr::var(lc.v1, lc.a);
    if (lc.v2 != kInvalidVar && lc.b != 0) e = e + LinExpr::var(lc.v2, lc.b);
    assumeLeqZero(e);
}

std::string OctagonDBM::formatInvariants(const std::vector<VarInfo>& vars,
                                         const std::vector<VarId>* focusVars) const {
    if (bottom_) return "{ bottom }";
    auto nameOf = [&](VarId v) -> std::string {
        if (v >= 0 && static_cast<size_t>(v) < vars.size()) return vars[v].name;
        return "v" + std::to_string(v);
    };
    std::unordered_set<VarId> focus;
    if (focusVars) focus.insert(focusVars->begin(), focusVars->end());
    std::vector<std::string> parts;
    for (VarId v : idxVar_) {
        if (focusVars && focus.find(v) == focus.end()) continue;
        Interval iv = getInterval(v);
        if (iv.isTop()) continue;
        if (iv.isConstant()) parts.push_back(nameOf(v) + " == " + std::to_string(iv.lo.value));
        else if (iv.lo.isFinite() && iv.hi.isFinite())
            parts.push_back(std::to_string(iv.lo.value) + " <= " + nameOf(v) + " <= " + std::to_string(iv.hi.value));
        else if (iv.lo.isFinite()) parts.push_back(nameOf(v) + " >= " + std::to_string(iv.lo.value));
        else parts.push_back(nameOf(v) + " <= " + std::to_string(iv.hi.value));
    }
    const size_t n = idxVar_.size();
    for (size_t i = 0; i < n && parts.size() < 12; ++i) {
        for (size_t j = i + 1; j < n && parts.size() < 12; ++j) {
            VarId vi = idxVar_[i], vj = idxVar_[j];
            if (focusVars && (focus.find(vi) == focus.end() || focus.find(vj) == focus.end())) continue;
            if (at(2 * j, 2 * i).isFinite())
                parts.push_back(nameOf(vi) + " - " + nameOf(vj) + " <= " + std::to_string(at(2 * j, 2 * i).value));
            if (at(2 * i, 2 * j).isFinite())
                parts.push_back(nameOf(vj) + " - " + nameOf(vi) + " <= " + std::to_string(at(2 * i, 2 * j).value));
        }
    }
    std::ostringstream oss;
    oss << "{ ";
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) oss << ", ";
        oss << parts[i];
    }
    oss << " }";
    return oss.str();
}

} // namespace relbounds
