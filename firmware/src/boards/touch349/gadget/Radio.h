#pragma once

// Internet radio and beeps on the 3.49 bar: ES8311 codec + amplifier, ESP32-audioI2S for the streams (MP3/AAC),
// a small spectrum analyzer on the decoded samples, and beeps mixed into whatever plays (or played alone).
// All calls are safe from the UI loop; the stream work happens in the radio task on core 0.

#include <Arduino.h>
#include "../../../hw/i2c_bsp.h"
#include "Settings.h"

enum class RadioState { Off, Connecting, Playing, Failed };

// amp(true/false) switches the speaker amplifier (TCA9554 EXIO7 on this board).
void Radio_Begin(I2cMasterBus *bus, void (*amp)(bool on));
bool Radio_Ready();

void Radio_Play(int station);  // index into settings::station()
void Radio_PlayUrl(const char *url);  // try a stream URL (settings page "test"), the station index stays
void Radio_Stop();
void Radio_Toggle();
RadioState Radio_State();
bool Radio_On();               // playing or trying to
bool Radio_AudioOn();          // the radio stream or the SD player holds the speaker (blocks standby and deep sleep)
int Radio_Load();              // decode load over ~2 s, 0-100 % of a core, -1 when not streaming
int Radio_Buf();               // stream input buffer fill, 0-100 (-1 when not streaming): draining = the network
uint32_t Radio_Retries();      // stall reconnects since boot
void Radio_LastMsg(char *out, size_t len);  // last message from the audio lib (bitrate found, log, errors)
int Radio_Station();           // the station playing or last played
String Radio_Title();          // "ARTIST - SONG" from the stream, empty if none yet

int Radio_Volume();            // 0..100
void Radio_SetVolume(int pct);
// Volume ramps from low to the set level over ms (alarm); 0 cancels a ramp.
void Radio_RampVolume(uint32_t ms);

// Spectrum, 14 bands, each 0..10 (log scale, auto gain).
static constexpr int RADIO_BANDS = 14;
void Radio_Levels(uint8_t out[RADIO_BANDS]);

// Beat of what plays, from the bass onsets: on = a steady beat is heard, bpm = its tempo, phase 0..1 within the
// current beat (0 = on the beat), count = beats so far, strength 0..1 = how sure the tracker is.
struct RadioBeat {
  bool on;
  float bpm;
  float phase;
  uint32_t count;
  float strength;
};
RadioBeat Radio_Beat();

// Loudness per channel 0..1 (VU needles) and ~10 ms of the wave, -100..100 (oscilloscope).
static constexpr int RADIO_TRACE = 128;
void Radio_Vu(float &left, float &right);
void Radio_Trace(int8_t out[RADIO_TRACE]);

// count beeps of hz for ms each, gap_ms apart; mixed into the radio, or played alone. tag = who asked,
// for the sound log (/status last_sound).
void Radio_Beep(int hz, int ms, int count = 1, int gap_ms = 120, const char *tag = nullptr);

// ---------- microSD player ----------
// The card (FAT32, 1-bit SDMMC) holds playlists as folders of MP3/M4A/AAC/WAV files. The player page scans the card's
// root, picks a folder, and plays through it in file-name order, wrapping at the end. The player and the radio share
// the one audio task and the speaker: starting either stops the other.
enum class PlayerState { Off, Loading, Playing, Paused, Failed };

void Player_Scan();            // re-read the playlist folders (async: the radio task does it)
bool Player_ScanDone();        // the first scan happened (until then the list is not an answer)
bool Player_Card();            // a card is mounted
int Player_PlaylistCount();    // folders with playable files, 0 while scanning or without a card
String Player_PlaylistName(int i);
void Player_Select(int i);     // start this playlist: from its first file, in file-name order
void Player_Next();
void Player_Prev();            // restarts the track a few seconds in, else the one before it
void Player_Toggle();          // play / pause
void Player_Stop();
PlayerState Player_State();
int Player_Playlist();         // the folder playing or paused, -1 = none
int Player_Track();            // 1-based position in the shuffled list, 0 = nothing loaded
int Player_TrackCount();
String Player_TrackName();     // the file's name cleaned up (what the title shows)
uint32_t Player_PosSec();
uint32_t Player_LenSec();
bool Player_Shuffle();             // false = play in file-name order, true = shuffled
void Player_SetShuffle(bool on);   // re-orders the loaded playlist live, keeping the track that plays
