#include <cstddef>
#include <utility>
#include <vector>

// Level 3: Two Pointers & Monotonic Queue

void reverse_two_pointers_safe(std::vector<int>& a) {
    int n = (int)a.size();
    for (int l = 0, r = n - 1; l < r; ++l, --r) {
        int t = a.at(l); // EXPECT: PROVED_SAFE REDUNDANT_CHECK
        a.at(l) = a.at(r); // EXPECT: PROVED_SAFE REDUNDANT_CHECK (both)
        a.at(r) = t; // EXPECT: PROVED_SAFE REDUNDANT_CHECK
    }
}

void copy_reverse_coupled_safe(const std::vector<int>& a, std::vector<int>& b) {
    if (a.size() != b.size()) return;
    int n = (int)a.size();
    for (int i = 0; i < n; ++i) {
        int j = n - 1 - i;
        b.at(j) = a.at(i); // EXPECT: PROVED_SAFE REDUNDANT_CHECK (both)
    }
}

int mono_queue_safe(const std::vector<int>& a) {
    int n = (int)a.size();
    if (n <= 0) return 0;
    std::vector<int> q(n, 0);
    int head = 0, tail = 0;
    int sum = 0;
    for (int i = 0; i < n; ++i) {
        while (head < tail && q[tail - 1] >= 0) { // EXPECT: PROVED_SAFE
            --tail;
        }
        q[tail] = i; // EXPECT: PROVED_SAFE
        ++tail;
        if (head < tail) {
            sum += q.at(head); // EXPECT: PROVED_SAFE REDUNDANT_CHECK
        }
    }
    return sum;
}

int mono_queue_buggy(const std::vector<int>& a) {
    int n = (int)a.size();
    if (n <= 0) return 0;
    std::vector<int> q(n, 0);
    int head = 0, tail = 0;
    int sum = 0;
    for (int i = 0; i < n; ++i) {
        // Bug: head <= tail instead of head < tail allows tail - 1 == -1 on first iter!
        if (head <= tail) {
            sum += q[tail - 1]; // EXPECT: PROVED_OOB
        }
        q[tail++] = i;
    }
    return sum;
}
