#include "relbounds/domain/TvpiDomain.h"
#include "relbounds/domain/IntervalDomain.h"

#include <algorithm>
#include <deque>
#include <set>
#include <sstream>

namespace relbounds {

std::unique_ptr<AbstractDomain> TvpiDomain::clone() const {
    return std::make_unique<TvpiDomain>(*this);
}

Interval TvpiDomain::getInterval(VarId v) const {
    if (bottom_) return Interval::bot();
    auto it = bounds_.find(v);
    if (it == bounds_.end()) return Interval::top();
    return it->second;
}

void TvpiDomain::setInterval(VarId v, const Interval& iv) {
    if (bottom_) return;
    if (iv.isBottom()) {
        setBottom();
        return;
    }
    if (iv.isTop()) bounds_.erase(v);
    else bounds_[v] = iv;
}

void TvpiDomain::refineInterval(VarId v, const Interval& iv) {
    if (bottom_) return;
    Interval merged = Interval::meet(getInterval(v), iv);
    if (merged.isBottom()) {
        setBottom();
        return;
    }
    setInterval(v, merged);
}

void TvpiDomain::syncBoundsIntoPair(VarPair vp, PlanarPoly& poly) {
    if (bottom_ || poly.isBottom()) return;
    Interval iu = getInterval(vp.u);
    Interval iv = getInterval(vp.v);
    if (iu.lo.isFinite()) poly.addConstraint(-1, 0, -iu.lo.value);
    if (iu.hi.isFinite()) poly.addConstraint(1, 0, iu.hi.value);
    if (iv.lo.isFinite()) poly.addConstraint(0, -1, -iv.lo.value);
    if (iv.hi.isFinite()) poly.addConstraint(0, 1, iv.hi.value);
    if (poly.isBottom()) setBottom();
}

bool TvpiDomain::syncPairIntoBounds(VarPair vp, const PlanarPoly& poly) {
    if (bottom_) return false;
    if (poly.isBottom()) {
        setBottom();
        return true;
    }
    Interval oldU = getInterval(vp.u);
    Interval oldV = getInterval(vp.v);
    Interval newU = Interval::meet(oldU, poly.projectX());
    Interval newV = Interval::meet(oldV, poly.projectY());
    if (newU.isBottom() || newV.isBottom()) {
        setBottom();
        return true;
    }
    bool changed = (newU != oldU) || (newV != oldV);
    setInterval(vp.u, newU);
    setInterval(vp.v, newV);
    return changed;
}

void TvpiDomain::addPairConstraint(VarId u, VarId v, Int128 a, Int128 b, Int128 c) {
    if (bottom_) return;
    if (u == v) {
        Int128 coeff = a + b;
        if (coeff == 0) {
            if (c < 0) setBottom();
            return;
        }
        if (coeff > 0) {
            refineInterval(u, {Bound::negInf(), Bound::finite(clampToI64(floorDiv128(c, coeff))), false});
        } else {
            refineInterval(u, {Bound::finite(clampToI64(ceilDiv128(-c, -coeff))), Bound::posInf(), false});
        }
        return;
    }
    if (a == 0) {
        if (b == 0) {
            if (c < 0) setBottom();
        } else if (b > 0) {
            refineInterval(v, {Bound::negInf(), Bound::finite(clampToI64(floorDiv128(c, b))), false});
        } else {
            refineInterval(v, {Bound::finite(clampToI64(ceilDiv128(-c, -b))), Bound::posInf(), false});
        }
        return;
    }
    if (b == 0) {
        if (a > 0) {
            refineInterval(u, {Bound::negInf(), Bound::finite(clampToI64(floorDiv128(c, a))), false});
        } else {
            refineInterval(u, {Bound::finite(clampToI64(ceilDiv128(-c, -a))), Bound::posInf(), false});
        }
        return;
    }
    if (u > v) {
        std::swap(u, v);
        std::swap(a, b);
    }
    VarPair vp{u, v};
    auto& poly = pairs_[vp];
    syncBoundsIntoPair(vp, poly);
    if (bottom_) return;
    poly.addConstraint(a, b, c);
    if (poly.isBottom()) {
        setBottom();
        return;
    }
    syncPairIntoBounds(vp, poly);
}

PlanarPoly TvpiDomain::getPairPoly(VarId u, VarId v) const {
    if (bottom_) return PlanarPoly::bot();
    bool swapped = false;
    if (u > v) {
        std::swap(u, v);
        swapped = true;
    }
    VarPair vp{u, v};
    PlanarPoly res;
    auto it = pairs_.find(vp);
    if (it != pairs_.end()) {
        res = it->second;
    }
    Interval iu = getInterval(u);
    Interval iv = getInterval(v);
    if (iu.lo.isFinite()) res.addConstraint(-1, 0, -iu.lo.value);
    if (iu.hi.isFinite()) res.addConstraint(1, 0, iu.hi.value);
    if (iv.lo.isFinite()) res.addConstraint(0, -1, -iv.lo.value);
    if (iv.hi.isFinite()) res.addConstraint(0, 1, iv.hi.value);
    return swapped ? res.swapped() : res;
}

bool TvpiDomain::hasRelationalPair(VarId u, VarId v) const {
    if (bottom_ || u == v) return false;
    VarPair vp = VarPair::make(u, v);
    auto it = pairs_.find(vp);
    if (it == pairs_.end()) return false;
    for (const auto& hp : it->second.planes()) {
        if (hp.a != 0 && hp.b != 0) return true;
    }
    return false;
}

std::vector<VarId> TvpiDomain::activeVars() const {
    std::set<VarId> s;
    for (const auto& [v, _] : bounds_) s.insert(v);
    for (const auto& [vp, _] : pairs_) {
        s.insert(vp.u);
        s.insert(vp.v);
    }
    return std::vector<VarId>(s.begin(), s.end());
}

void TvpiDomain::close() {
    if (bottom_) return;

    // 1. Sync all 1D bounds into existing pairs and back
    for (auto& [vp, poly] : pairs_) {
        syncBoundsIntoPair(vp, poly);
        if (bottom_) return;
        syncPairIntoBounds(vp, poly);
        if (bottom_) return;
    }

    // 2. Bounded worklist planar transitive closure across variable triples (x, y, z)
    std::vector<VarId> vars = activeVars();
    if (vars.size() <= 2) return;

    // Build adjacency list of variables connected by pairs_
    constexpr int kMaxClosureRounds = 4;
    for (int round = 0; round < kMaxClosureRounds; ++round) {
        bool anyChanged = false;
        std::unordered_map<VarId, std::vector<VarId>> adj;
        for (const auto& [vp, poly] : pairs_) {
            if (!poly.isTop()) {
                adj[vp.u].push_back(vp.v);
                adj[vp.v].push_back(vp.u);
            }
        }
        // Snapshot current pairs to iterate safely
        std::vector<std::pair<VarPair, PlanarPoly>> snap(pairs_.begin(), pairs_.end());
        for (const auto& [vp1, p1] : snap) {
            if (bottom_) return;
            // Try composing vp1=(a, b) with any neighbor c of b (and of a)
            auto composeAtPivot = [&](VarId x, VarId y, const PlanarPoly& pXY) {
                auto nit = adj.find(y);
                if (nit == adj.end()) return;
                for (VarId z : nit->second) {
                    if (z == x || z == y) continue;
                    PlanarPoly pYZ = getPairPoly(y, z);
                    auto derived = PlanarPoly::composeEliminateMiddle(pXY, pYZ);
                    if (derived.empty()) continue;
                    VarPair target = VarPair::make(x, z);
                    bool swapXZ = (x > z);
                    auto& targetPoly = pairs_[target];
                    if (targetPoly.isTop()) syncBoundsIntoPair(target, targetPoly);
                    for (const auto& hp : derived) {
                        Int128 a = swapXZ ? hp.b : hp.a;
                        Int128 b = swapXZ ? hp.a : hp.b;
                        if (targetPoly.addConstraint(a, b, hp.c)) {
                            anyChanged = true;
                        }
                        if (targetPoly.isBottom()) {
                            setBottom();
                            return;
                        }
                    }
                    if (syncPairIntoBounds(target, targetPoly)) {
                        anyChanged = true;
                    }
                    if (bottom_) return;
                }
            };
            composeAtPivot(vp1.u, vp1.v, p1);
            if (bottom_) return;
            composeAtPivot(vp1.v, vp1.u, p1.swapped());
            if (bottom_) return;
        }
        // Re-sync 1D bounds into pairs if bounds tightened
        if (anyChanged) {
            for (auto& [vp, poly] : pairs_) {
                syncBoundsIntoPair(vp, poly);
                if (bottom_) return;
                syncPairIntoBounds(vp, poly);
                if (bottom_) return;
            }
        } else {
            break;
        }
    }

    // Prune pairs that carry no relational (2-var) constraint
    for (auto it = pairs_.begin(); it != pairs_.end();) {
        bool hasRel = false;
        for (const auto& hp : it->second.planes()) {
            if (hp.a != 0 && hp.b != 0) {
                hasRel = true;
                break;
            }
        }
        if (!hasRel) it = pairs_.erase(it);
        else ++it;
    }
}

bool TvpiDomain::leq(const AbstractDomain& other) const {
    const auto* o = dynamic_cast<const TvpiDomain*>(&other);
    if (!o) return false;
    if (bottom_) return true;
    if (o->bottom_) return false;

    for (const auto& [v, oiv] : o->bounds_) {
        Interval tiv = getInterval(v);
        if (tiv.lo < oiv.lo || tiv.hi > oiv.hi) return false;
    }
    for (const auto& [vp, opoly] : o->pairs_) {
        PlanarPoly tpoly = getPairPoly(vp.u, vp.v);
        if (!tpoly.leq(opoly)) return false;
    }
    return true;
}

void TvpiDomain::joinWith(const AbstractDomain& other) {
    const auto* o = dynamic_cast<const TvpiDomain*>(&other);
    if (!o || o->bottom_) return;
    if (bottom_) {
        *this = *o;
        return;
    }
    TvpiDomain lhs = *this;
    TvpiDomain rhs = *o;
    lhs.close();
    rhs.close();

    TvpiDomain res;
    std::set<VarId> allVars;
    for (VarId v : lhs.activeVars()) allVars.insert(v);
    for (VarId v : rhs.activeVars()) allVars.insert(v);

    // 1. Join 1D bounds
    for (VarId v : allVars) {
        Interval j = Interval::join(lhs.getInterval(v), rhs.getInterval(v));
        if (!j.isTop()) res.bounds_[v] = j;
    }

    // 2. Collect candidate pairs: existing relational pairs in either branch,
    // PLUS pairs among active variables (when small, e.g. inside a cluster <= 16 vars)
    // so convex hull join can synthesize new linear invariants like tot == 2*i!
    std::unordered_set<VarPair, VarPairHash> candPairs;
    for (const auto& [vp, _] : lhs.pairs_) candPairs.insert(vp);
    for (const auto& [vp, _] : rhs.pairs_) candPairs.insert(vp);

    std::vector<VarId> varVec(allVars.begin(), allVars.end());
    if (varVec.size() <= 16) {
        for (size_t i = 0; i < varVec.size(); ++i) {
            for (size_t j = i + 1; j < varVec.size(); ++j) {
                candPairs.insert(VarPair::make(varVec[i], varVec[j]));
            }
        }
    }

    for (const auto& vp : candPairs) {
        PlanarPoly p1 = lhs.getPairPoly(vp.u, vp.v);
        PlanarPoly p2 = rhs.getPairPoly(vp.u, vp.v);
        PlanarPoly pj = PlanarPoly::join(p1, p2);
        bool hasRel = false;
        for (const auto& hp : pj.planes()) {
            if (hp.a != 0 && hp.b != 0) {
                hasRel = true;
                break;
            }
        }
        if (hasRel) {
            res.pairs_[vp] = std::move(pj);
        }
    }
    res.close();
    *this = std::move(res);
}

void TvpiDomain::meetWith(const AbstractDomain& other) {
    const auto* o = dynamic_cast<const TvpiDomain*>(&other);
    if (!o || bottom_) return;
    if (o->bottom_) {
        setBottom();
        return;
    }
    for (const auto& [v, oiv] : o->bounds_) {
        refineInterval(v, oiv);
        if (bottom_) return;
    }
    for (const auto& [vp, opoly] : o->pairs_) {
        for (const auto& hp : opoly.planes()) {
            addPairConstraint(vp.u, vp.v, hp.a, hp.b, hp.c);
            if (bottom_) return;
        }
    }
    close();
}

void TvpiDomain::widenWith(const AbstractDomain& next,
                           const std::vector<int64_t>& thresholds) {
    const auto* n = dynamic_cast<const TvpiDomain*>(&next);
    if (!n || n->bottom_) return;
    if (bottom_) {
        *this = *n;
        return;
    }
    TvpiDomain prev = *this;
    TvpiDomain nxt = *n;
    prev.close();
    nxt.close();

    TvpiDomain res;
    // 1. Widen 1D bounds with thresholds
    for (const auto& [v, oldIv] : prev.bounds_) {
        auto it = nxt.bounds_.find(v);
        if (it == nxt.bounds_.end()) continue;
        const Interval& newIv = it->second;
        Bound nlo = oldIv.lo;
        Bound nhi = oldIv.hi;
        if (newIv.lo < oldIv.lo) {
            if (newIv.lo.isFinite()) {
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
        if (!w.isTop()) res.bounds_[v] = w;
    }

    // 2. Widen 2D polygons (retain inequalities of prev satisfied by nxt, plus thresholds)
    for (const auto& [vp, pPrev] : prev.pairs_) {
        PlanarPoly pNxt = nxt.getPairPoly(vp.u, vp.v);
        PlanarPoly pw = PlanarPoly::widen(pPrev, pNxt, thresholds);
        bool hasRel = false;
        for (const auto& hp : pw.planes()) {
            if (hp.a != 0 && hp.b != 0) {
                hasRel = true;
                break;
            }
        }
        if (hasRel) {
            res.pairs_[vp] = std::move(pw);
        }
    }
    res.close();
    *this = std::move(res);
}

void TvpiDomain::narrowWith(const AbstractDomain& next) {
    const auto* n = dynamic_cast<const TvpiDomain*>(&next);
    if (!n || bottom_) return;
    if (n->bottom_) {
        setBottom();
        return;
    }
    // Meet with next tightens unbounded or over-widened faces safely when next <= prev
    meetWith(*n);
}

Interval TvpiDomain::evalExpr(const LinExpr& expr) const {
    if (bottom_) return Interval::bot();
    if (expr.terms.empty()) return Interval::constant(expr.constant);
    if (expr.terms.size() == 1) {
        return IntervalDomain::add(
            IntervalDomain::mul(getInterval(expr.terms[0].first),
                                Interval::constant(expr.terms[0].second)),
            Interval::constant(expr.constant));
    }
    if (expr.terms.size() == 2) {
        VarId u = expr.terms[0].first;
        int64_t a = expr.terms[0].second;
        VarId v = expr.terms[1].first;
        int64_t b = expr.terms[1].second;
        PlanarPoly poly = getPairPoly(u, v);
        Bound hi = poly.maximize(a, b);
        Bound lo = -poly.maximize(-a, -b);
        return IntervalDomain::add({lo, hi, lo > hi}, Interval::constant(expr.constant));
    }
    // 3+ terms: greedily pair terms that share a relational pair for tighter evaluation
    std::vector<bool> used(expr.terms.size(), false);
    Interval total = Interval::constant(expr.constant);
    for (size_t i = 0; i < expr.terms.size(); ++i) {
        if (used[i]) continue;
        for (size_t j = i + 1; j < expr.terms.size(); ++j) {
            if (used[j]) continue;
            if (hasRelationalPair(expr.terms[i].first, expr.terms[j].first)) {
                PlanarPoly poly = getPairPoly(expr.terms[i].first, expr.terms[j].first);
                Bound hi = poly.maximize(expr.terms[i].second, expr.terms[j].second);
                Bound lo = -poly.maximize(-expr.terms[i].second, -expr.terms[j].second);
                total = IntervalDomain::add(total, {lo, hi, lo > hi});
                used[i] = used[j] = true;
                break;
            }
        }
    }
    for (size_t i = 0; i < expr.terms.size(); ++i) {
        if (used[i]) continue;
        total = IntervalDomain::add(
            total,
            IntervalDomain::mul(getInterval(expr.terms[i].first),
                                Interval::constant(expr.terms[i].second)));
    }
    return total;
}

VarId TvpiDomain::freshTempVar() const {
    VarId mx = 100000;
    for (const auto& [v, _] : bounds_) mx = std::max(mx, v + 1);
    for (const auto& [vp, _] : pairs_) {
        mx = std::max(mx, vp.u + 1);
        mx = std::max(mx, vp.v + 1);
    }
    return mx;
}

void TvpiDomain::applyInvertibleSelfAssign(VarId x, int64_t a, int64_t c) {
    // Exact substitution for x' = a*x + c (a != 0):
    // Substitute x = (x' - c) / a into every constraint p*x + q*y <= r
    Interval oldIv = getInterval(x);
    Interval newIv = IntervalDomain::add(IntervalDomain::mul(oldIv, Interval::constant(a)),
                                         Interval::constant(c));
    setInterval(x, newIv);

    std::vector<std::pair<VarPair, PlanarPoly>> updated;
    for (auto it = pairs_.begin(); it != pairs_.end();) {
        if (it->first.u == x || it->first.v == x) {
            bool xIsFirst = (it->first.u == x);
            PlanarPoly np;
            for (const auto& hp : it->second.planes()) {
                Int128 p = xIsFirst ? hp.a : hp.b;
                Int128 q = xIsFirst ? hp.b : hp.a;
                Int128 r = hp.c;
                // p * ((x' - c) / a) + q * y <= r
                Int128 np_x, np_y, np_c;
                if (a > 0) {
                    np_x = p;
                    np_y = static_cast<Int128>(a) * q;
                    np_c = static_cast<Int128>(a) * r + p * c;
                } else {
                    Int128 absA = -static_cast<Int128>(a);
                    np_x = -p;
                    np_y = absA * q;
                    np_c = absA * r - p * c;
                }
                if (xIsFirst) np.addConstraint(np_x, np_y, np_c);
                else np.addConstraint(np_y, np_x, np_c);
            }
            updated.emplace_back(it->first, std::move(np));
            it = pairs_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto& [vp, np] : updated) {
        if (np.isBottom()) {
            setBottom();
            return;
        }
        pairs_[vp] = std::move(np);
    }
    close();
}

void TvpiDomain::assignLinear(VarId dst, const LinExpr& expr) {
    if (bottom_) return;
    if (expr.terms.empty()) {
        forget(dst);
        setInterval(dst, Interval::constant(expr.constant));
        return;
    }
    // Single-variable linear assignment dst = a*x + c
    if (expr.terms.size() == 1) {
        VarId x = expr.terms[0].first;
        int64_t a = expr.terms[0].second;
        int64_t c = expr.constant;
        if (x == dst) {
            applyInvertibleSelfAssign(dst, a, c);
            return;
        }
        forget(dst);
        addPairConstraint(dst, x, 1, -a, c);
        addPairConstraint(dst, x, -1, a, -c);
        close();
        return;
    }

    // Multi-variable linear assignment: use temp var if dst appears on RHS
    bool selfRef = false;
    for (const auto& [v, _] : expr.terms) {
        if (v == dst) {
            selfRef = true;
            break;
        }
    }
    VarId target = selfRef ? freshTempVar() : dst;
    if (!selfRef) forget(dst);

    // 1. Direct interval bound via pairwise-aware evalExpr
    Interval rhsIv = evalExpr(expr);
    setInterval(target, rhsIv);
    if (bottom_) return;

    // 2. Pairwise relational projection onto each RHS variable x_k:
    //    target - a_k * x_k = rest  =>  rest.lo <= target - a_k * x_k <= rest.hi
    for (size_t k = 0; k < expr.terms.size(); ++k) {
        VarId vk = expr.terms[k].first;
        int64_t ak = expr.terms[k].second;
        LinExpr rest(expr.constant);
        for (size_t j = 0; j < expr.terms.size(); ++j) {
            if (j == k) continue;
            rest.terms.push_back(expr.terms[j]);
        }
        rest.canonicalize();
        Interval rIv = evalExpr(rest);
        if (rIv.hi.isFinite()) {
            addPairConstraint(target, vk, 1, -ak, rIv.hi.value);
        }
        if (rIv.lo.isFinite()) {
            addPairConstraint(target, vk, -1, ak, -rIv.lo.value);
        }
        if (bottom_) return;
    }

    // 3. For 2-term sums target = x1 + x2 + c (e.g. ZKW p = l + M with l <= M - 1):
    //    Use pairwise difference bounds between x1 and x2 to derive exact 2x bounds!
    if (expr.terms.size() == 2 &&
        std::abs(expr.terms[0].second) == 1 && std::abs(expr.terms[1].second) == 1) {
        VarId x1 = expr.terms[0].first;
        int64_t a1 = expr.terms[0].second;
        VarId x2 = expr.terms[1].first;
        int64_t a2 = expr.terms[1].second;
        // target = a1*x1 + a2*x2 + c = 2*a2*x2 + (a1*x1 - a2*x2) + c
        Interval d12 = evalExpr(LinExpr::var(x1, a1) - LinExpr::var(x2, a2));
        if (d12.hi.isFinite()) {
            addPairConstraint(target, x2, 1, -2 * a2, d12.hi.value + expr.constant);
        }
        if (d12.lo.isFinite()) {
            addPairConstraint(target, x2, -1, 2 * a2, -d12.lo.value - expr.constant);
        }
        // Symmetrically target = 2*a1*x1 + (a2*x2 - a1*x1) + c
        Interval d21 = evalExpr(LinExpr::var(x2, a2) - LinExpr::var(x1, a1));
        if (d21.hi.isFinite()) {
            addPairConstraint(target, x1, 1, -2 * a1, d21.hi.value + expr.constant);
        }
        if (d21.lo.isFinite()) {
            addPairConstraint(target, x1, -1, 2 * a1, -d21.lo.value - expr.constant);
        }
        if (bottom_) return;
    }

    close();
    if (selfRef) {
        forget(dst);
        // Replace target with dst
        auto bit = bounds_.find(target);
        if (bit != bounds_.end()) {
            bounds_[dst] = bit->second;
            bounds_.erase(bit);
        }
        std::vector<std::pair<VarPair, PlanarPoly>> moved;
        for (auto it = pairs_.begin(); it != pairs_.end();) {
            if (it->first.u == target || it->first.v == target) {
                VarId otherV = (it->first.u == target) ? it->first.v : it->first.u;
                bool targetWasFirst = (it->first.u == target);
                PlanarPoly p = it->second;
                bool dstIsFirst = (dst < otherV);
                if (targetWasFirst != dstIsFirst) p = p.swapped();
                moved.emplace_back(VarPair::make(dst, otherV), std::move(p));
                it = pairs_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto& [vp, p] : moved) pairs_[vp] = std::move(p);
        close();
    }
}

void TvpiDomain::assignBinary(const AssignBinaryStmt& stmt) {
    if (bottom_) return;
    // Constant multiplication / left shift -> exact linear assignment!
    if (stmt.op == AssignBinaryStmt::Op::Mul) {
        Interval lv = evalExpr(stmt.lhs);
        Interval rv = evalExpr(stmt.rhs);
        if (auto rc = rv.asConstant()) {
            assignLinear(stmt.dst, stmt.lhs * (*rc));
            return;
        }
        if (auto lc = lv.asConstant()) {
            assignLinear(stmt.dst, stmt.rhs * (*lc));
            return;
        }
        forget(stmt.dst);
        setInterval(stmt.dst, IntervalDomain::mul(lv, rv));
        return;
    }
    if (stmt.op == AssignBinaryStmt::Op::ShiftLeft) {
        Interval rv = evalExpr(stmt.rhs);
        if (auto sc = rv.asConstant(); sc && *sc >= 0 && *sc < 10) {
            assignLinear(stmt.dst, stmt.lhs * (int64_t(1) << (*sc)));
            return;
        }
    }

    // Special relational rule for midpoint: dst = (a + b) / 2 or (a + b) >> 1
    if (stmt.op == AssignBinaryStmt::Op::Div || stmt.op == AssignBinaryStmt::Op::ShiftRight) {
        Interval rv = evalExpr(stmt.rhs);
        int64_t divisor = 0;
        if (stmt.op == AssignBinaryStmt::Op::Div && rv.asConstant() && *rv.asConstant() > 0) {
            divisor = *rv.asConstant();
        } else if (stmt.op == AssignBinaryStmt::Op::ShiftRight && rv.asConstant() &&
                   *rv.asConstant() >= 1 && *rv.asConstant() < 10) {
            divisor = int64_t(1) << (*rv.asConstant());
        }
        if (divisor > 0) {
            // Check 1-var division: dst = x / d (for x >= 0: d*dst <= x <= d*dst + d - 1)
            if (auto sv = stmt.lhs.asSingleVar()) {
                Interval xIv = evalExpr(stmt.lhs);
                VarId x = *sv;
                bool selfRef = (x == stmt.dst);
                VarId target = selfRef ? freshTempVar() : stmt.dst;
                if (!selfRef) forget(stmt.dst);
                Interval divIv = (stmt.op == AssignBinaryStmt::Op::ShiftRight)
                                     ? IntervalDomain::shiftRight(xIv, rv)
                                     : IntervalDomain::divTrunc(xIv, rv);
                setInterval(target, divIv);
                if (xIv.lo >= Bound::finite(0) || stmt.op == AssignBinaryStmt::Op::ShiftRight) {
                    // Floor division: d*target <= x and x <= d*target + d - 1
                    addPairConstraint(target, x, divisor, -1, 0);
                    addPairConstraint(target, x, -divisor, 1, divisor - 1);
                }
                close();
                if (selfRef) {
                    forget(stmt.dst);
                    std::unordered_map<VarId, VarId> rmap;
                    for (VarId v : activeVars()) rmap[v] = (v == target) ? stmt.dst : v;
                    renameAndProject(rmap);
                }
                return;
            }
            // Check 2-var midpoint: dst = (a + b) / 2 or (a + b + 1) / 2
            if (divisor == 2 && stmt.lhs.terms.size() == 2 &&
                stmt.lhs.terms[0].second == 1 && stmt.lhs.terms[1].second == 1 &&
                (stmt.lhs.constant == 0 || stmt.lhs.constant == 1)) {
                VarId a = stmt.lhs.terms[0].first;
                VarId b = stmt.lhs.terms[1].first;
                int64_t c = stmt.lhs.constant;
                Interval sumIv = evalExpr(stmt.lhs);
                Interval diffAB = evalExpr(LinExpr::var(a) - LinExpr::var(b)); // a - b
                Interval divIv = (stmt.op == AssignBinaryStmt::Op::ShiftRight)
                                     ? IntervalDomain::shiftRight(sumIv, rv)
                                     : IntervalDomain::divTrunc(sumIv, rv);
                bool selfRef = (a == stmt.dst || b == stmt.dst);
                VarId target = selfRef ? freshTempVar() : stmt.dst;
                if (!selfRef) forget(stmt.dst);
                setInterval(target, divIv);
                // If a <= b (diffAB.hi <= 0):
                //   2*mid <= a + b + c <= 2*b + c  =>  mid <= b + floor(c/2) = b;
                //   if a <= b - 1 and c == 0: 2*mid <= 2*b - 1 => mid <= b - 1!
                //   2*mid >= a + b + c - 1 >= 2*a + c - 1 => if a <= b - 1: 2*mid >= 2*a + c => mid >= a!
                if (sumIv.lo >= Bound::finite(0) || stmt.op == AssignBinaryStmt::Op::ShiftRight) {
                    if (diffAB.hi.isFinite()) {
                        // a - b <= D => a + b + c <= 2*b + D + c => 2*target - 2*b <= D + c
                        addPairConstraint(target, b, 2, -2, diffAB.hi.value + c);
                        // b - a >= -D => a + b + c >= 2*a - D + c => 2*a - 2*target <= D - c + 1
                        addPairConstraint(a, target, 2, -2, diffAB.hi.value - c + 1);
                    }
                    if (diffAB.lo.isFinite()) {
                        // a - b >= d => b - a <= -d => a + b + c <= 2*a - d + c
                        addPairConstraint(target, a, 2, -2, -diffAB.lo.value + c);
                        // a + b + c >= 2*b + d + c => 2*b - 2*target <= -d - c + 1
                        addPairConstraint(b, target, 2, -2, -diffAB.lo.value - c + 1);
                    }
                }
                close();
                if (selfRef) {
                    forget(stmt.dst);
                    std::unordered_map<VarId, VarId> rmap;
                    for (VarId v : activeVars()) rmap[v] = (v == target) ? stmt.dst : v;
                    renameAndProject(rmap);
                }
                return;
            }
        }
    }

    // Bitwise LowBit: x & -x
    if (stmt.op == AssignBinaryStmt::Op::LowBit) {
        if (auto sv = stmt.lhs.asSingleVar()) {
            VarId x = *sv;
            Interval xIv = getInterval(x);
            bool selfRef = (x == stmt.dst);
            VarId target = selfRef ? freshTempVar() : stmt.dst;
            if (!selfRef) forget(stmt.dst);
            if (xIv.lo >= Bound::finite(1)) {
                setInterval(target, {Bound::finite(1), xIv.hi, false});
                addPairConstraint(target, x, 1, -1, 0); // target <= x
            } else if (xIv.lo >= Bound::finite(0)) {
                setInterval(target, {Bound::finite(0), xIv.hi, false});
                addPairConstraint(target, x, 1, -1, 0);
            }
            close();
            if (selfRef) {
                forget(stmt.dst);
                std::unordered_map<VarId, VarId> rmap;
                for (VarId v : activeVars()) rmap[v] = (v == target) ? stmt.dst : v;
                renameAndProject(rmap);
            }
            return;
        }
    }

    // Bitwise XOR with 1: e - 1 <= (e ^ 1) <= e + 1
    if (stmt.op == AssignBinaryStmt::Op::BitXor) {
        Interval rv = evalExpr(stmt.rhs);
        if (rv.asConstant() && *rv.asConstant() == 1) {
            if (auto sv = stmt.lhs.asSingleVar()) {
                VarId e = *sv;
                Interval eIv = getInterval(e);
                bool selfRef = (e == stmt.dst);
                VarId target = selfRef ? freshTempVar() : stmt.dst;
                if (!selfRef) forget(stmt.dst);
                setInterval(target, IntervalDomain::bitXor(eIv, rv));
                addPairConstraint(target, e, 1, -1, 1);  // target - e <= 1
                addPairConstraint(target, e, -1, 1, 1);  // e - target <= 1
                close();
                if (selfRef) {
                    forget(stmt.dst);
                    std::unordered_map<VarId, VarId> rmap;
                    for (VarId v : activeVars()) rmap[v] = (v == target) ? stmt.dst : v;
                    renameAndProject(rmap);
                }
                return;
            }
        }
    }

    // Fallback to sound interval evaluation
    Interval lv = evalExpr(stmt.lhs);
    Interval rv = evalExpr(stmt.rhs);
    forget(stmt.dst);
    switch (stmt.op) {
        case AssignBinaryStmt::Op::Mul: setInterval(stmt.dst, IntervalDomain::mul(lv, rv)); break;
        case AssignBinaryStmt::Op::Div: setInterval(stmt.dst, IntervalDomain::divTrunc(lv, rv)); break;
        case AssignBinaryStmt::Op::Mod: setInterval(stmt.dst, IntervalDomain::modTrunc(lv, rv)); break;
        case AssignBinaryStmt::Op::BitAnd: setInterval(stmt.dst, IntervalDomain::bitAnd(lv, rv)); break;
        case AssignBinaryStmt::Op::BitXor: setInterval(stmt.dst, IntervalDomain::bitXor(lv, rv)); break;
        case AssignBinaryStmt::Op::ShiftLeft: setInterval(stmt.dst, IntervalDomain::shiftLeft(lv, rv)); break;
        case AssignBinaryStmt::Op::ShiftRight: setInterval(stmt.dst, IntervalDomain::shiftRight(lv, rv)); break;
        case AssignBinaryStmt::Op::LowBit:
            if (lv.lo >= Bound::finite(1)) setInterval(stmt.dst, {Bound::finite(1), lv.hi, false});
            break;
    }
}

void TvpiDomain::assignRange(VarId dst, std::optional<int64_t> minVal,
                             std::optional<int64_t> maxVal) {
    if (bottom_) return;
    forget(dst);
    Bound lo = minVal ? Bound::finite(*minVal) : Bound::negInf();
    Bound hi = maxVal ? Bound::finite(*maxVal) : Bound::posInf();
    setInterval(dst, {lo, hi, lo > hi});
}

void TvpiDomain::assumeLeqZero(const LinExpr& expr) {
    if (bottom_) return;
    if (expr.terms.empty()) {
        if (expr.constant > 0) setBottom();
        return;
    }
    if (expr.terms.size() == 1) {
        addPairConstraint(expr.terms[0].first, expr.terms[0].first,
                          expr.terms[0].second, 0, -expr.constant);
        close();
        return;
    }
    if (expr.terms.size() == 2) {
        addPairConstraint(expr.terms[0].first, expr.terms[1].first,
                          expr.terms[0].second, expr.terms[1].second, -expr.constant);
        close();
        return;
    }
    // 3+ vars: check feasibility & project onto every pair of terms
    Interval ev = evalExpr(expr);
    if (ev.isBottom() || ev.lo > Bound::finite(0)) {
        setBottom();
        return;
    }
    for (size_t i = 0; i < expr.terms.size(); ++i) {
        for (size_t j = i + 1; j < expr.terms.size(); ++j) {
            LinExpr rest(expr.constant);
            for (size_t k = 0; k < expr.terms.size(); ++k) {
                if (k == i || k == j) continue;
                rest.terms.push_back(expr.terms[k]);
            }
            rest.canonicalize();
            Interval rIv = evalExpr(rest);
            if (rIv.lo.isFinite()) {
                addPairConstraint(expr.terms[i].first, expr.terms[j].first,
                                  expr.terms[i].second, expr.terms[j].second, -rIv.lo.value);
                if (bottom_) return;
            }
        }
    }
    close();
}

void TvpiDomain::assume(const Condition& cond) {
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
            if (ev.isConstant() && *ev.asConstant() == 0) {
                setBottom();
                return;
            }
            if (cond.expr.terms.size() == 1 &&
                (cond.expr.terms[0].second == 1 || cond.expr.terms[0].second == -1)) {
                VarId v = cond.expr.terms[0].first;
                int64_t val = cond.expr.terms[0].second == 1 ? -cond.expr.constant : cond.expr.constant;
                Interval iv = getInterval(v);
                if (iv.lo.isFinite() && iv.lo.value == val) {
                    refineInterval(v, {Bound::finite(val + 1), Bound::posInf(), false});
                    close();
                } else if (iv.hi.isFinite() && iv.hi.value == val) {
                    refineInterval(v, {Bound::negInf(), Bound::finite(val - 1), false});
                    close();
                }
            }
            break;
        }
    }
}

void TvpiDomain::forget(VarId v) {
    if (bottom_) return;
    // Close first so all transitive constraints between neighbors of v are preserved!
    bool hasPairs = false;
    for (const auto& [vp, _] : pairs_) {
        if (vp.u == v || vp.v == v) {
            hasPairs = true;
            break;
        }
    }
    if (hasPairs) close();
    bounds_.erase(v);
    for (auto it = pairs_.begin(); it != pairs_.end();) {
        if (it->first.u == v || it->first.v == v) it = pairs_.erase(it);
        else ++it;
    }
}

void TvpiDomain::renameAndProject(const std::unordered_map<VarId, VarId>& mapping) {
    if (bottom_) return;
    close();
    TvpiDomain res;
    for (const auto& [oldV, newV] : mapping) {
        Interval iv = getInterval(oldV);
        if (!iv.isTop()) res.refineInterval(newV, iv);
        if (res.bottom_) {
            setBottom();
            return;
        }
    }
    for (const auto& [vp, poly] : pairs_) {
        auto itU = mapping.find(vp.u);
        auto itV = mapping.find(vp.v);
        if (itU == mapping.end() || itV == mapping.end()) continue;
        VarId nu = itU->second;
        VarId nv = itV->second;
        for (const auto& hp : poly.planes()) {
            res.addPairConstraint(nu, nv, hp.a, hp.b, hp.c);
            if (res.bottom_) {
                setBottom();
                return;
            }
        }
    }
    res.close();
    *this = std::move(res);
}

void TvpiDomain::projectTo(const std::vector<VarId>& keepVars) {
    if (bottom_) return;
    std::unordered_map<VarId, VarId> keepMap;
    for (VarId v : keepVars) keepMap[v] = v;
    renameAndProject(keepMap);
}

void TvpiDomain::tightenWithCongruence(VarId u, uint64_t modU, int64_t remU,
                                       VarId v, uint64_t modV, int64_t remV) {
    if (bottom_ || u == v) return;
    if (u > v) {
        std::swap(u, v);
        std::swap(modU, modV);
        std::swap(remU, remV);
    }
    auto it = pairs_.find(VarPair{u, v});
    if (it == pairs_.end()) return;
    std::vector<HalfPlane> tightened;
    bool changed = false;
    for (const auto& hp : it->second.planes()) {
        if (hp.a == 0 || hp.b == 0) continue;
        // For a*u + b*v <= c:
        // a*u === a*remU (mod |a|*modU), b*v === b*remV (mod |b|*modV)
        Int128 m1 = abs128(hp.a) * static_cast<Int128>(modU);
        Int128 m2 = abs128(hp.b) * static_cast<Int128>(modV);
        Int128 g = gcd128(m1, m2);
        if (g > 1) {
            Int128 targetRem = (static_cast<Int128>(hp.a) * remU +
                                static_cast<Int128>(hp.b) * remV) % g;
            if (targetRem < 0) targetRem += g;
            Int128 diff = (static_cast<Int128>(hp.c) - targetRem) % g;
            if (diff < 0) diff += g;
            if (diff > 0) {
                Int128 newC = static_cast<Int128>(hp.c) - diff;
                if (auto nhp = HalfPlane::make(hp.a, hp.b, newC)) {
                    tightened.push_back(*nhp);
                    changed = true;
                }
            }
        }
    }
    if (changed) {
        it->second.addConstraints(tightened);
        if (it->second.isBottom()) {
            setBottom();
            return;
        }
        syncPairIntoBounds(VarPair{u, v}, it->second);
    }
}

std::vector<LinearConstraint> TvpiDomain::exportLinearConstraints() const {
    std::vector<LinearConstraint> res;
    if (bottom_) return res;
    for (const auto& [v, iv] : bounds_) {
        if (iv.lo.isFinite()) res.push_back({v, -1, kInvalidVar, 0, -iv.lo.value});
        if (iv.hi.isFinite()) res.push_back({v, 1, kInvalidVar, 0, iv.hi.value});
    }
    for (const auto& [vp, poly] : pairs_) {
        for (const auto& hp : poly.planes()) {
            if (hp.a != 0 && hp.b != 0) {
                res.push_back({vp.u, hp.a, vp.v, hp.b, hp.c});
            }
        }
    }
    return res;
}

void TvpiDomain::addLinearConstraint(const LinearConstraint& lc) {
    if (bottom_) return;
    if (lc.v2 == kInvalidVar || lc.b == 0) {
        addPairConstraint(lc.v1, lc.v1, lc.a, 0, lc.c);
    } else {
        addPairConstraint(lc.v1, lc.v2, lc.a, lc.b, lc.c);
    }
}

std::string TvpiDomain::formatInvariants(const std::vector<VarInfo>& vars,
                                         const std::vector<VarId>* focusVars) const {
    if (bottom_) return "{ bottom }";
    auto nameOf = [&](VarId v) -> std::string {
        if (v >= 0 && static_cast<size_t>(v) < vars.size()) return vars[v].name;
        return "v" + std::to_string(v);
    };
    std::unordered_set<VarId> focusSet;
    if (focusVars) focusSet.insert(focusVars->begin(), focusVars->end());

    std::vector<std::string> parts;
    std::vector<VarId> vlist = activeVars();
    for (VarId v : vlist) {
        if (focusVars && focusSet.find(v) == focusSet.end()) continue;
        Interval iv = getInterval(v);
        if (iv.isTop()) continue;
        if (iv.isConstant()) {
            parts.push_back(nameOf(v) + " == " + std::to_string(iv.lo.value));
        } else if (iv.lo.isFinite() && iv.hi.isFinite()) {
            parts.push_back(std::to_string(iv.lo.value) + " <= " + nameOf(v) + " <= " + std::to_string(iv.hi.value));
        } else if (iv.lo.isFinite()) {
            parts.push_back(nameOf(v) + " >= " + std::to_string(iv.lo.value));
        } else if (iv.hi.isFinite()) {
            parts.push_back(nameOf(v) + " <= " + std::to_string(iv.hi.value));
        }
    }

    // Format 2-var inequalities (detect equalities a*u + b*v == c too!)
    std::vector<VarPair> sortedPairs;
    for (const auto& [vp, _] : pairs_) sortedPairs.push_back(vp);
    std::sort(sortedPairs.begin(), sortedPairs.end());
    for (const auto& vp : sortedPairs) {
        if (focusVars && (focusSet.find(vp.u) == focusSet.end() || focusSet.find(vp.v) == focusSet.end())) {
            continue;
        }
        const auto& planes = pairs_.at(vp).planes();
        std::vector<bool> emitted(planes.size(), false);
        for (size_t i = 0; i < planes.size(); ++i) {
            if (emitted[i]) continue;
            const auto& hp = planes[i];
            if (hp.a == 0 || hp.b == 0) continue;
            // Check opposite plane for equality
            bool isEq = false;
            for (size_t j = i + 1; j < planes.size(); ++j) {
                if (planes[j].a == -hp.a && planes[j].b == -hp.b && planes[j].c == -hp.c) {
                    emitted[j] = true;
                    isEq = true;
                    break;
                }
            }
            LinExpr lhs;
            lhs.terms.emplace_back(vp.u, hp.a);
            lhs.terms.emplace_back(vp.v, hp.b);
            parts.push_back(lhs.str(&vars) + (isEq ? " == " : " <= ") + std::to_string(hp.c));
            emitted[i] = true;
            if (parts.size() >= 14) break;
        }
        if (parts.size() >= 14) break;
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
