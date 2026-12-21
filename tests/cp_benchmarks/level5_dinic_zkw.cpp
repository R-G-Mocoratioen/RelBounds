#include <vector>

// Level 5: Dinic Reverse Edge (e ^ 1) & ZKW Segment Tree (p ^ 1)

int dinic_reverse_edge_safe(int m, int e, const std::vector<int>& cap) {
    if (m <= 0 || (int)cap.size() != 2 * m) return 0;
    if (e >= 0 && e < 2 * m) {
        // size(cap) == 2*m === 0 (mod 2) => [0, 2*m - 1] is closed under ^ 1!
        return cap.at(e ^ 1); // EXPECT: PROVED_SAFE REDUNDANT_CHECK
    }
    return 0;
}

int dinic_reverse_edge_odd_bug(int m, int e, const std::vector<int>& cap) {
    if (m <= 0 || (int)cap.size() != 2 * m + 1) return 0;
    if (e >= 1 && e <= 2 * m) {
        // Bug: 1-indexed edges up to 2*m; when e == 2*m (even), e ^ 1 == 2*m + 1 == size(cap)!
        return cap[e ^ 1]; // EXPECT: POTENTIAL_OOB
    }
    return 0;
}

int zkw_segtree_query_safe(int M, int l, int r, const std::vector<int>& tree) {
    // ZKW segment tree: M >= 2 even (power of 2), size(tree) == 2*M, 1 <= l <= r < M
    if (M <= 1) return 0;
    int twoM = 2 * M;
    if ((int)tree.size() != twoM) return 0;
    if (l < 0 || r < l || r >= M) return 0;
    int p = l + M;
    int q = r + M;
    int ans = tree.at(p) + tree.at(q); // EXPECT: PROVED_SAFE REDUNDANT_CHECK (both)
    if (p < twoM) {
        ans += tree.at(p ^ 1); // EXPECT: PROVED_SAFE REDUNDANT_CHECK
    }
    return ans;
}
