#pragma once

#include "relbounds/ir/RelIR.h"

#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace relbounds {

using Int128 = __int128_t;

inline Int128 abs128(Int128 x) { return x < 0 ? -x : x; }

inline Int128 gcd128(Int128 a, Int128 b) {
    a = abs128(a);
    b = abs128(b);
    while (b != 0) {
        Int128 t = a % b;
        a = b;
        b = t;
    }
    return a;
}

inline Int128 floorDiv128(Int128 a, Int128 b) {
    // Assumes b > 0
    if (a >= 0) return a / b;
    return -((-a + b - 1) / b);
}

inline Int128 ceilDiv128(Int128 a, Int128 b) {
    // Assumes b > 0
    return -floorDiv128(-a, b);
}

inline int64_t clampToI64(Int128 x) {
    constexpr Int128 kMax = std::numeric_limits<int64_t>::max() / 4;
    constexpr Int128 kMin = std::numeric_limits<int64_t>::min() / 4;
    if (x > kMax) return static_cast<int64_t>(kMax);
    if (x < kMin) return static_cast<int64_t>(kMin);
    return static_cast<int64_t>(x);
}

struct Bound {
    enum class Kind { NegInf, Finite, PosInf };
    Kind kind = Kind::PosInf;
    int64_t value = 0;

    static Bound negInf() { return {Kind::NegInf, 0}; }
    static Bound posInf() { return {Kind::PosInf, 0}; }
    static Bound finite(int64_t v) { return {Kind::Finite, v}; }

    bool isFinite() const { return kind == Kind::Finite; }
    bool isNegInf() const { return kind == Kind::NegInf; }
    bool isPosInf() const { return kind == Kind::PosInf; }

    bool operator==(const Bound& o) const {
        return kind == o.kind && (kind != Kind::Finite || value == o.value);
    }
    bool operator!=(const Bound& o) const { return !(*this == o); }
    bool operator<(const Bound& o) const {
        if (kind != o.kind) return static_cast<int>(kind) < static_cast<int>(o.kind);
        return kind == Kind::Finite && value < o.value;
    }
    bool operator<=(const Bound& o) const { return *this < o || *this == o; }
    bool operator>(const Bound& o) const { return o < *this; }
    bool operator>=(const Bound& o) const { return o <= *this; }

    Bound operator-() const {
        if (kind == Kind::NegInf) return posInf();
        if (kind == Kind::PosInf) return negInf();
        return finite(clampToI64(-static_cast<Int128>(value)));
    }

    static Bound add(const Bound& a, const Bound& b) {
        if (a.isNegInf() || b.isNegInf()) return negInf();
        if (a.isPosInf() || b.isPosInf()) return posInf();
        Int128 s = static_cast<Int128>(a.value) + static_cast<Int128>(b.value);
        constexpr Int128 kLim = std::numeric_limits<int64_t>::max() / 4;
        if (s > kLim) return posInf();
        if (s < -kLim) return negInf();
        return finite(static_cast<int64_t>(s));
    }

    static Bound mul(const Bound& a, int64_t c) {
        if (c == 0) return finite(0);
        if (a.isNegInf()) return c > 0 ? negInf() : posInf();
        if (a.isPosInf()) return c > 0 ? posInf() : negInf();
        Int128 p = static_cast<Int128>(a.value) * static_cast<Int128>(c);
        constexpr Int128 kLim = std::numeric_limits<int64_t>::max() / 4;
        if (p > kLim) return posInf();
        if (p < -kLim) return negInf();
        return finite(static_cast<int64_t>(p));
    }

    std::string str() const {
        if (isNegInf()) return "-inf";
        if (isPosInf()) return "+inf";
        return std::to_string(value);
    }
};

struct Interval {
    Bound lo = Bound::negInf();
    Bound hi = Bound::posInf();
    bool bottom = false;

    static Interval top() { return {Bound::negInf(), Bound::posInf(), false}; }
    static Interval bot() { return {Bound::posInf(), Bound::negInf(), true}; }
    static Interval constant(int64_t v) { return {Bound::finite(v), Bound::finite(v), false}; }
    static Interval range(int64_t l, int64_t h) {
        if (l > h) return bot();
        return {Bound::finite(l), Bound::finite(h), false};
    }

    bool isBottom() const { return bottom || lo > hi; }
    bool isTop() const { return !isBottom() && lo.isNegInf() && hi.isPosInf(); }
    bool isConstant() const { return !isBottom() && lo.isFinite() && hi.isFinite() && lo.value == hi.value; }
    std::optional<int64_t> asConstant() const {
        if (isConstant()) return lo.value;
        return std::nullopt;
    }

    bool operator==(const Interval& o) const {
        if (isBottom() && o.isBottom()) return true;
        if (isBottom() != o.isBottom()) return false;
        return lo == o.lo && hi == o.hi;
    }
    bool operator!=(const Interval& o) const { return !(*this == o); }

    static Interval join(const Interval& a, const Interval& b) {
        if (a.isBottom()) return b;
        if (b.isBottom()) return a;
        return {a.lo < b.lo ? a.lo : b.lo, a.hi > b.hi ? a.hi : b.hi, false};
    }

    static Interval meet(const Interval& a, const Interval& b) {
        if (a.isBottom() || b.isBottom()) return bot();
        Bound nl = a.lo > b.lo ? a.lo : b.lo;
        Bound nh = a.hi < b.hi ? a.hi : b.hi;
        if (nl > nh) return bot();
        return {nl, nh, false};
    }

    std::string str() const {
        if (isBottom()) return "bottom";
        if (isTop()) return "[-inf, +inf]";
        if (isConstant()) return std::to_string(lo.value);
        return "[" + lo.str() + ", " + hi.str() + "]";
    }
};

// Exportable 1-var or 2-var linear inequality: a * v1 + b * v2 <= c
// (for 1-var: v2 == kInvalidVar, b == 0)
struct LinearConstraint {
    VarId v1 = kInvalidVar;
    int64_t a = 0;
    VarId v2 = kInvalidVar;
    int64_t b = 0;
    int64_t c = 0;
};

struct CongruenceConstraint {
    VarId var = kInvalidVar;
    uint64_t mod = 1; // 0 = constant, 1 = top, >1 = mod
    int64_t rem = 0;
};

enum class DomainKind {
    Interval,
    Octagon,
    Tvpi,
    Product
};

inline std::string domainKindStr(DomainKind k) {
    switch (k) {
        case DomainKind::Interval: return "interval";
        case DomainKind::Octagon: return "octagon";
        case DomainKind::Tvpi: return "tvpi";
        case DomainKind::Product: return "product";
    }
    return "product";
}

// Unified abstract numerical domain interface
class AbstractDomain {
public:
    virtual ~AbstractDomain() = default;

    virtual std::unique_ptr<AbstractDomain> clone() const = 0;
    virtual bool isBottom() const = 0;
    virtual void setBottom() = 0;
    virtual void setTop() = 0;

    virtual bool leq(const AbstractDomain& other) const = 0;
    virtual void joinWith(const AbstractDomain& other) = 0;
    virtual void meetWith(const AbstractDomain& other) = 0;
    virtual void widenWith(const AbstractDomain& next,
                           const std::vector<int64_t>& thresholds) = 0;
    virtual void narrowWith(const AbstractDomain& next) = 0;

    virtual void assignLinear(VarId dst, const LinExpr& expr) = 0;
    virtual void assignBinary(const AssignBinaryStmt& stmt) = 0;
    virtual void assignRange(VarId dst, std::optional<int64_t> minVal,
                             std::optional<int64_t> maxVal) = 0;
    virtual void assume(const Condition& cond) = 0;
    virtual void forget(VarId v) = 0;

    // Rename variables according to map (unmapped vars are dropped)
    virtual void renameAndProject(const std::unordered_map<VarId, VarId>& mapping) = 0;
    // Project out all variables NOT in keepSet
    virtual void projectTo(const std::vector<VarId>& keepVars) = 0;

    // Query interval of a linear expression (or single var)
    virtual Interval evalExpr(const LinExpr& expr) const = 0;
    virtual Interval getInterval(VarId v) const = 0;

    // Export constraints for interprocedural summary serialization & pretty printing
    virtual std::vector<LinearConstraint> exportLinearConstraints() const = 0;
    virtual std::vector<CongruenceConstraint> exportCongruences() const { return {}; }
    virtual void addLinearConstraint(const LinearConstraint& lc) = 0;
    virtual void addCongruenceConstraint(const CongruenceConstraint& cc) { (void)cc; }

    virtual std::string formatInvariants(const std::vector<VarInfo>& vars,
                                         const std::vector<VarId>* focusVars = nullptr) const = 0;
};

} // namespace relbounds
