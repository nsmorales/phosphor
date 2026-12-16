#ifdef BOARD_TOUCH349

#include "Dune.h"
#include <time.h>
#include "Motion.h"
#include "Px.h"
#include "Radio.h"
#include "Vfd.h"

using namespace px;

static constexpr int LAYERS = 3;
static const int REST[LAYERS] = { 27, 46, 68 };  // where each ridge's crest sits when the sand is still

static uint32_t frame_no = 0;
static bool inited = false;

// The sand: each ridge is a fixed profile plus a small one-dimensional wave field, so a tap travels along it.
static float (*disp)[W] = nullptr, (*vel)[W] = nullptr;  // LAYERS rows of W, PSRAM

// The worm: mound, rise, hold, sink; then the sand rests before taps can call another one.
enum class WormPhase : uint8_t { Idle, Mound, Rise, Hold, Sink };
static WormPhase worm = WormPhase::Idle;
static int worm_t = 0, worm_cool = 0;
static float worm_x = 160, worm_h = 0, worm_bump = 0;

static float stir_flash = 0;  // 0..1: a tap lights the spice up for a moment

// A traveler: now and then a worm swims across a ridge hidden under the sand. All you see is the sand moving:
// a mound travels the crest, grains spray off its leading edge, a wake of ripples trails behind.
struct Travel {
  bool on;
  uint8_t layer;  // which ridge it swims along
  float x, v;     // position and speed, px per frame
  int dive_x;     // it dives here (mid-screen), or when it runs off the edge
};
static Travel travel = {};
static int travel_next = 700;  // frame_no of the next crossing (frame = 50 ms)

// The surface of a ridge at x, in Px pixels: the fixed shape, the wave field, the worm's mound on the near one and
// the traveler's moving mound on its own.
static int surfaceY(int layer, int x)
{
  float s = REST[layer] + 4.0f * sinf(x * 0.021f + layer * 2.1f) + 2.5f * sinf(x * 0.043f + layer * 4.7f) + 1.5f * sinf(x * 0.09f + layer * 1.3f) +
            disp[layer][x];
  if (layer == LAYERS - 1) {  // the mound the worm pushes up
    float d = x - worm_x;
    s += worm_bump * expf(-d * d / 140.0f);
  }
  if (travel.on && layer == travel.layer) {  // the mound the traveler carries with it
    float d = x - travel.x;
    s += 3.5f * expf(-d * d / 90.0f);
  }
  return constrain((int)s, 4, H - 6);
}

// Spice: flecks sitting on the crests and faces, each on its own twinkle. They read the live surface, so the sand
// carries them when it moves.
struct Fleck {
  uint8_t layer, ph, spd;
  uint16_t x;
};
static constexpr int FLECKS_N = 96;
static Fleck *flecks = nullptr;  // FLECKS_N of them, PSRAM

// Grains of sand in the air: a tap kicks a few up, the worm throws a whole spray.
struct Grain {
  float x, y, vx, vy;
  uint8_t life;  // frames left; 0 = not in the air
};
static constexpr int GRAINS_N = 48;
static Grain *grains = nullptr;  // GRAINS_N of them, PSRAM

// Puffs of spice smoke: breathed out by the harvester's stack, drifting back over its wake and thinning to dark.
struct Puff {
  float x, y, vx, vy;
  uint8_t life, tot;  // frames left, and the total, for the fade
};
static constexpr int PUFFS_N = 26;
static Puff *puffs = nullptr;  // PUFFS_N of them, PSRAM

// The wave field and the particles live in PSRAM, allocated on the first draw: about 9 KB that used to sit in
// internal RAM even when the page was never shown. If any allocation fails, what did land is freed, the page is
// logged as out of memory and Dune_Draw draws nothing (and tries again next frame).
static bool duneAlloc()
{
  disp = (float (*)[W])ps_malloc(sizeof(float) * LAYERS * W);
  vel = (float (*)[W])ps_malloc(sizeof(float) * LAYERS * W);
  flecks = (Fleck *)ps_malloc(FLECKS_N * sizeof(Fleck));
  grains = (Grain *)ps_malloc(GRAINS_N * sizeof(Grain));
  puffs = (Puff *)ps_malloc(PUFFS_N * sizeof(Puff));
  if (!disp || !vel || !flecks || !grains || !puffs) {
    free(disp), free(vel), free(flecks), free(grains), free(puffs);  // free(nullptr) is fine, so this catches the ones that did land
    disp = vel = nullptr, flecks = nullptr, grains = nullptr, puffs = nullptr;
    Serial.println("dune: out of memory");
    return false;
  }
  memset(disp, 0, sizeof(float) * LAYERS * W);  // heap is not zeroed the way the old static arrays were
  memset(vel, 0, sizeof(float) * LAYERS * W);
  memset(grains, 0, GRAINS_N * sizeof(Grain));  // life 0 = not in the air; the flecks are placed in Dune_Draw
  memset(puffs, 0, PUFFS_N * sizeof(Puff));  // life 0 = not breathing
  return true;
}

static float frand01() { return (esp_random() & 0xffff) / 65535.0f; }

static uint32_t hash32(uint32_t v)
{
  v ^= v >> 16;
  v *= 0x7feb352d;
  v ^= v >> 15;
  v *= 0x846ca68b;
  return v ^ (v >> 16);
}

static void spawnGrains(float x, float y, int n, float up)
{
  if (!grains) return;
  for (int k = 0; k < n; k++) {
    for (int i = 0; i < GRAINS_N; i++) {
      Grain &g = grains[i];
      if (g.life) continue;
      g = { x + (frand01() - 0.5f) * 8, y, (frand01() - 0.5f) * 2.2f, -(0.5f + frand01() * up), (uint8_t)(16 + esp_random() % 18) };
      break;
    }
  }
}

static void spawnPuff(float x, float y, int dir)  // dir = which way the machine crawls; the smoke drifts the other way
{
  if (!puffs) return;
  for (int i = 0; i < PUFFS_N; i++) {
    Puff &p = puffs[i];
    if (p.life) continue;
    uint8_t tot = 34 + esp_random() % 22;
    p = { x + (frand01() - 0.5f) * 2, y, -dir * (0.10f + frand01() * 0.18f), -(0.14f + frand01() * 0.22f), tot, tot };
    return;
  }
}

// ---------------------------------------------------------------------------------------------------------------------
// The worm
// ---------------------------------------------------------------------------------------------------------------------

static uint32_t tap_ms[6] = { 0, 0, 0, 0, 0, 0 };
static int tap_i = 0;

static void callWorm(float x)
{
  if (worm != WormPhase::Idle || worm_cool > 0) return;
  worm_x = constrain(x, 30.0f, W - 30.0f);
  worm = WormPhase::Mound;
  worm_t = 0;
  worm_h = 0;
  worm_bump = 0;
}

// The taps of the last moment: five in a breath wake something that does not like noise. Dune_Tap sets worm_x to
// the tap's spot first, so the call rises where the fuss was.
static void noteTap()
{
  tap_ms[tap_i] = millis();
  tap_i = (tap_i + 1) % 6;
  int recent = 0;
  for (uint32_t t : tap_ms) {
    if (t && millis() - t <= 2200) recent++;
  }
  if (recent >= 5) {
    memset(tap_ms, 0, sizeof(tap_ms));
    callWorm(worm_x);
  }
}

void Dune_Hold()  // the thumper: calls it on purpose
{
  callWorm(worm_x);
}

static void wormTick()
{
  if (worm_cool > 0) worm_cool--;
  switch (worm) {
    case WormPhase::Idle: {
      worm_bump = max(0.0f, worm_bump - 0.15f);
      return;
    }
    case WormPhase::Mound: {  // the sand swells
      worm_bump = (worm_t / 14.0f) * 6.0f;
      if (worm_t % 4 == 0) spawnGrains(worm_x, surfaceY(LAYERS - 1, (int)worm_x) - 2, 2, 1.2f);
      if (++worm_t >= 14) {
        worm = WormPhase::Rise;
        worm_t = 0;
        if (Radio_Ready() && !Radio_On()) Radio_Beep(60, 900, 1, 120, "worm");  // the long low roar
      }
      return;
    }
    case WormPhase::Rise: {  // up it comes
      float t = worm_t / 26.0f;
      worm_h = (1 - (1 - t) * (1 - t)) * 30.0f;
      spawnGrains(worm_x, surfaceY(LAYERS - 1, (int)worm_x) - 2, 2, 2.2f);
      if (++worm_t >= 26) {
        worm = WormPhase::Hold;
        worm_t = 0;
      }
      return;
    }
    case WormPhase::Hold: {  // it listens
      worm_h = 30 + sinf(worm_t * 0.55f) * 2.5f;
      if (++worm_t >= 26) {
        worm = WormPhase::Sink;
        worm_t = 0;
      }
      return;
    }
    case WormPhase::Sink: {  // and down, throwing sand as it goes
      float t = worm_t / 22.0f;
      worm_h = (1 - t * t) * 30.0f;
      spawnGrains(worm_x, surfaceY(LAYERS - 1, (int)worm_x) - 2, 2, 2.6f);
      if (++worm_t >= 22) {
        spawnGrains(worm_x, surfaceY(LAYERS - 1, (int)worm_x) - 2, 18, 3.0f);
        worm = WormPhase::Idle;
        worm_h = 0;
        worm_cool = 560;  // half a minute of quiet sand
      }
      return;
    }
  }
}

// ---------------------------------------------------------------------------------------------------------------------
// The traveler: a hidden swimmer. All you see is sand — a mound travelling the crest, grains spraying off its bow,
// a wake of ripples behind. It dives on its own after a while; a tap close by sends it under at once.
// ---------------------------------------------------------------------------------------------------------------------

static void travelDive()
{
  if (!travel.on) return;
  int x = constrain((int)travel.x, 0, W - 1);
  spawnGrains(x, surfaceY(travel.layer, x) - 2, 7, 1.6f);
  for (int j = -10; j <= 10; j++) vel[travel.layer][constrain(x + j, 0, W - 1)] += 1.4f * expf(-j * j / 40.0f);
  travel.on = false;
  travel_next = frame_no + 900 + (int)(esp_random() % 1800);  // the next crossing in 45..90 s
}

static void travelSpawn()
{
  travel.on = true;
  travel.layer = esp_random() % 10 < 7 ? LAYERS - 1 : LAYERS - 2;  // mostly the near ridge
  travel.v = (esp_random() & 1 ? 1 : -1) * (0.22f + frand01() * 0.2f);
  travel.x = travel.v > 0 ? -18.0f : W + 18.0f;
  travel.dive_x = 50 + (int)(esp_random() % (W - 100));
  travel_next = frame_no + 900 + (int)(esp_random() % 1800);
}

static void travelTick()
{
  if (!travel.on) {
    if (worm == WormPhase::Idle && (int32_t)(frame_no - travel_next) >= 0) travelSpawn();
    return;
  }
  travel.x += travel.v;
  int x = (int)travel.x, dir = travel.v > 0 ? 1 : -1;
  if (x < -20 || x > W + 20 || (travel.v > 0 ? x >= travel.dive_x : x <= travel.dive_x)) {
    travelDive();
    return;
  }
  if (frame_no % 3 == 0)  // sand sprays off the leading edge
    spawnGrains(x + dir * 6, surfaceY(travel.layer, constrain(x + dir * 6, 0, W - 1)) - 1, 1, 0.9f);
  if (frame_no % 4 == 0)  // and a wake of ripples trails behind, through the wave field
    for (int j = -6; j <= 6; j++) vel[travel.layer][constrain(x - dir * 2 + j, 0, W - 1)] += 0.06f * expf(-j * j / 12.0f);
}

// ---------------------------------------------------------------------------------------------------------------------
// The frigate: now and then a guild ship crosses the sky. It glides in from the nearer edge, hangs a while as if
// taking a bearing, then flashes and is gone — the hull smears, a streak stretches across the sky and thins to
// specks, and only the sand below keeps its shape.
// ---------------------------------------------------------------------------------------------------------------------

enum class ShipPhase : uint8_t { Idle, Enter, Hover, Warp, Fade };
static ShipPhase ship = ShipPhase::Idle;
static int ship_t = 0, ship_hover = 0;
static float ship_x = -20, ship_y = 10, ship_hx = 160, ship_hy = 10;  // now, and the spot it hangs on
static int8_t ship_dir = 1;  // which way it faces
static uint32_t ship_next = 900;  // the first pass ~45 s in, then 2..4 min between visits (frame = 50 ms)

static void shipSpawn()
{
  ship_hx = 50 + (int)(esp_random() % (W - 100));
  ship_hy = 5 + (int)(esp_random() % 10);
  ship_dir = ship_hx < W / 2 ? 1 : -1;  // it drops in from the nearer edge
  ship_x = ship_dir > 0 ? -12.0f : W + 12.0f;
  ship_y = ship_hy - 3;  // comes in a little high and levels off
  ship_hover = 160 + (int)(esp_random() % 160);  // 8..16 s of hanging
  ship = ShipPhase::Enter;
  ship_t = 0;
  ship_next = frame_no + 2400 + (int)(esp_random() % 2400);
}

static void shipTick()
{
  switch (ship) {
    case ShipPhase::Idle:
      if ((int32_t)(frame_no - ship_next) >= 0) shipSpawn();
      return;
    case ShipPhase::Enter: {
      ship_x += ship_dir * 1.5f;
      if (ship_y < ship_hy) ship_y += 0.25f; else ship_y -= 0.25f;
      if (ship_dir > 0 ? ship_x >= ship_hx : ship_x <= ship_hx) {
        ship = ShipPhase::Hover;
        ship_t = 0;
      }
      return;
    }
    case ShipPhase::Hover:
      if (++ship_t >= ship_hover) {
        ship = ShipPhase::Warp;
        ship_t = 0;
      }
      return;
    case ShipPhase::Warp:
      if (++ship_t >= 4) {
        ship = ShipPhase::Fade;
        ship_t = 0;
      }
      return;
    case ShipPhase::Fade:
      if (++ship_t >= 10) ship = ShipPhase::Idle;
      return;
  }
}

// ---------------------------------------------------------------------------------------------------------------------
// The harvester: it crawls in from one horizon and out the other, chewing the sand all the way. It keeps to the
// near crest, so the live sand carries it — waves lift it, the worm's mound rides it up, the quake shakes it.
// Ripples roll back from its treads, grains fly off its flanks, and the stack breathes plumes of spice smoke.
// ---------------------------------------------------------------------------------------------------------------------

static bool harv_on = false;
static int8_t harv_dir = 1;
static float harv_x = -20;
static uint32_t harv_next = 600;  // the first crossing ~30 s in, then 45..90 s between them

static void harvSpawn()
{
  harv_on = true;
  harv_dir = esp_random() & 1 ? 1 : -1;
  harv_x = harv_dir > 0 ? -16.0f : W + 16.0f;
  harv_next = frame_no + 900 + (int)(esp_random() % 1800);
}

static void harvTick()
{
  if (!harv_on) {
    if (worm == WormPhase::Idle && (int32_t)(frame_no - harv_next) >= 0) harvSpawn();
    return;
  }
  harv_x += harv_dir * 0.55f;
  int x = (int)harv_x;
  if (x < -20 || x > W + 20) {  // off past the far horizon
    harv_on = false;
    return;
  }
  if (frame_no % 4 == 0)  // ripples roll back from the treads, through the wave field
    for (int j = -5; j <= 5; j++) vel[LAYERS - 1][constrain(x - harv_dir * 6 + j, 0, W - 1)] += 0.05f * expf(-j * j / 14.0f);
  if (frame_no % 6 == 0)  // sand thrown off the flanks
    spawnGrains(x - harv_dir * 7, surfaceY(LAYERS - 1, constrain(x - harv_dir * 7, 0, W - 1)) - 1, 1, 0.8f);
  if (frame_no % 3 == 0) {  // a puff off the stack
    int top = surfaceY(LAYERS - 1, constrain(x, 0, W - 1)) - 7;
    spawnPuff(x - harv_dir * 7, top - 1, harv_dir);
  }
}

// ---------------------------------------------------------------------------------------------------------------------
// Input: a ripple through the ridges near the finger, a few grains, a flash of spice
// ---------------------------------------------------------------------------------------------------------------------

void Dune_Tap(int screen_x, int screen_y)
{
  if (!vel) return;  // before the first draw there is no sand to kick
  int x = constrain(screen_x / 2, 1, W - 2), y = screen_y / 2;
  stir_flash = 1;
  worm_x = x;
  noteTap();
  if (travel.on && abs(x - (int)travel.x) < 26) travelDive();  // it shies from the noise and dives

  for (int layer = 0; layer < LAYERS; layer++) {
    float d = surfaceY(layer, x) - y;  // how far the tap lands from this ridge's crest
    if (fabsf(d) > 16) continue;
    float amp = 2.6f * (1 - fabsf(d) / 16.0f) * (layer == LAYERS - 1 ? 1.2f : 0.7f);
    for (int j = -18; j <= 18; j++) vel[layer][constrain(x + j, 0, W - 1)] += amp * expf(-j * j / 90.0f);
  }
  spawnGrains(x, y, 5, 1.4f);
}

// ---------------------------------------------------------------------------------------------------------------------
// The simulation
// ---------------------------------------------------------------------------------------------------------------------

// Waves run along each ridge, bounce at the ends and die out.
static void sandTick()
{
  for (int layer = 0; layer < LAYERS; layer++) {
    for (int x = 0; x < W; x++) {
      float left = disp[layer][max(0, x - 1)], right = disp[layer][min(W - 1, x + 1)];
      vel[layer][x] = (vel[layer][x] + (left + right - 2 * disp[layer][x]) * 0.18f) * 0.965f;
    }
    for (int x = 0; x < W; x++) disp[layer][x] = constrain(disp[layer][x] + vel[layer][x], -9.0f, 9.0f);
  }
}

static void grainsTick()
{
  for (int i = 0; i < GRAINS_N; i++) {
    Grain &g = grains[i];
    if (!g.life) continue;
    g.vy += 0.14f;
    g.x += g.vx;
    g.y += g.vy;
    int land = H;  // the first ridge top at or below the grain
    for (int layer = 0; layer < LAYERS; layer++) {
      int s = surfaceY(layer, constrain((int)g.x, 0, W - 1));
      if (s >= (int)g.y && s < land) land = s;
    }
    if (g.y >= land || g.x < -2 || g.x > W + 1 || --g.life == 0) g.life = 0;
  }
}

static void puffsTick()
{
  for (int i = 0; i < PUFFS_N; i++) {
    Puff &p = puffs[i];
    if (!p.life) continue;
    p.x += p.vx + sinf(p.life * 0.35f) * 0.08f;  // a small wobble as it climbs
    p.y += p.vy;
    p.vy *= 0.995f;  // the rise dies out as the puff cools
    p.life--;
  }
}

// ---------------------------------------------------------------------------------------------------------------------
// The drawing
// ---------------------------------------------------------------------------------------------------------------------

// The hour of day: the sun crosses from dawn to dusk (6:00 to 20:00), the two moons cross the night (20:00 to 5:00).
// Before the clock has set itself the desert stays in a still dusk with the moons parked.
enum class Light { Day, Dusk, Night };

static Light lightNow()
{
  time_t t = time(nullptr);
  struct tm lt;
  localtime_r(&t, &lt);
  if (t < 100000) return Light::Dusk;  // no clock yet
  int h = lt.tm_hour;
  if (h >= 20 || h < 6) return Light::Night;
  if (h >= 17 || h < 8) return Light::Dusk;
  return Light::Day;
}

// Sky by the hour, with sun and moons on their arcs.
static void sky(Light l)
{
  static const uint8_t DUSK[] = { NIGHT, N1, P1, M1, F2 };
  static const uint8_t DAY[] = { W4, W5, N5, F3 };
  static const uint8_t NIGHTS[] = { NIGHT, NIGHT, N1, N1, P1 };
  if (l == Light::Day) gradient(0, 40, DAY, 4);
  else if (l == Light::Night) gradient(0, 40, NIGHTS, 5);
  else gradient(0, 40, DUSK, 5);

  time_t t = time(nullptr);
  if (t < 100000) {  // no clock yet: a still dusk, both moons parked where they were
    for (int i = 0; i < 34; i++) {
      uint32_t h = hash32(i * 613 + 11);
      int x = h % W, y = (h >> 9) % 11;
      bool tw = ((frame_no / 7 + i) % 31) == 0;
      set(x, y, tw ? N4 : N2);
    }
    disc(236, 9, 4, N6);  // the big moon with a bite
    disc(239, 7, 3, NIGHT);
    disc(204, 5, 2, N4);  // and the small one
    return;
  }
  struct tm lt;
  localtime_r(&t, &lt);
  int mins = lt.tm_hour * 60 + lt.tm_min;

  if (l == Light::Night) {
    for (int i = 0; i < 70; i++) {  // stars all the way down toward the far ridge
      uint32_t h = hash32(i * 613 + 11);
      int x = h % W, y = (h >> 9) % 32;
      bool tw = ((frame_no / 7 + i) % 31) == 0;
      set(x, y, tw ? N5 : (i % 3 ? N3 : N4));
    }
    float p = ((mins - 1200 + 1440) % 1440) / 540.0f;  // 20:00 .. 5:00 across the night
    int ax = (int)(-8 + p * (W + 16));
    disc(ax, 9, 4, N6);       // the big moon with a bite
    disc(ax + 3, 7, 3, NIGHT);
    float p2 = fmodf(p * 1.45f + 0.12f, 1.0f);  // the small one runs its own, faster arc
    disc((int)(-6 + p2 * (W + 12)), 6 + (int)(sinf(p2 * 6.2832f) * 2), 2, N4);
  } else {
    if (l == Light::Dusk) {
      for (int i = 0; i < 34; i++) {  // faint stars, high up only
        uint32_t h = hash32(i * 613 + 11);
        int x = h % W, y = (h >> 9) % 11;
        bool tw = ((frame_no / 7 + i) % 31) == 0;
        set(x, y, tw ? N4 : N2);
      }
    }
    float p = (mins - 360) / 840.0f;  // 6:00 .. 20:00 across the day
    if (p >= -0.02f && p <= 1.02f) {
      int sx = (int)(-8 + p * (W + 16)), sy = (int)(30 - sinf(constrain(p, 0.0f, 1.0f) * 3.1416f) * 24);
      bool low = sy > 24;  // near the horizon: bigger and redder
      disc(sx, sy, low ? 7 : 6, F4);
      disc(sx, sy, low ? 5 : 4, low ? M1 : F5);
      disc(sx, sy, 2, low ? F4 : Y1);
    }
  }
}

// The frigate itself: a long capsule with a fin, lit portholes and a drive at the stern. The hull follows the hour
// — dark against the pale day sky, moonlit at night — while the portholes stay lit whatever the light does.
static const char *const FRIGATE[] = {
  "........f......",
  ".....hhhhhh....",
  "...hhhhhhhhhh..",
  "eehhphhphhhhhh.",
  "...hhhhhhhhhh..",
  ".....hhhhhh....",
};
static const char FRIGATE_KEY[] = "fhpe";
static const uint8_t SHIP_VALS[3][4] = {
  { N2, N3, C3, N1 },  // day
  { N2, N4, C3, N1 },  // dusk
  { N2, N4, C3, N1 },  // night
};

static void shipDraw(Light l)
{
  if (ship == ShipPhase::Idle) return;
  int cx = (int)ship_x;
  int cy = (int)(ship_y + (ship == ShipPhase::Hover ? sinf(frame_no * 0.09f) * 1.2f : 0));  // it hangs with a small sway
  bool flip = ship_dir < 0;
  if (ship == ShipPhase::Fade) {  // the streak it leaves: bright, then thinning to specks, then nothing
    int t = ship_t, len = 6 + t * 4;
    for (int i = 0; i <= len; i++) {
      if (t > 5 && (i & 1)) continue;
      uint8_t c = i < 2 ? F5 : i < 7 ? F4 : C2;
      set(cx - i, cy, c), set(cx + i, cy, c);
    }
    if (t < 3) disc(cx, cy, 2 - t, F5);  // the last of the flash collapsing
    return;
  }
  if (ship == ShipPhase::Warp) {  // the hull smears, the flash builds over it and takes it
    int t = ship_t, sm = 1 + t * 2;
    const uint8_t *vals = SHIP_VALS[(int)l];
    sprite(FRIGATE, 6, cx - 7 - sm, cy - 3, FRIGATE_KEY, vals, flip);
    sprite(FRIGATE, 6, cx - 7 + sm, cy - 3, FRIGATE_KEY, vals, flip);
    if (t >= 2) disc(cx, cy, 3 + t, M1);
    if (t >= 1) disc(cx, cy, 2 + t, C2);
    disc(cx, cy, 1 + t, F5);
    return;
  }
  sprite(FRIGATE, 6, cx - 7, cy - 3, FRIGATE_KEY, SHIP_VALS[(int)l], flip);
  uint8_t glow = ship == ShipPhase::Hover ? ((frame_no & 7) ? C1 : C2) : ((frame_no & 3) ? C2 : C3);
  set(cx - ship_dir * 8, cy, glow);  // the drive, just off the nozzle
  if (frame_no & 1) set(cx - ship_dir * 9, cy, C1);
  if ((frame_no / 12) % 4 == 0) set(cx + (flip ? -1 : 1), cy - 3, R3);  // a running light on the fin tip
}

// Sand colors by the hour of day: [day, dusk, night][ridge] = fill, crest, seam, speck.
static const uint8_t RIDGE[3][3][4] = {
  { { F3, F5, F4, F4 }, { S3, N6, S2, S2 }, { S2, S3, S1, D2 } },                  // day: lit sand, pale haze
  { { F2, F4, F3, F3 }, { S2, S3, S1, S1 }, { S1, S2, D1, D2 } },                  // dusk: the far one melts into the sky's glow
  { { N2, N3, N1, N1 }, { N2, N3, NIGHT, NIGHT }, { N1, N2, NIGHT, NIGHT } },      // night: moonlit neutrals
};

// One ridge: fill below its crest, a lit edge on top, a darker seam under it, sparse darker grains in the body.
static void ridge(int layer, int tremble, Light l)
{
  const uint8_t *c = RIDGE[(int)l][layer];
  uint8_t fill = c[0], crest = c[1], seam = c[2], speck = c[3];
  for (int x = 0; x < W; x++) {
    int y0 = surfaceY(layer, x) + tremble;
    for (int y = y0; y < H; y++) {
      uint8_t k;
      if (y == y0) k = crest;
      else if (y <= y0 + 2) k = seam;
      else if ((x * 7 + y * 13) % 31 == 0) k = speck;
      else k = fill;
      set(x, y, k);
    }
    if ((x * 13 + layer * 5) % 23 == 0) set(x, y0, l == Light::Night ? N3 : F5);  // a lit grain on the crest
  }
}

// Wind: thin dust running along above the crests.
static void wind(Light l)
{
  for (int s = 0; s < 5; s++) {
    uint32_t h = hash32(s * 71 + 3);
    int layer = s % LAYERS;
    int x = (int)(frame_no * (0.5f + (h % 5) * 0.14f)) % (W + 40) - 40 + (h >> 4) % 30;
    if (x < 0 || x >= W - 5) continue;
    int y = REST[layer] - 4 - (h >> 8) % 4;
    if (y <= surfaceY(layer, x) + 1) continue;
    uint8_t c = l == Light::Day ? N6 : l == Light::Night ? (layer == 0 ? N3 : N2) : (layer == 0 ? F4 : S3);
    for (int k = 0; k < 5; k++)
      if (((x + k + (frame_no >> 1)) & 3) != 0) set(x + k, y, c);
  }
}

// The flecks: mostly a dark speck, now and then lit; a stir lights every one of them for a moment. They shine
// hardest at night and keep a low glow by day.
static void spice(Light l)
{
  stir_flash *= 0.93f;
  float boost = l == Light::Day ? -0.4f : l == Light::Night ? 0.15f : 0.0f;
  for (int i = 0; i < FLECKS_N; i++) {
    const Fleck &f = flecks[i];
    float b = sinf(frame_no * (0.02f + f.spd * 0.0006f) + f.ph) + boost + stir_flash * 1.6f;
    int x = f.x, y = surfaceY(f.layer, x) + 1 + (f.ph & 1);
    uint8_t c = b > 1.15f ? F5 : b > 0.75f ? O1 : b > 0.3f ? F3 : b > -0.25f ? F2 : D2;
    set(x, y, c);
    if (b > 1.15f) {  // the brightest flash one pixel of glow
      set(x - 1, y, F4);
      set(x + 1, y, F4);
    }
  }
}

static void grainsDraw()
{
  for (int i = 0; i < GRAINS_N; i++) {
    const Grain &g = grains[i];
    if (!g.life) continue;
    set((int)g.x, (int)g.y, g.vy < 0 ? S3 : S2);  // rising grains catch the light, falling ones are in shadow
  }
}

// The harvester itself: a slab of a machine on treads, the cab at the front and the stack at the back. Rusty iron
// on the bright day sand, a moonlit block at night; the cab window stays lit whatever the light does.
static const char *const HARV[] = {
  ".s..............",
  ".s..............",
  ".s...........hh.",
  "hhhhhhhhhhhhhwh.",
  "hhhhhhhhhhhhhwhh",
  "hhhhhhhhhhhhhhhh",
  ".hhhhhhhhhhhhh..",
  ".dgdgdgdgdgdgd..",
};
static const char HARV_KEY[] = "shwdg";
static const uint8_t HARV_VALS[3][5] = {
  { D2, D3, C3, N1, D2 },  // day
  { N1, D2, C3, N1, N3 },  // dusk
  { N1, N4, C3, N1, N2 },  // night
};

static void harvDraw(Light l, int tremble)
{
  if (!harv_on) return;
  int x = (int)harv_x;
  int a = surfaceY(LAYERS - 1, constrain(x - 6, 0, W - 1)), b = surfaceY(LAYERS - 1, constrain(x + 6, 0, W - 1));
  int top = (a + b) / 2 - 7 + tremble;  // read both ends of the tread so it pitches with the slope of the crest
  sprite(HARV, 8, x - 8, top, HARV_KEY, HARV_VALS[(int)l], harv_dir < 0);
}

// The plume: young puffs bright spice, old ones dark and thin. Drawn after the machine, so the smoke drifts over it.
static void puffsDraw()
{
  for (int i = 0; i < PUFFS_N; i++) {
    const Puff &p = puffs[i];
    if (!p.life) continue;
    float a = (float)p.life / p.tot;
    uint8_t c = a > 0.6f ? O1 : a > 0.35f ? F2 : a > 0.15f ? D2 : D1;
    set((int)p.x, (int)p.y, c);
    if (a > 0.75f) set((int)p.x + 1, (int)p.y, c);  // the fresh ones are fat
  }
}

// Rings, then the head with its maw: a dark opening, a lit throat, a ring of teeth.
static void wormDraw()
{
  if (worm == WormPhase::Idle || worm_h < 4) return;  // still under, or just under again
  float sway = sinf(worm_t * 0.5f + frame_no * 0.05f) * 1.5f;
  int x = (int)(worm_x + sway), base = surfaceY(LAYERS - 1, x);
  int head = base - (int)worm_h;
  for (int k = 0; k < 6; k++) {  // the body runs back down into the sand, pinched at the joints
    int cy = head + 12 + k * 7;
    if (cy > base + 2) break;
    int r = k & 1 ? 5 : 7;
    disc(x, cy, r + 1, D2);
    disc(x, cy, r, k & 1 ? D1 : S2);
  }
  disc(x, head + 8, 10, D2);  // the head
  disc(x, head + 8, 9, S2);
  disc(x, head + 6, 6, D1);   // lips around the maw
  disc(x, head + 5, 5, N1);   // the opening
  disc(x, head + 5, 3, F4);   // the lit throat
  disc(x, head + 5, 1, F5);
  for (int a = 0; a < 12; a++) {  // the teeth, standing in a ring
    float an = a * 0.5236f + 0.26f;
    set(x + (int)(cosf(an) * 5), head + 5 + (int)(sinf(an) * 3.4f), N6);
  }
  for (int j = -9; j <= 9; j++)  // a thrown-up collar of sand where the body breaks the surface
    if (abs(j) > 6) set(x + j, surfaceY(LAYERS - 1, x + j) - 1 - (abs(j) & 1), S3);
}

void Dune_Draw(const char *corner_text)
{
  if (!inited) {
    if (!duneAlloc()) return;  // logged there; draws nothing and this is tried again next frame
    inited = true;
    for (int i = 0; i < FLECKS_N; i++) {
      Fleck &f = flecks[i];
      f.layer = esp_random() % LAYERS;
      f.x = esp_random() % W;
      f.ph = esp_random();
      f.spd = esp_random();
    }
  }
  frame_no++;
  sandTick();
  grainsTick();
  puffsTick();
  wormTick();
  travelTick();
  shipTick();
  harvTick();
  if (Motion_Shake() > 0.55f) {  // a shake rustles the whole desert
    stir_flash = 1;
    for (int layer = 0; layer < LAYERS; layer++)
      for (int k = 0; k < 3; k++) {
        int x = esp_random() % W;
        for (int j = -10; j <= 10; j++) vel[layer][constrain(x + j, 0, W - 1)] += 0.8f * expf(-j * j / 50.0f);
      }
  }

  Light l = lightNow();
  int tremble = worm != WormPhase::Idle ? (int)(sinf(frame_no * 0.8f) * 1.5f) : 0;  // the ground shakes while it moves
  sky(l);
  shipDraw(l);
  ridge(0, tremble / 2, l);
  ridge(1, tremble, l);
  ridge(2, tremble, l);
  wind(l);
  spice(l);
  grainsDraw();
  harvDraw(l, tremble);
  puffsDraw();
  wormDraw();
  present();
  if (corner_text && *corner_text) {
    int w = vfd::textWidth(corner_text, 2);
    vfd::text(corner_text, vfd::W - 12 - w, 154, 2, vfd::Ink{ px::ink(S3) });
  }
}

#endif
