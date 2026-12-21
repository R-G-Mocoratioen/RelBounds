#include "relbounds/domain/PackedTvpi.h"
#include "relbounds/domain/IntervalDomain.h"

#include <algorithm>
#include <set>
#include <sstream>
#include <unordered_set>

namespace relbounds {

std::unique_ptr<AbstractDomain> PackedTvpi::clone() const {
    return std::make_unique<PackedTvpi>(*this);
}

Interval PackedTvpi::getInterval(VarId v) const {
    if (bottom_) return Interval::bot();
    auto cit = varToCluster_.find(v);
    if (cit != varToCluster_.end()) {
        return clusters_[cit->second].getInterval(v);
    }
    auto sit = singletons_.find(v);
    if (sit != singletons_.end()) return sit->second;
    return Interval::top();
}

void PackedTvpi::refineInterval(VarId v, const Interval& iv) {
    if (bottom_) return;
    if (iv.isBottom()) {
        setBottom();
        return;
    }
    auto cit = varToCluster_.find(v);
    if (cit != varToCluster_.end()) {
        clusters_[cit->second].refineInterval(v, iv);
        clusters_[cit->second].close();
        if (clusters_[cit->second].isBottom()) setBottom();
        return;
    }
    Interval merged = Interval::meet(getInterval(v), iv);
    if (merged.isBottom()) {
        setBottom();
        return;
    }
    if (merged.isTop()) singletons_.erase(v);
    else singletons_[v] = merged;
}

size_t PackedTvpi::promoteToCluster(VarId v) {
    auto cit = varToCluster_.find(v);
    if (cit != varToCluster_.end()) return cit->second;
    size_t idx = clusters_.size();
    TvpiDomain dom;
    auto sit = singletons_.find(v);
    if (sit != singletons_.end()) {
        dom.setInterval(v, sit->second);
        singletons_.erase(sit);
    }
    clusters_.push_back(std::move(dom));
    varToCluster_[v] = idx;
    return idx;
}

size_t PackedTvpi::mergeClusters(size_t c1, size_t c2) {
    if (c1 == c2) return c1;
    if (c1 > c2) std::swap(c1, c2);
    // Merge c2 into c1
    clusters_[c1].meetWith(clusters_[c2]);
    for (auto& [v, cid] : varToCluster_) {
        if (cid == c2) cid = c1;
    }
    clusters_[c2].setTop(); // leave empty slot (cleaned up during repack)
    if (clusters_[c1].isBottom()) setBottom();
    return c1;
}

std::optional<size_t> PackedTvpi::ensureCoClustered(const std::vector<VarId>& vars) {
    if (bottom_ || vars.empty()) return std::nullopt;
    std::set<VarId> uniq(vars.begin(), vars.end());
    std::set<size_t> involvedClusters;
    size_t newVarCount = 0;
    for (VarId v : uniq) {
        auto it = varToCluster_.find(v);
        if (it != varToCluster_.end()) involvedClusters.insert(it->second);
        else ++newVarCount;
    }
    // Estimate combined cluster size
    size_t totalSize = newVarCount;
    for (size_t cid : involvedClusters) {
        for (const auto& [v, c] : varToCluster_) {
            if (c == cid) ++totalSize;
        }
    }
    if (totalSize > kMaxClusterSize) return std::nullopt;

    size_t target = kInvalidBlock;
    for (VarId v : uniq) {
        size_t cid = promoteToCluster(v);
        if (target == static_cast<size_t>(kInvalidBlock)) {
            target = cid;
        } else {
            target = mergeClusters(target, cid);
            if (bottom_) return std::nullopt;
        }
    }
    return target;
}

void PackedTvpi::addPairConstraint(VarId u, VarId v, Int128 a, Int128 b, Int128 c, bool closeNow) {
    if (bottom_) return;
    if (u == v || a == 0 || b == 0) {
        TvpiDomain tmp;
        tmp.addPairConstraint(u, v, a, b, c);
        if (tmp.isBottom()) {
            setBottom();
            return;
        }
        if (u != kInvalidVar) refineInterval(u, tmp.getInterval(u));
        if (v != kInvalidVar && v != u) refineInterval(v, tmp.getInterval(v));
        return;
    }
    auto cid = ensureCoClustered({u, v});
    if (!cid) {
        // Cluster size cap reached: fall back to interval tightening
        IntervalDomain idom;
        idom.setInterval(u, getInterval(u));
        idom.setInterval(v, getInterval(v));
        idom.addLinearConstraint({u, clampToI64(a), v, clampToI64(b), clampToI64(c)});
        if (idom.isBottom()) {
            setBottom();
            return;
        }
        refineInterval(u, idom.getInterval(u));
        refineInterval(v, idom.getInterval(v));
        return;
    }
    clusters_[*cid].addPairConstraint(u, v, a, b, c);
    if (closeNow) clusters_[*cid].close();
    if (clusters_[*cid].isBottom()) setBottom();
}

void PackedTvpi::closeAll() {
    if (bottom_) return;
    for (auto& cl : clusters_) {
        cl.close();
        if (cl.isBottom()) {
            setBottom();
            return;
        }
    }
}

PlanarPoly PackedTvpi::getPairPoly(VarId u, VarId v) const {
    if (bottom_) return PlanarPoly::bot();
    auto itU = varToCluster_.find(u);
    auto itV = varToCluster_.find(v);
    if (itU != varToCluster_.end() && itV != varToCluster_.end() && itU->second == itV->second) {
        return clusters_[itU->second].getPairPoly(u, v);
    }
    PlanarPoly res;
    Interval iu = getInterval(u);
    Interval iv = getInterval(v);
    if (iu.lo.isFinite()) res.addConstraint(-1, 0, -iu.lo.value);
    if (iu.hi.isFinite()) res.addConstraint(1, 0, iu.hi.value);
    if (iv.lo.isFinite()) res.addConstraint(0, -1, -iv.lo.value);
    if (iv.hi.isFinite()) res.addConstraint(0, 1, iv.hi.value);
    return res;
}

std::vector<VarId> PackedTvpi::activeVars() const {
    std::set<VarId> s;
    for (const auto& [v, _] : singletons_) s.insert(v);
    for (const auto& [v, _] : varToCluster_) s.insert(v);
    return std::vector<VarId>(s.begin(), s.end());
}

void PackedTvpi::repack() {
    if (bottom_) return;
    // Extract all 1D intervals and all true 2D relational pairs, then re-partition
    // into connected components via Union-Find.
    std::unordered_map<VarId, Interval> allBounds;
    std::unordered_map<VarPair, PlanarPoly, VarPairHash> allPairs;
    for (const auto& [v, iv] : singletons_) {
        if (!iv.isTop()) allBounds[v] = iv;
    }
    for (auto& cl : clusters_) {
        for (const auto& [v, iv] : cl.boundsMap()) {
            if (!iv.isTop()) allBounds[v] = iv;
        }
        for (const auto& [vp, poly] : cl.pairsMap()) {
            bool hasRel = false;
            for (const auto& hp : poly.planes()) {
                if (hp.a != 0 && hp.b != 0) {
                    hasRel = true;
                    break;
                }
            }
            if (hasRel) allPairs[vp] = poly;
        }
    }

    // Union-Find on variables appearing in relational pairs
    std::unordered_map<VarId, VarId> parent;
    auto findRoot = [&](VarId x) {
        VarId r = x;
        while (parent[r] != r) r = parent[r];
        while (parent[x] != r) {
            VarId nx = parent[x];
            parent[x] = r;
            x = nx;
        }
        return r;
    };
    for (const auto& [vp, _] : allPairs) {
        if (parent.find(vp.u) == parent.end()) parent[vp.u] = vp.u;
        if (parent.find(vp.v) == parent.end()) parent[vp.v] = vp.v;
        VarId ru = findRoot(vp.u);
        VarId rv = findRoot(vp.v);
        if (ru != rv) parent[rv] = ru;
    }

    singletons_.clear();
    clusters_.clear();
    varToCluster_.clear();

    std::unordered_map<VarId, size_t> rootToCid;
    for (const auto& [v, _] : parent) {
        VarId r = findRoot(v);
        auto it = rootToCid.find(r);
        size_t cid;
        if (it == rootToCid.end()) {
            cid = clusters_.size();
            clusters_.emplace_back();
            rootToCid[r] = cid;
        } else {
            cid = it->second;
        }
        varToCluster_[v] = cid;
        auto bit = allBounds.find(v);
        if (bit != allBounds.end()) {
            clusters_[cid].setInterval(v, bit->second);
        }
    }
    for (const auto& [v, iv] : allBounds) {
        if (varToCluster_.find(v) == varToCluster_.end()) {
            singletons_[v] = iv;
        }
    }
    for (const auto& [vp, poly] : allPairs) {
        size_t cid = varToCluster_[vp.u];
        for (const auto& hp : poly.planes()) {
            clusters_[cid].addPairConstraint(vp.u, vp.v, hp.a, hp.b, hp.c);
        }
    }
}

bool PackedTvpi::leq(const AbstractDomain& other) const {
    const auto* o = dynamic_cast<const PackedTvpi*>(&other);
    if (!o) return false;
    if (bottom_) return true;
    if (o->bottom_) return false;
    for (VarId v : o->activeVars()) {
        Interval tiv = getInterval(v);
        Interval oiv = o->getInterval(v);
        if (tiv.lo < oiv.lo || tiv.hi > oiv.hi) return false;
    }
    for (const auto& cl : o->clusters_) {
        for (const auto& [vp, opoly] : cl.pairsMap()) {
            PlanarPoly tpoly = getPairPoly(vp.u, vp.v);
            if (!tpoly.leq(opoly)) return false;
        }
    }
    return true;
}

void PackedTvpi::joinWith(const AbstractDomain& other) {
    const auto* o = dynamic_cast<const PackedTvpi*>(&other);
    if (!o || o->bottom_) return;
    if (bottom_) {
        *this = *o;
        return;
    }

    std::set<VarId> allVars;
    for (VarId v : activeVars()) allVars.insert(v);
    for (VarId v : o->activeVars()) allVars.insert(v);

    // 1. Collect candidate pairs: existing relational pairs in either branch +
    //    pairs of variables whose intervals differ between the two states (enabling
    //    induction invariant discovery such as tot == 2*i or l + r == n - 1 on first loop join!)
    std::unordered_set<VarPair, VarPairHash> candPairs;
    for (const auto& cl : clusters_) {
        for (const auto& [vp, _] : cl.pairsMap()) candPairs.insert(vp);
    }
    for (const auto& cl : o->clusters_) {
        for (const auto& [vp, _] : cl.pairsMap()) candPairs.insert(vp);
    }
    std::vector<VarId> changedVars;
    for (VarId v : allVars) {
        Interval i1 = getInterval(v);
        Interval i2 = o->getInterval(v);
        if (i1 != i2) changedVars.push_back(v);
    }
    if (changedVars.size() <= 14) {
        for (size_t i = 0; i < changedVars.size(); ++i) {
            for (size_t j = i + 1; j < changedVars.size(); ++j) {
                candPairs.insert(VarPair::make(changedVars[i], changedVars[j]));
            }
        }
    }

    PackedTvpi res;
    for (VarId v : allVars) {
        Interval j = Interval::join(getInterval(v), o->getInterval(v));
        if (!j.isTop()) res.singletons_[v] = j;
    }
    for (const auto& vp : candPairs) {
        PlanarPoly p1 = getPairPoly(vp.u, vp.v);
        PlanarPoly p2 = o->getPairPoly(vp.u, vp.v);
        PlanarPoly pj = PlanarPoly::join(p1, p2);
        for (const auto& hp : pj.planes()) {
            if (hp.a != 0 && hp.b != 0) {
                res.addPairConstraint(vp.u, vp.v, hp.a, hp.b, hp.c, /*closeNow=*/false);
            }
        }
    }
    res.repack();
    res.closeAll();
    *this = std::move(res);
}

void PackedTvpi::meetWith(const AbstractDomain& other) {
    const auto* o = dynamic_cast<const PackedTvpi*>(&other);
    if (!o || bottom_) return;
    if (o->bottom_) {
        setBottom();
        return;
    }
    for (VarId v : o->activeVars()) {
        refineInterval(v, o->getInterval(v));
        if (bottom_) return;
    }
    for (const auto& cl : o->clusters_) {
        for (const auto& [vp, poly] : cl.pairsMap()) {
            for (const auto& hp : poly.planes()) {
                if (hp.a != 0 && hp.b != 0) {
                    addPairConstraint(vp.u, vp.v, hp.a, hp.b, hp.c, /*closeNow=*/false);
                    if (bottom_) return;
                }
            }
        }
    }
    closeAll();
}

void PackedTvpi::widenWith(const AbstractDomain& next,
                           const std::vector<int64_t>& thresholds) {
    const auto* n = dynamic_cast<const PackedTvpi*>(&next);
    if (!n || n->bottom_) return;
    if (bottom_) {
        *this = *n;
        return;
    }

    PackedTvpi res;
    // 1. Widen 1D bounds with thresholds
    for (VarId v : activeVars()) {
        Interval oldIv = getInterval(v);
        Interval newIv = n->getInterval(v);
        if (oldIv.isTop() || newIv.isTop()) continue;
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
        if (!w.isTop()) res.singletons_[v] = w;
    }

    // 2. Widen 2D relational polygons
    for (const auto& cl : clusters_) {
        for (const auto& [vp, pPrev] : cl.pairsMap()) {
            PlanarPoly pNxt = n->getPairPoly(vp.u, vp.v);
            PlanarPoly pw = PlanarPoly::widen(pPrev, pNxt, thresholds);
            for (const auto& hp : pw.planes()) {
                if (hp.a != 0 && hp.b != 0) {
                    res.addPairConstraint(vp.u, vp.v, hp.a, hp.b, hp.c, /*closeNow=*/false);
                }
            }
        }
    }
    res.repack();
    res.closeAll();
    *this = std::move(res);
}

void PackedTvpi::narrowWith(const AbstractDomain& next) {
    const auto* n = dynamic_cast<const PackedTvpi*>(&next);
    if (!n || bottom_) return;
    if (n->bottom_) {
        setBottom();
        return;
    }
    meetWith(*n);
}

Interval PackedTvpi::evalExpr(const LinExpr& expr) const {
    if (bottom_) return Interval::bot();
    if (expr.terms.empty()) return Interval::constant(expr.constant);
    if (expr.terms.size() == 1) {
        return IntervalDomain::add(
            IntervalDomain::mul(getInterval(expr.terms[0].first),
                                Interval::constant(expr.terms[0].second)),
            Interval::constant(expr.constant));
    }
    if (expr.terms.size() == 2) {
        PlanarPoly poly = getPairPoly(expr.terms[0].first, expr.terms[1].first);
        Bound hi = poly.maximize(expr.terms[0].second, expr.terms[1].second);
        Bound lo = -poly.maximize(-expr.terms[0].second, -expr.terms[1].second);
        return IntervalDomain::add({lo, hi, lo > hi}, Interval::constant(expr.constant));
    }
    // 3+ vars: greedily evaluate co-clustered pairs
    std::vector<bool> used(expr.terms.size(), false);
    Interval total = Interval::constant(expr.constant);
    for (size_t i = 0; i < expr.terms.size(); ++i) {
        if (used[i]) continue;
        auto ci = varToCluster_.find(expr.terms[i].first);
        if (ci != varToCluster_.end()) {
            for (size_t j = i + 1; j < expr.terms.size(); ++j) {
                if (used[j]) continue;
                auto cj = varToCluster_.find(expr.terms[j].first);
                if (cj != varToCluster_.end() && cj->second == ci->second) {
                    PlanarPoly poly = clusters_[ci->second].getPairPoly(
                        expr.terms[i].first, expr.terms[j].first);
                    Bound hi = poly.maximize(expr.terms[i].second, expr.terms[j].second);
                    Bound lo = -poly.maximize(-expr.terms[i].second, -expr.terms[j].second);
                    total = IntervalDomain::add(total, {lo, hi, lo > hi});
                    used[i] = used[j] = true;
                    break;
                }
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

void PackedTvpi::assignLinear(VarId dst, const LinExpr& expr) {
    if (bottom_) return;
    if (expr.terms.empty()) {
        forget(dst);
        singletons_[dst] = Interval::constant(expr.constant);
        return;
    }
    std::vector<VarId> vars = {dst};
    for (const auto& [v, _] : expr.terms) vars.push_back(v);
    auto cid = ensureCoClustered(vars);
    if (cid) {
        clusters_[*cid].assignLinear(dst, expr);
        if (clusters_[*cid].isBottom()) setBottom();
        return;
    }
    // Cluster cap fallback: interval evaluation
    Interval iv = evalExpr(expr);
    forget(dst);
    if (!iv.isTop()) singletons_[dst] = iv;
}

void PackedTvpi::assignBinary(const AssignBinaryStmt& stmt) {
    if (bottom_) return;
    std::vector<VarId> vars = {stmt.dst};
    for (const auto& [v, _] : stmt.lhs.terms) vars.push_back(v);
    for (const auto& [v, _] : stmt.rhs.terms) vars.push_back(v);
    auto cid = ensureCoClustered(vars);
    if (cid) {
        clusters_[*cid].assignBinary(stmt);
        if (clusters_[*cid].isBottom()) setBottom();
        return;
    }
    // Fallback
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
    if (!res.isTop()) singletons_[stmt.dst] = res;
}

void PackedTvpi::assignRange(VarId dst, std::optional<int64_t> minVal,
                             std::optional<int64_t> maxVal) {
    if (bottom_) return;
    forget(dst);
    Bound lo = minVal ? Bound::finite(*minVal) : Bound::negInf();
    Bound hi = maxVal ? Bound::finite(*maxVal) : Bound::posInf();
    if (lo > hi) {
        setBottom();
        return;
    }
    Interval iv{lo, hi, false};
    if (!iv.isTop()) singletons_[dst] = iv;
}

void PackedTvpi::assume(const Condition& cond) {
    if (bottom_) return;
    if (cond.expr.terms.empty()) {
        IntervalDomain idom;
        idom.assume(cond);
        if (idom.isBottom()) setBottom();
        return;
    }
    if (cond.expr.terms.size() == 1) {
        VarId v = cond.expr.terms[0].first;
        auto cit = varToCluster_.find(v);
        if (cit != varToCluster_.end()) {
            clusters_[cit->second].assume(cond);
            if (clusters_[cit->second].isBottom()) setBottom();
        } else {
            IntervalDomain idom;
            idom.setInterval(v, getInterval(v));
            idom.assume(cond);
            if (idom.isBottom()) setBottom();
            else refineInterval(v, idom.getInterval(v));
        }
        return;
    }
    std::vector<VarId> vars;
    for (const auto& [v, _] : cond.expr.terms) vars.push_back(v);
    auto cid = ensureCoClustered(vars);
    if (cid) {
        clusters_[*cid].assume(cond);
        if (clusters_[*cid].isBottom()) setBottom();
        return;
    }
    // Cluster cap fallback: interval assume
    IntervalDomain idom;
    for (VarId v : vars) idom.setInterval(v, getInterval(v));
    idom.assume(cond);
    if (idom.isBottom()) {
        setBottom();
        return;
    }
    for (VarId v : vars) refineInterval(v, idom.getInterval(v));
}

void PackedTvpi::forget(VarId v) {
    if (bottom_) return;
    singletons_.erase(v);
    auto cit = varToCluster_.find(v);
    if (cit != varToCluster_.end()) {
        clusters_[cit->second].forget(v);
        varToCluster_.erase(cit);
    }
}

void PackedTvpi::renameAndProject(const std::unordered_map<VarId, VarId>& mapping) {
    if (bottom_) return;
    PackedTvpi res;
    for (const auto& [oldV, newV] : mapping) {
        Interval iv = getInterval(oldV);
        if (!iv.isTop()) res.refineInterval(newV, iv);
        if (res.bottom_) {
            setBottom();
            return;
        }
    }
    for (auto& cl : clusters_) {
        cl.close();
        for (const auto& [vp, poly] : cl.pairsMap()) {
            auto itU = mapping.find(vp.u);
            auto itV = mapping.find(vp.v);
            if (itU == mapping.end() || itV == mapping.end()) continue;
            for (const auto& hp : poly.planes()) {
                if (hp.a != 0 && hp.b != 0) {
                    res.addPairConstraint(itU->second, itV->second, hp.a, hp.b, hp.c, /*closeNow=*/false);
                    if (res.bottom_) {
                        setBottom();
                        return;
                    }
                }
            }
        }
    }
    res.repack();
    res.closeAll();
    *this = std::move(res);
}

void PackedTvpi::projectTo(const std::vector<VarId>& keepVars) {
    if (bottom_) return;
    std::unordered_map<VarId, VarId> keepMap;
    for (VarId v : keepVars) keepMap[v] = v;
    renameAndProject(keepMap);
}

void PackedTvpi::tightenWithCongruences(
    const std::unordered_map<VarId, std::pair<uint64_t, int64_t>>& congs) {
    if (bottom_) return;
    for (auto& cl : clusters_) {
        std::vector<VarPair> vps;
        for (const auto& [vp, _] : cl.pairsMap()) vps.push_back(vp);
        bool touched = false;
        for (const auto& vp : vps) {
            auto iu = congs.find(vp.u);
            auto iv = congs.find(vp.v);
            uint64_t mu = (iu != congs.end()) ? iu->second.first : 1;
            int64_t ru = (iu != congs.end()) ? iu->second.second : 0;
            uint64_t mv = (iv != congs.end()) ? iv->second.first : 1;
            int64_t rv = (iv != congs.end()) ? iv->second.second : 0;
            if (mu == 1 && mv == 1) continue;
            cl.tightenWithCongruence(vp.u, mu, ru, vp.v, mv, rv);
            touched = true;
            if (cl.isBottom()) {
                setBottom();
                return;
            }
        }
        if (touched) {
            cl.close();
            if (cl.isBottom()) {
                setBottom();
                return;
            }
        }
    }
}

std::vector<LinearConstraint> PackedTvpi::exportLinearConstraints() const {
    std::vector<LinearConstraint> res;
    if (bottom_) return res;
    for (const auto& [v, iv] : singletons_) {
        if (iv.lo.isFinite()) res.push_back({v, -1, kInvalidVar, 0, -iv.lo.value});
        if (iv.hi.isFinite()) res.push_back({v, 1, kInvalidVar, 0, iv.hi.value});
    }
    for (const auto& cl : clusters_) {
        auto ccs = cl.exportLinearConstraints();
        res.insert(res.end(), ccs.begin(), ccs.end());
    }
    return res;
}

void PackedTvpi::addLinearConstraint(const LinearConstraint& lc) {
    if (bottom_) return;
    if (lc.v2 == kInvalidVar || lc.b == 0) {
        addPairConstraint(lc.v1, lc.v1, lc.a, 0, lc.c);
    } else {
        addPairConstraint(lc.v1, lc.v2, lc.a, lc.b, lc.c);
    }
}

std::string PackedTvpi::formatInvariants(const std::vector<VarInfo>& vars,
                                         const std::vector<VarId>* focusVars) const {
    if (bottom_) return "{ bottom }";
    // Flatten into a temporary TvpiDomain for clean deduplicated formatting
    TvpiDomain flat;
    for (const auto& [v, iv] : singletons_) flat.setInterval(v, iv);
    for (const auto& cl : clusters_) {
        for (const auto& [v, iv] : cl.boundsMap()) flat.setInterval(v, iv);
        for (const auto& [vp, poly] : cl.pairsMap()) {
            for (const auto& hp : poly.planes()) {
                if (hp.a != 0 && hp.b != 0) flat.addPairConstraint(vp.u, vp.v, hp.a, hp.b, hp.c);
            }
        }
    }
    return flat.formatInvariants(vars, focusVars);
}

} // namespace relbounds
