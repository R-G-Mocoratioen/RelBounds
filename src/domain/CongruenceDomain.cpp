#include "relbounds/domain/CongruenceDomain.h"

#include <algorithm>
#include <numeric>
#include <sstream>
#include <unordered_set>

namespace relbounds {

namespace {

int64_t posMod(Int128 a, uint64_t m) {
    Int128 mm = static_cast<Int128>(m);
    Int128 r = a % mm;
    if (r < 0) r += mm;
    return static_cast<int64_t>(r);
}

// Extended Euclidean algorithm: returns g = gcd(a, b) with a*x + b*y = g
Int128 extGcd(Int128 a, Int128 b, Int128& x, Int128& y) {
    if (b == 0) {
        x = (a >= 0) ? 1 : -1;
        y = 0;
        return a >= 0 ? a : -a;
    }
    Int128 x1 = 0, y1 = 0;
    Int128 g = extGcd(b, a % b, x1, y1);
    x = y1;
    y = x1 - (a / b) * y1;
    return g;
}

} // namespace

Congruence Congruence::make(uint64_t m, int64_t r) {
    if (m == 0) return {0, r, false};
    if (m == 1) return {1, 0, false};
    return {m, posMod(r, m), false};
}

bool Congruence::leq(const Congruence& o) const {
    if (bottom) return true;
    if (o.bottom) return false;
    if (o.mod == 1) return true;
    if (o.mod == 0) return mod == 0 && rem == o.rem;
    if (mod == 0) return posMod(rem, o.mod) == o.rem;
    return (mod % o.mod == 0) && (posMod(rem, o.mod) == o.rem);
}

Congruence Congruence::join(const Congruence& a, const Congruence& b) {
    if (a.bottom) return b;
    if (b.bottom) return a;
    Int128 diff = abs128(static_cast<Int128>(a.rem) - static_cast<Int128>(b.rem));
    Int128 g = gcd128(static_cast<Int128>(a.mod), static_cast<Int128>(b.mod));
    g = gcd128(g, diff);
    if (g == 0) return constant(a.rem);
    if (g > static_cast<Int128>(std::numeric_limits<uint64_t>::max() / 4)) {
        return top();
    }
    return make(static_cast<uint64_t>(g), a.rem);
}

Congruence Congruence::meet(const Congruence& a, const Congruence& b) {
    if (a.bottom || b.bottom) return bot();
    if (a.isTop()) return b;
    if (b.isTop()) return a;
    if (a.isConstant() && b.isConstant()) {
        return a.rem == b.rem ? a : bot();
    }
    if (a.isConstant()) {
        return posMod(a.rem, b.mod) == b.rem ? a : bot();
    }
    if (b.isConstant()) {
        return posMod(b.rem, a.mod) == a.rem ? b : bot();
    }
    Int128 x = 0, y = 0;
    Int128 m1 = static_cast<Int128>(a.mod);
    Int128 m2 = static_cast<Int128>(b.mod);
    Int128 g = extGcd(m1, m2, x, y);
    Int128 diff = static_cast<Int128>(b.rem) - static_cast<Int128>(a.rem);
    if (diff % g != 0) return bot();
    Int128 lcm = (m1 / g) * m2;
    if (lcm > static_cast<Int128>(std::numeric_limits<int64_t>::max() / 4)) {
        // Sound over-approximation if LCM overflows 64-bit
        return m1 >= m2 ? a : b;
    }
    Int128 k = (diff / g) * x;
    Int128 r = static_cast<Int128>(a.rem) + m1 * (k % (m2 / g));
    return make(static_cast<uint64_t>(lcm), posMod(r, static_cast<uint64_t>(lcm)));
}

Congruence Congruence::add(const Congruence& a, const Congruence& b) {
    if (a.bottom || b.bottom) return bot();
    Int128 g = gcd128(static_cast<Int128>(a.mod), static_cast<Int128>(b.mod));
    Int128 r = static_cast<Int128>(a.rem) + static_cast<Int128>(b.rem);
    if (g == 0) return constant(clampToI64(r));
    return make(static_cast<uint64_t>(g), posMod(r, static_cast<uint64_t>(g)));
}

Congruence Congruence::sub(const Congruence& a, const Congruence& b) {
    if (a.bottom || b.bottom) return bot();
    Int128 g = gcd128(static_cast<Int128>(a.mod), static_cast<Int128>(b.mod));
    Int128 r = static_cast<Int128>(a.rem) - static_cast<Int128>(b.rem);
    if (g == 0) return constant(clampToI64(r));
    return make(static_cast<uint64_t>(g), posMod(r, static_cast<uint64_t>(g)));
}

Congruence Congruence::scale(const Congruence& a, int64_t c) {
    if (a.bottom) return bot();
    if (c == 0) return constant(0);
    Int128 ac = abs128(c);
    Int128 nm = static_cast<Int128>(a.mod) * ac;
    Int128 nr = static_cast<Int128>(a.rem) * static_cast<Int128>(c);
    if (nm > static_cast<Int128>(std::numeric_limits<int64_t>::max() / 4)) {
        return make(static_cast<uint64_t>(ac), 0);
    }
    if (nm == 0) return constant(clampToI64(nr));
    return make(static_cast<uint64_t>(nm), posMod(nr, static_cast<uint64_t>(nm)));
}

Congruence Congruence::mul(const Congruence& a, const Congruence& b) {
    if (a.bottom || b.bottom) return bot();
    if (a.isConstant()) return scale(b, a.rem);
    if (b.isConstant()) return scale(a, b.rem);
    Int128 m1 = static_cast<Int128>(a.mod);
    Int128 m2 = static_cast<Int128>(b.mod);
    Int128 g = gcd128(m1 * m2, gcd128(m1 * abs128(b.rem), m2 * abs128(a.rem)));
    Int128 nr = static_cast<Int128>(a.rem) * static_cast<Int128>(b.rem);
    if (g == 0) return constant(clampToI64(nr));
    if (g > static_cast<Int128>(std::numeric_limits<int64_t>::max() / 4)) return top();
    return make(static_cast<uint64_t>(g), posMod(nr, static_cast<uint64_t>(g)));
}

Interval Congruence::tightenInterval(const Interval& iv, const Congruence& c) {
    if (iv.isBottom() || c.isBottom()) return Interval::bot();
    if (c.isTop()) return iv;
    if (c.isConstant()) {
        return Interval::meet(iv, Interval::constant(c.rem));
    }
    Bound nlo = iv.lo;
    Bound nhi = iv.hi;
    Int128 m = static_cast<Int128>(c.mod);
    if (nlo.isFinite()) {
        // Smallest x >= lo such that x === rem (mod m)
        Int128 diff = static_cast<Int128>(c.rem) - static_cast<Int128>(nlo.value);
        Int128 rem = diff % m;
        if (rem < 0) rem += m;
        nlo = Bound::finite(clampToI64(static_cast<Int128>(nlo.value) + rem));
    }
    if (nhi.isFinite()) {
        // Largest x <= hi such that x === rem (mod m)
        Int128 diff = static_cast<Int128>(nhi.value) - static_cast<Int128>(c.rem);
        Int128 rem = diff % m;
        if (rem < 0) rem += m;
        nhi = Bound::finite(clampToI64(static_cast<Int128>(nhi.value) - rem));
    }
    if (nlo > nhi) return Interval::bot();
    return {nlo, nhi, false};
}

std::string Congruence::str() const {
    if (bottom) return "bottom";
    if (mod == 0) return std::to_string(rem);
    if (mod == 1) return "Z";
    return std::to_string(rem) + " (mod " + std::to_string(mod) + ")";
}

std::unique_ptr<AbstractDomain> CongruenceDomain::clone() const {
    return std::make_unique<CongruenceDomain>(*this);
}

Congruence CongruenceDomain::getCongruence(VarId v) const {
    if (bottom_) return Congruence::bot();
    auto it = env_.find(v);
    if (it == env_.end()) return Congruence::top();
    return it->second;
}

void CongruenceDomain::setCongruence(VarId v, const Congruence& c) {
    if (bottom_) return;
    if (c.isBottom()) {
        setBottom();
        return;
    }
    if (c.isTop()) env_.erase(v);
    else env_[v] = c;
}

void CongruenceDomain::refineCongruence(VarId v, const Congruence& c) {
    if (bottom_) return;
    setCongruence(v, Congruence::meet(getCongruence(v), c));
}

bool CongruenceDomain::leq(const AbstractDomain& other) const {
    const auto* o = dynamic_cast<const CongruenceDomain*>(&other);
    if (!o) return false;
    if (bottom_) return true;
    if (o->bottom_) return false;
    for (const auto& [v, oc] : o->env_) {
        if (!getCongruence(v).leq(oc)) return false;
    }
    return true;
}

void CongruenceDomain::joinWith(const AbstractDomain& other) {
    const auto* o = dynamic_cast<const CongruenceDomain*>(&other);
    if (!o || o->bottom_) return;
    if (bottom_) {
        *this = *o;
        return;
    }
    std::unordered_map<VarId, Congruence> res;
    for (const auto& [v, tc] : env_) {
        auto it = o->env_.find(v);
        if (it == o->env_.end()) continue;
        Congruence j = Congruence::join(tc, it->second);
        if (!j.isTop()) res[v] = j;
    }
    env_ = std::move(res);
}

void CongruenceDomain::meetWith(const AbstractDomain& other) {
    const auto* o = dynamic_cast<const CongruenceDomain*>(&other);
    if (!o || bottom_) return;
    if (o->bottom_) {
        setBottom();
        return;
    }
    for (const auto& [v, oc] : o->env_) {
        refineCongruence(v, oc);
        if (bottom_) return;
    }
}

Congruence CongruenceDomain::evalCongruence(const LinExpr& expr) const {
    if (bottom_) return Congruence::bot();
    Congruence res = Congruence::constant(expr.constant);
    for (const auto& [v, c] : expr.terms) {
        res = Congruence::add(res, Congruence::scale(getCongruence(v), c));
    }
    return res;
}

void CongruenceDomain::assignLinear(VarId dst, const LinExpr& expr) {
    if (bottom_) return;
    setCongruence(dst, evalCongruence(expr));
}

void CongruenceDomain::assignBinary(const AssignBinaryStmt& stmt) {
    if (bottom_) return;
    Congruence lc = evalCongruence(stmt.lhs);
    Congruence rc = evalCongruence(stmt.rhs);
    Congruence res = Congruence::top();
    switch (stmt.op) {
        case AssignBinaryStmt::Op::Mul:
            res = Congruence::mul(lc, rc);
            break;
        case AssignBinaryStmt::Op::Div:
            if (rc.isConstant() && rc.rem != 0) {
                int64_t d = rc.rem;
                if (lc.isConstant()) {
                    res = Congruence::constant(lc.rem / d);
                } else if (lc.mod > 0 && lc.mod % static_cast<uint64_t>(d > 0 ? d : -d) == 0 &&
                           lc.rem % d == 0) {
                    uint64_t ad = static_cast<uint64_t>(d > 0 ? d : -d);
                    res = Congruence::make(lc.mod / ad, lc.rem / d);
                }
            }
            break;
        case AssignBinaryStmt::Op::Mod:
            if (rc.isConstant() && rc.rem != 0) {
                int64_t d = rc.rem;
                uint64_t ad = static_cast<uint64_t>(d > 0 ? d : -d);
                if (lc.isConstant()) {
                    res = Congruence::constant(lc.rem % d);
                } else if (lc.mod > 0 && lc.mod % ad == 0) {
                    // Preserves residue modulo ad (even if sign can be negative, x % d === x (mod ad)!)
                    res = Congruence::make(ad, lc.rem);
                }
            }
            break;
        case AssignBinaryStmt::Op::ShiftLeft:
            if (rc.isConstant() && rc.rem >= 0 && rc.rem < 60) {
                res = Congruence::scale(lc, int64_t(1) << rc.rem);
            }
            break;
        case AssignBinaryStmt::Op::ShiftRight:
            if (rc.isConstant() && rc.rem >= 0 && rc.rem < 60) {
                int64_t d = int64_t(1) << rc.rem;
                if (lc.isConstant()) {
                    res = Congruence::constant(static_cast<int64_t>(floorDiv128(lc.rem, d)));
                } else if (lc.mod > 0 && lc.mod % static_cast<uint64_t>(d) == 0) {
                    res = Congruence::make(lc.mod / static_cast<uint64_t>(d),
                                           static_cast<int64_t>(floorDiv128(lc.rem, d)));
                }
            }
            break;
        case AssignBinaryStmt::Op::BitAnd:
            if (lc.isConstant() && rc.isConstant()) {
                res = Congruence::constant(lc.rem & rc.rem);
            } else if (rc.isConstant() && rc.rem == 1 && lc.mod > 0 && lc.mod % 2 == 0) {
                res = Congruence::constant(lc.rem & 1);
            } else if (lc.isConstant() && lc.rem == 1 && rc.mod > 0 && rc.mod % 2 == 0) {
                res = Congruence::constant(rc.rem & 1);
            }
            break;
        case AssignBinaryStmt::Op::BitXor:
            if (lc.isConstant() && rc.isConstant()) {
                res = Congruence::constant(lc.rem ^ rc.rem);
            } else if (rc.isConstant() && rc.rem == 1 && lc.mod > 0 && lc.mod % 2 == 0) {
                res = Congruence::make(2, (lc.rem + 1) & 1);
            } else if (lc.isConstant() && lc.rem == 1 && rc.mod > 0 && rc.mod % 2 == 0) {
                res = Congruence::make(2, (rc.rem + 1) & 1);
            }
            break;
        case AssignBinaryStmt::Op::LowBit:
            if (lc.isConstant()) {
                res = Congruence::constant(lc.rem & -lc.rem);
            }
            break;
    }
    setCongruence(stmt.dst, res);
}

void CongruenceDomain::assignRange(VarId dst, std::optional<int64_t> minVal,
                                   std::optional<int64_t> maxVal) {
    if (bottom_) return;
    if (minVal && maxVal && *minVal == *maxVal) {
        setCongruence(dst, Congruence::constant(*minVal));
    } else if (minVal && maxVal && *minVal > *maxVal) {
        setBottom();
    } else {
        forget(dst);
    }
}

void CongruenceDomain::assume(const Condition& cond) {
    if (bottom_) return;
    if (cond.op == CmpOp::EQ) {
        Congruence ev = evalCongruence(cond.expr);
        // 0 must be in ev
        if (ev.isBottom() || (ev.isConstant() && ev.rem != 0) || (ev.mod > 1 && ev.rem != 0)) {
            setBottom();
            return;
        }
        // Refine each variable: ck * vk == -constant - rest
        for (size_t k = 0; k < cond.expr.terms.size(); ++k) {
            VarId vk = cond.expr.terms[k].first;
            int64_t ck = cond.expr.terms[k].second;
            Congruence rhs = Congruence::constant(-cond.expr.constant);
            for (size_t j = 0; j < cond.expr.terms.size(); ++j) {
                if (j == k) continue;
                rhs = Congruence::sub(rhs, Congruence::scale(getCongruence(cond.expr.terms[j].first),
                                                             cond.expr.terms[j].second));
            }
            if (ck == 1) {
                refineCongruence(vk, rhs);
            } else if (ck == -1) {
                refineCongruence(vk, Congruence::scale(rhs, -1));
            } else {
                // ck * vk === rhs.rem (mod rhs.mod)
                if (rhs.isConstant()) {
                    if (rhs.rem % ck != 0) {
                        setBottom();
                        return;
                    }
                    refineCongruence(vk, Congruence::constant(rhs.rem / ck));
                } else if (rhs.mod > 1) {
                    Int128 ack = abs128(ck);
                    Int128 g = gcd128(ack, static_cast<Int128>(rhs.mod));
                    if (rhs.rem % static_cast<int64_t>(g) != 0) {
                        setBottom();
                        return;
                    }
                    // Solve (ck/g)*vk === (rhs.rem/g) (mod rhs.mod/g)
                    Int128 x = 0, y = 0;
                    Int128 a = static_cast<Int128>(ck) / g;
                    Int128 m = static_cast<Int128>(rhs.mod) / g;
                    extGcd(a, m, x, y);
                    Int128 sol = (static_cast<Int128>(rhs.rem) / g) * x;
                    if (m > 0) {
                        refineCongruence(vk, Congruence::make(static_cast<uint64_t>(m),
                                                              posMod(sol, static_cast<uint64_t>(m))));
                    }
                }
            }
            if (bottom_) return;
        }
    } else if (cond.op == CmpOp::NE) {
        Congruence ev = evalCongruence(cond.expr);
        if (ev.isConstant() && ev.rem == 0) setBottom();
    }
}

void CongruenceDomain::forget(VarId v) {
    env_.erase(v);
}

void CongruenceDomain::renameAndProject(const std::unordered_map<VarId, VarId>& mapping) {
    if (bottom_) return;
    std::unordered_map<VarId, Congruence> next;
    for (const auto& [oldV, newV] : mapping) {
        auto it = env_.find(oldV);
        if (it != env_.end()) {
            auto nit = next.find(newV);
            if (nit == next.end()) next[newV] = it->second;
            else next[newV] = Congruence::meet(nit->second, it->second);
            if (next[newV].isBottom()) {
                setBottom();
                return;
            }
        }
    }
    env_ = std::move(next);
}

void CongruenceDomain::projectTo(const std::vector<VarId>& keepVars) {
    if (bottom_) return;
    std::unordered_set<VarId> keep(keepVars.begin(), keepVars.end());
    for (auto it = env_.begin(); it != env_.end();) {
        if (keep.find(it->first) == keep.end()) it = env_.erase(it);
        else ++it;
    }
}

Interval CongruenceDomain::getInterval(VarId v) const {
    if (bottom_) return Interval::bot();
    Congruence c = getCongruence(v);
    if (c.isConstant()) return Interval::constant(c.rem);
    return Interval::top();
}

Interval CongruenceDomain::evalExpr(const LinExpr& expr) const {
    if (bottom_) return Interval::bot();
    Congruence c = evalCongruence(expr);
    if (c.isConstant()) return Interval::constant(c.rem);
    return Interval::top();
}

std::vector<LinearConstraint> CongruenceDomain::exportLinearConstraints() const {
    std::vector<LinearConstraint> res;
    if (bottom_) return res;
    for (const auto& [v, c] : env_) {
        if (c.isConstant()) {
            res.push_back({v, 1, kInvalidVar, 0, c.rem});
            res.push_back({v, -1, kInvalidVar, 0, -c.rem});
        }
    }
    return res;
}

std::vector<CongruenceConstraint> CongruenceDomain::exportCongruences() const {
    std::vector<CongruenceConstraint> res;
    if (bottom_) return res;
    for (const auto& [v, c] : env_) {
        if (!c.isTop()) {
            res.push_back({v, c.mod, c.rem});
        }
    }
    return res;
}

void CongruenceDomain::addLinearConstraint(const LinearConstraint& lc) {
    (void)lc; // Inequalities do not refine congruence unless paired as equalities
}

void CongruenceDomain::addCongruenceConstraint(const CongruenceConstraint& cc) {
    if (bottom_) return;
    refineCongruence(cc.var, Congruence::make(cc.mod, cc.rem));
}

std::string CongruenceDomain::formatInvariants(const std::vector<VarInfo>& vars,
                                               const std::vector<VarId>* focusVars) const {
    if (bottom_) return "{ bottom }";
    std::vector<VarId> ids;
    if (focusVars) ids = *focusVars;
    else {
        for (const auto& [v, _] : env_) ids.push_back(v);
        std::sort(ids.begin(), ids.end());
    }
    std::ostringstream oss;
    oss << "{ ";
    bool first = true;
    for (VarId v : ids) {
        Congruence c = getCongruence(v);
        if (c.isTop() || c.isConstant()) continue;
        if (!first) oss << ", ";
        first = false;
        std::string name = (v >= 0 && static_cast<size_t>(v) < vars.size()) ? vars[v].name : ("v" + std::to_string(v));
        oss << name << " == " << c.str();
    }
    oss << " }";
    return oss.str();
}

} // namespace relbounds
