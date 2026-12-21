#include "relbounds/report/DiagnosticPrinter.h"

#include <iomanip>

namespace relbounds {

void DiagnosticPrinter::print(const AuditReport& report, std::ostream& os,
                              const PrintOptions& opts) {
    const char* cReset = opts.useColor ? "\033[0m" : "";
    const char* cBold = opts.useColor ? "\033[1m" : "";
    const char* cRed = opts.useColor ? "\033[1;31m" : "";
    const char* cYellow = opts.useColor ? "\033[1;33m" : "";
    const char* cGreen = opts.useColor ? "\033[1;32m" : "";
    const char* cCyan = opts.useColor ? "\033[1;36m" : "";
    const char* cDim = opts.useColor ? "\033[2m" : "";

    if (opts.showSummaries && !report.summaryStrings.empty()) {
        for (const auto& s : report.summaryStrings) {
            os << cCyan << s << cReset << "\n";
        }
        os << "\n";
    }

    for (const auto& w : report.callWarnings) {
        os << cBold << w.callLoc.str() << ": " << cYellow << "warning: [POTENTIAL_OOB] "
           << cReset << w.message << "\n";
        if (opts.showInvariants && !w.invariantsStr.empty()) {
            os << "  " << cDim << "invariants: " << w.invariantsStr << cReset << "\n";
        }
        os << "\n";
    }

    for (const auto& f : report.findings) {
        if (!opts.showSafe && f.verdict == Verdict::ProvedSafe &&
            f.redundancy != RedundancyStatus::RedundantCheck) {
            continue;
        }

        const char* sevColor = cGreen;
        const char* sevLabel = "note";
        if (f.verdict == Verdict::ProvedOOB) {
            sevColor = cRed;
            sevLabel = "error";
        } else if (f.verdict == Verdict::PotentialOOB || f.verdict == Verdict::Unproven) {
            sevColor = cYellow;
            sevLabel = "warning";
        }

        os << cBold << f.loc.str() << ": " << sevColor << sevLabel << ": ["
           << verdictStr(f.verdict) << "]";
        if (f.redundancy == RedundancyStatus::RedundantCheck) {
            os << " [REDUNDANT_CHECK]";
        }
        os << cReset << " " << f.exprText << " (in " << f.functionName << ")\n";

        if (opts.showInvariants && !f.invariantsStr.empty() && f.invariantsStr != "{  }") {
            os << "  " << cDim << "invariants: " << f.invariantsStr << cReset << "\n";
        }
        if (!f.detail.empty()) {
            os << "  detail: " << f.detail << "\n";
        }
        if (!f.suggestion.empty()) {
            os << "  " << cCyan << "suggestion: " << f.suggestion << cReset << "\n";
        }
        os << "\n";
    }

    os << cBold << "=== RelBounds Audit Summary ===" << cReset << "\n";
    os << "  Checked accesses : " << report.totalAccessChecks
       << " (PROVED_SAFE: " << report.provedSafeCount
       << ", PROVED_OOB: " << report.provedOobCount
       << ", POTENTIAL_OOB: " << report.potentialOobCount
       << ", UNPROVEN: " << report.unprovenCount << ")\n";
    if (report.totalBoundsChecks > 0) {
        os << "  Bounds checks    : " << report.totalBoundsChecks
           << " (REDUNDANT_CHECK: " << report.redundantCheckCount
           << ", NECESSARY_CHECK: " << report.necessaryCheckCount << ")\n";
    }
    if (!report.callWarnings.empty()) {
        os << "  Callsite alerts  : " << report.callWarnings.size() << "\n";
    }
    os << "  Elapsed time     : " << std::fixed << std::setprecision(2)
       << report.elapsedMs << " ms\n";
}

} // namespace relbounds
