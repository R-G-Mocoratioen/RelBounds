#include "relbounds/domain/ReducedProduct.h"

#include <algorithm>
#include <set>
#include <sstream>
#include <unordered_set>

namespace relbounds {

std::unique_ptr<AbstractDomain> ReducedProduct::clone() const {
    return std::make_unique<ReducedProduct>(*this);
}

void ReducedProduct::checkBottom() {
    if (intervals_.isBottom() || congruences_.isBottom() || tvpi_.isBottom()) {
        setBottom();
    }
}

void ReducedProduct::reduce() {
    checkBottom();
    if (bottom_) return;

    // Collect active variables across all three subdomains
    std::set<VarId> vars;
    for (const auto& [v, _] : intervals_.env()) vars.insert(v);
    for (const auto& [v, _] : congruences_.env()) vars.insert(v);
    for (VarId v : tvpi_.activeVars()) vars.insert(v);

    // 1. Exchange 1D intervals & congruences (two passes for mutual tightening)
    for (int pass = 0; pass < 2; ++pass) {
        for (VarId v : vars) {
            Interval iv = Interval::meet(intervals_.getInterval(v), tvpi_.getInterval(v));
            Congruence cg = congruences_.getCongruence(v);
            iv = Congruence::tightenInterval(iv, cg);
            if (iv.isBottom()) {
                setBottom();
                return;
            }
            if (auto c = iv.asConstant()) {
                cg = Congruence::meet(cg, Congruence::constant(*c));
                if (cg.isBottom()) {
                    setBottom();
                    return;
                }
            }
            intervals_.setInterval(v, iv);
            congruences_.setCongruence(v, cg);
            tvpi_.refineInterval(v, iv);
            if (tvpi_.isBottom()) {
                setBottom();
                return;
            }
        }
    }

    // 2. Congruence -> TVPI 2D inequality tightening (e.g., 2*i+1 <= 2*n with odd/even -> <= 2*n - 1)
    std::unordered_map<VarId, std::pair<uint64_t, int64_t>> congMap;
    for (const auto& [v, cg] : congruences_.env()) {
        if (!cg.isTop()) {
            congMap[v] = {cg.mod, cg.rem};
        }
    }
    if (!congMap.empty()) {
        tvpi_.tightenWithCongruences(congMap);
        checkBottom();
        if (bottom_) return;
        // Sync tightened TVPI bounds back to intervals
        for (VarId v : vars) {
            Interval iv = Interval::meet(intervals_.getInterval(v), tvpi_.getInterval(v));
            if (iv.isBottom()) {
                setBottom();
                return;
            }
            intervals_.setInterval(v, iv);
        }
    }
}

bool ReducedProduct::leq(const AbstractDomain& other) const {
    const auto* o = dynamic_cast<const ReducedProduct*>(&other);
    if (!o) return false;
    if (bottom_) return true;
    if (o->bottom_) return false;
    return intervals_.leq(o->intervals_) &&
           congruences_.leq(o->congruences_) &&
           tvpi_.leq(o->tvpi_);
}

void ReducedProduct::joinWith(const AbstractDomain& other) {
    const auto* o = dynamic_cast<const ReducedProduct*>(&other);
    if (!o || o->bottom_) return;
    if (bottom_) {
        *this = *o;
        return;
    }
    intervals_.joinWith(o->intervals_);
    congruences_.joinWith(o->congruences_);
    tvpi_.joinWith(o->tvpi_);
    reduce();
}

void ReducedProduct::meetWith(const AbstractDomain& other) {
    const auto* o = dynamic_cast<const ReducedProduct*>(&other);
    if (!o || bottom_) return;
    if (o->bottom_) {
        setBottom();
        return;
    }
    intervals_.meetWith(o->intervals_);
    congruences_.meetWith(o->congruences_);
    tvpi_.meetWith(o->tvpi_);
    reduce();
}

void ReducedProduct::widenWith(const AbstractDomain& next,
                               const std::vector<int64_t>& thresholds) {
    const auto* n = dynamic_cast<const ReducedProduct*>(&next);
    if (!n || n->bottom_) return;
    if (bottom_) {
        *this = *n;
        return;
    }
    intervals_.widenWith(n->intervals_, thresholds);
    congruences_.widenWith(n->congruences_, thresholds);
    tvpi_.widenWith(n->tvpi_, thresholds);
    reduce();
}

void ReducedProduct::narrowWith(const AbstractDomain& next) {
    const auto* n = dynamic_cast<const ReducedProduct*>(&next);
    if (!n || bottom_) return;
    if (n->bottom_) {
        setBottom();
        return;
    }
    intervals_.narrowWith(n->intervals_);
    congruences_.narrowWith(n->congruences_);
    tvpi_.narrowWith(n->tvpi_);
    reduce();
}

void ReducedProduct::assignLinear(VarId dst, const LinExpr& expr) {
    if (bottom_) return;
    intervals_.assignLinear(dst, expr);
    congruences_.assignLinear(dst, expr);
    tvpi_.assignLinear(dst, expr);
    reduce();
}

void ReducedProduct::assignBinary(const AssignBinaryStmt& stmt) {
    if (bottom_) return;

    // Special Reduced-Product synergy for `dst = e ^ 1` (Dinic reverse edge / ZKW segment tree)!
    // Theorem: If 0 <= e <= U - 1 and U === 0 (mod 2) (U is even), then 0 <= (e ^ 1) <= U - 1!
    if (stmt.op == AssignBinaryStmt::Op::BitXor) {
        Interval rv = evalExpr(stmt.rhs);
        if (rv.asConstant() && *rv.asConstant() == 1) {
            if (auto sv = stmt.lhs.asSingleVar()) {
                VarId e = *sv;
                Interval eIv = getInterval(e);
                // Discover all variables U such that e <= U - 1 and U === 0 (mod 2) BEFORE updating dst
                std::vector<VarId> evenUpperVars;
                if (eIv.lo >= Bound::finite(0)) {
                    for (VarId u : tvpi_.activeVars()) {
                        if (u == e || u == stmt.dst) continue;
                        Congruence uCong = congruences_.getCongruence(u);
                        bool uIsEven = (uCong.isConstant() && (uCong.rem % 2 == 0)) ||
                                       (uCong.mod > 0 && uCong.mod % 2 == 0 && uCong.rem % 2 == 0);
                        if (!uIsEven) continue;
                        // Check if TVPI entails e - u <= -1 (i.e. e <= u - 1)
                        Interval diff = tvpi_.evalExpr(LinExpr::var(e) - LinExpr::var(u));
                        if (diff.hi.isFinite() && diff.hi.value <= -1) {
                            evenUpperVars.push_back(u);
                        }
                    }
                }
                intervals_.assignBinary(stmt);
                congruences_.assignBinary(stmt);
                tvpi_.assignBinary(stmt);
                checkBottom();
                if (bottom_) return;
                // Inject exact even-bound closure: 0 <= dst <= U - 1!
                if (eIv.lo >= Bound::finite(0)) {
                    tvpi_.refineInterval(stmt.dst, {Bound::finite(0), Bound::posInf(), false});
                    for (VarId u : evenUpperVars) {
                        tvpi_.addPairConstraint(stmt.dst, u, 1, -1, -1); // dst - u <= -1
                    }
                }
                reduce();
                return;
            }
        }
    }

    // Standard transfer on all three subdomains
    intervals_.assignBinary(stmt);
    congruences_.assignBinary(stmt);
    tvpi_.assignBinary(stmt);
    reduce();
}

void ReducedProduct::assignRange(VarId dst, std::optional<int64_t> minVal,
                                 std::optional<int64_t> maxVal) {
    if (bottom_) return;
    intervals_.assignRange(dst, minVal, maxVal);
    congruences_.assignRange(dst, minVal, maxVal);
    tvpi_.assignRange(dst, minVal, maxVal);
    reduce();
}

void ReducedProduct::assume(const Condition& cond) {
    if (bottom_) return;
    intervals_.assume(cond);
    congruences_.assume(cond);
    tvpi_.assume(cond);
    reduce();
}

void ReducedProduct::forget(VarId v) {
    if (bottom_) return;
    intervals_.forget(v);
    congruences_.forget(v);
    tvpi_.forget(v);
}

void ReducedProduct::renameAndProject(const std::unordered_map<VarId, VarId>& mapping) {
    if (bottom_) return;
    intervals_.renameAndProject(mapping);
    congruences_.renameAndProject(mapping);
    tvpi_.renameAndProject(mapping);
    reduce();
}

void ReducedProduct::projectTo(const std::vector<VarId>& keepVars) {
    if (bottom_) return;
    intervals_.projectTo(keepVars);
    congruences_.projectTo(keepVars);
    tvpi_.projectTo(keepVars);
    reduce();
}

Interval ReducedProduct::getInterval(VarId v) const {
    if (bottom_) return Interval::bot();
    return Interval::meet(intervals_.getInterval(v), tvpi_.getInterval(v));
}

Interval ReducedProduct::evalExpr(const LinExpr& expr) const {
    if (bottom_) return Interval::bot();
    Interval iv1 = tvpi_.evalExpr(expr);
    Interval iv2 = intervals_.evalExpr(expr);
    Interval iv = Interval::meet(iv1, iv2);
    Congruence cg = congruences_.evalCongruence(expr);
    return Congruence::tightenInterval(iv, cg);
}

std::vector<LinearConstraint> ReducedProduct::exportLinearConstraints() const {
    if (bottom_) return {};
    return tvpi_.exportLinearConstraints();
}

std::vector<CongruenceConstraint> ReducedProduct::exportCongruences() const {
    if (bottom_) return {};
    return congruences_.exportCongruences();
}

void ReducedProduct::addLinearConstraint(const LinearConstraint& lc) {
    if (bottom_) return;
    intervals_.addLinearConstraint(lc);
    tvpi_.addLinearConstraint(lc);
    reduce();
}

void ReducedProduct::addCongruenceConstraint(const CongruenceConstraint& cc) {
    if (bottom_) return;
    congruences_.addCongruenceConstraint(cc);
    reduce();
}

std::string ReducedProduct::formatInvariants(const std::vector<VarInfo>& vars,
                                             const std::vector<VarId>* focusVars) const {
    if (bottom_) return "{ bottom }";
    std::string tvpiStr = tvpi_.formatInvariants(vars, focusVars);
    std::string congStr = congruences_.formatInvariants(vars, focusVars);
    if (congStr == "{  }") return tvpiStr;
    // Merge congruence parts inside braces
    if (tvpiStr.size() >= 4 && congStr.size() >= 4) {
        std::string innerT = tvpiStr.substr(2, tvpiStr.size() - 4);
        std::string innerC = congStr.substr(2, congStr.size() - 4);
        if (innerT.empty()) return "{ " + innerC + " }";
        if (innerC.empty()) return "{ " + innerT + " }";
        return "{ " + innerT + ", " + innerC + " }";
    }
    return tvpiStr;
}

std::unique_ptr<AbstractDomain> makeDomain(DomainKind kind) {
    switch (kind) {
        case DomainKind::Interval: return std::make_unique<IntervalDomain>();
        case DomainKind::Octagon: return std::make_unique<OctagonDBM>();
        case DomainKind::Tvpi: return std::make_unique<PackedTvpi>();
        case DomainKind::Product: return std::make_unique<ReducedProduct>();
    }
    return std::make_unique<ReducedProduct>();
}

} // namespace relbounds
