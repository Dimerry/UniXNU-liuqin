// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "Recording.h"
#import "Events.h"
#include "Tuning.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <os/log.h>
#include <mach/mach_time.h>

namespace {

bool isWindowServer() {
    static const bool compositor = std::strcmp(getprogname(), "WindowServer") == 0;
    return compositor;
}

const char *targetKindName(uint8_t kind) {
    static constexpr const char *kNames[kTargetKindCount] = {
        "surf_lin", "surf_copy", "priv", "priv_pfv", "shared", "memless", "other",
    };
    return kind < kTargetKindCount ? kNames[kind] : "other";
}

char loadOpCode(uint8_t load) {
    return load == MTLLoadActionLoad ? 'L' : load == MTLLoadActionClear ? 'C' : 'D';
}

}  // namespace

NSError *commandBufferError(MTLCommandBufferError code, NSString *text) {
    return [NSError errorWithDomain:MTLCommandBufferErrorDomain code:code userInfo:@{NSLocalizedDescriptionKey: text}];
}

Recording::Recording(AdrenoDevice *device) : device(device) { upkeep.begin(device); }

VkCommandBuffer Recording::commands() {
    if (_segments.empty() || !_segments.back().signals.empty()) _segments.emplace_back();
    VkCommandBuffer &commands = _segments.back().commands;
    if (commands) return commands;
    commands = adreno::begin(device->_gpu, VK_COMMAND_BUFFER_LEVEL_PRIMARY, nullptr);
    upkeep.retain(commands);
    if (!_times.contents) {
        tuningFlags = liuqin::tuningFlags();
        adreno::setTuningFlags(tuningFlags);
        _times = upkeep.allocate(sizeof(Times));
        adreno::writeTimestamp(commands, _times.address, false);
        if (isWindowServer() && !(tuningFlags & liuqin::kFlagDisablePassTiming)) {
            static std::atomic<uint64_t> taskSequence{0};
            const uint64_t period = (tuningFlags & liuqin::kFlagFrequentPassTiming) ? 16 : 120;
            if ((taskSequence.fetch_add(1, std::memory_order_relaxed) % period) == 0) {
                _passTimes = upkeep.allocate(sizeof(Times) * kMaxTimedPasses);
                if (_passTimes.contents) {
                    std::memset(_passTimes.contents, 0, sizeof(Times) * kMaxTimedPasses);
                    _passSamples.reset(new (std::nothrow) PassSample[kMaxTimedPasses]);
                    _samplePasses = bool(_passSamples);
                }
            }
        }
    }
    return commands;
}

uint32_t Recording::beginPassSample(VkCommandBuffer commands, const PassSample &sample) {
    if (!_samplePasses || !_passTimes.contents) return UINT32_MAX;
    if (_timedPasses >= kMaxTimedPasses) {
        ++_droppedTimedPasses;
        return UINT32_MAX;
    }
    const uint32_t slot = _timedPasses++;
    _passSamples[slot] = sample;
    adreno::writeTimestamp(commands, _passTimes.address + uint64_t(slot) * sizeof(Times) + offsetof(Times, start), false);
    return slot;
}

void Recording::endPassSample(VkCommandBuffer commands, uint32_t slot) {
    if (slot >= _timedPasses || !_passTimes.contents) return;
    adreno::writeTimestamp(commands, _passTimes.address + uint64_t(slot) * sizeof(Times) + offsetof(Times, end), true);
}

void Recording::failWith(NSError *error) {
    logRefusal(error.localizedDescription);
    os_unfair_lock_lock(&_lock);
    _failure = _failure ?: error;
    os_unfair_lock_unlock(&_lock);
}
void Recording::fail(NSString *reason) { failWith(commandBufferError(MTLCommandBufferErrorInvalidResource, reason)); }
void Recording::failWithoutMemoryFor(NSString *what) {
    const bool lost = adreno::lost(device->_gpu);      // which gives nobody memory
    failWith(commandBufferError(lost ? MTLCommandBufferErrorDeviceRemoved : MTLCommandBufferErrorOutOfMemory,
                                [@"out of memory for " stringByAppendingString:what]));
}

void Recording::use(AdrenoResidencySet *set) {
    if (!set) return;                                  // see Submissions::add
    os_unfair_lock_lock(&_lock);
    _residencySets.push_back(set);
    os_unfair_lock_unlock(&_lock);
}

void Recording::waitForEvent(AdrenoEvent *event, uint64_t value) {
    if (_segments.empty() || _segments.back().commands || !_segments.back().signals.empty()) _segments.emplace_back();
    _segments.back().waits.push_back({event->_event, value});
    upkeep.retain(event);
}
void Recording::waitBeforeAll(AdrenoEvent *event, uint64_t value) {
    if (_segments.empty()) _segments.emplace_back();
    _segments.front().waits.push_back({event->_event, value});
    upkeep.retain(event);
}
void Recording::signalEvent(AdrenoEvent *event, uint64_t value) {
    if (_segments.empty()) _segments.emplace_back();
    _segments.back().signals.push_back({event->_event, value});
    upkeep.retain(event);
}

void Recording::updateFence(AdrenoFence *fence, Units after) {
    const auto known = std::ranges::find(_updatedFences, fence, &std::pair<AdrenoFence *, Units>::first);
    if (known == _updatedFences.end()) _updatedFences.push_back({fence, after});
    else known->second |= after;
}
void Recording::waitForFence(AdrenoFence *fence, Units before) {
    for (const auto &[updated, by] : _updatedFences)
        if (updated == fence) hazards.wait(by, before);
}

void Recording::close() {
    VkCommandBuffer last = VK_NULL_HANDLE;
    for (const Segment &segment : _segments)
        if (segment.commands) last = segment.commands;
    if (last) adreno::writeTimestamp(last, _times.address + offsetof(Times, end), true);
    else if (_segments.empty()) _segments.emplace_back();
    // What later command buffers find in memory is what this one left there, so no hazard reaches from one into the next.
    Barrier everything;
    everything.add(everyUnit, everyUnit);
    for (const Segment &segment : _segments) {
        if (!segment.commands) continue;
        record(segment.commands, everything);
        if (vkEndCommandBuffer(segment.commands) != VK_SUCCESS) failWithoutMemoryFor(@"commands");
    }
    if (upkeep.lacksMemory()) failWithoutMemoryFor(@"arguments");
    hazards.forEach([&](AdrenoMemory *memory, bool) { if (memory->_givenUp) failWithoutMemoryFor(@"a resource that was purgeable"); });
    // From here until it is done, and no longer, or their owners would find no surface free for the next frame.
    hazards.forEach([](AdrenoMemory *memory, bool) { if (memory->_surface) IOSurfaceIncrementUseCount(memory->_surface); });
}

// Per completion thread. No extra GPU commands or waits.
static void measureComposition(const Recording &recording, uint64_t ns) {
    if (!isWindowServer()) return;
    struct Sample {
        uint64_t us = 0, pixels = 0, savedBytes = 0;
        unsigned skipped = 0, partial = 0;
        unsigned loads = 0, clears = 0, stores = 0;
        uint64_t trimmed = 0, blend = 0, fetch = 0;
        unsigned reused = 0, draws = 0;
        unsigned count = 0, late = 0, passes = 0, full = 0, copies = 0, conversions = 0;
        PassBucket buckets[kTargetKindCount] = {};
    };
    static thread_local Sample sample;
    static thread_local uint64_t batchFlags = 0;
    // A partial batch belongs to the old policy, even if a late completion arrives.
    if (batchFlags != recording.tuningFlags) {
        sample = {};
        batchFlags = recording.tuningFlags;
    }
    sample.us += ns / 1000;
    sample.late += ns > 8333333;
    sample.pixels += recording.renderPixels;
    sample.passes += recording.passCount;
    sample.full += recording.fullPasses;
    sample.trimmed += recording.trimmedPixels;
    sample.reused += recording.reusedStates;
    sample.draws += recording.drawGroups;
    sample.blend += recording.blendPixels;
    sample.fetch += recording.fetchPixels;
    sample.loads += recording.loads;
    sample.clears += recording.clears;
    sample.stores += recording.stores;
    sample.copies += recording.copiedTargets;
    sample.skipped += recording.skippedLoads;
    sample.partial += recording.partialCopies;
    sample.savedBytes += recording.savedBytes;
    sample.conversions += recording.conversions;
    for (size_t i = 0; i < kTargetKindCount; i++) {
        sample.buckets[i].passes += recording.buckets[i].passes;
        sample.buckets[i].fullPasses += recording.buckets[i].fullPasses;
        sample.buckets[i].loads += recording.buckets[i].loads;
        sample.buckets[i].clears += recording.buckets[i].clears;
        sample.buckets[i].stores += recording.buckets[i].stores;
        sample.buckets[i].groups += recording.buckets[i].groups;
        sample.buckets[i].areaPixels += recording.buckets[i].areaPixels;
        sample.buckets[i].blendPixels += recording.buckets[i].blendPixels;
        sample.buckets[i].fetchPixels += recording.buckets[i].fetchPixels;
    }
    if (++sample.count == 120) {
        os_log(OS_LOG_DEFAULT, "liuqin-compose n=120 avg_us=%llu late=%u passes=%u full=%u area_kpx=%llu copied_targets=%u conversions=%u skipped=%u partial=%u saved_kib=%llu trimmed_px=%llu loads=%u clears=%u stores=%u",
               sample.us / 120, sample.late, sample.passes, sample.full, sample.pixels / 1000,
               sample.copies, sample.conversions, sample.skipped, sample.partial, sample.savedBytes / 1024,
               sample.trimmed, sample.loads, sample.clears, sample.stores);
        os_log(OS_LOG_DEFAULT, "liuqin-draw n=120 groups=%u reused_states=%u blend_bounds_kpx=%llu fetch_bounds_kpx=%llu",
               sample.draws, sample.reused, sample.blend / 1000, sample.fetch / 1000);
        char bucketText[512];
        size_t pos = 0;
        for (size_t i = 0; i < kTargetKindCount && pos + 1 < sizeof bucketText; i++) {
            const PassBucket &b = sample.buckets[i];
            const int wrote = std::snprintf(bucketText + pos, sizeof bucketText - pos, "%s%s=%u/%u/%u/%u/%u/%llu/%llu/%llu",
                                            i ? " " : "", targetKindName(uint8_t(i)), b.passes, b.fullPasses, b.loads, b.clears,
                                            b.groups, b.areaPixels / 1000, b.blendPixels / 1000, b.fetchPixels / 1000);
            if (wrote > 0) pos += std::min<size_t>(size_t(wrote), sizeof bucketText - pos - 1);
        }
        os_log(OS_LOG_DEFAULT, "liuqin-buckets n=120 flags=%#llx fields=p/f/l/c/g/akpx/bkpx/fkpx %{public}s",
               recording.tuningFlags, bucketText);
        sample = {};
    }
}

static void logPassSample(const Recording &recording, uint64_t taskNs, const Recording::Times *ticks, uint32_t timed, uint32_t dropped,
                          const PassSample *samples) {
    uint64_t sumUs = 0;
    uint32_t invalid = 0;
    uint64_t kindUs[kTargetKindCount] = {};
    uint32_t kindCnt[kTargetKindCount] = {};
    struct Ranked { uint32_t index; uint64_t us; };
    std::array<Ranked, kMaxTimedPasses> ranked = {};
    uint32_t valid = 0;
    for (uint32_t i = 0; i < timed; i++) {
        const uint64_t durNs = adreno::gpuDurationNs(ticks[i].start, ticks[i].end);
        if (!taskNs || !durNs || durNs > taskNs + 1000000ULL) {
            ++invalid;
            continue;
        }
        const uint64_t us = durNs / 1000;
        sumUs += us;
        const uint8_t k = samples[i].kind < kTargetKindCount ? samples[i].kind : uint8_t(TargetKind::Other);
        kindUs[k] += us;
        ++kindCnt[k];
        ranked[valid++] = {i, us};
    }
    std::sort(ranked.begin(), ranked.begin() + valid, [](const Ranked &a, const Ranked &b) { return a.us > b.us; });
    char kindsText[256];
    size_t kpos = 0;
    for (size_t i = 0; i < kTargetKindCount && kpos + 1 < sizeof kindsText; i++) {
        const int wrote = std::snprintf(kindsText + kpos, sizeof kindsText - kpos, "%s%s:%llu/%u",
                                        i ? "," : "", targetKindName(uint8_t(i)), kindUs[i], kindCnt[i]);
        if (wrote > 0) kpos += std::min<size_t>(size_t(wrote), sizeof kindsText - kpos - 1);
    }
    char topText[256];
    topText[0] = '\0';
    size_t tpos = 0;
    const uint32_t topCount = std::min<uint32_t>(valid, 4);
    for (uint32_t r = 0; r < topCount && tpos + 1 < sizeof topText; r++) {
        const uint32_t idx = ranked[r].index;
        const PassSample &s = samples[idx];
        const int wrote = std::snprintf(topText + tpos, sizeof topText - tpos, "%s#%u:%s:%ux%u:%u:%c:g%u:%llu",
                                        r ? "," : "", idx, targetKindName(s.kind), s.width, s.height, s.format,
                                        loadOpCode(s.load), s.groups, ranked[r].us);
        if (wrote > 0) tpos += std::min<size_t>(size_t(wrote), sizeof topText - tpos - 1);
    }
    // Emit edges for intermediate consumers too, including passes outside the top four.
    char links[512] = {};
    size_t used = 0;
    for (uint32_t i = 0; i < timed; ++i) {
        const PassSample &s = samples[i];
        if (!s.surface && !s.reads && !s.writes) continue;
        const int n = std::snprintf(links + used, sizeof links - used,
                                    "%s%u:%u:%x:%x:%x:%u/%u:%llu:%llu:%u",
                                    used ? "," : "", i, unsigned(s.surface != 0), s.same, s.reads, s.writes,
                                    s.wholeDraws, s.groups, s.blendPixels / 1000ULL, s.fetchPixels / 1000ULL,
                                    unsigned(s.store));
        if (n < 0 || size_t(n) >= sizeof links - used) {
            links[used] = '!';
            links[used + 1] = 0;
            break;
        }
        used += size_t(n);
        if (sizeof links - used < 2) break;
    }
    os_log(OS_LOG_DEFAULT, "liuqin-pass task_us=%llu passes=%u timed=%u dropped=%u invalid=%u sum_us=%llu flags=%#llx kinds=%{public}s top=%{public}s links=%{public}s",
           taskNs / 1000, recording.passCount, timed, dropped, invalid, sumUs, recording.tuningFlags, kindsText, topText, links);
}

Recording::Times Recording::finish(bool ran) {
    const uint64_t now = mach_absolute_time();
    Times times = {now, now};
    if (ran && !_failure && _times.contents) {
        Times ticks;
        memcpy(&ticks, _times.contents, sizeof ticks);
        times = {adreno::hostTime(device->_gpu, ticks.start), adreno::hostTime(device->_gpu, ticks.end)};
        // The two GPU writes share a counter even while the wake clock offset is stale.
        const uint64_t ns = adreno::gpuDurationNs(ticks.start, ticks.end);
        if (ns) measureComposition(*this, ns);
        if (ns && _samplePasses && _passTimes.contents && _timedPasses > 0) {
            Times passTicks[kMaxTimedPasses];
            std::memcpy(passTicks, _passTimes.contents, sizeof(Times) * _timedPasses);
            logPassSample(*this, ns, passTicks, _timedPasses, _droppedTimedPasses, _passSamples.get());
        }
    }
    // A client may keep the command buffer long after; what it used is free from here on.
    hazards.forEach([](AdrenoMemory *memory, bool) { if (memory->_surface) IOSurfaceDecrementUseCount(memory->_surface); });
    upkeep.release();
    hazards.clear();
    _segments.clear();
    _updatedFences.clear();
    _residencySets.clear();
    _times = {};
    _passTimes = {};
    _passSamples.reset();
    _timedPasses = 0;
    _droppedTimedPasses = 0;
    _samplePasses = false;
    return times;
}
