#include <algorithm>
#include <vector>

// Level 6: Dynamic Programming Traps (Knapsack, Rolling Array Modulo, Interval DP)

int knapsack_buggy(int W, int w, int val) {
    if (W <= 0 || w <= 0 || w > W) return 0;
    std::vector<int> dp(W + 1, 0);
    for (int j = W; j >= 0; --j) {
        // Bug: loop goes down to 0 instead of w => j - w < 0 when j < w!
        dp[j] = std::max(dp[j], dp[j - w] + val); // EXPECT: dp[j - w] POTENTIAL_OOB
    }
    return dp[W];
}

int knapsack_safe(int W, int w, int val) {
    if (W <= 0 || w <= 0 || w > W) return 0;
    std::vector<int> dp(W + 1, 0);
    for (int j = W; j >= w; --j) {
        dp.at(j) = std::max(dp.at(j), dp.at(j - w) + val); // EXPECT: PROVED_SAFE REDUNDANT_CHECK (all 3)
    }
    return dp.at(W); // EXPECT: PROVED_SAFE REDUNDANT_CHECK
}

int rolling_array_neg_mod_bug(int n, int W) {
    if (n <= 0 || W <= 0) return 0;
    std::vector<int> dp0(W + 1, 0), dp1(W + 1, 0);
    std::vector<int>* dp[2] = { &dp0, &dp1 };
    for (int i = 0; i < n; ++i) {
        int prev = (i - 1) % 2; // Bug: i == 0 => prev == -1!
        (*dp[i & 1])[0] = (*dp[prev])[0]; // EXPECT: dp[prev] PROVED_OOB
    }
    return 0;
}

int rolling_array_bitand_safe(int n, int W) {
    if (n <= 0 || W <= 0) return 0;
    std::vector<int> dp0(W + 1, 0), dp1(W + 1, 0);
    std::vector<int>* dp[2] = { &dp0, &dp1 };
    for (int i = 0; i < n; ++i) {
        int prev = (i - 1) & 1; // Safe: & 1 always yields [0, 1]
        (*dp[i & 1])[0] = (*dp[prev])[0]; // EXPECT: PROVED_SAFE (both)
    }
    return 0;
}

int interval_dp_safe(int n) {
    if (n <= 1) return 0;
    std::vector<std::vector<int>> dp(n, std::vector<int>(n, 0));
    for (int len = 2; len <= n; ++len) {
        for (int l = 0; l + len <= n; ++l) {
            int r = l + len - 1;
            dp[l][r] = dp[l][r - 1] + 1; // EXPECT: PROVED_SAFE (all 4)
        }
    }
    return dp[0][n - 1]; // EXPECT: PROVED_SAFE
}
