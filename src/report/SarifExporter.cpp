#include "relbounds/report/SarifExporter.h"

#include <nlohmann/json.hpp>

namespace relbounds {

using json = nlohmann::json;

std::string SarifExporter::toJson(const AuditReport& report, DomainKind domain, bool interproc) {
    json root;
    root["tool"] = "RelBounds";
    root["version"] = "0.1.0";
    root["domain"] = domainKindStr(domain);
    root["interproc"] = interproc;
    root["elapsed_ms"] = report.elapsedMs;

    root["summary"] = {
        {"total_access_checks", report.totalAccessChecks},
        {"proved_safe", report.provedSafeCount},
        {"proved_oob", report.provedOobCount},
        {"potential_oob", report.potentialOobCount},
        {"unproven", report.unprovenCount},
        {"total_bounds_checks", report.totalBoundsChecks},
        {"redundant_checks", report.redundantCheckCount},
        {"necessary_checks", report.necessaryCheckCount},
        {"callsite_warnings", report.callWarnings.size()}
    };

    root["function_summaries"] = report.summaryStrings;

    json findings = json::array();
    for (const auto& f : report.findings) {
        findings.push_back({
            {"file", f.loc.file},
            {"line", f.loc.line},
            {"column", f.loc.column},
            {"function", f.functionName},
            {"kind", checkKindStr(f.kind)},
            {"container", f.containerName},
            {"expr", f.exprText},
            {"verdict", verdictStr(f.verdict)},
            {"redundant_check", f.redundancy == RedundancyStatus::RedundantCheck},
            {"invariants", f.invariantsStr},
            {"detail", f.detail},
            {"suggestion", f.suggestion}
        });
    }
    root["findings"] = findings;

    json calls = json::array();
    for (const auto& w : report.callWarnings) {
        calls.push_back({
            {"file", w.callLoc.file},
            {"line", w.callLoc.line},
            {"column", w.callLoc.column},
            {"caller", w.callerName},
            {"callee", w.calleeName},
            {"container", w.containerName},
            {"message", w.message},
            {"invariants", w.invariantsStr}
        });
    }
    root["callsite_warnings"] = calls;

    return root.dump(2);
}

std::string SarifExporter::toSarif(const AuditReport& report) {
    json results = json::array();

    for (const auto& f : report.findings) {
        std::string ruleId = "RB001";
        std::string level = "note";
        if (f.verdict == Verdict::ProvedOOB) {
            ruleId = "RB001";
            level = "error";
        } else if (f.verdict == Verdict::PotentialOOB || f.verdict == Verdict::Unproven) {
            ruleId = "RB002";
            level = "warning";
        } else if (f.redundancy == RedundancyStatus::RedundantCheck) {
            ruleId = "RB003";
            level = "note";
        } else {
            continue; // Keep SARIF focused on actionable OOB & redundant-check findings
        }

        std::string msg = "[" + verdictStr(f.verdict) + "] " + f.exprText;
        if (!f.detail.empty()) msg += " — " + f.detail;
        if (!f.suggestion.empty()) msg += " (" + f.suggestion + ")";

        results.push_back({
            {"ruleId", ruleId},
            {"level", level},
            {"message", {{"text", msg}}},
            {"locations", json::array({
                {{"physicalLocation", {
                    {"artifactLocation", {{"uri", f.loc.file}}},
                    {"region", {
                        {"startLine", f.loc.line > 0 ? f.loc.line : 1},
                        {"startColumn", f.loc.column > 0 ? f.loc.column : 1}
                    }}
                }}}
            })},
            {"properties", {
                {"function", f.functionName},
                {"invariants", f.invariantsStr}
            }}
        });
    }

    for (const auto& w : report.callWarnings) {
        results.push_back({
            {"ruleId", "RB004"},
            {"level", "warning"},
            {"message", {{"text", w.message}}},
            {"locations", json::array({
                {{"physicalLocation", {
                    {"artifactLocation", {{"uri", w.callLoc.file}}},
                    {"region", {
                        {"startLine", w.callLoc.line > 0 ? w.callLoc.line : 1},
                        {"startColumn", w.callLoc.column > 0 ? w.callLoc.column : 1}
                    }}
                }}}
            })}
        });
    }

    json sarif = {
        {"version", "2.1.0"},
        {"$schema", "https://json.schemastore.org/sarif-2.1.0.json"},
        {"runs", json::array({
            {
                {"tool", {
                    {"driver", {
                        {"name", "RelBounds"},
                        {"version", "0.1.0"},
                        {"rules", json::array({
                            {{"id", "RB001"}, {"name", "DefiniteOutOfBounds"}, {"shortDescription", {{"text", "Definite array/container out-of-bounds access"}}}},
                            {{"id", "RB002"}, {"name", "PotentialOutOfBounds"}, {"shortDescription", {{"text", "Potential or unproven array/container out-of-bounds access"}}}},
                            {{"id", "RB003"}, {"name", "RedundantBoundsCheck"}, {"shortDescription", {{"text", "Provably redundant runtime bounds check"}}}},
                            {{"id", "RB004"}, {"name", "CalleePreconditionViolation"}, {"shortDescription", {{"text", "Call site may violate callee bounds precondition"}}}}
                        })}
                    }}
                }},
                {"results", results}
            }
        })}
    };
    return sarif.dump(2);
}

} // namespace relbounds
