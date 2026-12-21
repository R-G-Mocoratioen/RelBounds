#include "relbounds/domain/PlanarPoly.h"

#include <algorithm>
#include <cmath>

namespace relbounds {

std::optional<HalfPlane> HalfPlane::make(Int128 a, Int128 b, Int128 c) {
    if (a == 0 && b == 0) return std::nullopt;
    Int128 g = gcd128(a, b);
    a /= g;
    b /= g;
    c = floorDiv128(c, g); // Exact integer tightening!
    if (abs128(a) > PlanarPoly::kMaxCoeff || abs128(b) > PlanarPoly::kMaxCoeff) {
        return std::nullopt;
    }
    constexpr Int128 kMaxC = std::numeric_limits<int64_t>::max() / 8;
    if (c > kMaxC) return std::nullopt; // Tautologically loose
    if (c < -kMaxC) c = -kMaxC;
    return HalfPlane{static_cast<int64_t>(a), static_cast<int64_t>(b), static_cast<int64_t>(c)};
}

bool PlanarPoly::intersectLines(const HalfPlane& l1, const HalfPlane& l2, RatPoint& out) {
    Int128 det = HalfPlane::cross(l1, l2);
    if (det == 0) return false;
    Int128 nx = static_cast<Int128>(l1.c) * l2.b - static_cast<Int128>(l1.b) * l2.c;
    Int128 ny = static_cast<Int128>(l1.a) * l2.c - static_cast<Int128>(l1.c) * l2.a;
    if (det < 0) {
        det = -det;
        nx = -nx;
        ny = -ny;
    }
    Int128 g = gcd128(gcd128(nx, ny), det);
    if (g > 1) {
        nx /= g;
        ny /= g;
        det /= g;
    }
    out = {nx, ny, det};
    return true;
}

bool PlanarPoly::addConstraint(Int128 a, Int128 b, Int128 c) {
    if (bottom_) return false;
    if (a == 0 && b == 0) {
        if (c < 0) {
            bottom_ = true;
            planes_.clear();
            return true;
        }
        return false;
    }
    auto hp = HalfPlane::make(a, b, c);
    if (!hp) return false;
    if (entails(hp->a, hp->b, hp->c)) return false;
    planes_.push_back(*hp);
    canonicalize();
    return true;
}

void PlanarPoly::addConstraints(const std::vector<HalfPlane>& list) {
    if (bottom_ || list.empty()) return;
    planes_.insert(planes_.end(), list.begin(), list.end());
    canonicalize();
}

void PlanarPoly::canonicalize() {
    if (bottom_) {
        planes_.clear();
        return;
    }
    if (planes_.empty()) return;

    // 1. Sort by polar angle, breaking ties by tightest c first
    std::sort(planes_.begin(), planes_.end(), [](const HalfPlane& p, const HalfPlane& q) {
        if (HalfPlane::sameDirection(p, q)) return p.c < q.c;
        return HalfPlane::polarLess(p, q);
    });

    // 2. Deduplicate parallel directions (keep tightest c)
    std::vector<HalfPlane> uniq;
    uniq.reserve(planes_.size());
    for (const auto& hp : planes_) {
        if (!uniq.empty() && HalfPlane::sameDirection(uniq.back(), hp)) {
            continue;
        }
        uniq.push_back(hp);
    }

    // 3. Check opposite (anti-parallel) pairs for immediate emptiness
    for (size_t i = 0; i < uniq.size(); ++i) {
        for (size_t j = i + 1; j < uniq.size(); ++j) {
            if (HalfPlane::oppositeDirection(uniq[i], uniq[j])) {
                if (static_cast<Int128>(uniq[i].c) + static_cast<Int128>(uniq[j].c) < 0) {
                    bottom_ = true;
                    planes_.clear();
                    return;
                }
            }
        }
    }

    // 4. Half-plane intersection / redundancy removal in O(n) via cyclic deque
    // When l_prev and l_next span < 180 deg, if l_mid is violated or implied at
    // their intersection:
    // - If l_mid is strictly implied (a_m * x* + b_m * y* <= c_m * d), drop l_mid.
    // If l_prev and l_curr span >= 180 deg or opposite, check vertices explicitly.
    bool changed = true;
    while (changed && uniq.size() >= 3) {
        changed = false;
        const size_t m = uniq.size();
        for (size_t i = 0; i < m; ++i) {
            const HalfPlane& prev = uniq[(i + m - 1) % m];
            const HalfPlane& curr = uniq[i];
            const HalfPlane& next = uniq[(i + 1) % m];
            Int128 cpc = HalfPlane::cross(prev, curr);
            Int128 ccn = HalfPlane::cross(curr, next);
            Int128 cpn = HalfPlane::cross(prev, next);
            if (cpc > 0 && ccn > 0 && cpn > 0) {
                // prev -> curr -> next spans < 180 deg, curr lies strictly inside cone(prev, next)
                RatPoint pt;
                if (intersectLines(prev, next, pt)) {
                    Int128 val = static_cast<Int128>(curr.a) * pt.nx + static_cast<Int128>(curr.b) * pt.ny;
                    if (val <= static_cast<Int128>(curr.c) * pt.d) {
                        // curr is redundant (implied by prev & next)
                        uniq.erase(uniq.begin() + static_cast<ptrdiff_t>(i));
                        changed = true;
                        break;
                    }
                }
            } else if (cpc > 0 && ccn > 0 && cpn < 0) {
                // prev, curr, next truly positively span R^2! Check if empty at intersection of next & prev
                RatPoint pt;
                if (intersectLines(next, prev, pt)) {
                    Int128 val = static_cast<Int128>(curr.a) * pt.nx + static_cast<Int128>(curr.b) * pt.ny;
                    if (val > static_cast<Int128>(curr.c) * pt.d) {
                        bottom_ = true;
                        planes_.clear();
                        return;
                    }
                }
            } else if (cpc > 0 && ccn > 0 && cpn == 0) {
                // prev and next are anti-parallel (cross == 0, dot < 0)
                if (static_cast<Int128>(prev.c) + static_cast<Int128>(next.c) < 0) {
                    bottom_ = true;
                    planes_.clear();
                    return;
                }
            }
        }
    }

    // 5. Final emptiness verification: every non-degenerate intersection of two
    // half-planes in the same half-space must leave a feasible region.
    // Specifically, check all pairwise vertices of non-parallel half-planes:
    // if >= 2 non-parallel lines exist and NO pairwise vertex satisfies all constraints,
    // check whether a feasible point exists (only possible if polygon is a strip/band
    // of 2 parallel lines or a single line/half-plane).
    if (uniq.size() >= 3) {
        bool hasFeasibleVertex = false;
        bool hasAnyVertex = false;
        for (size_t i = 0; i < uniq.size(); ++i) {
            for (size_t j = i + 1; j < uniq.size(); ++j) {
                RatPoint pt;
                if (!intersectLines(uniq[i], uniq[j], pt)) continue;
                hasAnyVertex = true;
                bool ok = true;
                for (const auto& hp : uniq) {
                    Int128 val = static_cast<Int128>(hp.a) * pt.nx + static_cast<Int128>(hp.b) * pt.ny;
                    if (val > static_cast<Int128>(hp.c) * pt.d) {
                        ok = false;
                        break;
                    }
                }
                if (ok) {
                    hasFeasibleVertex = true;
                    break;
                }
            }
            if (hasFeasibleVertex) break;
        }
        if (hasAnyVertex && !hasFeasibleVertex) {
            bottom_ = true;
            planes_.clear();
            return;
        }
    }

    // 6. Enforce size cap (soundly drop steepest non-axis inequalities if > kMaxInequalities)
    if (uniq.size() > kMaxInequalities) {
        std::vector<HalfPlane> kept;
        kept.reserve(kMaxInequalities);
        // Prioritize axis-aligned & unit-slope (octagon) inequalities
        for (const auto& hp : uniq) {
            if (abs128(hp.a) <= 1 && abs128(hp.b) <= 1) kept.push_back(hp);
        }
        for (const auto& hp : uniq) {
            if (kept.size() >= kMaxInequalities) break;
            if (!(abs128(hp.a) <= 1 && abs128(hp.b) <= 1)) kept.push_back(hp);
        }
        std::sort(kept.begin(), kept.end(), HalfPlane::polarLess);
        uniq = std::move(kept);
    }

    planes_ = std::move(uniq);
}

std::vector<RatPoint> PlanarPoly::vertices() const {
    std::vector<RatPoint> pts;
    if (bottom_ || planes_.size() < 2) return pts;
    const size_t m = planes_.size();
    for (size_t i = 0; i < m; ++i) {
        const HalfPlane& l1 = planes_[i];
        const HalfPlane& l2 = planes_[(i + 1) % m];
        if (HalfPlane::cross(l1, l2) <= 0) continue;
        RatPoint pt;
        if (!intersectLines(l1, l2, pt)) continue;
        bool ok = true;
        for (const auto& hp : planes_) {
            Int128 val = static_cast<Int128>(hp.a) * pt.nx + static_cast<Int128>(hp.b) * pt.ny;
            if (val > static_cast<Int128>(hp.c) * pt.d) {
                ok = false;
                break;
            }
        }
        if (ok) {
            bool dup = false;
            for (const auto& e : pts) {
                if (e.nx * pt.d == pt.nx * e.d && e.ny * pt.d == pt.ny * e.d) {
                    dup = true;
                    break;
                }
            }
            if (!dup) pts.push_back(pt);
        }
    }
    return pts;
}

Bound PlanarPoly::maximize(Int128 p, Int128 q) const {
    if (bottom_) return Bound::negInf();
    if (p == 0 && q == 0) return Bound::finite(0);
    if (planes_.empty()) return Bound::posInf();

    // Avoid overflow in HalfPlane if p or q is large by normalizing dir
    Int128 g = gcd128(p, q);
    Int128 pn = p / g, qn = q / g;
    HalfPlane ndir{clampToI64(pn), clampToI64(qn), 0};

    // 1. Check exact same-direction half-plane
    for (const auto& hp : planes_) {
        if (HalfPlane::sameDirection(hp, ndir)) {
            // (a, b) = (pn, qn) since both are gcd-normalized!
            Int128 val = static_cast<Int128>(hp.c) * g;
            return Bound::finite(clampToI64(val));
        }
    }

    // 2. Find bracketing adjacent pair (l1, l2) with cross(l1, l2) > 0 containing ndir
    const size_t m = planes_.size();
    if (m < 2) return Bound::posInf();
    for (size_t i = 0; i < m; ++i) {
        const HalfPlane& l1 = planes_[i];
        const HalfPlane& l2 = planes_[(i + 1) % m];
        if (HalfPlane::cross(l1, l2) <= 0) continue;
        if (HalfPlane::cross(l1, ndir) >= 0 && HalfPlane::cross(ndir, l2) >= 0) {
            RatPoint pt;
            if (intersectLines(l1, l2, pt)) {
                Int128 num = p * pt.nx + q * pt.ny;
                Int128 fl = floorDiv128(num, pt.d);
                return Bound::finite(clampToI64(fl));
            }
        }
    }
    return Bound::posInf();
}

Interval PlanarPoly::projectX() const {
    if (bottom_) return Interval::bot();
    Bound hi = maximize(1, 0);
    Bound negLo = maximize(-1, 0);
    Bound lo = -negLo;
    if (lo > hi) return Interval::bot();
    return {lo, hi, false};
}

Interval PlanarPoly::projectY() const {
    if (bottom_) return Interval::bot();
    Bound hi = maximize(0, 1);
    Bound negLo = maximize(0, -1);
    Bound lo = -negLo;
    if (lo > hi) return Interval::bot();
    return {lo, hi, false};
}

bool PlanarPoly::entails(Int128 a, Int128 b, Int128 c) const {
    if (bottom_) return true;
    Bound mx = maximize(a, b);
    if (!mx.isFinite()) return false;
    return static_cast<Int128>(mx.value) <= c;
}

bool PlanarPoly::leq(const PlanarPoly& other) const {
    if (bottom_) return true;
    if (other.bottom_) return false;
    for (const auto& hp : other.planes_) {
        if (!entails(hp.a, hp.b, hp.c)) return false;
    }
    return true;
}

PlanarPoly PlanarPoly::meet(const PlanarPoly& p1, const PlanarPoly& p2) {
    if (p1.bottom_ || p2.bottom_) return bot();
    PlanarPoly res = p1;
    res.addConstraints(p2.planes_);
    return res;
}

PlanarPoly PlanarPoly::join(const PlanarPoly& p1, const PlanarPoly& p2) {
    if (p1.bottom_) return p2;
    if (p2.bottom_) return p1;
    if (p1.isTop() || p2.isTop()) return top();

    // Exact 2D convex hull of two (possibly unbounded) convex polygons:
    // Every supporting facet of conv(P1 U P2) has normal either:
    //   (a) equal to an existing normal of P1 or P2, OR
    //   (b) orthogonal to a segment connecting a vertex of P1 and a vertex of P2.
    std::vector<std::pair<Int128, Int128>> candNormals;
    candNormals.reserve(p1.planes_.size() + p2.planes_.size() + 32);

    for (const auto& hp : p1.planes_) candNormals.emplace_back(hp.a, hp.b);
    for (const auto& hp : p2.planes_) candNormals.emplace_back(hp.a, hp.b);

    auto v1 = p1.vertices();
    auto v2 = p2.vertices();
    for (const auto& a : v1) {
        for (const auto& b : v2) {
            // Vector (dx, dy) = b - a in integer coordinates (scaled by a.d * b.d)
            Int128 dx = b.nx * a.d - a.nx * b.d;
            Int128 dy = b.ny * a.d - a.ny * b.d;
            if (dx == 0 && dy == 0) continue;
            Int128 g = gcd128(dx, dy);
            dx /= g;
            dy /= g;
            if (abs128(dx) <= kMaxCoeff && abs128(dy) <= kMaxCoeff) {
                candNormals.emplace_back(dy, -dx);
                candNormals.emplace_back(-dy, dx);
            }
        }
    }

    PlanarPoly res;
    std::vector<HalfPlane> hullPlanes;
    hullPlanes.reserve(candNormals.size());
    for (const auto& [a, b] : candNormals) {
        Bound m1 = p1.maximize(a, b);
        if (!m1.isFinite()) continue;
        Bound m2 = p2.maximize(a, b);
        if (!m2.isFinite()) continue;
        int64_t c = std::max(m1.value, m2.value);
        if (auto hp = HalfPlane::make(a, b, c)) {
            hullPlanes.push_back(*hp);
        }
    }
    res.addConstraints(hullPlanes);
    return res;
}

PlanarPoly PlanarPoly::widen(const PlanarPoly& prev, const PlanarPoly& next,
                             const std::vector<int64_t>& thresholds) {
    if (prev.bottom_) return next;
    if (next.bottom_) return prev;
    PlanarPoly res;
    std::vector<HalfPlane> kept;
    for (const auto& hp : prev.planes_) {
        Bound nxtMax = next.maximize(hp.a, hp.b);
        if (!nxtMax.isFinite()) continue;
        if (nxtMax.value <= hp.c) {
            kept.push_back(hp);
        } else {
            // Threshold widening: keep smallest threshold >= nxtMax.value
            for (int64_t t : thresholds) {
                if (t >= nxtMax.value) {
                    if (auto thp = HalfPlane::make(hp.a, hp.b, t)) {
                        kept.push_back(*thp);
                    }
                    break;
                }
            }
        }
    }
    res.addConstraints(kept);
    return res;
}

PlanarPoly PlanarPoly::swapped() const {
    if (bottom_) return bot();
    PlanarPoly res;
    std::vector<HalfPlane> sw;
    sw.reserve(planes_.size());
    for (const auto& hp : planes_) {
        sw.push_back({hp.b, hp.a, hp.c});
    }
    res.addConstraints(sw);
    return res;
}

std::vector<HalfPlane> PlanarPoly::composeEliminateMiddle(const PlanarPoly& pXY,
                                                          const PlanarPoly& pYZ) {
    std::vector<HalfPlane> derived;
    if (pXY.bottom_ || pYZ.bottom_) return derived;
    // pXY has inequalities a1*x + b1*y <= c1
    // pYZ has inequalities a2*y + b2*z <= c2
    // Eliminate y whenever b1 and a2 have opposite signs!
    for (const auto& h1 : pXY.planes_) {
        if (h1.b == 0) continue;
        for (const auto& h2 : pYZ.planes_) {
            if (h2.a == 0) continue;
            if ((h1.b > 0 && h2.a < 0) || (h1.b < 0 && h2.a > 0)) {
                Int128 k1 = abs128(h2.a);
                Int128 k2 = abs128(h1.b);
                Int128 g = gcd128(k1, k2);
                k1 /= g;
                k2 /= g;
                Int128 na = k1 * h1.a;
                Int128 nb = k2 * h2.b;
                Int128 nc = k1 * h1.c + k2 * h2.c;
                if (na == 0 && nb == 0) continue;
                if (auto hp = HalfPlane::make(na, nb, nc)) {
                    derived.push_back(*hp);
                }
            }
        }
    }
    return derived;
}

} // namespace relbounds
