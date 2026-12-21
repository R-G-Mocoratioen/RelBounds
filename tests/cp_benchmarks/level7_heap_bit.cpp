#include <vector>

// Level 7: Binary Heap (2*u, 2*u + 1) & Fenwick Tree / BIT (lowbit)

void heap_sift_down_buggy(std::vector<int>& h, int sz, int u) {
    if (sz <= 0 || (int)h.size() < sz + 1 || u < 1 || u > sz) return;
    while (2 * u <= sz) {
        int lc = 2 * u;
        int rc = 2 * u + 1;
        // Bug: forgot to check rc <= sz! When 2*u == sz, rc == sz + 1 == size(h)!
        int best = (h[rc] > h[lc]) ? rc : lc; // EXPECT: h[rc] POTENTIAL_OOB, h[lc] PROVED_SAFE
        if (h[best] <= h[u]) break;
        u = best;
    }
}

void heap_sift_down_safe(std::vector<int>& h, int sz, int u) {
    if (sz <= 0 || (int)h.size() < sz + 1 || u < 1 || u > sz) return;
    while (2 * u <= sz) {
        int lc = 2 * u;
        int rc = 2 * u + 1;
        int best = lc;
        if (rc <= sz && h.at(rc) > h.at(lc)) { // EXPECT: PROVED_SAFE REDUNDANT_CHECK (both)
            best = rc;
        }
        if (h.at(best) <= h.at(u)) break; // EXPECT: PROVED_SAFE REDUNDANT_CHECK (both)
        u = best;
    }
}

void bit_update_buggy(int n, int x, int delta) {
    if (n <= 0 || x < 1 || x > n) return;
    std::vector<int> bit(n, 0); // Bug: 1-indexed BIT needs n + 1, not n!
    for (int i = x; i <= n; i += (i & -i)) {
        bit[i] += delta; // EXPECT: POTENTIAL_OOB (i == n == size(bit))
    }
}

void bit_update_safe(int n, int x, int delta) {
    if (n <= 0 || x < 1 || x > n) return;
    std::vector<int> bit(n + 1, 0); // Safe: size == n + 1
    for (int i = x; i <= n; i += (i & -i)) {
        bit.at(i) += delta; // EXPECT: PROVED_SAFE REDUNDANT_CHECK
    }
}
