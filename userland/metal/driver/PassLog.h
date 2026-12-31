// SPDX-License-Identifier: BSD-2-Clause-Patent
// What each pass of the compositor takes of the GPU, for a start with gpu-passes=1 in the boot arguments and nowhere else: a line in the
// unified log ("Adreno passes") for the passes that take the most, every half minute. With gpu-passes=2 it also draws ten seconds as Turnip
// wants, ten straight into memory and ten in tile memory, so that the same desktop shows which is faster. It ends by itself after forty minutes.
#pragma once
#import "Upkeep.h"

#include <span>
#include <string>
#include <vector>

struct PassLog {
    struct Pass {
        std::string what;
        const uint64_t *ticks;                         // its start and its end, once the GPU is done
    };
    static bool on(const adreno::Device *gpu);
    static adreno::Drawing drawing(const adreno::Device *gpu);   // how passes are drawn now
    // The command buffer's own ticks, and its passes'.
    static void add(uint64_t start, uint64_t end, std::span<const Pass> passes, adreno::Drawing drawing);
};
