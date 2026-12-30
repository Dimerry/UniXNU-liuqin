// SPDX-License-Identifier: BSD-2-Clause-Patent
// Runtime A/B/A control flags for P0 composition diagnosis and fallback switches.
// Controlled via `notifyutil -s org.unixnu.liuqin.metal <mask> && notifyutil -p org.unixnu.liuqin.metal`
// or `LIUQIN_METAL_FLAGS=<mask>` at process start. Zero selects default 0.1.14 behavior.
#pragma once
#include <atomic>
#include <cstdint>
#include <cstdlib>
#ifdef __APPLE__
#include <notify.h>
#endif

namespace liuqin {

// Bit 0: revert Mesa tu_autotune linear/cold GMEM fix (0031) to 0.1.13 behavior.
constexpr uint64_t kFlagDisableAutotuneLinearGmem = 1ull << 0;
// Bit 1: disable sampled pass-level GPU timing (liuqin-pass).
constexpr uint64_t kFlagDisablePassTiming = 1ull << 1;
// Bit 2: sample pass-level GPU timing every 16 WindowServer tasks instead of 120.
constexpr uint64_t kFlagFrequentPassTiming = 1ull << 2;

inline uint64_t envTuningFlags() {
    static const uint64_t env = []() -> uint64_t {
        const char *text = std::getenv("LIUQIN_METAL_FLAGS");
        return text && *text ? std::strtoull(text, nullptr, 0) : 0;
    }();
    return env;
}

inline uint64_t tuningFlags() {
    static std::atomic<uint64_t> cached{envTuningFlags()};
#ifdef __APPLE__
    static const int token = []() -> int {
        int t = NOTIFY_TOKEN_INVALID;
        if (notify_register_check("org.unixnu.liuqin.metal", &t) == NOTIFY_STATUS_OK) {
            uint64_t state = 0;
            if (notify_get_state(t, &state) == NOTIFY_STATUS_OK && state)
                cached.store(envTuningFlags() | state, std::memory_order_relaxed);
            return t;
        }
        return NOTIFY_TOKEN_INVALID;
    }();
    if (token != NOTIFY_TOKEN_INVALID) {
        int changed = 0;
        if (notify_check(token, &changed) == NOTIFY_STATUS_OK && changed) {
            uint64_t state = 0;
            if (notify_get_state(token, &state) == NOTIFY_STATUS_OK)
                cached.store(envTuningFlags() | state, std::memory_order_relaxed);
        }
    }
#endif
    return cached.load(std::memory_order_relaxed);
}

}  // namespace liuqin
