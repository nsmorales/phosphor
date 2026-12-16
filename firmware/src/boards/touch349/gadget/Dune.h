#pragma once

// Dune in pixel art (Px): desert hills whose sky follows the clock — the sun crosses from dawn to dusk (6:00 to
// 20:00), the two moons cross the night, and the sand, the haze and the stars change with the hour. Spice glitters
// on the crests (the flecks ride the sand, so they shimmer along with it), hardest at night. A tap stirs the sand:
// a ripple travels along the ridges, grains hop, the spice flashes. Tap again and again within a moment and
// something that does not like noise rises from the sand: a shai-hulud, mound first, then the rings, the maw and
// the teeth, then back under with a spray. Hold = a thumper's beat: it calls the worm on purpose (then the sand
// rests a while). Now and then another one just swims past hidden under the sand: a mound travels the crest, grains
// spray off its bow, ripples trail in its wake — tap close and it dives. A guild frigate crosses the sky now and
// then: it glides in from the nearer edge, hangs a while as if taking a bearing, then flashes and warps away, a
// bright streak and gone. And a spice harvester crawls in from one horizon and out the other along the near crest,
// chewing the sand — ripples behind its treads, grains off its flanks, plumes of spice smoke off its stack.

#include <Arduino.h>

void Dune_Draw(const char *corner_text);  // advances one frame (call every ~50 ms) and draws
void Dune_Tap(int screen_x, int screen_y);
void Dune_Hold();
