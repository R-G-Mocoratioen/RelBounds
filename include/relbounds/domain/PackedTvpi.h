#pragma once

#include "relbounds/domain/AbstractDomain.h"
#include "relbounds/domain/TvpiDomain.h"

#include <unordered_map>
#include <vector>

namespace relbounds {

// Variable-Packed TVPI domain: partitions variables into small disjoint clusters,
// each running an independent TvpiDomain to keep planar closure fast on large functions.
class PackedTvpi : public AbstractDomain {
public:
    static constexpr size_t kMaxClusterSize = 14;

    PackedTvpi() = default;

    std::unique_ptr<AbstractDomain> clone() const override;
    bool isBottom() const override { return bottom_; }
    void setBottom() override {
        bottom_ = true;
        singletons_.clear();
        clusters_.clear();
        varToCluster_.clear();
    }
    void setTop() override {
        bottom_ = false;
        singletons_.clear();
        clusters_.clear();
        varToCluster_.clear();
    }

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

    // Helpers for ReducedProduct
    void refineInterval(VarId v, const Interval& iv);
    void addPairConstraint(VarId u, VarId v, Int128 a, Int128 b, Int128 c, bool closeNow = true);
    void closeAll();
    PlanarPoly getPairPoly(VarId u, VarId v) const;
    std::vector<VarId> activeVars() const;
    void tightenWithCongruences(const std::unordered_map<VarId, std::pair<uint64_t, int64_t>>& congs);
    void repack();
    size_t clusterCount() const { return clusters_.size(); }

private:
    bool bottom_ = false;
    std::unordered_map<VarId, Interval> singletons_;
    std::vector<TvpiDomain> clusters_;
    std::unordered_map<VarId, size_t> varToCluster_;

    // Ensure all variables in `vars` reside in a single cluster and return its index.
    // Returns std::nullopt if merging would exceed kMaxClusterSize.
    std::optional<size_t> ensureCoClustered(const std::vector<VarId>& vars);
    size_t mergeClusters(size_t c1, size_t c2);
    size_t promoteToCluster(VarId v);
};

} // namespace relbounds
