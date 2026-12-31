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

void aPanelThatOpenedIsTriedAgain() {
    DrawingChoice choice;
    draw(choice, 1, 40, 100, 900);                     // while it opens
    draw(choice, 1, 300, 800, 300);
    expect("tiles soon after", draw(choice, 1, 100, 800, 300) >= 97);
    draw(choice, 2, 250, 800, 2000);                   // as slow at both tries, then tiles are fast
    draw(choice, 2, 2100, 800, 300);
    expect("one fast try leads to the next", draw(choice, 2, 100, 800, 300) >= 97);
}

void unmeasuredPassesStayInMemory() {
    DrawingChoice choice;
    for (int i = 0; i < 6; i++) choice.next(1);
    expect("nothing is known yet", choice.next(1).way == DrawingChoice::Memory);
    choice.add(2, DrawingChoice::Tiles, 1);            // of a kind it has not seen
}

void oldKindsMakeRoom() {
    DrawingChoice choice;
    draw(choice, 9999, 20, 800, 200);
    for (uint64_t key = 0; key < 5000; key++) {        // a window that grows for long, over one that stays
        draw(choice, key, 1, 100, 100);
        draw(choice, 9999, 1, 800, 200);
    }
    expect("the one in use is still known", draw(choice, 9999, 100, 800, 200) >= 97);
    expect("a new one is tried both ways", draw(choice, 10000, 6, 800, 200) == 3);
}

}  // namespace

int main() {
    theFasterWayIsKept();
    aSmallGainIsNone();
    aChangeIsNoticed();
    aPanelThatOpenedIsTriedAgain();
    unmeasuredPassesStayInMemory();
    oldKindsMakeRoom();
    return failures != 0;
}
