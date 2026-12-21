#include <bits/stdc++.h>

namespace rgs = std::ranges;

void solve() {
  int n, x, y;
  std::cin >> n >> x >> y;
  x--;
  y--;

  std::vector<std::vector<int>> g(n);
  for (int i = 1; i < n; i++) {
    int u, v;
    std::cin >> u >> v;
    u--;
    v--;
    g[u].push_back(v);
    g[v].push_back(u);
  }

  std::vector<int> par(n, -1), q{x};
  par[x] = x;
  for (int i = 0; i < (int)q.size(); i++) {
    for (int v : g[q[i]]) {
      if (par[v] == -1) {
        par[v] = q[i];
        q.push_back(v);
      }
    }
  }

  std::vector<int> path;
  for (int u = y; u != x; u = par[u]) {
    path.push_back(u);
  }
  path.push_back(x);
  rgs::reverse(path);

  int d = (int)path.size() - 1;
  if (d == 1) {
    std::cout << (n - 2) % 2 << "\n";
    return;
  }

  std::vector<int> on(n), b(d + 1);
  for (int u : path) {
    on[u] = true;
  }

  auto size = [&](this auto &&self, int u, int p) -> int {
    int s = 1;
    for (int v : g[u]) {
      if (v != p) {
        s += self(v, u);
      }
    }
    return s;
  };
  for (int i = 0; i <= d; i++) {
    for (int v : g[path[i]]) {
      if (!on[v]) {
        b[i] += size(v, path[i]);
      }
    }
  }

  int m = d - 1;
  std::bitset<3000> a, dp0, dp1, valid;
  for (int i = 1; i <= m; i++) {
    a[i] = b[i] % 2;
    dp1[i] = valid[i] = 1;
  }
  for (int len = 2; len <= m; len++) {
    valid[m - len + 2] = 0;
    auto diff = dp0 ^ dp1;
    auto ld = (diff >> 1) & a;
    auto rd = diff & (a >> (len - 1));
    auto l0 = (dp0 >> 1) ^ ld;
    auto r0 = dp0 ^ rd;
    auto l1 = (dp1 >> 1) ^ ld;
    auto r1 = dp1 ^ rd;
    auto ndp0 = ~(l0 & r0) & valid;
    auto ndp1 = ~(l1 & r1 & ndp0) & valid;
    dp0 = ndp0;
    dp1 = ndp1;
  }

  std::cout << (((b[0] + b[d]) & 1) ? dp1[1] : dp0[1]) << "\n";
}

int main() {
  std::ios::sync_with_stdio(false);
  std::cin.tie(nullptr);

  int T;
  std::cin >> T;
  while (T--) {
    solve();
  }
}