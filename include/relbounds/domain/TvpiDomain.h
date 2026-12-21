#pragma once

#include "relbounds/domain/AbstractDomain.h"
#include "relbounds/domain/PlanarPoly.h"

#include <map>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace relbounds {

struct VarPair {
    VarId u = kInvalidVar; // always u < v
    VarId v = kInvalidVar;

    static VarPair make(VarId a, VarId b) {
        return a < b ? VarPair{a, b} : VarPair{b, a};
    }
    bool operator==(const VarPair& o) const { return u == o.u && v == o.v; }
    bool operator<(const VarPair& o) const {
        return u != o.u ? u < o.u : v < o.v;
    }
};

struct VarPairHash {
    size_t operator()(const VarPair& p) const {
        return (static_cast<size_t>(p.u) * 1315423911ULL) ^ static_cast<size_t>(p.v);
    }
};

// TVPI (Two Variables Per Inequality) abstract domain over integer variables.
// Represents conjunctions of 1-var intervals and 2-var planar convex polygons a*x + b*y <= c.
class TvpiDomain : public AbstractDomain {
public:
    TvpiDomain() = default;

    std::unique_ptr<AbstractDomain> clone() const override;
    bool isBottom() const override { return bottom_; }
    void setBottom() override { bottom_ = true; bounds_.clear(); pairs_.clear(); }
    void setTop() override { bottom_ = false; bounds_.clear(); pairs_.clear(); }

    bool leq(const AbstractDomain& other) const override;
    void joinWith(const AbstractDomain& other) override;
    void meetWith(const AbstractDomain& other) override;
    void widenWith(const AbstractDomain& next,
                   const std::vector<int64_t>& thresholds) override;
    void narrowWith(const AbstractDomain& next) override;

    void assignLinear(VarId dst, const LinExpr& expr) override;
    void assignBinary(const AssignBinaryStmt& stmt) override;
    void assignRange(VarId dst, std::optional<int64_t> minVal,
                     std::optional<int64_t> maxVal) override;
    void assume(const Condition& cond) override;
    void forget(VarId v) override;
    void renameAndProject(const std::unordered_map<VarId, VarId>& mapping) override;
    void projectTo(const std::vector<VarId>& keepVars) override;

    Interval evalExpr(const LinExpr& expr) const override;
    Interval getInterval(VarId v) const override;

    std::vector<LinearConstraint> exportLinearConstraints() const override;
    void addLinearConstraint(const LinearConstraint& lc) override;
    std::string formatInvariants(const std::vector<VarInfo>& vars,
                                 const std::vector<VarId>* focusVars = nullptr) const override;

    // TVPI-specific helpers used by PackedTvpi and ReducedProduct
    void close();
    void setInterval(VarId v, const Interval& iv);
    void refineInterval(VarId v, const Interval& iv);
    void addPairConstraint(VarId u, VarId v, Int128 a, Int128 b, Int128 c);
    PlanarPoly getPairPoly(VarId u, VarId v) const;
    bool hasRelationalPair(VarId u, VarId v) const;
    std::vector<VarId> activeVars() const;
    const std::unordered_map<VarId, Interval>& boundsMap() const { return bounds_; }
    const std::unordered_map<VarPair, PlanarPoly, VarPairHash>& pairsMap() const { return pairs_; }

    // Tighten a*x + b*y <= c using external congruence info
    void tightenWithCongruence(VarId u, uint64_t modU, int64_t remU,
                               VarId v, uint64_t modV, int64_t remV);

private:
    bool bottom_ = false;
    std::unordered_map<VarId, Interval> bounds_;
    std::unordered_map<VarPair, PlanarPoly, VarPairHash> pairs_;

    void assumeLeqZero(const LinExpr& expr);
    void applyInvertibleSelfAssign(VarId x, int64_t a, int64_t c);
    void syncBoundsIntoPair(VarPair vp, PlanarPoly& poly);
    bool syncPairIntoBounds(VarPair vp, const PlanarPoly& poly);
    VarId freshTempVar() const;
};

} // namespace relbounds
