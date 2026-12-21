#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace relbounds {

using VarId = int32_t;
using BlockId = int32_t;

constexpr VarId kInvalidVar = -1;
constexpr BlockId kInvalidBlock = -1;

struct SourceLoc {
    std::string file;
    uint32_t line = 0;
    uint32_t column = 0;
    std::string snippet;

    bool valid() const { return !file.empty() && line > 0; }
    std::string str() const;
};

enum class VarKind {
    Local,
    Param,
    ParamIn,
    Ret,
    GhostSize,
    GhostCap,
    GhostLen,
    GhostAlloc,
    GhostOffset,
    AuxExpr,
    Temp
};

enum class ContainerKind {
    None,
    RawArray,
    HeapPointer,
    StdVector,
    StdArray,
    StdSpan,
    StdString,
    StdStringView
};

struct VarInfo {
    VarId id = kInvalidVar;
    std::string name;
    VarKind kind = VarKind::Local;
    ContainerKind containerKind = ContainerKind::None;
    bool isUnsigned = false;
    bool isBool = false;
    bool isRefParam = false;
    uint32_t bitWidth = 64;
    VarId parentContainer = kInvalidVar;
    // For constant arrays (e.g., direction arrays dx[4] = {-1, 1, 0, 0})
    bool hasConstElemBounds = false;
    int64_t constElemMin = 0;
    int64_t constElemMax = 0;
    // For fixed-size arrays
    std::optional<int64_t> fixedLength;
};

// Linear expression: constant + sum_i (coeff_i * var_i)
struct LinExpr {
    int64_t constant = 0;
    std::vector<std::pair<VarId, int64_t>> terms; // sorted by VarId, non-zero coeff

    LinExpr() = default;
    explicit LinExpr(int64_t c) : constant(c) {}
    static LinExpr var(VarId v, int64_t coeff = 1);
    static LinExpr constantExpr(int64_t c) { return LinExpr(c); }

    void canonicalize();
    bool isConstant() const { return terms.empty(); }
    bool isSingleVar() const { return terms.size() == 1 && constant == 0 && terms[0].second == 1; }
    std::optional<VarId> asSingleVar() const;

    LinExpr operator+(const LinExpr& rhs) const;
    LinExpr operator-(const LinExpr& rhs) const;
    LinExpr operator-() const;
    LinExpr operator*(int64_t scale) const;

    bool operator==(const LinExpr& rhs) const = default;
    std::string str(const std::vector<VarInfo>* vars = nullptr) const;
};

enum class CmpOp {
    LE, // expr <= 0
    LT, // expr < 0  (equiv to expr + 1 <= 0 over integers)
    GE, // expr >= 0
    GT, // expr > 0  (equiv to -expr + 1 <= 0 over integers)
    EQ, // expr == 0
    NE  // expr != 0
};

CmpOp negateCmp(CmpOp op);
std::string cmpOpStr(CmpOp op);

// Condition: lhs op 0
struct Condition {
    LinExpr expr;
    CmpOp op = CmpOp::EQ;
    // Optional boolean flag correlation (e.g. from `bool ok = (i < n);`)
    std::optional<VarId> boolVar;

    Condition negated() const;
    std::string str(const std::vector<VarInfo>* vars = nullptr) const;
};

enum class CheckKind {
    ArraySubscript,
    VectorSubscript,
    VectorAt,
    SpanSubscript,
    StringSubscript,
    PtrOffset,
    ExplicitGuard
};

std::string checkKindStr(CheckKind kind);

struct AssignLinearStmt {
    VarId dst = kInvalidVar;
    LinExpr expr;
};

struct AssignBinaryStmt {
    enum class Op { Mul, Div, Mod, BitAnd, BitXor, ShiftLeft, ShiftRight, LowBit };
    VarId dst = kInvalidVar;
    Op op = Op::Mul;
    LinExpr lhs;
    LinExpr rhs;
};

struct AssignRangeStmt {
    VarId dst = kInvalidVar;
    std::optional<int64_t> minVal;
    std::optional<int64_t> maxVal;
    bool clearExisting = true;
};

struct AssumeStmt {
    Condition cond;
};

struct CheckBoundsStmt {
    uint32_t checkId = 0;
    SourceLoc loc;
    CheckKind kind = CheckKind::ArraySubscript;
    std::string containerName;
    std::string exprText;
    LinExpr indexExpr;
    LinExpr lengthExpr;
    // True for .at() or explicit if (i < size) checks eligible for redundancy auditing
    bool isRedundantCheckCandidate = false;
    // Optional hint category (e.g., "reserve_without_resize", "truncating_modulo")
    std::string hintTag;
};

struct CallArgBinding {
    VarId calleeParam = kInvalidVar; // filled after call resolution if known, else index-matched
    LinExpr callerExpr;
    VarId callerVar = kInvalidVar; // non-invalid if passing an lvalue / container / ref
    // Ghost variables associated with a container argument
    VarId callerGhostSize = kInvalidVar;
    VarId callerGhostCap = kInvalidVar;
    VarId callerGhostLen = kInvalidVar;
    VarId callerGhostAlloc = kInvalidVar;
    VarId callerGhostOffset = kInvalidVar;
    bool isRef = false;
};

struct CallStmt {
    SourceLoc loc;
    std::string calleeName;
    std::vector<CallArgBinding> args;
    VarId retDst = kInvalidVar;
};

struct ReturnStmt {
    std::optional<LinExpr> value;
};

using StmtPayload = std::variant<
    AssignLinearStmt,
    AssignBinaryStmt,
    AssignRangeStmt,
    AssumeStmt,
    CheckBoundsStmt,
    CallStmt,
    ReturnStmt
>;

struct Stmt {
    SourceLoc loc;
    StmtPayload payload;
};

struct CFGEdge {
    BlockId target = kInvalidBlock;
    std::optional<Condition> guard;
    bool isTrueBranch = true;
    bool isBackEdge = false;
};

struct BasicBlock {
    BlockId id = kInvalidBlock;
    std::vector<Stmt> stmts;
    std::vector<CFGEdge> succs;
    std::vector<BlockId> preds;
    bool isLoopHeader = false;
};

struct ParamDesc {
    VarId var = kInvalidVar;
    bool isRef = false;
    ContainerKind containerKind = ContainerKind::None;
    VarId ghostSize = kInvalidVar;
    VarId ghostCap = kInvalidVar;
    VarId ghostLen = kInvalidVar;
    VarId ghostAlloc = kInvalidVar;
    VarId ghostOffset = kInvalidVar;
};

struct ContainerGhosts {
    ContainerKind kind = ContainerKind::None;
    VarId sizeVar = kInvalidVar;
    VarId capVar = kInvalidVar;
    VarId lenVar = kInvalidVar;
    VarId allocVar = kInvalidVar;
    VarId offsetVar = kInvalidVar;
    // For 2D containers like vector<vector<T>>(n, vector<T>(m)) or T a[R][C]
    VarId innerLenVar = kInvalidVar;
    // Track whether reserve() was called without a subsequent resize/push_back
    bool sawReserveWithoutResize = false;
};

struct IRFunction {
    std::string name;
    std::string qualifiedName;
    SourceLoc loc;
    std::vector<VarInfo> vars;
    std::vector<ParamDesc> params;
    VarId retVar = kInvalidVar;
    std::unordered_map<VarId, ContainerGhosts> containerGhosts;
    std::vector<BasicBlock> blocks;
    BlockId entryBlock = 0;
    BlockId exitBlock = kInvalidBlock;
    std::vector<int64_t> thresholds;

    VarId addVar(const std::string& vname, VarKind kind,
                 bool isUnsigned = false, bool isBool = false,
                 ContainerKind ckind = ContainerKind::None,
                 VarId parentContainer = kInvalidVar);
    BlockId addBlock();
    void addEdge(BlockId from, BlockId to,
                 std::optional<Condition> guard = std::nullopt,
                 bool isTrueBranch = true);
    void computeLoopHeaders();
    void collectThresholds();
    std::string dump() const;
};

struct IRProgram {
    std::vector<IRFunction> functions;
    std::unordered_map<std::string, size_t> funcByName;

    IRFunction* findFunction(const std::string& name);
    const IRFunction* findFunction(const std::string& name) const;
    void rebuildIndex();
};

} // namespace relbounds
