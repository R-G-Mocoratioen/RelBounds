#include <cstddef>
#include <cstdint>
#include <vector>

// ============================================================================
// Real-World C++ Out-of-Bounds Bugs Collection (Verified Public Sources)
// Each case includes the original vulnerable logic and the official upstream fix.
// ============================================================================

// ----------------------------------------------------------------------------
// Case 1: ROS geometry2 (tf2/src/buffer_core.cpp) — BufferCore::getFrame
// Source : https://github.com/ros/geometry2/commit/729a6531929203720f4a518ac9e79321fe3c5537
// Bug    : CWE-125 Off-by-one out-of-bounds read on std::vector member `frames_`.
//          Guarded with `frame_id > frames_.size()` instead of `>=`, allowing
//          `frames_[frames_.size()]` when `frame_id == frames_.size()`.
// ----------------------------------------------------------------------------
struct Tf2BufferCore {
    std::vector<int> frames_;

    int getFrame_buggy(uint32_t frame_id) const {
        if (frame_id == 0 || frame_id > frames_.size()) {
            return 0;
        }
        return frames_[frame_id]; // BUG: POTENTIAL_OOB (frame_id - size(frames_) <= 0)
    }

    int getFrame_fixed(uint32_t frame_id) const {
        if (frame_id == 0 || frame_id >= frames_.size()) {
            return 0;
        }
        return frames_.at(frame_id); // FIXED: PROVED_SAFE + REDUNDANT_CHECK
    }
};

// ----------------------------------------------------------------------------
// Case 2: FastNetMon (src/dynamic_binary_buffer.hpp) — CVE-2026-48689
// Source : pavel-odintsov/fastnetmon (CVE-2026-48689, heap off-by-one write)
// Bug    : Erroneous `+ 1` in capacity check `shift + len > max_size + 1`
//          permits writing 1 byte past the heap allocation `storage[max_size]`.
// ----------------------------------------------------------------------------
bool fastnetmon_append_buggy(int max_size, int shift, int len, const std::vector<uint8_t>& src) {
    if (max_size <= 0 || shift < 0 || len <= 0) return false;
    if ((int)src.size() < len) return false;
    std::vector<uint8_t> storage(max_size, 0);

    // CVE-2026-48689: off-by-one `+ 1` on RHS!
    if (shift + len > max_size + 1) {
        return false;
    }
    int last = shift + len - 1;
    storage[last] = src[len - 1]; // BUG: POTENTIAL_OOB (last reaches max_size == size(storage))
    return true;
}

bool fastnetmon_append_fixed(int max_size, int shift, int len, const std::vector<uint8_t>& src) {
    if (max_size <= 0 || shift < 0 || len <= 0) return false;
    if ((int)src.size() < len) return false;
    std::vector<uint8_t> storage(max_size, 0);

    // Upstream patch: remove erroneous `+ 1`
    if (shift + len > max_size) {
        return false;
    }
    int last = shift + len - 1;
    storage.at(last) = src.at(len - 1); // FIXED: PROVED_SAFE + REDUNDANT_CHECK
    return true;
}

// ----------------------------------------------------------------------------
// Case 3: Squirrel (sqstdlib/sqstdstring.cpp) — validate_format off-by-one
// Source : albertodemichelis/squirrel (CWE-193 off-by-one null terminator write)
// Bug    : Buffer `fmt` has size `MAX_FORMAT_LEN + 2` (22). Guard checks
//          `n - start > MAX_FORMAT_LEN` (allowing `n - start == 20`), then
//          writes `fmt[(n - start) + 2] = '\0'` -> `fmt[22]` OOB!
// ----------------------------------------------------------------------------
bool squirrel_validate_format_buggy(int start, int n) {
    constexpr int MAX_FORMAT_LEN = 20;
    char fmt[MAX_FORMAT_LEN + 2];
    if (start < 0 || n < start) return false;
    if (n - start > MAX_FORMAT_LEN) return false; // BUG: allows n - start == 20
    int diff = n - start;
    fmt[diff + 2] = '\0'; // BUG: POTENTIAL_OOB (diff + 2 reaches 22 == len(fmt))
    return fmt[0] == '\0';
}

bool squirrel_validate_format_fixed(int start, int n) {
    constexpr int MAX_FORMAT_LEN = 20;
    char fmt[MAX_FORMAT_LEN + 2];
    if (start < 0 || n < start) return false;
    if (n - start >= MAX_FORMAT_LEN) return false; // FIXED: n - start <= 19
    int diff = n - start;
    fmt[diff + 2] = '\0'; // FIXED: diff + 2 <= 21 < 22 -> PROVED_SAFE
    return fmt[0] == '\0';
}

// ----------------------------------------------------------------------------
// Case 4: uglyDwarf/linuxtrack (hashing.h) — Issue #200 (reserve vs resize)
// Source : https://github.com/uglyDwarf/linuxtrack/issues/200
// Bug    : `buffer.reserve(length)` allocates capacity while leaving `size() == 0`,
//          causing out-of-bounds write when indexing `buffer[i]` in the init loop.
// ----------------------------------------------------------------------------
void linuxtrack_fasthash_buggy(int length) {
    if (length <= 0) return;
    std::vector<uint8_t> buffer;
    buffer.reserve(length); // BUG: Issue #200 — reserve() leaves size(buffer) == 0!
    for (int i = 0; i < length; ++i) {
        buffer[i] = 0; // BUG: PROVED_OOB (size(buffer) == 0)
    }
}

void linuxtrack_fasthash_fixed(int length) {
    if (length <= 0) return;
    std::vector<uint8_t> buffer;
    buffer.resize(length); // FIXED: size(buffer) == length
    for (int i = 0; i < length; ++i) {
        buffer.at(i) = 0; // FIXED: PROVED_SAFE + REDUNDANT_CHECK
    }
}

// ----------------------------------------------------------------------------
// Case 5: async-sockets-cpp (include/udpsocket.hpp) — CVE-2023-40296
// Source : https://github.com/eminfedar/async-sockets-cpp (CVE-2023-40296)
// Bug    : `ReceiveFrom` allocates `char tempBuffer[BUFFER_SIZE]`, receives up
//          to `BUFFER_SIZE` bytes (returning `messageLength` in [-1, BUFFER_SIZE]),
//          and writes `tempBuffer[messageLength] = '\0'` -> 1-byte stack overflow!
//          Official patch: `char tempBuffer[BUFFER_SIZE + 1];`
//          Requires interprocedural relational summary to catch!
// ----------------------------------------------------------------------------
int recvfrom_model(size_t max_len, int incoming_len) {
    if (incoming_len < 0) return -1;
    if (incoming_len > (int)max_len) return (int)max_len;
    return incoming_len;
}

char async_sockets_receivefrom_buggy(int incoming_len) {
    constexpr int BUFFER_SIZE = 1024;
    char tempBuffer[BUFFER_SIZE]; // CVE-2023-40296: missing + 1 for '\0'!
    int messageLength = recvfrom_model(BUFFER_SIZE, incoming_len);
    if (messageLength >= 0) {
        tempBuffer[messageLength] = '\0'; // BUG: POTENTIAL_OOB (reaches tempBuffer[1024])
        return tempBuffer[0];
    }
    return 0;
}

char async_sockets_receivefrom_fixed(int incoming_len) {
    constexpr int BUFFER_SIZE = 1024;
    char tempBuffer[BUFFER_SIZE + 1]; // Official patch: BUFFER_SIZE + 1
    int messageLength = recvfrom_model(BUFFER_SIZE, incoming_len);
    if (messageLength >= 0) {
        tempBuffer[messageLength] = '\0'; // FIXED: 0 <= messageLength <= 1024 < 1025 -> PROVED_SAFE
        return tempBuffer[0];
    }
    return 0;
}
