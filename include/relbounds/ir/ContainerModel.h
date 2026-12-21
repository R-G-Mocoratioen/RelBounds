#pragma once

#include "relbounds/ir/RelIR.h"

#include <optional>
#include <string>

namespace relbounds {

// Helper for modeling STL containers, views, raw arrays, and heap buffers
// via ghost numerical variables inside RelIR.
class ContainerModel {
public:
    static ContainerKind classifyTypeName(const std::string& qualifiedTypeName);

    // Ensure ghost variables exist for a container variable inside IRFunction.
    static ContainerGhosts& ensureGhosts(IRFunction& fn, VarId containerVar,
                                         const std::string& containerName,
                                         ContainerKind kind,
                                         std::optional<int64_t> fixedLen = std::nullopt);

    // Return the primary logical length variable (size for vector/string, len for array/span/sv, alloc for heap ptr)
    static VarId primaryLengthVar(const ContainerGhosts& g);

    // Emit initialization statements when a container is constructed
    static void emitConstruct(IRFunction& fn, BasicBlock& bb, const SourceLoc& loc,
                              VarId containerVar, const std::optional<LinExpr>& initialSize,
                              bool isCopyFromOther = false, VarId otherContainer = kInvalidVar);

    // Emit method transfer statements (push_back, pop_back, resize, reserve, clear, etc.)
    // Returns true if the method was recognized and modeled.
    static bool emitMethodEffect(IRFunction& fn, BasicBlock& bb, const SourceLoc& loc,
                                 VarId containerVar, const std::string& methodName,
                                 const std::vector<LinExpr>& argExprs,
                                 uint32_t& nextCheckId);
};

} // namespace relbounds
