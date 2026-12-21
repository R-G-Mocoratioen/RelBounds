#include "relbounds/analysis/BoundsAuditor.h"
#include "relbounds/analysis/FixpointEngine.h"
#include "relbounds/analysis/SummaryManager.h"
#include "relbounds/analysis/TopDownRefiner.h"
#include "relbounds/frontend/CallGraphBuilder.h"
#include "relbounds/frontend/ClangFrontend.h"
#include "relbounds/report/DiagnosticPrinter.h"
#include "relbounds/report/DotExporter.h"
#include "relbounds/report/SarifExporter.h"

#include <clang/Tooling/CompilationDatabase.h>
#include <clang/Tooling/JSONCompilationDatabase.h>

#include <chrono>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace relbounds;

namespace {

void printUsage(const char* prog) {
    std::cout
        << "RelBounds - Relational Abstract Interpretation Bounds & Redundancy Auditor for C++\n\n"
        << "Usage:\n"
        << "  " << prog << " [options] <source1.cpp> [source2.cpp ...] [-- <clang-flags>]\n\n"
        << "Options:\n"
        << "  -p <build-dir>           Path to directory containing compile_commands.json\n"
        << "  --domain=<kind>          Abstract domain: interval | octagon | tvpi | product (default: product)\n"
        << "  --interproc              Enable pure-relational interprocedural summaries & top-down context (default)\n"
        << "  --no-interproc           Disable interprocedural analysis (intraprocedural only)\n"
        << "  --audit-redundant        Audit redundant .at() and explicit bounds checks (default)\n"
        << "  --no-audit-redundant     Disable redundant check auditing\n"
        << "  --trace-depth=<N>        Bounded trace partitioning depth (default: 2)\n"
        << "  --format=<fmt>           Output format: text | json | sarif (default: text)\n"
        << "  -o <file>                Write report output to file instead of stdout\n"
        << "  --only-warnings          Hide PROVED_SAFE accesses in text output\n"
        << "  --no-color               Disable ANSI colors in text output\n"
        << "  --dump-summaries         Print computed interprocedural relational summaries\n"
        << "  --dump-invariants        Print converged invariants at every block entry\n"
        << "  --dump-ir                Print lowered RelIR for all analyzed functions\n"
        << "  --dump-dot=<file>        Export CFG with converged invariants to Graphviz .dot file\n"
        << "  -h, --help               Show this help message\n";
}

bool parseDomainKind(const std::string& s, DomainKind& out) {
    if (s == "interval") { out = DomainKind::Interval; return true; }
    if (s == "octagon") { out = DomainKind::Octagon; return true; }
    if (s == "tvpi") { out = DomainKind::Tvpi; return true; }
    if (s == "product") { out = DomainKind::Product; return true; }
    return false;
}

} // namespace

int main(int argc, char** argv) {
    std::string buildPath;
    std::vector<std::string> sourceFiles;
    std::vector<std::string> extraClangArgs;
    DomainKind domainKind = DomainKind::Product;
    bool interproc = true;
    bool auditRedundant = true;
    int traceDepth = 2;
    std::string format = "text";
    std::string outFile;
    std::string dotFile;
    bool onlyWarnings = false;
    bool useColor = true;
    bool dumpSummaries = false;
    bool dumpInvariants = false;
    bool dumpIR = false;

    bool inExtraArgs = false;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (inExtraArgs) {
            extraClangArgs.push_back(arg);
            continue;
        }
        if (arg == "--") {
            inExtraArgs = true;
            continue;
        }
        if (arg == "-h" || arg == "--help") {
            printUsage(argv[0]);
            return 0;
        }
        if (arg == "-p" && i + 1 < argc) {
            buildPath = argv[++i];
        } else if (arg.rfind("--domain=", 0) == 0) {
            if (!parseDomainKind(arg.substr(9), domainKind)) {
                std::cerr << "Error: unknown domain '" << arg.substr(9) << "'\n";
                return 1;
            }
        } else if (arg == "--interproc") {
            interproc = true;
        } else if (arg == "--no-interproc") {
            interproc = false;
        } else if (arg == "--audit-redundant") {
            auditRedundant = true;
        } else if (arg == "--no-audit-redundant") {
            auditRedundant = false;
        } else if (arg.rfind("--trace-depth=", 0) == 0) {
            traceDepth = std::stoi(arg.substr(14));
        } else if (arg.rfind("--format=", 0) == 0) {
            format = arg.substr(9);
        } else if (arg == "-o" && i + 1 < argc) {
            outFile = argv[++i];
        } else if (arg == "--only-warnings") {
            onlyWarnings = true;
        } else if (arg == "--no-color") {
            useColor = false;
        } else if (arg == "--dump-summaries") {
            dumpSummaries = true;
        } else if (arg == "--dump-invariants") {
            dumpInvariants = true;
        } else if (arg == "--dump-ir") {
            dumpIR = true;
        } else if (arg.rfind("--dump-dot=", 0) == 0) {
            dotFile = arg.substr(11);
        } else if (!arg.empty() && arg[0] == '-') {
            std::cerr << "Error: unknown option '" << arg << "'\n";
            return 1;
        } else {
            sourceFiles.push_back(arg);
        }
    }

    if (sourceFiles.empty()) {
        printUsage(argv[0]);
        return 1;
    }

    // Build compilation database
    std::unique_ptr<clang::tooling::CompilationDatabase> compDb;
    if (!buildPath.empty()) {
        std::string errMsg;
        compDb = clang::tooling::CompilationDatabase::autoDetectFromDirectory(buildPath, errMsg);
        if (!compDb) {
            compDb = clang::tooling::JSONCompilationDatabase::loadFromFile(
                buildPath, errMsg, clang::tooling::JSONCommandLineSyntax::AutoDetect);
        }
        if (!compDb) {
            std::cerr << "Error loading compilation database: " << errMsg << "\n";
            return 1;
        }
    } else {
        if (extraClangArgs.empty()) {
            extraClangArgs.push_back("-std=c++20");
        }
        compDb = std::make_unique<clang::tooling::FixedCompilationDatabase>(".", extraClangArgs);
    }

    auto t0 = std::chrono::steady_clock::now();

    IRProgram prog;
    FrontendOptions fopts;
    fopts.auditExplicitGuards = auditRedundant;
    if (!runClangFrontend(*compDb, sourceFiles, prog, fopts)) {
        std::cerr << "Warning: Clang frontend reported syntax/semantic errors; partial results follow.\n";
    }

    if (dumpIR) {
        for (const auto& fn : prog.functions) {
            std::cerr << fn.dump() << "\n";
        }
    }

    FixpointConfig cfg;
    cfg.domainKind = domainKind;
    cfg.traceDepth = traceDepth;

    CallGraph cg = CallGraph::build(prog);
    SummaryManager summaries(cfg);
    ProgramAnalysisResult analysisResult;

    if (interproc) {
        summaries.computeSummaries(prog, cg);
        TopDownRefiner refiner(cfg);
        analysisResult = refiner.analyzeProgram(prog, cg, &summaries);
    } else {
        FixpointEngine engine(cfg);
        analysisResult.funcResults.resize(prog.functions.size());
        for (size_t i = 0; i < prog.functions.size(); ++i) {
            analysisResult.funcResults[i] = engine.analyze(prog.functions[i]);
        }
    }

    BoundsAuditor auditor;
    AuditReport report = auditor.audit(prog, analysisResult,
                                       interproc ? &summaries : nullptr,
                                       auditRedundant);

    auto t1 = std::chrono::steady_clock::now();
    report.elapsedMs = std::chrono::duration<double, std::milli>(t1 - t0).count();

    if (dumpInvariants) {
        for (size_t fi = 0; fi < prog.functions.size(); ++fi) {
            const auto& fn = prog.functions[fi];
            std::cerr << "=== Invariants for " << fn.name << " ===\n";
            for (const auto& bb : fn.blocks) {
                if (fi < analysisResult.funcResults.size() &&
                    static_cast<size_t>(bb.id) < analysisResult.funcResults[fi].blockEntryStates.size() &&
                    analysisResult.funcResults[fi].blockEntryStates[bb.id]) {
                    std::cerr << "  B" << bb.id << ": "
                              << analysisResult.funcResults[fi].blockEntryStates[bb.id]->formatInvariants(fn.vars)
                              << "\n";
                }
            }
        }
    }

    if (!dotFile.empty()) {
        std::ofstream dof(dotFile);
        dof << DotExporter::exportProgramCfg(prog, analysisResult);
    }

    std::ofstream fileOut;
    std::ostream* out = &std::cout;
    if (!outFile.empty()) {
        fileOut.open(outFile);
        if (!fileOut) {
            std::cerr << "Error: cannot open output file " << outFile << "\n";
            return 1;
        }
        out = &fileOut;
        useColor = false;
    }

    if (format == "json") {
        *out << SarifExporter::toJson(report, domainKind, interproc) << "\n";
    } else if (format == "sarif") {
        *out << SarifExporter::toSarif(report) << "\n";
    } else {
        PrintOptions popts;
        popts.useColor = useColor;
        popts.showSafe = !onlyWarnings;
        popts.showSummaries = dumpSummaries;
        DiagnosticPrinter::print(report, *out, popts);
    }

    return 0;
}
