#include <cstddef>
#include <vector>

// Level 1: Prefix Sum & Difference Array (0/1-indexed off-by-one bugs)

void diff_array_buggy(int n, int l, int r, int val) {
    if (n <= 0 || l < 0 || r < l || r >= n) return;
    std::vector<int> diff(n, 0);
    diff[l] += val;       // EXPECT: PROVED_SAFE
    diff[r + 1] -= val;   // EXPECT: POTENTIAL_OOB (r == n - 1 => r + 1 == n)
}

void diff_array_safe(int n, int l, int r, int val) {
    if (n <= 0 || l < 0 || r < l || r >= n) return;
    std::vector<int> diff(n + 1, 0);
    diff.at(l) += val;     // EXPECT: PROVED_SAFE REDUNDANT_CHECK
    diff.at(r + 1) -= val; // EXPECT: PROVED_SAFE REDUNDANT_CHECK
}

int prefix_sum_buggy(const std::vector<int>& pref, int l, int r) {
    int n = (int)pref.size();
    if (n <= 0 || l < 0 || r < l || r >= n) return 0;
    return pref[r] - pref[l - 1]; // EXPECT: pref[r] PROVED_SAFE, pref[l - 1] POTENTIAL_OOB (l == 0 => -1)
}

int prefix_sum_safe(const std::vector<int>& pref, int l, int r) {
    int n = (int)pref.size();
    if (n <= 0 || l < 0 || r < l || r >= n) return 0;
    int ans = pref.at(r); // EXPECT: PROVED_SAFE REDUNDANT_CHECK
    if (l > 0) {
        ans -= pref.at(l - 1); // EXPECT: PROVED_SAFE REDUNDANT_CHECK
    }
    return ans;
}
