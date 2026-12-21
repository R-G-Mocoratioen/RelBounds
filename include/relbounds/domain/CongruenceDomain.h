#pragma once

#include "relbounds/domain/AbstractDomain.h"

#include <cstdint>
#include <unordered_map>

namespace relbounds {

// Granger (1989) Congruence value: mod * Z + rem
// - bottom == true: empty set
// - mod == 0: exact singleton {rem}
// - mod == 1: TOP (all integers, rem == 0)
// - mod > 1:  residue class x === rem (mod mod), 0 <= rem < mod
struct Congruence {
    uint64_t mod = 1;
    int64_t rem = 0;
    bool bottom = false;

    static Congruence top() { return {1, 0, false}; }
    static Congruence bot() { return {0, 0, true}; }
    static Congruence constant(int64_t v) { return {0, v, false}; }
    static Congruence make(uint64_t m, int64_t r);

    bool isBottom() const { return bottom; }
    bool isTop() const { return !bottom && mod == 1; }
    bool isConstant() const { return !bottom && mod == 0; }

    bool operator==(const Congruence& o) const {
        if (bottom && o.bottom) return true;
        if (bottom != o.bottom) return false;
        return mod == o.mod && rem == o.rem;
    }
    bool operator!=(const Congruence& o) const { return !(*this == o); }

    bool leq(const Congruence& o) const;
    static Congruence join(const Congruence& a, const Congruence& b);
    static Congruence meet(const Congruence& a, const Congruence& b);
    static Congruence add(const Congruence& a, const Congruence& b);
    static Congruence sub(const Congruence& a, const Congruence& b);
    static Congruence mul(const Congruence& a, const Congruence& b);
    static Congruence scale(const Congruence& a, int64_t c);

    // Tighten an interval [lo, hi] to integers belonging to this congruence class
    static Interval tightenInterval(const Interval& iv, const Congruence& c);

    std::string str() const;
};

class CongruenceDomain : public AbstractDomain {
public:
    CongruenceDomain() = default;

    std::unique_ptr<AbstractDomain> clone() const override;
    bool isBottom() const override { return bottom_; }
    void setBottom() override { bottom_ = true; env_.clear(); }
    void setTop() override { bottom_ = false; env_.clear(); }

    bool leq(const AbstractDomain& other) const override;
    void joinWith(const AbstractDomain& other) override;
    void meetWith(const AbstractDomain& other) override;
    // Finite ascending chain height O(log m): widen is identical to join!
    void widenWith(const AbstractDomain& next,
                   const std::vector<int64_t>& thresholds) override { joinWith(next); }
    void narrowWith(const AbstractDomain& next) override { meetWith(next); }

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

    Congruence evalCongruence(const LinExpr& expr) const;
    Congruence getCongruence(VarId v) const;
    void setCongruence(VarId v, const Congruence& c);
    void refineCongruence(VarId v, const Congruence& c);

    std::vector<LinearConstraint> exportLinearConstraints() const override;
    std::vector<CongruenceConstraint> exportCongruences() const override;
    void addLinearConstraint(const LinearConstraint& lc) override;
    void addCongruenceConstraint(const CongruenceConstraint& cc) override;
    std::string formatInvariants(const std::vector<VarInfo>& vars,
                                 const std::vector<VarId>* focusVars = nullptr) const override;

    const std::unordered_map<VarId, Congruence>& env() const { return env_; }

private:
    bool bottom_ = false;
    std::unordered_map<VarId, Congruence> env_;
};

} // namespace relbounds
