// SPDX-License-Identifier: BSD-2-Clause-Patent
// Whether a pass of the compositor is drawn straight into memory or in tile memory: what took less of the GPU's time for passes like it.
//
// Neither way suits all of them. Tile memory takes the whole picture in and out again, which is most of the time of a pass that changes little.
// In memory every layer of a pass that blends many over each other goes there and back, and a shader that reads its attachments waits for the
// layer before it to arrive. So each kind of pass is tried both ways a few times, and now and then once more, since what is in it changes.
#pragma once
#include <algorithm>
#include <mutex>
#include <stdint.h>
#include <unordered_map>

class DrawingChoice {
public:
    enum Way : uint8_t { Memory, Tiles };
    struct Chosen {
        Way way;
        bool measure;                                  // whether add() wants to know how long it took
    };

    // For the next pass of the kind KEY.
    Chosen next(uint64_t key) {
        std::lock_guard lock(_mutex);
        if (_kinds.size() >= mostKinds && !_kinds.contains(key)) return {Memory, false};
        Kind &kind = _kinds[key];
        const uint32_t use = kind.uses++;
        if (use < 2 * firstTries) return {Way(use & 1), true};
        const Way best = kind.best();
        // The other way costs what it is slower by, so the slower it was, the less often it is tried.
        const uint32_t apart = kind.farApart() ? 8 * triesApart : triesApart;
        if (use % apart == 0) return {Way(!best), true};
        return {best, use % measuresApart == 0};
    }

    void add(uint64_t key, Way way, uint64_t ticks) {
        std::lock_guard lock(_mutex);
        const auto found = _kinds.find(key);
        if (found == _kinds.end()) return;
        Average &average = found->second.took[way];
        // The first ones count alike, later ones an eighth.
        const uint32_t count = std::min(++average.count, 8u);
        average.ticks += (double(ticks) - average.ticks) / count;
    }

private:
    static constexpr size_t mostKinds = 512;
    static constexpr uint32_t firstTries = 3, triesApart = 240, measuresApart = 8;

    struct Average {
        double ticks = 0;
        uint32_t count = 0;
    };
    struct Kind {
        uint32_t uses = 0;
        Average took[2];

        // Memory until tiles are known to be clearly faster.
        Way best() const { return took[Memory].count && took[Tiles].count && took[Tiles].ticks < 0.9 * took[Memory].ticks ? Tiles : Memory; }
        bool farApart() const {
            const double a = took[Memory].ticks, b = took[Tiles].ticks;
            return a > 1.5 * b || b > 1.5 * a;
        }
    };
    std::mutex _mutex;
    std::unordered_map<uint64_t, Kind> _kinds;
};
