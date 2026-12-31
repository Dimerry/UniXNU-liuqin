// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "PassLog.h"

#include <algorithm>
#include <map>
#include <mutex>
#include <os/log.h>
#include <stdlib.h>

namespace {

constexpr uint64_t second = 24000000;                  // of mach_absolute_time
constexpr uint64_t windowTicks = 10 * second, reportTicks = 30 * second, startTicks = 30 * second, allTicks = 2400 * second;
constexpr const char *names[] = {"own choice", "memory", "tiles", "as is best"};
constexpr size_t shown = 8;

struct Sum {
    uint64_t count, ticks, longest;
    void add(uint64_t t) { count++, ticks += t, longest = std::max(longest, t); }
};
struct Sums {
    Sum buffers;
    std::map<std::string, Sum> passes;
};
std::mutex mutex;
Sums sums[4];
uint64_t began, reported;

double ms(uint64_t ticks) { return double(ticks) * 1000 / adreno::timestampsPerSecond; }

void report() {
    for (size_t i = 0; i < std::size(sums); i++) {
        const Sum &all = sums[i].buffers;
        if (!all.count) continue;
        os_log(OS_LOG_DEFAULT, "Adreno passes: %{public}s: %llu command buffers, %.2f ms each, longest %.1f", names[i], all.count,
               ms(all.ticks) / all.count, ms(all.longest));
        std::vector<std::pair<std::string, Sum>> most(sums[i].passes.begin(), sums[i].passes.end());
        std::ranges::sort(most, [](const auto &a, const auto &b) { return a.second.ticks > b.second.ticks; });
        for (size_t n = 0; n < std::min(shown, most.size()); n++)
            os_log(OS_LOG_DEFAULT, "Adreno passes:   %.2f ms each, %.2f a buffer, longest %.1f: %{public}s", ms(most[n].second.ticks) / most[n].second.count,
                   ms(most[n].second.ticks) / all.count, ms(most[n].second.longest), most[n].first.c_str());
        sums[i] = {};
    }
}

}  // namespace

bool PassLog::on(const adreno::Device *gpu) {
    static const bool asked = gpu->limits.logsPasses && !strcmp(getprogname(), "WindowServer");
    if (!asked) return false;
    static const uint64_t first = mach_absolute_time();
    return mach_absolute_time() - first < startTicks + allTicks;
}

std::optional<adreno::Drawing> PassLog::drawing(const adreno::Device *gpu) {
    if (!gpu->limits.triesDrawing) return std::nullopt;
    const uint64_t now = mach_absolute_time();
    std::lock_guard lock(mutex);
    if (!began) began = now;
    if (now - began < startTicks) return adreno::Drawing::Own;
    return adreno::Drawing((now - began - startTicks) / windowTicks % 3);
}

void PassLog::add(uint64_t start, uint64_t end, std::span<const Pass> passes, std::optional<adreno::Drawing> drawing) {
    const uint64_t now = mach_absolute_time();
    std::lock_guard lock(mutex);
    Sums &to = sums[drawing ? size_t(*drawing) : 3];
    if (end > start) to.buffers.add(end - start);
    for (const Pass &pass : passes)
        if (pass.ticks[1] > pass.ticks[0] && to.passes.size() < 500) to.passes[pass.what].add(pass.ticks[1] - pass.ticks[0]);
    if (!reported) reported = now;
    if (now - reported < reportTicks) return;
    reported = now;
    report();
}
