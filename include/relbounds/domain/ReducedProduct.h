#pragma once

#include "relbounds/domain/AbstractDomain.h"
#include "relbounds/domain/CongruenceDomain.h"
#include "relbounds/domain/IntervalDomain.h"
#include "relbounds/domain/OctagonDBM.h"
#include "relbounds/domain/PackedTvpi.h"

#include <memory>

namespace relbounds {

// Reduced Product of Interval + Granger Congruence + Variable-Packed TVPI.
// Also implements C++ bitwise/modulo transfer synergy (e.g., e ^ 1 closed under
// even upper bound U === 0 (mod 2), truncating modulo, lowbit, midpoint).
class ReducedProduct : public AbstractDomain {
public:
    ReducedProduct() = default;

    std::unique_ptr<AbstractDomain> clone() const override;
    bool isBottom() const override { return bottom_; }
    void setBottom() override {
        bottom_ = true;
        intervals_.setBottom();
        congruences_.setBottom();
        tvpi_.setBottom();
    }
    void setTop() override {
        bottom_ = false;
        intervals_.setTop();
        congruences_.setTop();
        tvpi_.setTop();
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
    Congruence getCongruence(VarId v) const { return congruences_.getCongruence(v); }

    std::vector<LinearConstraint> exportLinearConstraints() const override;
    std::vector<CongruenceConstraint> exportCongruences() const override;
    void addLinearConstraint(const LinearConstraint& lc) override;
    void addCongruenceConstraint(const CongruenceConstraint& cc) override;
    std::string formatInvariants(const std::vector<VarInfo>& vars,
                                 const std::vector<VarId>* focusVars = nullptr) const override;

    const PackedTvpi& tvpi() const { return tvpi_; }
    const CongruenceDomain& congruences() const { return congruences_; }

private:
    bool bottom_ = false;
    IntervalDomain intervals_;
    CongruenceDomain congruences_;
    PackedTvpi tvpi_;

    void reduce();
    void checkBottom();
};

// Factory for selecting domain mode (--domain=interval|octagon|tvpi|product)
std::unique_ptr<AbstractDomain> makeDomain(DomainKind kind);

} // namespace relbounds
