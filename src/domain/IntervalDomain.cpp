#include "relbounds/domain/IntervalDomain.h"

#include <algorithm>
#include <sstream>
#include <unordered_set>

namespace relbounds {

std::unique_ptr<AbstractDomain> IntervalDomain::clone() const {
    return std::make_unique<IntervalDomain>(*this);
}

Interval IntervalDomain::getInterval(VarId v) const {
    if (bottom_) return Interval::bot();
    auto it = env_.find(v);
    if (it == env_.end()) return Interval::top();
    return it->second;
}

void IntervalDomain::setInterval(VarId v, const Interval& iv) {
    if (bottom_) return;
    if (iv.isBottom()) {
        setBottom();
        return;
    }
    if (iv.isTop()) {
        env_.erase(v);
    } else {
        env_[v] = iv;
    }
}

void IntervalDomain::refineInterval(VarId v, const Interval& iv) {
    if (bottom_) return;
    setInterval(v, Interval::meet(getInterval(v), iv));
}

bool IntervalDomain::leq(const AbstractDomain& other) const {
    const auto* o = dynamic_cast<const IntervalDomain*>(&other);
    if (!o) return false;
    if (bottom_) return true;
    if (o->bottom_) return false;
    for (const auto& [v, oiv] : o->env_) {
        Interval tiv = getInterval(v);
        if (tiv.lo < oiv.lo || tiv.hi > oiv.hi) return false;
    }
    return true;
}

void IntervalDomain::joinWith(const AbstractDomain& other) {
    const auto* o = dynamic_cast<const IntervalDomain*>(&other);
    if (!o || o->bottom_) return;
    if (bottom_) {
        *this = *o;
        return;
    }
    std::unordered_map<VarId, Interval> res;
    for (const auto& [v, tiv] : env_) {
        auto it = o->env_.find(v);
        if (it == o->env_.end()) continue; // joined with top -> top
        Interval j = Interval::join(tiv, it->second);
        if (!j.isTop()) res[v] = j;
    }
    env_ = std::move(res);
}

void IntervalDomain::meetWith(const AbstractDomain& other) {
    const auto* o = dynamic_cast<const IntervalDomain*>(&other);
    if (!o) return;
    if (bottom_) return;
    if (o->bottom_) {
        setBottom();
        return;
    }
    for (const auto& [v, oiv] : o->env_) {
        refineInterval(v, oiv);
        if (bottom_) return;
    }
}

void IntervalDomain::widenWith(const AbstractDomain& next,
                               const std::vector<int64_t>& thresholds) {
    const auto* n = dynamic_cast<const IntervalDomain*>(&next);
    if (!n || n->bottom_) return;
    if (bottom_) {
        *this = *n;
        return;
    }
    std::unordered_map<VarId, Interval> res;
    for (const auto& [v, oldIv] : env_) {
        auto it = n->env_.find(v);
        if (it == n->env_.end()) continue;
        const Interval& newIv = it->second;
        Bound nlo = oldIv.lo;
        Bound nhi = oldIv.hi;
        if (newIv.lo < oldIv.lo) {
            if (newIv.lo.isFinite()) {
                // Pick largest threshold <= newIv.lo
                Bound chosen = Bound::negInf();
                for (auto tit = thresholds.rbegin(); tit != thresholds.rend(); ++tit) {
                    if (*tit <= newIv.lo.value) {
                        chosen = Bound::finite(*tit);
                        break;
                    }
                }
                nlo = chosen;
            } else {
                nlo = Bound::negInf();
            }
        }
        if (newIv.hi > oldIv.hi) {
            if (newIv.hi.isFinite()) {
                // Pick smallest threshold >= newIv.hi
                Bound chosen = Bound::posInf();
                for (int64_t t : thresholds) {
                    if (t >= newIv.hi.value) {
                        chosen = Bound::finite(t);
                        break;
                    }
                }
                nhi = chosen;
            } else {
                nhi = Bound::posInf();
            }
        }
        Interval w{nlo, nhi, false};
        if (!w.isTop()) res[v] = w;
    }
    env_ = std::move(res);
}

void IntervalDomain::narrowWith(const AbstractDomain& next) {
    const auto* n = dynamic_cast<const IntervalDomain*>(&next);
    if (!n) return;
    if (bottom_) return;
    if (n->bottom_) {
        setBottom();
        return;
    }
    std::unordered_set<VarId> allVars;
    for (const auto& [v, _] : env_) allVars.insert(v);
    for (const auto& [v, _] : n->env_) allVars.insert(v);
    std::unordered_map<VarId, Interval> res;
    for (VarId v : allVars) {
        Interval oldIv = getInterval(v);
        Interval newIv = n->getInterval(v);
        Bound nlo = oldIv.lo.isNegInf() ? newIv.lo : (newIv.lo > oldIv.lo ? newIv.lo : oldIv.lo);
        Bound nhi = oldIv.hi.isPosInf() ? newIv.hi : (newIv.hi < oldIv.hi ? newIv.hi : oldIv.hi);
        if (nlo > nhi) {
            setBottom();
            return;
        }
        Interval nar{nlo, nhi, false};
        if (!nar.isTop()) res[v] = nar;
    }
    env_ = std::move(res);
}

Interval IntervalDomain::add(const Interval& a, const Interval& b) {
    if (a.isBottom() || b.isBottom()) return Interval::bot();
    return {Bound::add(a.lo, b.lo), Bound::add(a.hi, b.hi), false};
}

Interval IntervalDomain::sub(const Interval& a, const Interval& b) {
    if (a.isBottom() || b.isBottom()) return Interval::bot();
    return {Bound::add(a.lo, -b.hi), Bound::add(a.hi, -b.lo), false};
}

Interval IntervalDomain::mul(const Interval& a, const Interval& b) {
    if (a.isBottom() || b.isBottom()) return Interval::bot();
    if (auto ca = a.asConstant()) {
        if (*ca == 0) return Interval::constant(0);
        Bound p1 = Bound::mul(b.lo, *ca);
        Bound p2 = Bound::mul(b.hi, *ca);
        return {p1 < p2 ? p1 : p2, p1 > p2 ? p1 : p2, false};
    }
    if (auto cb = b.asConstant()) {
        return mul(b, a);
    }
    if (!a.lo.isFinite() || !a.hi.isFinite() || !b.lo.isFinite() || !b.hi.isFinite()) {
        if (a.lo >= Bound::finite(0) && b.lo >= Bound::finite(0)) {
            return {Bound::finite(0), Bound::posInf(), false};
        }
        return Interval::top();
    }
    Int128 vals[4] = {
        static_cast<Int128>(a.lo.value) * b.lo.value,
        static_cast<Int128>(a.lo.value) * b.hi.value,
        static_cast<Int128>(a.hi.value) * b.lo.value,
        static_cast<Int128>(a.hi.value) * b.hi.value
    };
    Int128 mn = vals[0], mx = vals[0];
    for (int i = 1; i < 4; ++i) {
        if (vals[i] < mn) mn = vals[i];
        if (vals[i] > mx) mx = vals[i];
    }
    return Interval::range(clampToI64(mn), clampToI64(mx));
}

Interval IntervalDomain::divTrunc(const Interval& a, const Interval& b) {
    if (a.isBottom() || b.isBottom()) return Interval::bot();
    if (auto cb = b.asConstant()) {
        int64_t d = *cb;
        if (d == 0) return Interval::bot();
        if (d > 0) {
            Bound nlo = a.lo.isFinite() ? Bound::finite(a.lo.value / d) : a.lo;
            Bound nhi = a.hi.isFinite() ? Bound::finite(a.hi.value / d) : a.hi;
            return {nlo, nhi, false};
        } else {
            Bound nlo = a.hi.isFinite() ? Bound::finite(a.hi.value / d) : -a.hi;
            Bound nhi = a.lo.isFinite() ? Bound::finite(a.lo.value / d) : -a.lo;
            return {nlo, nhi, false};
        }
    }
    if (a.lo >= Bound::finite(0) && b.lo >= Bound::finite(1)) {
        return {Bound::finite(0), a.hi, false};
    }
    return Interval::top();
}

// C++ truncating-toward-zero modulo: sign matches dividend a!
Interval IntervalDomain::modTrunc(const Interval& a, const Interval& b) {
    if (a.isBottom() || b.isBottom()) return Interval::bot();
    if (auto cb = b.asConstant()) {
        int64_t d = *cb;
        if (d == 0) return Interval::bot();
        int64_t ad = d > 0 ? d : -d;
        if (auto ca = a.asConstant()) {
            return Interval::constant(*ca % d);
        }
        // Check if entire interval lies in a single monotonic segment without wrapping
        if (a.lo.isFinite() && a.hi.isFinite()) {
            if (a.lo.value >= 0 && a.hi.value - a.lo.value < ad &&
                (a.lo.value / ad) == (a.hi.value / ad)) {
                return Interval::range(a.lo.value % ad, a.hi.value % ad);
            }
            if (a.hi.value <= 0 && a.hi.value - a.lo.value < ad &&
                (a.lo.value / ad) == (a.hi.value / ad)) {
                return Interval::range(a.lo.value % ad, a.hi.value % ad);
            }
        }
        int64_t lo = (a.lo >= Bound::finite(0)) ? 0 : -(ad - 1);
        int64_t hi = (a.hi <= Bound::finite(0)) ? 0 : (ad - 1);
        if (a.hi.isFinite() && a.hi.value < hi && a.hi.value >= 0) hi = a.hi.value;
        if (a.lo.isFinite() && a.lo.value > lo && a.lo.value <= 0) lo = a.lo.value;
        return Interval::range(lo, hi);
    }
    return Interval::top();
}

Interval IntervalDomain::shiftRight(const Interval& a, const Interval& b) {
    if (a.isBottom() || b.isBottom()) return Interval::bot();
    if (auto cb = b.asConstant()) {
        int64_t s = *cb;
        if (s < 0 || s >= 62) return Interval::top();
        int64_t d = int64_t(1) << s;
        Bound nlo = a.lo.isFinite()
                        ? Bound::finite(static_cast<int64_t>(floorDiv128(a.lo.value, d)))
                        : a.lo;
        Bound nhi = a.hi.isFinite()
                        ? Bound::finite(static_cast<int64_t>(floorDiv128(a.hi.value, d)))
                        : a.hi;
        return {nlo, nhi, false};
    }
    if (a.lo >= Bound::finite(0)) return {Bound::finite(0), a.hi, false};
    return Interval::top();
}

Interval IntervalDomain::shiftLeft(const Interval& a, const Interval& b) {
    if (a.isBottom() || b.isBottom()) return Interval::bot();
    if (auto cb = b.asConstant()) {
        int64_t s = *cb;
        if (s < 0 || s >= 60) return Interval::top();
        return mul(a, Interval::constant(int64_t(1) << s));
    }
    return Interval::top();
}

Interval IntervalDomain::bitAnd(const Interval& a, const Interval& b) {
    if (a.isBottom() || b.isBottom()) return Interval::bot();
    if (auto ca = a.asConstant(), cb = b.asConstant(); ca && cb) {
        return Interval::constant(*ca & *cb);
    }
    auto handleConstMask = [](const Interval& x, int64_t mask) -> Interval {
        if (mask >= 0) {
            int64_t hi = mask;
            if (x.lo >= Bound::finite(0) && x.hi.isFinite() && x.hi.value < hi) {
                hi = x.hi.value;
            }
            return Interval::range(0, hi);
        }
        return Interval::top();
    };
    if (auto cb = b.asConstant()) return handleConstMask(a, *cb);
    if (auto ca = a.asConstant()) return handleConstMask(b, *ca);
    if (a.lo >= Bound::finite(0) && b.lo >= Bound::finite(0)) {
        Bound hi = a.hi < b.hi ? a.hi : b.hi;
        return {Bound::finite(0), hi, false};
    }
    return Interval::top();
}

Interval IntervalDomain::bitXor(const Interval& a, const Interval& b) {
    if (a.isBottom() || b.isBottom()) return Interval::bot();
    if (auto ca = a.asConstant(), cb = b.asConstant(); ca && cb) {
        return Interval::constant(*ca ^ *cb);
    }
    if (auto cb = b.asConstant(); cb && *cb == 1) {
        // For any integer x: x - 1 <= (x ^ 1) <= x + 1, and if x >= 0 then x ^ 1 >= 0
        Bound nlo = a.lo >= Bound::finite(0) ? Bound::finite(0) : Bound::add(a.lo, Bound::finite(-1));
        if (a.lo.isFinite() && a.lo.value > 0) {
            nlo = Bound::finite(a.lo.value & ~int64_t(1));
        }
        Bound nhi = a.hi.isFinite() ? Bound::finite(a.hi.value | int64_t(1)) : Bound::posInf();
        return {nlo, nhi, false};
    }
    if (a.lo >= Bound::finite(0) && b.lo >= Bound::finite(0)) {
        return {Bound::finite(0), Bound::posInf(), false};
    }
    return Interval::top();
}

Interval IntervalDomain::evalExpr(const LinExpr& expr) const {
    if (bottom_) return Interval::bot();
    Interval res = Interval::constant(expr.constant);
    for (const auto& [v, c] : expr.terms) {
        Interval term = mul(getInterval(v), Interval::constant(c));
        res = add(res, term);
    }
    return res;
}

void IntervalDomain::assignLinear(VarId dst, const LinExpr& expr) {
    if (bottom_) return;
    setInterval(dst, evalExpr(expr));
}

void IntervalDomain::assignBinary(const AssignBinaryStmt& stmt) {
    if (bottom_) return;
    Interval lv = evalExpr(stmt.lhs);
    Interval rv = evalExpr(stmt.rhs);
    Interval res = Interval::top();
    switch (stmt.op) {
        case AssignBinaryStmt::Op::Mul: res = mul(lv, rv); break;
        case AssignBinaryStmt::Op::Div: res = divTrunc(lv, rv); break;
        case AssignBinaryStmt::Op::Mod: res = modTrunc(lv, rv); break;
        case AssignBinaryStmt::Op::BitAnd: res = bitAnd(lv, rv); break;
        case AssignBinaryStmt::Op::BitXor: res = bitXor(lv, rv); break;
        case AssignBinaryStmt::Op::ShiftLeft: res = shiftLeft(lv, rv); break;
        case AssignBinaryStmt::Op::ShiftRight: res = shiftRight(lv, rv); break;
        case AssignBinaryStmt::Op::LowBit:
            if (lv.lo >= Bound::finite(1)) {
                res = {Bound::finite(1), lv.hi, false};
            } else if (lv.isConstant()) {
                int64_t x = *lv.asConstant();
                res = Interval::constant(x & -x);
            } else if (lv.lo >= Bound::finite(0)) {
                res = {Bound::finite(0), lv.hi, false};
            }
            break;
    }
    setInterval(stmt.dst, res);
}

void IntervalDomain::assignRange(VarId dst, std::optional<int64_t> minVal,
                                 std::optional<int64_t> maxVal) {
    if (bottom_) return;
    Bound lo = minVal ? Bound::finite(*minVal) : Bound::negInf();
    Bound hi = maxVal ? Bound::finite(*maxVal) : Bound::posInf();
    setInterval(dst, {lo, hi, lo > hi});
}

void IntervalDomain::assumeLeqZero(const LinExpr& expr) {
    if (bottom_) return;
    if (expr.terms.empty()) {
        if (expr.constant > 0) setBottom();
        return;
    }
    // Check overall satisfiability
    Interval ev = evalExpr(expr);
    if (ev.isBottom() || ev.lo > Bound::finite(0)) {
        setBottom();
        return;
    }
    // Refine each variable v_k: coeff_k * v_k <= -constant - sum_{j != k} coeff_j * v_j
    for (size_t k = 0; k < expr.terms.size(); ++k) {
        VarId vk = expr.terms[k].first;
        int64_t ck = expr.terms[k].second;
        Interval rest = Interval::constant(expr.constant);
        for (size_t j = 0; j < expr.terms.size(); ++j) {
            if (j == k) continue;
            rest = add(rest, mul(getInterval(expr.terms[j].first), Interval::constant(expr.terms[j].second)));
        }
        // ck * vk <= -rest.lo
        Bound rhs = -rest.lo;
        if (!rhs.isFinite()) continue;
        if (ck > 0) {
            int64_t ub = clampToI64(floorDiv128(rhs.value, ck));
            refineInterval(vk, {Bound::negInf(), Bound::finite(ub), false});
        } else {
            int64_t lb = clampToI64(ceilDiv128(-rhs.value, -ck));
            refineInterval(vk, {Bound::finite(lb), Bound::posInf(), false});
        }
        if (bottom_) return;
    }
}

void IntervalDomain::assume(const Condition& cond) {
    if (bottom_) return;
    switch (cond.op) {
        case CmpOp::LE:
            assumeLeqZero(cond.expr);
            break;
        case CmpOp::LT:
            assumeLeqZero(cond.expr + LinExpr(1));
            break;
        case CmpOp::GE:
            assumeLeqZero(-cond.expr);
            break;
        case CmpOp::GT:
            assumeLeqZero(-cond.expr + LinExpr(1));
            break;
        case CmpOp::EQ:
            assumeLeqZero(cond.expr);
            assumeLeqZero(-cond.expr);
            break;
        case CmpOp::NE: {
            Interval ev = evalExpr(cond.expr);
            if (ev.isConstant() && *ev.asConstant() == 0) {
                setBottom();
                return;
            }
            // If single var != c and c equals lo or hi, tighten by 1
            if (cond.expr.terms.size() == 1 && (cond.expr.terms[0].second == 1 || cond.expr.terms[0].second == -1)) {
                VarId v = cond.expr.terms[0].first;
                int64_t val = cond.expr.terms[0].second == 1 ? -cond.expr.constant : cond.expr.constant;
                Interval iv = getInterval(v);
                if (iv.lo.isFinite() && iv.lo.value == val) {
                    refineInterval(v, {Bound::finite(val + 1), Bound::posInf(), false});
                }
                if (iv.hi.isFinite() && iv.hi.value == val) {
                    refineInterval(v, {Bound::negInf(), Bound::finite(val - 1), false});
                }
            }
            break;
        }
    }
}

void IntervalDomain::forget(VarId v) {
    env_.erase(v);
}

void IntervalDomain::renameAndProject(const std::unordered_map<VarId, VarId>& mapping) {
    if (bottom_) return;
    std::unordered_map<VarId, Interval> next;
    for (const auto& [oldV, newV] : mapping) {
        auto it = env_.find(oldV);
        if (it != env_.end()) {
            auto nit = next.find(newV);
            if (nit == next.end()) next[newV] = it->second;
            else next[newV] = Interval::meet(nit->second, it->second);
            if (next[newV].isBottom()) {
                setBottom();
                return;
            }
        }
    }
    env_ = std::move(next);
}

void IntervalDomain::projectTo(const std::vector<VarId>& keepVars) {
    if (bottom_) return;
    std::unordered_set<VarId> keep(keepVars.begin(), keepVars.end());
    for (auto it = env_.begin(); it != env_.end();) {
        if (keep.find(it->first) == keep.end()) it = env_.erase(it);
        else ++it;
    }
}

std::vector<LinearConstraint> IntervalDomain::exportLinearConstraints() const {
    std::vector<LinearConstraint> res;
    if (bottom_) return res;
    for (const auto& [v, iv] : env_) {
        if (iv.lo.isFinite()) {
            res.push_back({v, -1, kInvalidVar, 0, -iv.lo.value});
        }
        if (iv.hi.isFinite()) {
            res.push_back({v, 1, kInvalidVar, 0, iv.hi.value});
        }
    }
    return res;
}

void IntervalDomain::addLinearConstraint(const LinearConstraint& lc) {
    if (bottom_) return;
    LinExpr e(-lc.c);
    if (lc.v1 != kInvalidVar && lc.a != 0) e = e + LinExpr::var(lc.v1, lc.a);
    if (lc.v2 != kInvalidVar && lc.b != 0) e = e + LinExpr::var(lc.v2, lc.b);
    assumeLeqZero(e);
}

std::string IntervalDomain::formatInvariants(const std::vector<VarInfo>& vars,
                                             const std::vector<VarId>* focusVars) const {
    if (bottom_) return "{ bottom }";
    std::vector<VarId> ids;
    if (focusVars) {
        ids = *focusVars;
    } else {
        for (const auto& [v, _] : env_) ids.push_back(v);
        std::sort(ids.begin(), ids.end());
    }
    std::ostringstream oss;
    oss << "{ ";
    bool first = true;
    for (VarId v : ids) {
        Interval iv = getInterval(v);
        if (iv.isTop()) continue;
        if (!first) oss << ", ";
        first = false;
        std::string name = (v >= 0 && static_cast<size_t>(v) < vars.size()) ? vars[v].name : ("v" + std::to_string(v));
        if (iv.isConstant()) {
            oss << name << " == " << iv.lo.value;
        } else if (iv.lo.isFinite() && iv.hi.isFinite()) {
            oss << iv.lo.value << " <= " << name << " <= " << iv.hi.value;
        } else if (iv.lo.isFinite()) {
            oss << name << " >= " << iv.lo.value;
        } else {
            oss << name << " <= " << iv.hi.value;
        }
    }
    oss << " }";
    return oss.str();
}

} // namespace relbounds
