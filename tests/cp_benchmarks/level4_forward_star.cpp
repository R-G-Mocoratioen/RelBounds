#include <vector>

// Level 4: Forward Star Undirected Graph (interprocedural add_edge + 2*m capacity)

void add_edge_fs(int u, int v, int& tot,
                 std::vector<int>& head, std::vector<int>& to, std::vector<int>& nxt) {
    to[tot] = v;
    nxt[tot] = head[u];
    head[u] = tot++;
}

void build_graph_buggy_m(int n, int m, const std::vector<int>& us, const std::vector<int>& vs) {
    if (n <= 0 || m <= 1) return;
    if ((int)us.size() < m || (int)vs.size() < m) return;
    std::vector<int> head(n + 1, -1);
    std::vector<int> to(m + 1), nxt(m + 1); // Bug: only m + 1 for undirected graph!
    int tot = 0;
    for (int i = 0; i < m; ++i) {
        int u = us[i], v = vs[i];
        if (u >= 1 && u <= n && v >= 1 && v <= n) {
            add_edge_fs(u, v, tot, head, to, nxt);
            add_edge_fs(v, u, tot, head, to, nxt); // EXPECT: CALLSITE_WARN (tot reaches 2*m - 1 > m)
        }
    }
}

void build_graph_safe_2m(int n, int m, const std::vector<int>& us, const std::vector<int>& vs) {
    if (n <= 0 || m <= 0) return;
    if ((int)us.size() < m || (int)vs.size() < m) return;
    std::vector<int> head(n + 1, -1);
    std::vector<int> to(2 * m), nxt(2 * m); // Correct: 2 * m edges!
    int tot = 0;
    for (int i = 0; i < m; ++i) {
        int u = us.at(i), v = vs.at(i); // EXPECT: PROVED_SAFE REDUNDANT_CHECK
        if (u >= 1 && u <= n && v >= 1 && v <= n) {
            add_edge_fs(u, v, tot, head, to, nxt);
            add_edge_fs(v, u, tot, head, to, nxt); // EXPECT: SAFE (tot <= 2*m - 1 < size(to))
        }
    }
}
