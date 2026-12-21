#pragma once

#include "relbounds/domain/AbstractDomain.h"

#include <unordered_map>
#include <vector>

namespace relbounds {

// Classic Octagon DBM domain (Mine 2006): expresses +/- x +/- y <= c.
// Included as a clean baseline domain for ablation comparison against TVPI!
class OctagonDBM : public AbstractDomain {
public:
    OctagonDBM() = default;

    std::unique_ptr<AbstractDomain> clone() const override;
    bool isBottom() const override { return bottom_; }
    void setBottom() override { bottom_ = true; varIdx_.clear(); idxVar_.clear(); dbm_.clear(); }
    void setTop() override { bottom_ = false; varIdx_.clear(); idxVar_.clear(); dbm_.clear(); }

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

    void close();

private:
    bool bottom_ = false;
    std::unordered_map<VarId, size_t> varIdx_;
    std::vector<VarId> idxVar_;
    // Flat (2*N) x (2*N) matrix:
    // node 2*i represents +v_i, node 2*i+1 represents -v_i.
    // dbm_[r * 2N + c] = bound on (node_c - node_r) <= val
    // Convention: m(i, j) represents v_j - v_i <= m(i, j) (so m(2k+1, 2k) = 2*v_k <= c -> v_k <= c/2)
    std::vector<Bound> dbm_;

    size_t dim() const { return idxVar_.size() * 2; }
    Bound& at(size_t r, size_t c) { return dbm_[r * dim() + c]; }
    const Bound& at(size_t r, size_t c) const { return dbm_[r * dim() + c]; }

    size_t ensureVar(VarId v);
    void addOctConstraint(size_t r, size_t c, int64_t val);
    void assumeLeqZero(const LinExpr& expr);
    void alignWith(const OctagonDBM& other, OctagonDBM& a, OctagonDBM& b) const;
};

} // namespace relbounds
