#pragma once

#include "relbounds/analysis/TopDownRefiner.h"
#include "relbounds/ir/RelIR.h"

#include <string>
#include <vector>

namespace relbounds {

enum class Verdict {
    ProvedSafe,
    ProvedOOB,
    PotentialOOB,
    Unproven
};

enum class RedundancyStatus {
    NotApplicable,
    RedundantCheck,
    NecessaryCheck
};

struct AuditFinding {
    uint32_t checkId = 0;
    SourceLoc loc;
    std::string functionName;
    CheckKind kind = CheckKind::ArraySubscript;
    std::string containerName;
    std::string exprText;
    Verdict verdict = Verdict::Unproven;
    RedundancyStatus redundancy = RedundancyStatus::NotApplicable;
    std::string invariantsStr;
    std::string detail;
    std::string suggestion;
};

struct AuditReport {
    std::vector<AuditFinding> findings;
    std::vector<CallPrecondWarning> callWarnings;
    std::vector<std::string> summaryStrings;
    size_t totalAccessChecks = 0;
    size_t provedSafeCount = 0;
    size_t provedOobCount = 0;
    size_t potentialOobCount = 0;
    size_t unprovenCount = 0;
    size_t totalBoundsChecks = 0;
    size_t redundantCheckCount = 0;
    size_t necessaryCheckCount = 0;
    double elapsedMs = 0.0;
};

std::string verdictStr(Verdict v);

class BoundsAuditor {
public:
    AuditReport audit(const IRProgram& prog, const ProgramAnalysisResult& analysis,
                      const SummaryManager* summaries = nullptr,
                      bool auditRedundant = true) const;
};

} // namespace relbounds
