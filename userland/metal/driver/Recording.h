// SPDX-License-Identifier: BSD-2-Clause-Patent
// What is encoded for one command buffer, of Metal 3 or of Metal 4: the commands, what they need and wait for, and why they cannot run.
#pragma once
#import "Barriers.h"
#import "Upkeep.h"

#include <os/lock.h>
#include <memory>

NS_ASSUME_NONNULL_BEGIN

@class AdrenoEvent, AdrenoFence, AdrenoResidencySet;

// The commands between two events: a submission waits before it starts and signals once it is done.
struct Segment {
    VkCommandBuffer _Nullable commands;
    std::vector<adreno::EventPoint> waits, signals;
};

enum class TargetKind : uint8_t {
    SurfLin = 0,
    SurfCopy = 1,
    Priv = 2,
    PrivPfv = 3,
    Shared = 4,
    Memless = 5,
    Other = 6,
};
constexpr size_t kTargetKindCount = 7;
constexpr uint32_t kMaxTimedPasses = 24;

struct PassBucket {
    uint32_t passes = 0, fullPasses = 0, loads = 0, clears = 0, stores = 0, groups = 0;
    uint64_t areaPixels = 0, blendPixels = 0, fetchPixels = 0;
};

struct PassSample {
    uint32_t width = 0, height = 0, format = 0, groups = 0;
    uint64_t areaPixels = 0, blendPixels = 0, fetchPixels = 0;
    uint32_t surface = 0, same = 0, reads = 0, writes = 0;
    uint32_t wholeDraws = 0;
    uint8_t kind = uint8_t(TargetKind::Other);
    uint8_t load = 0, store = 0, full = 0, samples = 1;
};

// IOSurface IDs are used only within one sampled task. The log contains
// pass-index masks, never IDs. Different views may share a backing surface.
static_assert(kMaxTimedPasses <= 32);
inline uint32_t matchingOutputs(const PassSample *prior, uint32_t count, uint32_t surface) {
    if (!surface) return 0;
    uint32_t mask = 0;
    for (uint32_t i = 0; i < count; ++i)
        if (prior[i].surface == surface) mask |= 1u << i;
    return mask;
}

class Recording {
public:
    explicit Recording(AdrenoDevice *device);

    VkCommandBuffer commands();                        // to record in, outside any render pass
    void recordBarrier() { record(commands(), hazards.take()); }        // in front of the current scope

    // Sampled pass-level GPU timing (WindowServer only; strictly outside render passes).
    bool wantsPassTiming() const { return _samplePasses; }
    uint32_t priorOutputs(uint32_t surface) const {
        return matchingOutputs(_passSamples.get(), _timedPasses, surface);
    }
    uint32_t beginPassSample(VkCommandBuffer commands, const PassSample &sample);
    void endPassSample(VkCommandBuffer commands, uint32_t slot);

    // These may be called on any thread. The first thing that could not be encoded is the failure, and none of the work runs.
    void fail(NSString *reason);
    void failWithoutMemoryFor(NSString *what);
    void failWith(NSError *error);
    void refuse(SEL method) { fail(NSStringFromSelector(method)); }
    NSError *_Nullable failure() const { return _failure; }
    void use(AdrenoResidencySet *set);

    void waitForEvent(AdrenoEvent *event, uint64_t value);
    void waitBeforeAll(AdrenoEvent *event, uint64_t value);
    void signalEvent(AdrenoEvent *event, uint64_t value);
    void updateFence(AdrenoFence *fence, Units after);
    void waitForFence(AdrenoFence *fence, Units before);

    void close();                                      // before it is submitted
    const std::vector<Segment> &segments() const { return _segments; }
    const std::vector<AdrenoResidencySet *> &residencySets() const { return _residencySets; }

    struct Times { uint64_t start, end; };             // as mach_absolute_time
    Times finish(bool ran);                            // once the GPU is done with it, and it with what it used

    AdrenoDevice *__unsafe_unretained const device;
    Hazards hazards;
    Upkeep upkeep;
    uint32_t reusedStates = 0, drawGroups = 0;
    uint64_t blendPixels = 0, fetchPixels = 0;           // summed bounds, not fragment counts
    uint64_t renderPixels = 0, trimmedPixels = 0;
    uint32_t loads = 0, clears = 0, stores = 0;
    uint32_t passCount = 0;
    uint32_t fullPasses = 0;
    uint32_t copiedTargets = 0;
    uint32_t skippedLoads = 0, partialCopies = 0;
    uint64_t savedBytes = 0;
    uint32_t conversions = 0;                          // each of which left another compute pipeline and other push constants behind
    uint64_t tuningFlags = 0;
    PassBucket buckets[kTargetKindCount] = {};

private:
    std::vector<Segment> _segments;
    std::vector<std::pair<AdrenoFence *, Units>> _updatedFences;        // and the units that did
    std::vector<AdrenoResidencySet *> _residencySets;
    NSError *_Nullable _failure = nil;
    Slice _times = {};                                 // the GPU's, when it starts and when it is done
    Slice _passTimes = {};                             // sampled per-pass GPU timestamps (strictly outside render passes)
    std::unique_ptr<PassSample[]> _passSamples;
    uint32_t _timedPasses = 0, _droppedTimedPasses = 0;
    bool _samplePasses = false;
    os_unfair_lock _lock = OS_UNFAIR_LOCK_INIT;
};

NSError *commandBufferError(MTLCommandBufferError code, NSString *text);

NS_ASSUME_NONNULL_END
