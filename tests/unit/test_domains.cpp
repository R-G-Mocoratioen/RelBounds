#include <gtest/gtest.h>

#include "relbounds/domain/CongruenceDomain.h"
#include "relbounds/domain/IntervalDomain.h"
#include "relbounds/domain/OctagonDBM.h"
#include "relbounds/domain/PackedTvpi.h"
#include "relbounds/domain/PlanarPoly.h"
#include "relbounds/domain/ReducedProduct.h"
#include "relbounds/domain/TvpiDomain.h"

using namespace relbounds;

TEST(IntervalDomainTest, TruncatingModuloPreservesNegativeSign) {
    Interval negOne = Interval::constant(-1);
    Interval two = Interval::constant(2);
    Interval r1 = IntervalDomain::modTrunc(negOne, two);
    EXPECT_TRUE(r1.isConstant());
    EXPECT_EQ(*r1.asConstant(), -1);

    Interval mixed = Interval::range(-1, 5);
    Interval r2 = IntervalDomain::modTrunc(mixed, two);
    EXPECT_EQ(r2.lo, Bound::finite(-1));
    EXPECT_EQ(r2.hi, Bound::finite(1));

    Interval nonNeg = Interval::range(0, 100);
    Interval r3 = IntervalDomain::modTrunc(nonNeg, two);
    EXPECT_EQ(r3.lo, Bound::finite(0));
    EXPECT_EQ(r3.hi, Bound::finite(1));
}

TEST(IntervalDomainTest, ThresholdWideningAndNarrowing) {
    IntervalDomain prev, next;
    prev.setInterval(0, Interval::range(0, 1));
    next.setInterval(0, Interval::range(0, 2));
    std::vector<int64_t> thresholds = {0, 1, 10, 100};
    prev.widenWith(next, thresholds);
    EXPECT_EQ(prev.getInterval(0), Interval::range(0, 10));

    IntervalDomain refined;
    refined.setInterval(0, Interval::range(0, 5));
    prev.narrowWith(refined);
    EXPECT_EQ(prev.getInterval(0), Interval::range(0, 5));
}

TEST(CongruenceDomainTest, ArbitraryModulusAndCRTMeet) {
    // x === 2 (mod 3) and x === 3 (mod 5) => x === 8 (mod 15)
    Congruence c1 = Congruence::make(3, 2);
    Congruence c2 = Congruence::make(5, 3);
    Congruence m = Congruence::meet(c1, c2);
    EXPECT_FALSE(m.isBottom());
    EXPECT_EQ(m.mod, 15ULL);
    EXPECT_EQ(m.rem, 8);

    // Contradictory congruences: x === 0 (mod 4) and x === 1 (mod 2) => bottom
    Congruence bad = Congruence::meet(Congruence::make(4, 0), Congruence::make(2, 1));
    EXPECT_TRUE(bad.isBottom());

    // Large arbitrary modulus (not restricted to small constants!)
    Congruence big1 = Congruence::make(1000000007ULL, 42);
    Congruence big2 = Congruence::constant(1000000049LL);
    Congruence j = Congruence::join(big1, big2);
    EXPECT_EQ(j.mod, 1000000007ULL);
    EXPECT_EQ(j.rem, 42);

    // Tighten interval [0, 10] with x === 1 (mod 2) => [1, 9]
    Interval tightened = Congruence::tightenInterval(Interval::range(0, 10), Congruence::make(2, 1));
    EXPECT_EQ(tightened, Interval::range(1, 9));
}

TEST(PlanarPolyTest, ExactConvexHullJoinDiscoversTwoTimesRelation) {
    // Point (0, 0) joined with point (1, 2) must discover exact line y == 2*x!
    PlanarPoly p1, p2;
    p1.addConstraint(1, 0, 0);
    p1.addConstraint(-1, 0, 0);
    p1.addConstraint(0, 1, 0);
    p1.addConstraint(0, -1, 0);

    p2.addConstraint(1, 0, 1);
    p2.addConstraint(-1, 0, -1);
    p2.addConstraint(0, 1, 2);
    p2.addConstraint(0, -1, -2);

    PlanarPoly hull = PlanarPoly::join(p1, p2);
    EXPECT_FALSE(hull.isBottom());
    // Must entail y - 2x <= 0 and 2x - y <= 0 (i.e., y == 2x)
    EXPECT_TRUE(hull.entails(-2, 1, 0));
    EXPECT_TRUE(hull.entails(2, -1, 0));
    EXPECT_EQ(hull.projectX(), Interval::range(0, 1));
    EXPECT_EQ(hull.projectY(), Interval::range(0, 2));
}

TEST(PlanarPolyTest, IntegerTighteningAndEmptiness) {
    PlanarPoly p;
    // 2x <= 5 => x <= 2; x >= 3 => bottom!
    p.addConstraint(2, 0, 5);
    EXPECT_EQ(p.projectX().hi, Bound::finite(2));
    p.addConstraint(-1, 0, -3);
    EXPECT_TRUE(p.isBottom());
}

TEST(TvpiDomainTest, TwoTimesIndexingProvedSafe) {
    // 0 <= i <= n - 1, len == 2*n, idx == 2*i + 1 => idx <= len - 1!
    TvpiDomain d;
    VarId i = 0, n = 1, len = 2, idx = 3;
    d.assume(Condition{LinExpr::var(i), CmpOp::GE, std::nullopt});
    d.assume(Condition{LinExpr::var(i) - LinExpr::var(n), CmpOp::LT, std::nullopt});
    d.assignLinear(len, LinExpr::var(n, 2));
    d.assignLinear(idx, LinExpr::var(i, 2) + LinExpr(1));

    Interval diff = d.evalExpr(LinExpr::var(idx) - LinExpr::var(len));
    EXPECT_TRUE(diff.hi.isFinite());
    EXPECT_LE(diff.hi.value, -1);
    EXPECT_GE(d.getInterval(idx).lo, Bound::finite(1));
}

TEST(TvpiDomainTest, MidpointPreservesBounds) {
    // 0 <= l <= r - 1, r <= n, mid = (l + r) >> 1 => l <= mid <= r - 1 <= n - 1!
    TvpiDomain d;
    VarId l = 0, r = 1, n = 2, mid = 3;
    d.assume(Condition{LinExpr::var(l), CmpOp::GE, std::nullopt});
    d.assume(Condition{LinExpr::var(l) - LinExpr::var(r), CmpOp::LT, std::nullopt});
    d.assume(Condition{LinExpr::var(r) - LinExpr::var(n), CmpOp::LE, std::nullopt});

    AssignBinaryStmt st;
    st.dst = mid;
    st.op = AssignBinaryStmt::Op::ShiftRight;
    st.lhs = LinExpr::var(l) + LinExpr::var(r);
    st.rhs = LinExpr(1);
    d.assignBinary(st);

    EXPECT_LE(d.evalExpr(LinExpr::var(l) - LinExpr::var(mid)).hi, Bound::finite(0));
    EXPECT_LE(d.evalExpr(LinExpr::var(mid) - LinExpr::var(r)).hi, Bound::finite(-1));
    EXPECT_LE(d.evalExpr(LinExpr::var(mid) - LinExpr::var(n)).hi, Bound::finite(-1));
}

TEST(ReducedProductTest, DinicReverseEdgeXorOneEvenBound) {
    // m >= 1, cap_size == 2*m, 0 <= e < 2*m, rev = e ^ 1 => 0 <= rev <= cap_size - 1!
    ReducedProduct rp;
    VarId m = 0, capSize = 1, e = 2, rev = 3;
    rp.assume(Condition{LinExpr::var(m) - LinExpr(1), CmpOp::GE, std::nullopt});
    rp.assignLinear(capSize, LinExpr::var(m, 2));
    rp.assume(Condition{LinExpr::var(e), CmpOp::GE, std::nullopt});
    rp.assume(Condition{LinExpr::var(e) - LinExpr::var(capSize), CmpOp::LT, std::nullopt});

    // Verify capSize is known even in CongruenceDomain
    Congruence cg = rp.getCongruence(capSize);
    EXPECT_EQ(cg.mod % 2, 0ULL);
    EXPECT_EQ(cg.rem % 2, 0);

    AssignBinaryStmt xorSt;
    xorSt.dst = rev;
    xorSt.op = AssignBinaryStmt::Op::BitXor;
    xorSt.lhs = LinExpr::var(e);
    xorSt.rhs = LinExpr(1);
    rp.assignBinary(xorSt);

    EXPECT_GE(rp.getInterval(rev).lo, Bound::finite(0));
    Interval diff = rp.evalExpr(LinExpr::var(rev) - LinExpr::var(capSize));
    EXPECT_TRUE(diff.hi.isFinite());
    EXPECT_LE(diff.hi.value, -1);
}

TEST(ReducedProductTest, OddCapacityXorOneNotProvedSafe) {
    // cap_size == 2*m + 1 (ODD!), 0 <= e < cap_size, rev = e ^ 1 => can reach cap_size!
    ReducedProduct rp;
    VarId m = 0, capSize = 1, e = 2, rev = 3;
    rp.assume(Condition{LinExpr::var(m) - LinExpr(1), CmpOp::GE, std::nullopt});
    rp.assignLinear(capSize, LinExpr::var(m, 2) + LinExpr(1));
    rp.assume(Condition{LinExpr::var(e), CmpOp::GE, std::nullopt});
    rp.assume(Condition{LinExpr::var(e) - LinExpr::var(capSize), CmpOp::LT, std::nullopt});

    AssignBinaryStmt xorSt;
    xorSt.dst = rev;
    xorSt.op = AssignBinaryStmt::Op::BitXor;
    xorSt.lhs = LinExpr::var(e);
    xorSt.rhs = LinExpr(1);
    rp.assignBinary(xorSt);

    // Must NOT falsely prove rev <= cap_size - 1!
    Interval diff = rp.evalExpr(LinExpr::var(rev) - LinExpr::var(capSize));
    EXPECT_TRUE(!diff.hi.isFinite() || diff.hi.value >= 0);
}

TEST(PackedTvpiTest, VariablePackingSeparatesDisjointClusters) {
    PackedTvpi pt;
    // Cluster 1: x == y
    pt.assume(Condition{LinExpr::var(0) - LinExpr::var(1), CmpOp::EQ, std::nullopt});
    // Cluster 2: a == 2*b
    pt.assignLinear(2, LinExpr::var(3, 2));
    pt.repack();
    EXPECT_EQ(pt.clusterCount(), 2ULL);
}

TEST(OctagonBaselineTest, ProvesUnitDifferenceButNotScaling) {
    OctagonDBM oct;
    VarId i = 0, n = 1, len = 2;
    oct.assume(Condition{LinExpr::var(i), CmpOp::GE, std::nullopt});
    oct.assume(Condition{LinExpr::var(i) - LinExpr::var(n), CmpOp::LT, std::nullopt});
    oct.assume(Condition{LinExpr::var(n) - LinExpr::var(len), CmpOp::LE, std::nullopt});
    EXPECT_LE(oct.evalExpr(LinExpr::var(i) - LinExpr::var(len)).hi, Bound::finite(-1));
}
