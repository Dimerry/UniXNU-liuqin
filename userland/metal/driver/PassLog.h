// SPDX-License-Identifier: BSD-2-Clause-Patent
// What each pass of the compositor takes of the GPU, for a start with gpu-passes=1 in the boot arguments and nowhere else: a line in the
// unified log ("Adreno passes") for the passes that take the most, every half minute, and what each shader took in the slowest ones, whose
// draws were timed one by one. With gpu-passes=2 it also draws ten seconds as Turnip wants, ten straight into memory and ten in tile memory,
// so that the same desktop shows which is faster. It ends by itself after forty minutes.
#pragma once
#import "DrawingChoice.h"
#import "Upkeep.h"

#include <optional>
#include <span>
#include <string>
#include <vector>

struct PassLog {
    static constexpr const char *inTiles = "tiles, ";  // begins the text of a pass that was not drawn straight into memory
    struct Draw {
        std::string shader;
        uint32_t width, height;                        // of its scissor
        const uint64_t *start;                         // it ends where the next one starts, or the pass
    };
    struct Pass {
        std::string what;
        const uint64_t *ticks;                         // its start and its end, once the GPU is done
        uint64_t kind;                                 // for DrawingChoice.h, as is the next
        DrawingChoice::Way way;
        bool measured;
        std::vector<Draw> draws;                       // if each was timed: the GPU waits between them, so the pass counts for nothing else
    };
    static bool on(const adreno::Device *gpu);
    static bool timesDraws();                          // of the next encoder; one in many
    static std::optional<adreno::Drawing> drawing(const adreno::Device *gpu);      // how all passes are drawn now; null: each as is best
    // The command buffer's own ticks, and its passes'.
    static void add(uint64_t start, uint64_t end, std::span<const Pass> passes, std::optional<adreno::Drawing> drawing);
};
