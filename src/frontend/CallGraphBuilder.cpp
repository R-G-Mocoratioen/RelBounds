#include "relbounds/frontend/CallGraphBuilder.h"

#include <algorithm>
#include <functional>
#include <set>
#include <sstream>

namespace relbounds {

CallGraph CallGraph::build(const IRProgram& prog) {
    CallGraph cg;
    const size_t n = prog.functions.size();
    cg.numFunctions = n;
    cg.callees.resize(n);
    cg.callers.resize(n);

    for (size_t i = 0; i < n; ++i) {
        std::set<size_t> seen;
        for (const auto& bb : prog.functions[i].blocks) {
            for (const auto& st : bb.stmts) {
                if (const auto* call = std::get_if<CallStmt>(&st.payload)) {
                    auto it = prog.funcByName.find(call->calleeName);
                    if (it != prog.funcByName.end()) {
                        size_t target = it->second;
                        if (seen.insert(target).second) {
                            cg.callees[i].push_back(target);
                            cg.callers[target].push_back(i);
                        }
                    }
                }
            }
        }
    }

    // Tarjan's SCC algorithm: outputs SCCs in reverse topological order (callees first!)
    std::vector<int> disc(n, -1);
    std::vector<int> low(n, -1);
    std::vector<bool> onStack(n, false);
    std::vector<size_t> st;
    int timer = 0;

    std::function<void(size_t)> dfs = [&](size_t u) {
        disc[u] = low[u] = timer++;
        st.push_back(u);
        onStack[u] = true;
        for (size_t v : cg.callees[u]) {
            if (disc[v] == -1) {
                dfs(v);
                low[u] = std::min(low[u], low[v]);
            } else if (onStack[v]) {
                low[u] = std::min(low[u], disc[v]);
            }
        }
        if (low[u] == disc[u]) {
            std::vector<size_t> comp;
            while (true) {
                size_t w = st.back();
                st.pop_back();
                onStack[w] = false;
                comp.push_back(w);
                if (w == u) break;
            }
            bool rec = comp.size() > 1;
            if (!rec && comp.size() == 1) {
                size_t f = comp[0];
                for (size_t c : cg.callees[f]) {
                    if (c == f) {
                        rec = true;
                        break;
                    }
                }
            }
            cg.sccsBottomUp.push_back(std::move(comp));
            cg.isRecursiveSCC.push_back(rec);
        }
    };

    for (size_t i = 0; i < n; ++i) {
        if (disc[i] == -1) dfs(i);
    }
    return cg;
}

std::string CallGraph::dumpDot(const IRProgram& prog) const {
    std::ostringstream oss;
    oss << "digraph CallGraph {\n";
    for (size_t i = 0; i < numFunctions; ++i) {
        oss << "  f" << i << " [label=\"" << prog.functions[i].name << "\"];\n";
        for (size_t c : callees[i]) {
            oss << "  f" << i << " -> f" << c << ";\n";
        }
    }
    oss << "}\n";
    return oss.str();
}

} // namespace relbounds
