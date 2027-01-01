// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "PassLog.h"
#import "Recording.h"

#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <os/log.h>
#include <stdlib.h>

namespace {

constexpr uint64_t second = 24000000;                  // of mach_absolute_time
constexpr uint64_t windowTicks = 10 * second, reportTicks = 30 * second, startTicks = 30 * second, allTicks = 2400 * second;
constexpr const char *names[] = {"own choice", "memory", "tiles", "as is best"};
constexpr size_t shown = 12, shownInside = 3, shownInSlowest = 6, shownShaders = 10;
constexpr uint32_t encodersApart = 23;                 // no multiple of the few passes a picture has

struct Sum {
    uint64_t count, ticks, longest, kind;              // the last one's, for DrawingChoice.h
    void add(uint64_t t) { count++, ticks += t, longest = std::max(longest, t); }
};
struct Inside {
    Sum draws;
    std::string longest;
};
struct Sums {
    Sum buffers;
    std::map<std::string, std::pair<uint64_t, std::map<std::string, Inside>>> inside;      // the slowest pass of a kind whose draws were timed
    std::map<std::string, Sum> passes;
    uint64_t slowest, inPasses;                        // the command buffer that took the longest, and what of it its passes took
    std::vector<std::pair<uint64_t, std::string>> slowestPasses;
};
std::mutex mutex;
Sums sums[4];
uint64_t began, reported;

double ms(double ticks) { return ticks * 1000 / adreno::timestampsPerSecond; }

void report() {
    for (size_t i = 0; i < std::size(sums); i++) {
        const Sum &all = sums[i].buffers;
        if (!all.count) continue;
        os_log(OS_LOG_DEFAULT, "Adreno passes: %{public}s: %llu command buffers, %.2f ms each, longest %.1f", names[i], all.count,
               ms(all.ticks) / all.count, ms(all.longest));
        os_log(OS_LOG_DEFAULT, "Adreno passes:  the slowest, %.1f ms: %.1f in %zu passes, the rest before, between and after them", ms(sums[i].slowest),
               ms(sums[i].inPasses), sums[i].slowestPasses.size());
        for (size_t n = 0; n < std::min(shownInSlowest, sums[i].slowestPasses.size()); n++)
            os_log(OS_LOG_DEFAULT, "Adreno passes:     %.2f ms: %{public}s", ms(sums[i].slowestPasses[n].first), sums[i].slowestPasses[n].second.c_str());
        std::vector<std::pair<std::string, Sum>> most(sums[i].passes.begin(), sums[i].passes.end());
        std::ranges::sort(most, [](const auto &a, const auto &b) { return a.second.ticks > b.second.ticks; });
        for (size_t n = 0; n < std::min(shown, most.size()); n++) {
            const auto &[what, sum] = most[n];
            const DrawingChoice::Took took = drawingChoice().took(sum.kind);
            char tried[64] = "";
            if (took.memory || took.tiles) snprintf(tried, sizeof tried, " (known: memory %.2f, tiles %.2f)", ms(took.memory), ms(took.tiles));
            os_log(OS_LOG_DEFAULT, "Adreno passes:   %.2f ms each%{public}s, %.2f a buffer, longest %.1f: %{public}s", ms(sum.ticks) / sum.count, tried,
                   ms(sum.ticks) / all.count, ms(sum.longest), what.c_str());
        }
        std::vector<const decltype(sums[i].inside)::value_type *> slow;
        for (const auto &one : sums[i].inside) slow.push_back(&one);
        std::ranges::sort(slow, [](const auto *a, const auto *b) { return a->second.first > b->second.first; });
        for (size_t n = 0; n < std::min(shownInside, slow.size()); n++) {
            os_log(OS_LOG_DEFAULT, "Adreno passes:  draw by draw %.2f ms: %{public}s", ms(slow[n]->second.first), slow[n]->first.c_str());
            std::vector<std::pair<std::string, Inside>> shaders(slow[n]->second.second.begin(), slow[n]->second.second.end());
            std::ranges::sort(shaders, [](const auto &a, const auto &b) { return a.second.draws.ticks > b.second.draws.ticks; });
            for (size_t k = 0; k < std::min(shownShaders, shaders.size()); k++) {
                const auto &[shader, in] = shaders[k];
                os_log(OS_LOG_DEFAULT, "Adreno passes:     %.3f ms in %llu draws of %{public}s, longest %.3f %{public}s", ms(in.draws.ticks), in.draws.count,
                       shader.c_str(), ms(in.draws.longest), in.longest.c_str());
            }
        }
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

bool PassLog::timesDraws() {
    static std::atomic<uint32_t> encoders;
    return encoders++ % encodersApart == 0;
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
    const bool timesDraws = std::ranges::any_of(passes, [](const Pass &pass) { return !pass.draws.empty(); });       // that alone makes it slow
    if (end > start && end - start > to.slowest && !timesDraws) {
        to.slowest = end - start, to.inPasses = 0, to.slowestPasses.clear();
        for (const Pass &pass : passes) {
            if (pass.ticks[1] <= pass.ticks[0]) continue;
            to.inPasses += pass.ticks[1] - pass.ticks[0];
            to.slowestPasses.emplace_back(pass.ticks[1] - pass.ticks[0], pass.what);
        }
        std::ranges::sort(to.slowestPasses, std::greater{}, &std::pair<uint64_t, std::string>::first);
    }
    for (const Pass &pass : passes) {
        if (pass.draws.empty()) continue;
        const uint64_t all = pass.ticks[1] - pass.ticks[0];
        auto &[known, shaders] = to.inside[pass.what];
        if (pass.ticks[1] <= pass.ticks[0] || all <= known) continue;
        known = all, shaders.clear();
        for (size_t i = 0; i < pass.draws.size(); i++) {
            const Draw &draw = pass.draws[i];
            const uint64_t until = i + 1 < pass.draws.size() ? *pass.draws[i + 1].start : pass.ticks[1], took = until > *draw.start ? until - *draw.start : 0;
            Inside &in = shaders[draw.shader];
            if (took > in.draws.longest) in.longest = "at " + std::to_string(i) + ", " + std::to_string(draw.width) + "x" + std::to_string(draw.height);
            in.draws.add(took);
        }
    }
    for (const Pass &pass : passes) {
        if (!pass.draws.empty() || pass.ticks[1] <= pass.ticks[0]) continue;
        if (to.passes.size() >= 500 && !to.passes.contains(pass.what)) continue;
        Sum &sum = to.passes[pass.what];
        sum.add(pass.ticks[1] - pass.ticks[0]);
        sum.kind = pass.kind;
    }
    if (!reported) reported = now;
    if (now - reported < reportTicks) return;
    reported = now;
    report();
}
