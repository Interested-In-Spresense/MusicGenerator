/*
 *  GeneratorCore.ino - Spresense MIDI generator SubCore implementation.
 *
 *  Copyright (c) 2026 Interested-In-Spresense
 *
 *  Permission is hereby granted, free of charge, to any person obtaining a copy
 *  of this software and associated documentation files (the "Software"), to deal
 *  in the Software without restriction, including without limitation the rights
 *  to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 *  copies of the Software, and to permit persons to whom the Software is
 *  furnished to do so, subject to the following conditions:
 *
 *  The above copyright notice and this permission notice shall be included in
 *  all copies or substantial portions of the Software.
 *
 *  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 *  IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 *  FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 *  AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 *  LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 *  OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 *  THE SOFTWARE.
 */

#include <MP.h>

#if (SUBCORE != 1)
#error "Core selection is wrong!!"
#endif

#include <vector>
#include <algorithm>
#include "SharedData.h"

#define GENERATOR_VERSION "MULTITRACK_AABC_V2_METER_BPM"
static const int MAIN_CORE_ID = 0;
static SharedMidiBank* sharedBank = nullptr;

struct SongRequest {
  String requestId;
  String mood;
  String meter;
  int bpm;
  String profile;
  float velocityScale;
  float gateScale;
  int swingTicks;
  float dropoutRate;
};

struct MidiOutEvent {
  uint32_t tick;
  uint8_t status;
  uint8_t data1;
  uint8_t data2;
  bool hasData2;
};

struct MidiWriter {
  uint8_t* data;
  size_t capacity;
  size_t size;
  bool valid;

  void push_back(uint8_t value) {
    if (size >= capacity) { valid = false; return; }
    data[size++] = value;
  }
};

String lastError = "";
String lastMood = "balanced";
int lastMeterIndex = 2;
int lastBpmIndex = 8;

const char* moodOptions[] = {"balanced", "sad", "powerful", "bitter", "okinawa", "open", "city", "mystic", "gentle"};
const char* meterOptions[] = {"2/4", "3/4", "4/4", "6/8", "12/8", "5/4", "7/8", "9/8"};
const int bpmOptions[] = {80, 84, 88, 92, 96, 100, 104, 108, 110, 112, 116, 120, 124, 128, 132, 136, 140, 145};

// MainCore-only setup, SD scan, and USB framing were removed after copying the
// working generator. SubCore receives a GenerateRequest through MP below.

bool appendSourceMelody(const uint8_t* data, size_t dataLen, uint32_t offset, const SongRequest& req, int section, std::vector<MidiOutEvent>& out);
void addArrangementEvents(const SongRequest& req, std::vector<MidiOutEvent>& chords, std::vector<MidiOutEvent>& drums, uint32_t totalTicks);
bool serializeGeneratedMidi(const SongRequest& req, std::vector<MidiOutEvent>& melody, std::vector<MidiOutEvent>& chords, std::vector<MidiOutEvent>& drums, uint8_t* output, size_t capacity, int& outLen);
int meterSlots(const String& meter);
int moodTranspose(const String& mood);
int melodyHarmonyPitch(int pitch, const SongRequest& req, int section, uint32_t slot);
int nextOneStepIndex(int current, int length);

bool buildGeneratedMidi(const SongRequest& req, SharedMidiBank* bank, uint8_t* output, size_t capacity, int& outLen) {
  if (!bank) return false;
  SongRequest song = req;
  song.mood = moodOptions[random(sizeof(moodOptions) / sizeof(moodOptions[0]))];
  lastMood = song.mood;
  const int meterCount = sizeof(meterOptions) / sizeof(meterOptions[0]);
  const int bpmCount = sizeof(bpmOptions) / sizeof(bpmOptions[0]);
  if (randomFloat(0.0f, 1.0f) >= 0.50f) lastMeterIndex = nextOneStepIndex(lastMeterIndex, meterCount);
  if (randomFloat(0.0f, 1.0f) >= 0.50f) lastBpmIndex = nextOneStepIndex(lastBpmIndex, bpmCount);
  song.meter = meterOptions[lastMeterIndex];
  song.bpm = bpmOptions[lastBpmIndex];
  song.profile = "A" + String(random(3)) + "/B" + String(random(5)) + "/C" + String(random(3));
  chooseMelodyTransform(song);

  uint32_t phraseTicks = meterSlots(song.meter) * 2UL * 240UL;
  const MidiBankEntry* a = &bank->aFiles[random(MIDI_SECTION_FILES)];
  const MidiBankEntry* b = &bank->bFiles[random(MIDI_SECTION_FILES)];
  const MidiBankEntry* c = &bank->cFiles[random(MIDI_SECTION_FILES)];
  if (!a->dataPhys || !b->dataPhys || !c->dataPhys || !a->size || !b->size || !c->size) return false;
  const MidiBankEntry* entries[5] = {a, a, b, c, b};
  std::vector<MidiOutEvent> melody;
  std::vector<MidiOutEvent> chords;
  std::vector<MidiOutEvent> drums;
  for (int section = 0; section < 5; section++) {
    int sourceSection = section < 2 ? 0 : ((section == 2 || section == 4) ? 1 : 2);
    if (!appendSourceMelody((const uint8_t*)entries[section]->dataPhys, entries[section]->size, section * phraseTicks, song, sourceSection, melody)) return false;
  }
  addArrangementEvents(song, chords, drums, phraseTicks * 5);
  return serializeGeneratedMidi(song, melody, chords, drums, output, capacity, outLen);
}

int nextOneStepIndex(int current, int length) {
  if (length <= 1) return 0;
  current = constrain(current, 0, length - 1);
  if (current <= 0) return 1;
  if (current >= length - 1) return length - 2;
  return randomFloat(0.0f, 1.0f) < 0.5f ? current - 1 : current + 1;
}

float randomFloat(float low, float high) {
  return low + (high - low) * (random(10000) / 10000.0f);
}

void chooseMelodyTransform(SongRequest& song) {
  const int swingOptions[] = {0, 0, 6, 12, 18, 24, -12};
  song.velocityScale = randomFloat(1.08f, 1.28f);
  song.gateScale = randomFloat(0.95f, 1.10f);
  song.swingTicks = swingOptions[random(sizeof(swingOptions) / sizeof(swingOptions[0]))];
  song.dropoutRate = randomFloat(0.00f, 0.05f);

  if (song.mood == "powerful") {
    song.velocityScale = randomFloat(1.18f, 1.40f);
    song.gateScale = randomFloat(0.98f, 1.18f);
    song.swingTicks = 12;
    song.dropoutRate = randomFloat(0.00f, 0.03f);
  } else if (song.mood == "gentle") {
    song.velocityScale = randomFloat(0.96f, 1.18f);
    song.gateScale = randomFloat(0.90f, 1.02f);
    song.swingTicks = 0;
    song.dropoutRate = randomFloat(0.02f, 0.08f);
  } else if (song.mood == "sad") {
    song.velocityScale = randomFloat(1.00f, 1.24f);
    song.gateScale = randomFloat(0.88f, 1.04f);
    song.swingTicks = 6;
    song.dropoutRate = randomFloat(0.04f, 0.10f);
  } else if (song.mood == "mystic" || song.mood == "city") {
    song.velocityScale = randomFloat(1.06f, 1.30f);
    song.gateScale = randomFloat(0.94f, 1.08f);
    song.swingTicks = 12;
    song.dropoutRate = randomFloat(0.02f, 0.06f);
  }
}

uint16_t midiRead16(const uint8_t* p) {
  return ((uint16_t)p[0] << 8) | p[1];
}

uint32_t midiRead32(const uint8_t* p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
         ((uint32_t)p[2] << 8) | p[3];
}

bool midiReadVlq(const uint8_t* data, size_t end, size_t& pos, uint32_t& value) {
  value = 0;
  for (int i = 0; i < 4; i++) {
    if (pos >= end) return false;
    uint8_t b = data[pos++];
    value = (value << 7) | (b & 0x7F);
    if ((b & 0x80) == 0) return true;
  }
  return false;
}

void pushMelodyEvent(std::vector<MidiOutEvent>& out, uint32_t tick, uint8_t status, uint8_t note, uint8_t velocity) {
  MidiOutEvent ev;
  ev.tick = tick;
  ev.status = status;
  ev.data1 = note;
  ev.data2 = velocity;
  ev.hasData2 = true;
  out.push_back(ev);
}

bool appendSourceMelody(const uint8_t* data, size_t dataLen, uint32_t offset, const SongRequest& req, int section, std::vector<MidiOutEvent>& out) {
  if (data == NULL || dataLen < 14 || memcmp(data, "MThd", 4) != 0) return false;
  uint32_t headerLen = midiRead32(data + 4);
  if (headerLen < 6 || 8 + headerLen > dataLen) return false;
  uint16_t trackCount = midiRead16(data + 10);
  size_t pos = 8 + headerLen;
  int found = 0;

  for (uint16_t track = 0; track < trackCount; track++) {
    if (pos + 8 > dataLen || memcmp(data + pos, "MTrk", 4) != 0) return false;
    uint32_t trackLen = midiRead32(data + pos + 4);
    size_t trackStart = pos + 8;
    size_t trackEnd = trackStart + trackLen;
    if (trackEnd > dataLen) return false;
    pos = trackStart;
    uint32_t tick = 0;
    uint8_t running = 0;
    uint32_t activeTick[128] = {0};
    uint8_t activePitch[128] = {0};
    bool dropped[128] = {false};

    while (pos < trackEnd) {
      uint32_t delta = 0;
      if (!midiReadVlq(data, trackEnd, pos, delta)) return false;
      tick += delta;
      if (pos >= trackEnd) break;
      uint8_t status = data[pos];
      if (status < 0x80) {
        if (running == 0) return false;
        status = running;
      } else {
        pos++;
        if (status < 0xF0) running = status;
      }

      if (status == 0xFF) {
        if (pos >= trackEnd) return false;
        pos++;
        uint32_t metaLen = 0;
        if (!midiReadVlq(data, trackEnd, pos, metaLen) || pos + metaLen > trackEnd) return false;
        pos += metaLen;
        continue;
      }
      if (status == 0xF0 || status == 0xF7) {
        uint32_t sysexLen = 0;
        if (!midiReadVlq(data, trackEnd, pos, sysexLen) || pos + sysexLen > trackEnd) return false;
        pos += sysexLen;
        continue;
      }

      uint8_t command = status & 0xF0;
      uint8_t channel = status & 0x0F;
      int needed = (command == 0xC0 || command == 0xD0) ? 1 : 2;
      if (pos + needed > trackEnd) return false;
      uint8_t note = data[pos++];
      uint8_t velocity = needed == 2 ? data[pos++] : 0;
      if (channel == 9 || (command != 0x80 && command != 0x90)) continue;
      int transpose = moodTranspose(req.mood);
      int swing = req.swingTicks;
      float velocityScale = req.velocityScale;
      float dropout = req.dropoutRate;
      uint32_t slotTicks = 240;
      uint32_t slot = tick / slotTicks;
      uint32_t barSlots = meterSlots(req.meter);
      bool strongBeat = isChordBoundarySlot(req.meter, slot % max(1UL, barSlots));
      int pitch = constrain((int)note + transpose, 24, 108);
      pitch = melodyHarmonyPitch(pitch, req, section, slot);
      uint32_t swungTick = tick + (((tick / slotTicks) % 2) ? swing : 0);
      uint32_t outTick = offset + swungTick;
      if (command == 0x90 && velocity > 0) {
        bool drop = !strongBeat && ((random(1000) / 1000.0f) < dropout);
        dropped[note] = drop;
        if (!drop) {
          uint8_t outVelocity = constrain((int)(velocity * velocityScale), 1, 127);
          pushMelodyEvent(out, outTick, 0x90, pitch, outVelocity);
          activeTick[note] = outTick;
          activePitch[note] = pitch;
          found++;
        }
      } else if (command == 0x80 || (command == 0x90 && velocity == 0)) {
        if (!dropped[note] && activeTick[note] > 0) {
          uint32_t duration = outTick > activeTick[note] ? outTick - activeTick[note] : 24;
          uint32_t gated = max(24UL, (uint32_t)(duration * req.gateScale));
          pushMelodyEvent(out, activeTick[note] + gated, 0x80, activePitch[note], 0);
        }
        dropped[note] = false;
        activeTick[note] = 0;
      }
    }
    pos = trackEnd;
  }
  return found > 0;
}

void pushArrangementEvent(std::vector<MidiOutEvent>& out, uint32_t tick, uint8_t status, uint8_t data1, uint8_t data2, bool hasData2) {
  MidiOutEvent ev;
  ev.tick = tick;
  ev.status = status;
  ev.data1 = data1;
  ev.data2 = data2;
  ev.hasData2 = hasData2;
  out.push_back(ev);
}

int meterSlots(const String& meter) {
  if (meter == "2/4") return 4;
  if (meter == "3/4") return 6;
  if (meter == "6/8") return 6;
  if (meter == "12/8") return 12;
  if (meter == "5/4") return 10;
  if (meter == "7/8") return 7;
  if (meter == "9/8") return 9;
  return 8;
}

bool isChordBoundarySlot(const String& meter, int inBarSlot) {
  if (meter == "2/4") return inBarSlot == 0 || inBarSlot == 2;
  if (meter == "3/4") return inBarSlot == 0 || inBarSlot == 2 || inBarSlot == 4;
    if (meter == "4/4") return inBarSlot == 0 || inBarSlot == 4;
  if (meter == "6/8") return inBarSlot == 0 || inBarSlot == 3;
  if (meter == "12/8") return inBarSlot == 0 || inBarSlot == 3 || inBarSlot == 6 || inBarSlot == 9;
  if (meter == "5/4") return inBarSlot == 0 || inBarSlot == 4 || inBarSlot == 8;
  if (meter == "7/8") return inBarSlot == 0 || inBarSlot == 2 || inBarSlot == 4;
  return inBarSlot == 0 || inBarSlot == 3 || inBarSlot == 6;
}

bool isKickSlot(const String& meter, int inBarSlot) {
  if (meter == "2/4") return inBarSlot == 0;
  if (meter == "3/4") return inBarSlot == 0;
  if (meter == "4/4") return inBarSlot == 0 || inBarSlot == 4;
  if (meter == "6/8") return inBarSlot == 0 || inBarSlot == 3;
  if (meter == "12/8") return inBarSlot == 0 || inBarSlot == 6;
  if (meter == "5/4") return inBarSlot == 0 || inBarSlot == 4 || inBarSlot == 8;
  if (meter == "7/8") return inBarSlot == 0 || inBarSlot == 4;
  return inBarSlot == 0 || inBarSlot == 3 || inBarSlot == 6;
}

bool isSnareSlot(const String& meter, int inBarSlot) {
  if (meter == "2/4") return inBarSlot == 2;
  if (meter == "3/4") return inBarSlot == 4;
  if (meter == "4/4") return inBarSlot == 2 || inBarSlot == 6;
  if (meter == "6/8") return inBarSlot == 3;
  if (meter == "12/8") return inBarSlot == 3 || inBarSlot == 9;
  if (meter == "5/4") return inBarSlot == 2 || inBarSlot == 6;
  if (meter == "7/8") return inBarSlot == 2 || inBarSlot == 5;
  return inBarSlot == 3 || inBarSlot == 7;
}

bool isHatSlot(const String& meter, int inBarSlot) {
  if (meter == "4/4" || meter == "2/4" || meter == "3/4" || meter == "5/4") {
    return (inBarSlot % 2) == 0;
  }
  return true;
}

bool isAccentFillSlot(const String& meter, int inBarSlot) {
  return inBarSlot == max(0, meterSlots(meter) - 2);
}

int chordTonePcs(int rootPc, const String& quality, int out[5]) {
  if (quality == "add9") { out[0] = rootPc; out[1] = (rootPc + 2) % 12; out[2] = (rootPc + 4) % 12; out[3] = (rootPc + 7) % 12; return 4; }
  if (quality == "diminished") { out[0] = rootPc; out[1] = (rootPc + 3) % 12; out[2] = (rootPc + 6) % 12; return 3; }
  if (quality == "minor" || quality == "minor6") { out[0] = rootPc; out[1] = (rootPc + 3) % 12; out[2] = (rootPc + 7) % 12; return 3; }
  if (quality == "sus2") { out[0] = rootPc; out[1] = (rootPc + 2) % 12; out[2] = (rootPc + 7) % 12; return 3; }
  if (quality == "sus4") { out[0] = rootPc; out[1] = (rootPc + 5) % 12; out[2] = (rootPc + 7) % 12; return 3; }
  out[0] = rootPc; out[1] = (rootPc + 4) % 12; out[2] = (rootPc + 7) % 12; return 3;
}

int scaleTonePcs(int transposition, int out[7]) {
  const int major[7] = {0, 2, 4, 5, 7, 9, 11};
  for (int i = 0; i < 7; i++) out[i] = ((transposition + major[i]) % 12 + 12) % 12;
  return 7;
}

int nearestPitchForPc(int around, int targetPc) {
  int base = around - (((around % 12) + 12) % 12) + targetPc;
  int best = base;
  int bestDist = abs(base - around);
  int up = base + 12;
  if (abs(up - around) < bestDist) { best = up; bestDist = abs(up - around); }
  int down = base - 12;
  if (abs(down - around) < bestDist) best = down;
  return best;
}

int moodTranspose(const String& mood) {
  if (mood == "sad") return -2;
  if (mood == "powerful") return 2;
  if (mood == "gentle") return 1;
  if (mood == "mystic" || mood == "city") return -1;
  return 0;
}

void baseProgression(const String& mood, int section, int out[4]) {
  const int balanced[3][4] = {{0,4,5,3},{5,3,0,4},{0,4,5,4}};
  const int sad[3][4] = {{5,3,1,4},{5,1,3,4},{5,3,0,1}};
  const int powerful[3][4] = {{0,4,3,4},{0,4,5,4},{0,4,0,5}};
  const int bitter[3][4] = {{0,5,3,4},{5,0,4,3},{3,5,0,4}};
  const int okinawa[3][4] = {{0,3,5,3},{0,5,3,4},{0,3,4,5}};
  const int open[3][4] = {{0,4,5,0},{0,5,4,0},{0,4,0,5}};
  const int city[3][4] = {{0,5,3,4},{3,4,0,5},{0,4,3,5}};
  const int mystic[3][4] = {{0,1,5,3},{1,5,3,4},{0,3,1,5}};
  const int gentle[3][4] = {{0,3,4,5},{0,4,3,5},{0,5,4,3}};
  const int (*table)[4] = balanced;
  if (mood == "sad") table = sad;
  else if (mood == "powerful") table = powerful;
  else if (mood == "bitter") table = bitter;
  else if (mood == "okinawa") table = okinawa;
  else if (mood == "open") table = open;
  else if (mood == "city") table = city;
  else if (mood == "mystic") table = mystic;
  else if (mood == "gentle") table = gentle;
  for (int i = 0; i < 4; i++) out[i] = table[section][i];
}

int progressionVariant(const String& profile, int section) {
  int start = section == 0 ? profile.indexOf("A") : (section == 1 ? profile.indexOf("B") : profile.indexOf("C"));
  if (start >= 0 && start + 1 < profile.length()) return constrain(profile.charAt(start + 1) - '0', 0, section == 1 ? 4 : 2);
  return 0;
}

int progressionIndex(int section, int variant, int index) {
  const int ordersA[3][4] = {{0,1,2,3},{0,2,1,3},{0,1,3,2}};
  const int ordersB[5][4] = {{0,1,2,3},{1,0,2,3},{0,2,3,1},{2,1,0,3},{0,3,1,2}};
  const int ordersC[3][4] = {{0,1,2,3},{0,1,3,2},{0,2,1,3}};
  if (section == 0) return ordersA[variant % 3][index % 4];
  if (section == 1) return ordersB[variant % 5][index % 4];
  return ordersC[variant % 3][index % 4];
}

String chordQuality(const String& mood, int degree, int inBar) {
  // A/B/C source sections are not the live "chorus" section used by the
  // original playback path, so its add9/sus4 chorus override does not apply.
  if (mood == "sad" && degree == 4) return "minor";
  if (mood == "bitter") {
    if (degree == 0 || degree == 4) return "major6";
    if (degree == 3 || degree == 5) return "minor6";
  }
  if (mood == "okinawa") return (degree == 0 || degree == 5 || degree == 3) ? "sus2" : "sus4";
  if (mood == "open") return (degree == 0 || degree == 4) ? "major6" : "sus4";
  if (mood == "city") return (degree == 0 || degree == 3 || degree == 4) ? "add9" : "minor6";
  if (mood == "mystic") return (degree == 0 || degree == 1 || degree == 3) ? "sus4" : "sus2";
  if (mood == "gentle") return (degree == 0 || degree == 4) ? "major6" : "minor6";
  if (degree == 1 || degree == 2 || degree == 5) return "minor";
  if (degree == 6) return "diminished";
  return "major";
}

int chordVelocity(const String& mood, int index) {
  if (mood == "powerful") return max(36, 64 - index * 4);
  if (mood == "sad" || mood == "mystic") return max(28, 50 - index * 4);
  if (mood == "gentle") return max(30, 52 - index * 4);
  return max(32, 58 - index * 4);
}

int buildChordVoicing(int root, const String& mood, const String& quality, int slotSeed, int out[5]) {
  int third = 4;
  int fifth = 7;
  int second = 2;
  int fourth = 5;
  int sixth = 9;
  int ninth = 14;

  if (quality == "minor") {
    third = 3;
  } else if (quality == "diminished") {
    third = 3;
    fifth = 6;
  } else if (quality == "sus2") {
    third = 2;
  } else if (quality == "sus4") {
    third = 5;
  } else if (quality == "minor6") {
    third = 3;
  }

  int count = 4;
  if (mood == "okinawa") {
    if (quality == "sus4") {
      out[0] = root - 12; out[1] = root; out[2] = root + fifth; out[3] = root + 12 + fourth;
    } else {
      out[0] = root - 12; out[1] = root; out[2] = root + fifth; out[3] = root + 12 + second;
    }
  } else if (mood == "powerful") {
    out[0] = root - 12; out[1] = root; out[2] = root + fifth; out[3] = root + third; out[4] = root + 12;
    count = 5;
  } else if (quality == "sus2") {
    out[0] = root; out[1] = root + second; out[2] = root + fifth; out[3] = root + 12;
  } else if (quality == "sus4") {
    out[0] = root; out[1] = root + fourth; out[2] = root + fifth; out[3] = root + 12;
  } else if (quality == "major6" || quality == "minor6" || quality == "add6") {
    out[0] = root; out[1] = root + fifth; out[2] = root + third; out[3] = root + sixth; out[4] = root + 12;
    count = 5;
  } else if (quality == "add9") {
    out[0] = root; out[1] = root + fifth; out[2] = root + third; out[3] = root + ninth; out[4] = root + 12;
    count = 5;
  } else {
    out[0] = root; out[1] = root + fifth; out[2] = root + third; out[3] = root + 12;
  }

  int variant = (slotSeed + 1) % 4;
  if (variant == 1) {
    int index = min(2, count - 1);
    out[index] = min(96, out[index] + 12);
  } else if (variant == 2) {
    int index = min(1, count - 1);
    out[index] = max(36, out[index] - 12);
  } else if (variant == 3) {
    int index = count - 1;
    out[index] = min(96, out[index] + 12);
  }

  for (int i = 0; i < count - 1; i++) {
    for (int j = i + 1; j < count; j++) {
      if (out[j] < out[i]) {
        int temp = out[i]; out[i] = out[j]; out[j] = temp;
      }
    }
  }
  return count;
}

int melodyHarmonyPitch(int pitch, const SongRequest& req, int section, uint32_t slot) {
  int base[4];
  baseProgression(req.mood, constrain(section, 0, 2), base);
  int variant = progressionVariant(req.profile, constrain(section, 0, 2));
  int harmonicIndex = (slot / max(1, meterSlots(req.meter) / 2)) % 4;
  int degree = base[progressionIndex(constrain(section, 0, 2), variant, harmonicIndex)];
  int transposition = moodTranspose(req.mood);
  int rootPc = (degree == 0 ? 0 : degree == 1 ? 2 : degree == 2 ? 4 : degree == 3 ? 5 : degree == 4 ? 7 : degree == 5 ? 9 : 11);
  rootPc = (rootPc + transposition + 12) % 12;
  String quality = chordQuality(req.mood, degree, slot % max(1, meterSlots(req.meter)));
  int chordPcs[5];
  int chordCount = chordTonePcs(rootPc, quality, chordPcs);
  int scalePcs[7];
  int scaleCount = scaleTonePcs(transposition, scalePcs);
  bool strongBeat = isChordBoundarySlot(req.meter, slot % max(1, (uint32_t)meterSlots(req.meter)));
  const int* targetPcs = strongBeat ? chordPcs : scalePcs;
  int targetCount = strongBeat ? chordCount : scaleCount;
  int best = constrain(nearestPitchForPc(pitch, targetPcs[0]), 36, 96);
  int bestDistance = abs(best - pitch);
  for (int i = 1; i < targetCount; i++) {
    int candidate = constrain(nearestPitchForPc(pitch, targetPcs[i]), 36, 96);
    int distance = abs(candidate - pitch);
    if (distance < bestDistance) {
      best = candidate;
      bestDistance = distance;
    }
  }
  return best;
}

void addArrangementEvents(const SongRequest& req, std::vector<MidiOutEvent>& chords, std::vector<MidiOutEvent>& drums, uint32_t totalTicks) {
  const uint32_t slotTicks = 240;
  const int slotsPerBar = meterSlots(req.meter);
  const int slots = totalTicks / slotTicks;
  const int scale[7] = {0,2,4,5,7,9,11};
  int sectionProgression[3][4];
  for (int section = 0; section < 3; section++) baseProgression(req.mood, section, sectionProgression[section]);
  int variantA = progressionVariant(req.profile, 0);
  int variantB = progressionVariant(req.profile, 1);
  int variantC = progressionVariant(req.profile, 2);

  pushArrangementEvent(chords, 0, 0xC1, 24, 0, false);
  for (int slot = 0; slot < slots; slot++) {
    uint32_t tick = (uint32_t)slot * slotTicks;
    int section = min(2, slot / max(1, slots / 4));
    int variant = section == 0 ? variantA : (section == 1 ? variantB : variantC);
    int harmonic = min(3, (slot % max(1, slotsPerBar * 2)) / max(1, slotsPerBar / 2));
    int degree = sectionProgression[section][progressionIndex(section, variant, harmonic)];
    int root = 48 + scale[degree % 7] + moodTranspose(req.mood);
    String quality = chordQuality(req.mood, degree, slot % slotsPerBar);
    int notes[5] = {0, 0, 0, 0, 0};
    int count = buildChordVoicing(root, req.mood, quality, slot, notes);
    if (slot % max(1, slotsPerBar / 2) == 0) {
      for (int i = 0; i < count; i++) {
        int note = constrain(notes[i], 24, 96);
        pushArrangementEvent(chords, tick, 0x91, note, chordVelocity(req.mood, i), true);
        pushArrangementEvent(chords, tick + slotTicks * max(1, slotsPerBar / 2) - 8, 0x81, note, 0, true);
      }
    }
    int inBar = slot % slotsPerBar;
    bool kick = isKickSlot(req.meter, inBar);
    bool snare = isSnareSlot(req.meter, inBar);
    bool hat = isHatSlot(req.meter, inBar);
    if (kick) { pushArrangementEvent(drums, tick, 0x99, 36, 96, true); pushArrangementEvent(drums, tick + 60, 0x89, 36, 0, true); }
    if (snare) { pushArrangementEvent(drums, tick, 0x99, 38, 90, true); pushArrangementEvent(drums, tick + 60, 0x89, 38, 0, true); }
    int hatVelocity = section == 1 ? 74 : 66;
    if (hat) { pushArrangementEvent(drums, tick, 0x99, 42, hatVelocity, true); pushArrangementEvent(drums, tick + 50, 0x89, 42, 0, true); }
    // The original arrangement adds note 46 only for the live chorus section;
    // A/B/C source generation has no chorus span, so no accent is emitted here.
  }
}

void appendMidiVlq(MidiWriter& out, uint32_t value) {
  uint8_t buf[5];
  int n = 0;
  buf[n++] = value & 0x7F;
  while ((value >>= 7) > 0) buf[n++] = (value & 0x7F) | 0x80;
  while (n > 0) out.push_back(buf[--n]);
}

void appendBE16(MidiWriter& out, uint16_t value) {
  out.push_back((value >> 8) & 0xFF); out.push_back(value & 0xFF);
}

void appendBE32(MidiWriter& out, uint32_t value) {
  out.push_back((value >> 24) & 0xFF); out.push_back((value >> 16) & 0xFF);
  out.push_back((value >> 8) & 0xFF); out.push_back(value & 0xFF);
}

void appendTrack(MidiWriter& file, std::vector<MidiOutEvent>& events) {
  std::sort(events.begin(), events.end(), [](const MidiOutEvent& a, const MidiOutEvent& b) { return a.tick < b.tick; });
  file.push_back('M'); file.push_back('T'); file.push_back('r'); file.push_back('k');
  size_t lengthOffset = file.size;
  appendBE32(file, 0);
  size_t trackStart = file.size;
  uint32_t previous = 0;
  for (size_t i = 0; i < events.size(); i++) {
    appendMidiVlq(file, events[i].tick - previous);
    file.push_back(events[i].status);
    file.push_back(events[i].data1);
    if (events[i].hasData2) file.push_back(events[i].data2);
    previous = events[i].tick;
  }
  file.push_back(0); file.push_back(0xFF); file.push_back(0x2F); file.push_back(0);
  if (file.valid) {
    uint32_t length = file.size - trackStart;
    file.data[lengthOffset] = length >> 24;
    file.data[lengthOffset + 1] = length >> 16;
    file.data[lengthOffset + 2] = length >> 8;
    file.data[lengthOffset + 3] = length;
  }
}

void appendMetaTrack(MidiWriter& file, const SongRequest& req) {
  int bpm = req.bpm > 0 ? req.bpm : 120;
  uint32_t micros = 60000000UL / bpm;
  int numerator = 4;
  int denominatorPower = 2;
  if (req.meter == "2/4") { numerator = 2; denominatorPower = 2; }
  else if (req.meter == "3/4") { numerator = 3; denominatorPower = 2; }
  else if (req.meter == "6/8") { numerator = 6; denominatorPower = 3; }
  else if (req.meter == "12/8") { numerator = 12; denominatorPower = 3; }
  else if (req.meter == "5/4") { numerator = 5; denominatorPower = 2; }
  else if (req.meter == "7/8") { numerator = 7; denominatorPower = 3; }
  else if (req.meter == "9/8") { numerator = 9; denominatorPower = 3; }
  file.push_back('M'); file.push_back('T'); file.push_back('r'); file.push_back('k');
  appendBE32(file, 19);
  file.push_back(0); file.push_back(0xFF); file.push_back(0x51); file.push_back(3);
  file.push_back((micros >> 16) & 0xFF); file.push_back((micros >> 8) & 0xFF); file.push_back(micros & 0xFF);
  file.push_back(0); file.push_back(0xFF); file.push_back(0x58); file.push_back(4);
  file.push_back(numerator); file.push_back(denominatorPower); file.push_back(24); file.push_back(8);
  file.push_back(0); file.push_back(0xFF); file.push_back(0x2F); file.push_back(0);
}

bool serializeGeneratedMidi(const SongRequest& req, std::vector<MidiOutEvent>& melody, std::vector<MidiOutEvent>& chords, std::vector<MidiOutEvent>& drums, uint8_t* output, size_t capacity, int& outLen) {
  MidiWriter file = {output, capacity, 0, true};
  file.push_back('M'); file.push_back('T'); file.push_back('h'); file.push_back('d');
  appendBE32(file, 6); appendBE16(file, 1); appendBE16(file, 4); appendBE16(file, 480);
  appendMetaTrack(file, req);
  appendTrack(file, melody);
  appendTrack(file, chords);
  appendTrack(file, drums);
  if (!file.valid) {
    lastError = "RESULT_BUFFER_TOO_SMALL";
    return false;
  }
  outLen = file.size;
  return true;
}

uint32_t readU32BE(const uint8_t* p) {
  return ((uint32_t)p[0] << 24) |
         ((uint32_t)p[1] << 16) |
         ((uint32_t)p[2] << 8) |
         (uint32_t)p[3];
}

void writeU32BE(uint8_t* p, uint32_t v) {
  p[0] = (uint8_t)((v >> 24) & 0xFF);
  p[1] = (uint8_t)((v >> 16) & 0xFF);
  p[2] = (uint8_t)((v >> 8) & 0xFF);
  p[3] = (uint8_t)(v & 0xFF);
}

void setup() {
  Serial.begin(115200);
  Serial.println("DEBUG_GENERATOR_SETUP_ENTER");
  MP.begin();
  Serial.println("DEBUG_GENERATOR_MP_BEGIN");
  randomSeed(analogRead(A0));
  Serial.print("GENERATOR_CORE_BUILD="); Serial.println(__DATE__);
  Serial.print("GENERATOR_CORE_TIME="); Serial.println(__TIME__);
  Serial.println("GENERATOR_CORE_READY");
  MP.Send(MSG_SUBCORE_READY, 1, MAIN_CORE_ID);
}

bool receiveBank() {
  int8_t msgid = 0;
  uint32_t phys = 0;
  if (MP.Recv(&msgid, &phys, MAIN_CORE_ID) < 0 || msgid != MSG_BANK_READY) return false;
  sharedBank = reinterpret_cast<SharedMidiBank*>(phys);
  Serial.println("GENERATOR_CORE_BANK_RECEIVED");
  if (sharedBank) MP.Send(MSG_BANK_ACK, 1, MAIN_CORE_ID);
  return sharedBank != nullptr;
}

void loop() {
  if (!sharedBank) {
    receiveBank();
    return;
  }
  int8_t msgid = 0;
  uint32_t phys = 0;
  if (MP.Recv(&msgid, &phys, MAIN_CORE_ID) < 0 || msgid != MSG_GENERATE_REQUEST) return;

  GenerateRequest* request = reinterpret_cast<GenerateRequest*>(phys);
  if (!request) return;
  SharedBlob* resultBlob = reinterpret_cast<SharedBlob*>(request->resultBlobPhys);
  if (!resultBlob || resultBlob->chunkCount != 1 || !resultBlob->chunks[0]) {
    Serial.println("GENERATOR_CORE_RESULT_BUFFER_INVALID");
    MP.Send(MSG_GENERATE_FAILED, uint32_t(0), MAIN_CORE_ID);
    return;
  }
  int generatedLen = 0;
  SongRequest requestInfo;
  requestInfo.requestId = String(request->requestId);
  if (!buildGeneratedMidi(requestInfo, sharedBank, reinterpret_cast<uint8_t*>(resultBlob->chunks[0]), resultBlob->chunkSize, generatedLen)) {
    Serial.println("GENERATOR_CORE_GENERATE_FAILED");
    MP.Send(MSG_GENERATE_FAILED, uint32_t(0), MAIN_CORE_ID);
    return;
  }
  resultBlob->size = generatedLen;
  MP.Send(MSG_GENERATE_RESULT, request->resultBlobPhys, MAIN_CORE_ID);
  Serial.print("GENERATOR_CORE_RESULT size="); Serial.println(generatedLen);
}
