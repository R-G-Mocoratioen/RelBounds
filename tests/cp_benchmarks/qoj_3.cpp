#include <bits/stdc++.h>

using u64 = unsigned long long;
using u128 = unsigned __int128;
using Vector = std::vector<u64>;
using Matrix = std::vector<Vector>;

struct Path {
  u64 depth;
  std::vector<u64> run{0};
};

struct Solver {
  static constexpr int LG = 60;
  int n;
  u64 cap;
  std::vector<std::array<int, 2>> child;
  std::vector<int> heavy;
  std::vector<Vector> level;
  std::vector<Matrix> power, left;
  std::vector<Vector> prefix;
  std::vector<std::vector<int>> jump;

  u64 dot(const Vector &a, const Vector &b) const {
    u64 res = 0;
    for (int i = 0; i < n; i++) {
      u128 value = res + u128(a[i]) * b[i];
      if (value >= cap) {
        return cap;
      }
      res = value;
    }
    return res;
  }

  Vector apply(const Matrix &a, const Vector &b) const {
    Vector res(n);
    for (int i = 0; i < n; i++) {
      res[i] = dot(a[i], b);
    }
    return res;
  }

  Vector apply(const Vector &a, const Matrix &b) const {
    Vector res(n);
    for (int j = 0; j < n; j++) {
      for (int i = 0; i < n; i++) {
        u128 value = res[j] + u128(a[i]) * b[i][j];
        if (value >= cap) {
          res[j] = cap;
          break;
        }
        res[j] = value;
      }
    }
    return res;
  }

  Matrix multiply(const Matrix &a, const Matrix &b) const {
    Matrix res(n, Vector(n));
    for (int i = 0; i < n; i++) {
      for (int k = 0; k < n; k++) {
        if (!a[i][k]) {
          continue;
        }
        for (int j = 0; j < n; j++) {
          if (b[k][j] && res[i][j] < cap) {
            u128 value = res[i][j] + u128(a[i][k]) * b[k][j];
            res[i][j] = value >= cap ? cap : u64(value);
          }
        }
      }
    }
    return res;
  }

  int classify() {
    std::vector<int> dfn(n, -1), low(n), comp(n, -1), stack;
    std::vector<std::vector<int>> groups;
    int timer = 0;
    auto dfs = [&](auto &&self, int u) -> void {
      dfn[u] = low[u] = timer++;
      stack.push_back(u);
      for (int v : child[u]) {
        if (v == -1) {
          continue;
        }
        if (dfn[v] == -1) {
          self(self, v);
          low[u] = std::min(low[u], low[v]);
        } else if (comp[v] == -1) {
          low[u] = std::min(low[u], dfn[v]);
        }
      }
      if (low[u] == dfn[u]) {
        int id = groups.size();
        groups.emplace_back();
        while (true) {
          int v = stack.back();
          stack.pop_back();
          comp[v] = id;
          groups.back().push_back(v);
          if (v == u) {
            break;
          }
        }
      }
    };
    dfs(dfs, 0);

    std::vector<int> type(groups.size()), cyclic(groups.size());
    for (int c = 0; c < int(groups.size()); c++) {
      cyclic[c] = groups[c].size() > 1;
      for (int u : groups[c]) {
        int inside = 0;
        for (int v : child[u]) {
          if (v == -1) {
            continue;
          }
          if (comp[v] == c) {
            inside++;
            cyclic[c] = true;
          } else {
            type[c] = std::max(type[c], type[comp[v]]);
          }
        }
        if (inside == 2) {
          type[c] = 2;
        }
      }
      if (cyclic[c]) {
        type[c] = std::max(type[c], 1);
      }
    }
    heavy.assign(n, -1);
    for (int u = 0; u < n; u++) {
      if (child[u][0] == -1) {
        continue;
      }
      int c = comp[u];
      if (type[c] == 1 && cyclic[c]) {
        heavy[u] = comp[child[u][0]] == c ? 0 : 1;
      } else {
        heavy[u] = type[comp[child[u][0]]] >= type[comp[child[u][1]]] ? 0 : 1;
      }
    }
    return type[comp[0]];
  }

  void prepare() {
    power.assign(LG, Matrix(n, Vector(n)));
    left.assign(LG, Matrix(n, Vector(n)));
    prefix.assign(LG, Vector(n));
    jump.assign(LG, std::vector<int>(n, -1));
    prefix[0].assign(n, 1);
    for (int u = 0; u < n; u++) {
      if (heavy[u] == -1) {
        continue;
      }
      for (int v : child[u]) {
        power[0][u][v]++;
      }
      jump[0][u] = child[u][heavy[u]];
      if (heavy[u] == 1) {
        left[0][u][child[u][0]]++;
      }
    }
    for (int k = 1; k < LG; k++) {
      power[k] = multiply(power[k - 1], power[k - 1]);
      left[k] = multiply(left[k - 1], power[k - 1]);
      prefix[k] = apply(power[k - 1], prefix[k - 1]);
      for (int u = 0; u < n; u++) {
        prefix[k][u] = std::min(cap, prefix[k][u] + prefix[k - 1][u]);
        int v = jump[k - 1][u];
        if (v == -1) {
          continue;
        }
        jump[k][u] = jump[k - 1][v];
        for (int j = 0; j < n; j++) {
          left[k][u][j] = std::min(cap, left[k][u][j] + left[k - 1][v][j]);
        }
      }
    }
  }

  std::pair<u64, u64> locate(u64 index) const {
    Vector current(n);
    current[0] = 1;
    u64 depth = 0;
    for (int k = LG - 1; k >= 0; k--) {
      u64 count = dot(current, prefix[k]);
      if (count < index) {
        index -= count;
        depth += 1ULL << k;
        current = apply(current, power[k]);
      }
    }
    return {depth, index};
  }

  void finish(Path &path, int u, int depth, u64 rank) const {
    while (depth) {
      u64 count = level[depth - 1][child[u][0]];
      int side = rank > count;
      if (side) {
        rank -= count;
      }
      if (side == heavy[u]) {
        path.run.back()++;
      } else {
        path.run.push_back(0);
      }
      u = child[u][side];
      depth--;
    }
  }

  Path trace(u64 depth, u64 rank) const {
    Path path{depth};
    if (depth < level.size()) {
      finish(path, 0, depth, rank);
      return path;
    }
    struct Block {
      int k;
      Vector after;
    };
    std::vector<Block> stack;
    Vector after(n, 1);
    for (int k = 0; k < LG; k++) {
      if (depth >> k & 1) {
        stack.push_back({k, after});
        after = apply(power[k], after);
      }
    }
    int u = 0;
    u64 remaining = depth;
    while (remaining) {
      if (remaining < level.size()) {
        finish(path, u, remaining, rank);
        break;
      }
      auto block = std::move(stack.back());
      stack.pop_back();
      int k = block.k;
      int v = jump[k][u];
      u64 before = dot(left[k][u], block.after);
      if (v != -1 && before < rank && rank - before <= block.after[v]) {
        rank -= before;
        u = v;
        remaining -= 1ULL << k;
        path.run.back() += 1ULL << k;
      } else if (k == 0) {
        u64 count = block.after[child[u][0]];
        int side = rank > count;
        if (side) {
          rank -= count;
        }
        path.run.push_back(0);
        u = child[u][side];
        remaining--;
      } else {
        auto middle = apply(power[k - 1], block.after);
        stack.push_back({k - 1, std::move(block.after)});
        stack.push_back({k - 1, std::move(middle)});
      }
    }
    return path;
  }

  u64 solve(const std::vector<std::array<int, 2>> &original, u64 a, u64 b) {
    cap = 2 * b;
    std::vector<int> id(original.size(), -1), order{1};
    id[1] = 0;
    for (int i = 0; i < int(order.size()); i++) {
      int u = order[i];
      child.push_back({-1, -1});
      if (u == 0) {
        continue;
      }
      for (int side = 0; side < 2; side++) {
        int v = original[u][side];
        if (id[v] == -1) {
          id[v] = order.size();
          order.push_back(v);
        }
        child[i][side] = id[v];
      }
    }
    n = child.size();
    int type = classify();
    int bound = n * (std::bit_width(b) + 1);
    level.push_back(Vector(n, 1));
    u64 total = 1;
    std::pair<u64, u64> first{0, a}, second{0, b};
    for (int d = 1; total < b && d <= bound; d++) {
      Vector next(n);
      for (int u = 0; u < n; u++) {
        if (child[u][0] != -1) {
          next[u] = std::min(cap, level.back()[child[u][0]] +
                                      level.back()[child[u][1]]);
        }
      }
      u64 end = std::min(cap, total + next[0]);
      if (total < a && a <= end) {
        first = {d, a - total};
      }
      if (total < b && b <= end) {
        second = {d, b - total};
      }
      total = end;
      level.push_back(std::move(next));
    }
    if (total < b) {
      assert(type == 1);
      prepare();
      first = locate(a);
      second = locate(b);
    }
    auto x = trace(first.first, first.second);
    auto y = trace(second.first, second.second);
    u64 lca = 0;
    for (int i = 0; i < int(std::min(x.run.size(), y.run.size())); i++) {
      lca += std::min(x.run[i], y.run[i]);
      if (x.run[i] != y.run[i] || i + 1 == int(x.run.size()) ||
          i + 1 == int(y.run.size())) {
        break;
      }
      lca++;
    }
    return x.depth + y.depth - 2 * lca;
  }
};

int main() {
  std::ios::sync_with_stdio(false);
  std::cin.tie(nullptr);

  int t;
  std::cin >> t;
  for (int test = 1; test <= t; test++) {
    int n;
    u64 a, b;
    std::cin >> n >> a >> b;
    std::vector<std::array<int, 2>> child(n + 1);
    for (int side = 0; side < 2; side++) {
      for (int i = 1; i <= n; i++) {
        std::cin >> child[i][side];
      }
    }
    std::cout << "Case #" << test << ": " << Solver().solve(child, a, b)
              << "\n";
  }
  return 0;
}
