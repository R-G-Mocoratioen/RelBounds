#include <cstddef>
#include <vector>

// 场景 1：链式前向星加边辅助函数（跨函数修改计数器 tot）
void add_edge(int u, int v, int& tot,
              std::vector<int>& head, std::vector<int>& to, std::vector<int>& nxt) {
    to[tot] = v;
    nxt[tot] = head[u];
    head[u] = tot++;
}

void build_undirected_graph_buggy(int n, int m, const std::vector<int>& us, const std::vector<int>& vs) {
    if (n <= 0 || m <= 1) return;
    if ((int)us.size() < m || (int)vs.size() < m) return;
    std::vector<int> head(n + 1, -1);
    std::vector<int> to(m + 1), nxt(m + 1); // 经典 Bug：无向图边数组忘乘 2，只开了 m + 1
    int tot = 0;
    for (int i = 0; i < m; ++i) {
        int u = us[i], v = vs[i];
        if (u >= 1 && u <= n && v >= 1 && v <= n) {
            add_edge(u, v, tot, head, to, nxt);
            add_edge(v, u, tot, head, to, nxt); // 循环结束时 tot 可达 2 * m - 1 > m
        }
    }
}

// 场景 2：Dinic 最大流反向边 e ^ 1 安全性证明（偶数容量 2 * m 下的位异或封闭性）
int reverse_edge_cap_safe(int m, int e, const std::vector<int>& cap) {
    if (m <= 0 || (int)cap.size() != 2 * m) return 0;
    if (e >= 0 && e < 2 * m) {
        return cap.at(e ^ 1); // 预期：PROVED_SAFE + REDUNDANT_CHECK
    }
    return 0;
}

// 场景 3：手写二分查找（循环内 a.at(mid) 冗余检查与循环外 a[l] 越界）
int binary_search_buggy(const std::vector<int>& a, int target) {
    int n = (int)a.size();
    if (n <= 0) return -1;
    int l = 0, r = n;
    while (l < r) {
        int mid = (l + r) >> 1;
        if (a.at(mid) < target) l = mid + 1; // 预期：PROVED_SAFE + REDUNDANT_CHECK
        else r = mid;
    }
    return a[l] == target ? l : -1; // 经典 Bug：未检查 l < n，目标不存在时 l == n 越界
}

// 场景 4：动态规划滚动数组负数取模陷阱
int rolling_dp_buggy(int n, int W) {
    if (n <= 0 || W <= 0) return 0;
    std::vector<int> dp0(W + 1, 0), dp1(W + 1, 0);
    std::vector<int>* dp[2] = { &dp0, &dp1 };
    for (int i = 0; i < n; ++i) {
        int prev = (i - 1) % 2; // 经典 Bug：i == 0 时 -1 % 2 == -1，导致负下标越界
        (*dp[i & 1])[0] = (*dp[prev])[0];
    }
    return (*dp[(n - 1) & 1])[0];
}
