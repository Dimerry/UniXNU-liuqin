// SPDX-License-Identifier: BSD-2-Clause-Patent
// How the Metal driver finds out which way of drawing is faster for a kind of pass.
#include "../driver/DrawingChoice.h"

#include <cstdio>

namespace {

int failures;
void expect(const char *what, bool right) {
    if (right) return;
    failures++;
    fprintf(stderr, "%s: no\n", what);
}

// Draws COUNT passes that take this long, and returns how many of them were drawn in tiles.
int draw(DrawingChoice &choice, uint64_t key, int count, uint64_t memory, uint64_t tiles) {
    int inTiles = 0;
    for (int i = 0; i < count; i++) {
        const DrawingChoice::Chosen chosen = choice.next(key);
        inTiles += chosen.way == DrawingChoice::Tiles;
        if (chosen.measure) choice.add(key, chosen.way, chosen.way == DrawingChoice::Tiles ? tiles : memory);
    }
    return inTiles;
}

void theFasterWayIsKept() {
    DrawingChoice choice;
    expect("both are tried at first", draw(choice, 1, 6, 800, 200) == 3);
    expect("then tiles", draw(choice, 1, 1000, 800, 200) >= 995);
    draw(choice, 2, 6, 100, 300);
    expect("another kind stays in memory", draw(choice, 2, 1000, 100, 300) <= 5);
}

void aSmallGainIsNone() {
    DrawingChoice choice;
    draw(choice, 1, 6, 100, 95);
    expect("memory unless tiles are clearly faster", draw(choice, 1, 200, 100, 95) == 0);
}

void aChangeIsNoticed() {
    DrawingChoice choice;
    draw(choice, 1, 500, 100, 120);
    draw(choice, 1, 20000, 800, 200);
    expect("tiles, once they are faster", draw(choice, 1, 1000, 800, 200) >= 995);
}

void unmeasuredPassesStayInMemory() {
    DrawingChoice choice;
    for (int i = 0; i < 6; i++) choice.next(1);
    expect("nothing is known yet", choice.next(1).way == DrawingChoice::Memory);
    choice.add(2, DrawingChoice::Tiles, 1);            // of a kind it has not seen
}

void kindsAreLimited() {
    DrawingChoice choice;
    for (uint64_t key = 0; key < 512; key++) choice.next(key);
    const DrawingChoice::Chosen chosen = choice.next(512);
    expect("one more is drawn in memory", chosen.way == DrawingChoice::Memory && !chosen.measure);
}

}  // namespace

int main() {
    theFasterWayIsKept();
    aSmallGainIsNone();
    aChangeIsNoticed();
    unmeasuredPassesStayInMemory();
    kindsAreLimited();
    return failures != 0;
}
