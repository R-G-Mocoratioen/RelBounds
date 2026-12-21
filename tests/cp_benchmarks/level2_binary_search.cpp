#include <cstddef>
#include <vector>

// Level 2: Binary Search & Peak Finding

int lower_bound_buggy(const std::vector<int>& a, int target) {
    int n = (int)a.size();
    if (n <= 0) return -1;
    int l = 0, r = n;
    while (l < r) {
        int mid = (l + r) >> 1;
        if (a.at(mid) < target) l = mid + 1; // EXPECT: PROVED_SAFE REDUNDANT_CHECK
        else r = mid;
    }
    return a[l] == target ? l : -1; // EXPECT: POTENTIAL_OOB (l == n when target > all elements)
}

int lower_bound_safe(const std::vector<int>& a, int target) {
    int n = (int)a.size();
    if (n <= 0) return -1;
    int l = 0, r = n;
    while (l < r) {
        int mid = (l + r) >> 1;
        if (a.at(mid) < target) l = mid + 1; // EXPECT: PROVED_SAFE REDUNDANT_CHECK
        else r = mid;
    }
    if (l < n) {
        return a.at(l) == target ? l : -1; // EXPECT: PROVED_SAFE REDUNDANT_CHECK
    }
    return -1;
}

int find_peak_safe(const std::vector<int>& a) {
    int n = (int)a.size();
    if (n <= 1) return 0;
    int l = 0, r = n - 1;
    while (l < r) {
        int mid = (l + r) >> 1;
        // l <= mid <= r - 1 => mid + 1 <= r <= n - 1!
        if (a.at(mid) < a.at(mid + 1)) l = mid + 1; // EXPECT: PROVED_SAFE REDUNDANT_CHECK (both)
        else r = mid;
    }
    return a.at(l); // EXPECT: PROVED_SAFE REDUNDANT_CHECK
}
