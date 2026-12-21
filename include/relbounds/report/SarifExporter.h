#pragma once

#include "relbounds/analysis/BoundsAuditor.h"

#include <ostream>
#include <string>

namespace relbounds {

class SarifExporter {
public:
    static std::string toJson(const AuditReport& report, DomainKind domain, bool interproc);
    static std::string toSarif(const AuditReport& report);
};

} // namespace relbounds
