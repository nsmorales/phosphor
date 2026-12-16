#pragma once

#include <Arduino.h>

// build.sh passes the release tag (or git describe) as -DFW_VERSION; "dev" is what a build outside it reports.
#ifndef FW_VERSION
#define FW_VERSION "dev"
#endif

enum class Mode { Clock, Info, Message, Image, Aquarium, AquariumNight, Radio, Weather, Timer, Snow, Fire, Sea, Study, Wave, Lava, Hourglass, Settings, Tools, Play, App, Dune, Player };

struct DeviceState {
  Mode mode = Mode::Clock;
  Mode home = Mode::Clock;        // where taps on a message or image and timeouts return
  String name;                    // hostname and mDNS name, e.g. phosphor-1a2b
  String message;
  String message_title;
  uint32_t mode_until_ms = 0;     // 0 = message/image stays until KEY
  uint8_t *image = nullptr;       // pushed image, board().frameBytes() in PSRAM
  bool dirty = true;              // full redraw requested
  bool inverted = false;          // light-on-dark theme (KEY double tap), kept in NVS
  float temp_c = NAN;
  float humi = NAN;
  float batt_v = 0;
  int batt_pct = -1;
  bool charging = false;          // on the charger (inferred from the battery voltage)
  bool sd_card = false;           // microSD card mounted (the gadget's player sets it); shown in /status
  int boot_mhz = 0;               // CPU clock the firmware booted at, before anything changes it; for /status
  int radio_cpu = -1;             // radio decode load, % of a core over ~2 s (-1 when not streaming); shown in /status
  int radio_buf = -1;             // stream input buffer fill, 0-100 (-1 when not streaming): draining = the network
  uint32_t radio_retry = 0;       // stall reconnects since boot
  String radio_msg;               // last message from the audio lib (bitrate found, log, errors)
};

extern DeviceState state;
