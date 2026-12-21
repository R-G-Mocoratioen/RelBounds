#pragma once

#include "relbounds/domain/AbstractDomain.h"

#include <unordered_map>

namespace relbounds {

class IntervalDomain : public AbstractDomain {
public:
    IntervalDomain() = default;

    std::unique_ptr<AbstractDomain> clone() const override;
    bool isBottom() const override { return bottom_; }
    void setBottom() override { bottom_ = true; env_.clear(); }
    void setTop() override { bottom_ = false; env_.clear(); }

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
    void setInterval(VarId v, const Interval& iv);
    void refineInterval(VarId v, const Interval& iv);

    std::vector<LinearConstraint> exportLinearConstraints() const override;
    void addLinearConstraint(const LinearConstraint& lc) override;
    std::string formatInvariants(const std::vector<VarInfo>& vars,
                                 const std::vector<VarId>* focusVars = nullptr) const override;

    const std::unordered_map<VarId, Interval>& env() const { return env_; }

    // Helper static arithmetic on Intervals
    static Interval add(const Interval& a, const Interval& b);
    static Interval sub(const Interval& a, const Interval& b);
    static Interval mul(const Interval& a, const Interval& b);
    static Interval divTrunc(const Interval& a, const Interval& b);
    static Interval modTrunc(const Interval& a, const Interval& b);
    static Interval shiftRight(const Interval& a, const Interval& b);
    static Interval shiftLeft(const Interval& a, const Interval& b);
    static Interval bitAnd(const Interval& a, const Interval& b);
    static Interval bitXor(const Interval& a, const Interval& b);

private:
    bool bottom_ = false;
    std::unordered_map<VarId, Interval> env_;

    void assumeLeqZero(const LinExpr& expr);
};

} // namespace relbounds
