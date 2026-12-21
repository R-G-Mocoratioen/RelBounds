#include <vector>

// Level 8: Recursive Merge Sort (Top-Down Context) + Boolean Trace Partitioning + Reserve Bug

void merge_sort_rec(std::vector<int>& a, std::vector<int>& tmp, int l, int r) {
    if (l >= r) return;
    int mid = (l + r) >> 1;
    merge_sort_rec(a, tmp, l, mid);
    merge_sort_rec(a, tmp, mid + 1, r);
    int i = l, j = mid + 1, k = l;
    while (i <= mid && j <= r) {
        if (a[i] <= a[j]) { // EXPECT: PROVED_SAFE (under caller's 0 <= l <= r < size(a))
            tmp[k++] = a[i++];
        } else {
            tmp[k++] = a[j++];
        }
    }
    while (i <= mid) tmp[k++] = a[i++];
    while (j <= r) tmp[k++] = a[j++];
    for (int p = l; p <= r; ++p) {
        a.at(p) = tmp.at(p); // EXPECT: PROVED_SAFE REDUNDANT_CHECK (both)
    }
}

void run_merge_sort(std::vector<int>& a) {
    int n = (int)a.size();
    if (n <= 1) return;
    std::vector<int> tmp(n, 0);
    merge_sort_rec(a, tmp, 0, n - 1);
}

// Boolean Flag Trace Partitioning: `if (found) use(a[pos])`
int find_and_use_safe(const std::vector<int>& a, int target) {
    int n = (int)a.size();
    bool found = false;
    int pos = -1;
    for (int i = 0; i < n; ++i) {
        if (a[i] == target) { // EXPECT: PROVED_SAFE
            found = true;
            pos = i;
        }
    }
    if (found) {
        return a.at(pos); // EXPECT: PROVED_SAFE REDUNDANT_CHECK (requires trace partitioning!)
    }
    return -1;
}

// Classic STL reserve() without resize() bug
void reserve_without_resize_bug(int n) {
    if (n <= 0) return;
    std::vector<int> out;
    out.reserve(n);
    out[0] = 42; // EXPECT: PROVED_OOB (size == 0, cap >= n)
}

// Grid BFS direction array bounds check
int grid_neighbors_safe(const std::vector<std::vector<int>>& grid, int x, int y) {
    int n = (int)grid.size();
    if (n <= 0) return 0;
    const int dx[4] = {-1, 1, 0, 0};
    const int dy[4] = {0, 0, -1, 1};
    int cnt = 0;
    for (int d = 0; d < 4; ++d) {
        int nx = x + dx[d]; // EXPECT: dx[d] PROVED_SAFE
        int ny = y + dy[d]; // EXPECT: dy[d] PROVED_SAFE
        if (nx >= 0 && nx < n && ny >= 0 && ny < n) {
            cnt += grid.at(nx)[0]; // EXPECT: grid.at(nx) PROVED_SAFE REDUNDANT_CHECK
        }
    }
    return cnt;
}
