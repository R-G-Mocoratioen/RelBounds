#include "relbounds/report/DotExporter.h"

#include <sstream>

namespace relbounds {

namespace {

std::string escapeDot(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '"' || c == '\\') out.push_back('\\');
        if (c == '\n') out += "\\l";
        else out.push_back(c);
    }
    return out;
}

} // namespace

std::string DotExporter::exportProgramCfg(const IRProgram& prog,
                                          const ProgramAnalysisResult& analysis) {
    std::ostringstream oss;
    oss << "digraph RelBoundsCFG {\n";
    oss << "  node [shape=box, fontname=\"monospace\", fontsize=10];\n";

    for (size_t fi = 0; fi < prog.functions.size(); ++fi) {
        const IRFunction& fn = prog.functions[fi];
        oss << "  subgraph cluster_f" << fi << " {\n";
        oss << "    label=\"function " << escapeDot(fn.name) << "\";\n";
        oss << "    style=rounded;\n";

        for (const auto& bb : fn.blocks) {
            std::ostringstream lbl;
            lbl << "B" << bb.id;
            if (bb.id == fn.entryBlock) lbl << " [ENTRY]";
            if (bb.id == fn.exitBlock) lbl << " [EXIT]";
            if (bb.isLoopHeader) lbl << " [LOOP]";
            lbl << "\n";

            if (fi < analysis.funcResults.size() &&
                static_cast<size_t>(bb.id) < analysis.funcResults[fi].blockEntryStates.size() &&
                analysis.funcResults[fi].blockEntryStates[bb.id]) {
                std::string inv = analysis.funcResults[fi].blockEntryStates[bb.id]->formatInvariants(fn.vars);
                if (inv.size() > 140) inv = inv.substr(0, 137) + "... }";
                lbl << "INV: " << inv << "\n";
            }

            for (const auto& st : bb.stmts) {
                if (const auto* a = std::get_if<AssignLinearStmt>(&st.payload)) {
                    lbl << fn.vars[a->dst].name << " := " << a->expr.str(&fn.vars) << "\n";
                } else if (const auto* chk = std::get_if<CheckBoundsStmt>(&st.payload)) {
                    lbl << "CHECK: " << chk->exprText << " @" << chk->loc.line << "\n";
                } else if (const auto* call = std::get_if<CallStmt>(&st.payload)) {
                    lbl << "CALL: " << call->calleeName << "\n";
                }
            }

            oss << "    f" << fi << "_b" << bb.id << " [label=\"" << escapeDot(lbl.str()) << "\"";
            if (bb.isLoopHeader) oss << ", style=filled, fillcolor=\"#fff8dc\"";
            oss << "];\n";

            for (const auto& e : bb.succs) {
                oss << "    f" << fi << "_b" << bb.id << " -> f" << fi << "_b" << e.target;
                std::ostringstream elbl;
                if (e.guard) elbl << e.guard->str(&fn.vars);
                if (e.isBackEdge) elbl << (e.guard ? " (back)" : "(back)");
                if (!elbl.str().empty()) {
                    oss << " [label=\"" << escapeDot(elbl.str()) << "\"";
                    if (e.isBackEdge) oss << ", color=blue, style=dashed";
                    oss << "]";
                }
                oss << ";\n";
            }
        }
        oss << "  }\n";
    }
    oss << "}\n";
    return oss.str();
}

} // namespace relbounds
