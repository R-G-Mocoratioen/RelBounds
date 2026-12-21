#pragma once

#include "relbounds/analysis/BoundsAuditor.h"

#include <ostream>

namespace relbounds {

struct PrintOptions {
    bool useColor = true;
    bool showSafe = true;
    bool showSummaries = false;
    bool showInvariants = true;
};

class DiagnosticPrinter {
public:
    static void print(const AuditReport& report, std::ostream& os,
                      const PrintOptions& opts = {});
};

} // namespace relbounds
