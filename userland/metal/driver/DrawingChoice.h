// SPDX-License-Identifier: BSD-2-Clause-Patent
// Whether a pass of the compositor is drawn straight into memory or in tile memory: what took less of the GPU's time for passes like it.
//
// Neither way suits all of them. Tile memory takes the whole picture in and out again, which is most of the time of a pass that changes little.
// In memory every layer of a pass that blends many over each other goes there and back, and a shader that reads its attachments waits for the
// layer before it to arrive. So each kind of pass is tried both ways a few times, and now and then once more, since what is in it changes:
// a panel that opens is not yet what it is when open.
#pragma once
#include <algorithm>
#include <mutex>
#include <stdint.h>
#include <unordered_map>
#include <vector>

class DrawingChoice {
public:
    enum Way : uint8_t { Memory, Tiles };
    struct Chosen {
        Way way;
        bool measure;                                  // whether add() wants to know how long it took
    };

    // What a kind took on average, in ticks; 0 where it was not tried yet.
    struct Took {
        double memory, tiles;
    };

    // For the next pass of the kind KEY.
    Chosen next(uint64_t key) {
        std::lock_guard lock(_mutex);
        if (_kinds.size() >= mostKinds && !_kinds.contains(key)) forgetOldKinds();
        Kind &kind = _kinds[key];
        kind.lastUse = ++_uses;
        const uint32_t use = kind.uses++;
        if (use < 2 * firstTries) return {Way(use & 1), true};
        const Way best = kind.best();
        // The other way costs what it is slower by, so the slower it was, the less often it is tried.
        const uint32_t apart = kind.farApart() ? 8 * triesApart : triesApart;
        if (use >= kind.nextTry) {
            kind.nextTry = use + apart;
            kind.tookThen = kind.took[best].ticks;
            return {Way(!best), true};
        }
        return {best, use % measuresApart == 0};
    }

    void add(uint64_t key, Way way, uint64_t ticks) {
        std::lock_guard lock(_mutex);
        const auto found = _kinds.find(key);
        if (found == _kinds.end()) return;
        Kind &kind = found->second;
        Average &average = kind.took[way];
        const Way best = kind.best();
        const bool tried = kind.uses > 2 * firstTries && way != best;
        // The first ones count alike, later ones an eighth. One of the way that is seldom tried counts as much as all before it.
        const uint32_t count = tried ? 2 : std::min(average.count + 1, 8u);
        average.count = std::min(average.count + 1, 8u);
        average.ticks += (double(ticks) - average.ticks) / count;
        if (kind.uses <= 2 * firstTries) return;
        // Soon again if this one was faster than the way in use, or if that no longer takes what it took at the last try.
        const double now = kind.took[best].ticks;
        const bool promising = tried && kind.best() == best && double(ticks) < clearly * now;
        const bool changed = !tried && kind.tookThen && (now > 1.3 * kind.tookThen || 1.3 * now < kind.tookThen);
        if (promising || changed) kind.nextTry = std::min(kind.nextTry, kind.uses + soon);
    }

    Took took(uint64_t key) {
        std::lock_guard lock(_mutex);
        const auto found = _kinds.find(key);
        return found == _kinds.end() ? Took{} : Took{found->second.took[Memory].ticks, found->second.took[Tiles].ticks};
    }

private:
    static constexpr size_t mostKinds = 512;
    static constexpr uint32_t firstTries = 3, triesApart = 240, measuresApart = 8, soon = 4;
    static constexpr double clearly = 0.9;

    struct Average {
        double ticks = 0;
        uint32_t count = 0;
    };
    struct Kind {
        uint32_t uses = 0, nextTry = triesApart;       // of the way that is not the best
        uint64_t lastUse = 0;
        double tookThen = 0;                           // the best way, at the last try of the other
        Average took[2];

        // Memory until tiles are known to be clearly faster.
        Way best() const { return took[Memory].count && took[Tiles].count && took[Tiles].ticks < clearly * took[Memory].ticks ? Tiles : Memory; }
        bool farApart() const {
            const double a = took[Memory].ticks, b = took[Tiles].ticks;
            return a > 1.5 * b || b > 1.5 * a;
        }
    };

    // The half that was not used for longest. Windows that move and grow leave many kinds behind.
    void forgetOldKinds() {
        std::vector<uint64_t> uses;
        uses.reserve(_kinds.size());
        for (const auto &[key, kind] : _kinds) uses.push_back(kind.lastUse);
        std::ranges::nth_element(uses, uses.begin() + uses.size() / 2);
        std::erase_if(_kinds, [last = uses[uses.size() / 2]](const auto &one) { return one.second.lastUse < last; });
    }

    std::mutex _mutex;
    uint64_t _uses = 0;
    std::unordered_map<uint64_t, Kind> _kinds;
};
