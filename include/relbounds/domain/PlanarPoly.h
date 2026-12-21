#pragma once

#include "relbounds/domain/AbstractDomain.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace relbounds {

// Exact 2D half-plane: a * x + b * y <= c, with gcd(|a|, |b|) == 1
struct HalfPlane {
    int64_t a = 0;
    int64_t b = 0;
    int64_t c = 0;

    static std::optional<HalfPlane> make(Int128 a, Int128 b, Int128 c);

    // Quadrant half-plane classification for exact CCW polar angle sorting
    int half() const { return (b > 0 || (b == 0 && a > 0)) ? 0 : 1; }
    static Int128 cross(const HalfPlane& p, const HalfPlane& q) {
        return static_cast<Int128>(p.a) * q.b - static_cast<Int128>(p.b) * q.a;
    }
    static Int128 dot(const HalfPlane& p, const HalfPlane& q) {
        return static_cast<Int128>(p.a) * q.a + static_cast<Int128>(p.b) * q.b;
    }
    static bool sameDirection(const HalfPlane& p, const HalfPlane& q) {
        return cross(p, q) == 0 && dot(p, q) > 0;
    }
    static bool oppositeDirection(const HalfPlane& p, const HalfPlane& q) {
        return cross(p, q) == 0 && dot(p, q) < 0;
    }
    static bool polarLess(const HalfPlane& p, const HalfPlane& q) {
        if (p.half() != q.half()) return p.half() < q.half();
        return cross(p, q) > 0;
    }
};

// Exact rational point (nx / d, ny / d) with d > 0
struct RatPoint {
    Int128 nx = 0;
    Int128 ny = 0;
    Int128 d = 1;
};

// 2D Convex Polygon over integer variables (x, y) represented as a canonical
// CCW-sorted minimal set of half-planes a*x + b*y <= c.
// Used as the core building block of the TVPI abstract domain (Simon-King-Howe 2002).
class PlanarPoly {
public:
    // Cap coefficient magnitude for derived inequalities to prevent blowup
    static constexpr int64_t kMaxCoeff = 1024;
    static constexpr size_t kMaxInequalities = 16;

    PlanarPoly() = default;

    static PlanarPoly top() { return PlanarPoly(); }
    static PlanarPoly bot() {
        PlanarPoly p;
        p.bottom_ = true;
        return p;
    }

    bool isBottom() const { return bottom_; }
    bool isTop() const { return !bottom_ && planes_.empty(); }
    const std::vector<HalfPlane>& planes() const { return planes_; }

    // Add inequality a*x + b*y <= c and re-canonicalize
    bool addConstraint(Int128 a, Int128 b, Int128 c);
    // Batch add and canonicalize
    void addConstraints(const std::vector<HalfPlane>& list);

    // Query exact upper bound (integer floor) of p*x + q*y over this polygon
    Bound maximize(Int128 p, Int128 q) const;
    Interval projectX() const;
    Interval projectY() const;

    // Entailment check: does *this imply a*x + b*y <= c?
    bool entails(Int128 a, Int128 b, Int128 c) const;
    bool leq(const PlanarPoly& other) const;

    // Lattice operations
    static PlanarPoly meet(const PlanarPoly& p1, const PlanarPoly& p2);
    static PlanarPoly join(const PlanarPoly& p1, const PlanarPoly& p2);
    static PlanarPoly widen(const PlanarPoly& prev, const PlanarPoly& next,
                            const std::vector<int64_t>& thresholds);

    // Swap x and y axes
    PlanarPoly swapped() const;

    // Enumerate all rational vertices of the 2D polygon
    std::vector<RatPoint> vertices() const;

    // Fourier-Motzkin elimination of shared variable y between P1(x, y) and P2(y, z)
    // returning derived inequalities over (x, z).
    static std::vector<HalfPlane> composeEliminateMiddle(const PlanarPoly& pXY,
                                                         const PlanarPoly& pYZ);

private:
    bool bottom_ = false;
    std::vector<HalfPlane> planes_; // CCW-sorted, minimal

    void canonicalize();
    static bool intersectLines(const HalfPlane& l1, const HalfPlane& l2, RatPoint& out);
};

} // namespace relbounds
