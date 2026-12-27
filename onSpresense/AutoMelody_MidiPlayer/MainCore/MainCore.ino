/*
 *  MainCore.ino - Spresense MIDI generator and AMY player Main Core implementation.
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
#include <SDHCI.h>
#include <MP.h>
#include <SharedMemoryAllocator.h>
#include <OutputMixer.h>
#include <MemoryUtil.h>
#include <arch/board/board.h>
#include <AMY-Arduino.h>
#include "SharedData.h"

#define MAIN_GENERATOR_VERSION "MAIN_AMY_RENDEROBJIF_V1"
#define PCM_FRAME_BYTES (AMY_BLOCK_SIZE * AMY_NCHANS * sizeof(int16_t))
#define PCM_QUEUE_FRAMES 12

SDClass SD;
static const uint8_t MIDI_QUEUE_CAPACITY = 1;
static SharedMemoryAllocator allocator;
static SharedMemoryArea bankAreas[1 + MIDI_BANK_MAX_FILES];
static SharedMemoryArea requestArea;
static SharedMemoryArea resultMetaArea;
static SharedMemoryArea resultDataArea;
static SharedBlob* resultBlob = nullptr;
static const size_t RESULT_CAPACITY = 16384;
static SharedMidiBank* bank = nullptr;
static const char* basePath = "/midi/base";
static unsigned long bootStartedAt = 0;
static bool generationPending = false;
static uint32_t generatedSongCount = 0;
static unsigned long generationRequestedAtMs = 0;
static const unsigned long GENERATION_TIMEOUT_MS = 8000;
static uint32_t generationTimeoutCount = 0;
static OutputMixer* mixer = nullptr;
static uint8_t pcmQueue[PCM_QUEUE_FRAMES][PCM_FRAME_BYTES];
static volatile uint8_t pcmReadIndex = 0;
static volatile uint8_t pcmWriteIndex = 0;
static uint32_t pcmRenderedCount = 0;
static uint32_t pcmSentCount = 0;
static uint32_t pcmUnderrunCount = 0;
static uint32_t mixerAttentionCount = 0;
static uint32_t mixerCallbackCount = 0;
static bool mixerStarted = false;
static uint32_t lastLoggedUnderrunCount = 0;
static uint32_t lastLoggedAttentionCount = 0;
static uint32_t amyUpdateEnterCount = 0;
static uint32_t amyUpdateNullCount = 0;
static uint32_t amyUpdateSlowCount = 0;
static uint32_t amyUpdateMaxUs = 0;
static unsigned long lastAmyTraceMs = 0;
static unsigned long lastAlertLogMs = 0;
static const uint8_t PCM_RENDER_BATCH_MAX = PCM_QUEUE_FRAMES - 1;

uint8_t pcmQueueCount() {
  uint8_t readIndex = __atomic_load_n(&pcmReadIndex, __ATOMIC_ACQUIRE);
  uint8_t writeIndex = __atomic_load_n(&pcmWriteIndex, __ATOMIC_ACQUIRE);
  return (writeIndex + PCM_QUEUE_FRAMES - readIndex) % PCM_QUEUE_FRAMES;
}

bool pcmQueueFull() {
  return pcmQueueCount() == PCM_QUEUE_FRAMES - 1;
}

bool prepareMixerFrame(AsPcmDataParam* pcm) {
  if (pcm->mh.allocSeg(S0_REND_PCM_BUF_POOL, PCM_FRAME_BYTES) != ERR_OK) return false;
  pcm->identifier = 0;
  pcm->callback = nullptr;
  pcm->bit_length = 16;
  pcm->size = PCM_FRAME_BYTES;
  pcm->sample = PCM_FRAME_BYTES / (sizeof(int16_t) * AMY_NCHANS);
  pcm->is_end = false;
  pcm->is_valid = true;

  uint8_t* destination = static_cast<uint8_t*>(pcm->mh.getPa());
  uint8_t readIndex = __atomic_load_n(&pcmReadIndex, __ATOMIC_ACQUIRE);
  uint8_t writeIndex = __atomic_load_n(&pcmWriteIndex, __ATOMIC_ACQUIRE);
  if (readIndex == writeIndex) {
    memset(destination, 0, PCM_FRAME_BYTES);
    pcmUnderrunCount++;
  } else {
    memcpy(destination, pcmQueue[readIndex], PCM_FRAME_BYTES);
    __atomic_store_n(&pcmReadIndex, (readIndex + 1) % PCM_QUEUE_FRAMES, __ATOMIC_RELEASE);
  }
  return true;
}

void mixerSendCallback(int32_t identifier, bool isEnd) {
  (void)identifier;
  mixerCallbackCount++;
  if (isEnd) return;
  AsPcmDataParam pcm;
  if (!prepareMixerFrame(&pcm)) return;
  int result = mixer->sendData(OutputMixer0, mixerSendCallback, pcm);
  if (result != OUTPUTMIXER_ECODE_OK) pcm.mh.freeSeg();
  else pcmSentCount++;
}

void mixerDoneCallback(MsgQueId requester, MsgType reply, AsOutputMixDoneParam* done) {
  (void)requester;
  (void)reply;
  (void)done;
}

void mixerAttentionCallback(const ErrorAttentionParam* attention) {
  if (attention && attention->error_code >= AS_ATTENTION_CODE_WARNING) mixerAttentionCount++;
}

bool startMixer() {
  initMemoryPools();
  createStaticPools(MEM_LAYOUT_PLAYER);
  mixer = OutputMixer::getInstance();
  if (mixer->activateBaseband() != OUTPUTMIXER_ECODE_OK) return false;
  if (mixer->create(mixerAttentionCallback) != OUTPUTMIXER_ECODE_OK) return false;
  mixer->setRenderingClkMode(OUTPUTMIXER_RNDCLK_NORMAL);
  if (mixer->activate(OutputMixer0, HPOutputDevice, mixerDoneCallback) != OUTPUTMIXER_ECODE_OK) return false;
  mixer->setVolume(0, 0, 0);
  board_external_amp_mute_control(false);
  for (uint8_t index = 0; index < 3; index++) {
    AsPcmDataParam pcm;
    if (!prepareMixerFrame(&pcm)) return false;
    int result = mixer->sendData(OutputMixer0, mixerSendCallback, pcm);
    if (result != OUTPUTMIXER_ECODE_OK) {
      pcm.mh.freeSeg();
      return false;
    }
    pcmSentCount++;
  }
  return true;
}

void renderPcmIfNeeded() {
  uint8_t framesThisCall = 0;
  while (!pcmQueueFull() && framesThisCall < PCM_RENDER_BATCH_MAX) {
    if (millis() - lastAmyTraceMs >= 10000) {
      lastAmyTraceMs = millis();
      Serial.print("MAIN,AMY_TRACE enter="); Serial.print(amyUpdateEnterCount);
      Serial.print(" null="); Serial.print(amyUpdateNullCount);
      Serial.print(" slow="); Serial.print(amyUpdateSlowCount);
      Serial.print(" maxUs="); Serial.print(amyUpdateMaxUs);
      Serial.print(" deltaFree="); Serial.print(delta_num_free());
      Serial.print(" pcmQ="); Serial.println(pcmQueueCount());
    }
    amyUpdateEnterCount++;
    uint32_t updateStartedAt = micros();
    int16_t* samples = amy_update();
    uint32_t updateUs = (uint32_t)(micros() - updateStartedAt);
    if (updateUs > amyUpdateMaxUs) amyUpdateMaxUs = updateUs;
    if (updateUs > 20000UL) {
      amyUpdateSlowCount++;
      Serial.print("MAIN,AMY_SLOW us="); Serial.print(updateUs);
      Serial.print(" count="); Serial.print(amyUpdateSlowCount);
      Serial.print(" deltaFree="); Serial.print(delta_num_free());
      Serial.print(" pcmQ="); Serial.println(pcmQueueCount());
    }
    if (!samples) {
      amyUpdateNullCount++;
      Serial.print("MAIN,AMY_NULL count="); Serial.print(amyUpdateNullCount);
      Serial.print(" deltaFree="); Serial.print(delta_num_free());
      Serial.print(" pcmQ="); Serial.println(pcmQueueCount());
      return;
    }
    uint8_t writeIndex = __atomic_load_n(&pcmWriteIndex, __ATOMIC_RELAXED);
    memcpy(pcmQueue[writeIndex], samples, PCM_FRAME_BYTES);
    __atomic_store_n(&pcmWriteIndex, (writeIndex + 1) % PCM_QUEUE_FRAMES, __ATOMIC_RELEASE);
    pcmRenderedCount++;
    framesThisCall++;
  }
}

void bootLog(const char* label) {
  Serial.print("BOOT ");
  Serial.print(millis() - bootStartedAt);
  Serial.print("ms ");
  Serial.println(label);
}

bool requestGeneratedSong() {
  if (generationPending) return false;
  GenerateRequest* request = static_cast<GenerateRequest*>(requestArea.data);
  memset(request, 0, sizeof(*request));
  generatedSongCount++;
  snprintf(request->requestId, sizeof(request->requestId), "amy-%lu", (unsigned long)generatedSongCount);
  request->resultBlobPhys = MP.Virt2Phys(resultBlob);
  int resultCode = MP.Send(MSG_GENERATE_REQUEST, MP.Virt2Phys(request), SUBCORE_ID);
  Serial.print("MAIN,GEN_REQUEST_SEND id="); Serial.print(request->requestId);
  Serial.print(" ret="); Serial.println(resultCode);
  if (resultCode < 0) return false;
  generationPending = true;
  generationRequestedAtMs = millis();
  return true;
}

bool isBaseSectionMidi(const String& fileName, char section) {
  String name = fileName;
  name = name.substring(name.lastIndexOf('/') + 1);
  name.toUpperCase();
  if (!name.startsWith(String(section))) return false;
  return name.endsWith(".MID") || name.endsWith(".MIDI");
}

bool loadBank() {
  bootLog("BANK_SCAN_START");
  File dir = SD.open(basePath);
  if (!dir || !dir.isDirectory()) return false;
  size_t aSizes[MIDI_SECTION_FILES] = {};
  size_t bSizes[MIDI_SECTION_FILES] = {};
  size_t cSizes[MIDI_SECTION_FILES] = {};
  size_t aScan = 0, bScan = 0, cScan = 0;
  while (true) {
    File f = dir.openNextFile();
    if (!f) break;
    if (!f.isDirectory()) {
      String name = f.name();
      name = name.substring(name.lastIndexOf('/') + 1);
      if (isBaseSectionMidi(name, 'A') && aScan < MIDI_SECTION_FILES) aSizes[aScan++] = f.size();
      else if (isBaseSectionMidi(name, 'B') && bScan < MIDI_SECTION_FILES) bSizes[bScan++] = f.size();
      else if (isBaseSectionMidi(name, 'C') && cScan < MIDI_SECTION_FILES) cSizes[cScan++] = f.size();
    }
    f.close();
  }
  dir.close();
  bootLog("BANK_SIZES_DONE");

  SharedLayoutArea layout[1 + MIDI_BANK_MAX_FILES];
  layout[0].size = sizeof(SharedMidiBank); layout[0].count = 1;
  for (size_t i = 0; i < MIDI_SECTION_FILES; i++) {
    layout[1 + i].size = aSizes[i];
    layout[1 + MIDI_SECTION_FILES + i].size = bSizes[i];
    layout[1 + MIDI_SECTION_FILES * 2 + i].size = cSizes[i];
    layout[1 + i].count = 1;
    layout[1 + MIDI_SECTION_FILES + i].count = 1;
    layout[1 + MIDI_SECTION_FILES * 2 + i].count = 1;
  }
  if (aScan != MIDI_SECTION_FILES || bScan != MIDI_SECTION_FILES || cScan != MIDI_SECTION_FILES || !allocator.alloc(layout, 1 + MIDI_BANK_MAX_FILES, bankAreas)) return false;
  bootLog("BANK_ALLOC_DONE");
  bank = static_cast<SharedMidiBank*>(bankAreas[0].data);
  uint32_t totalFiles = 0;
  uint32_t aCount = 0, bCount = 0, cCount = 0;

  dir = SD.open(basePath);
  while (true) {
    File f = dir.openNextFile();
    if (!f) break;
    if (!f.isDirectory()) {
      String name = f.name();
      name = name.substring(name.lastIndexOf('/') + 1);
      uint32_t areaIndex = 0;
      MidiBankEntry* entry = nullptr;
      if (isBaseSectionMidi(name, 'A') && aCount < MIDI_SECTION_FILES) { areaIndex = aCount; entry = &bank->aFiles[aCount++]; }
      else if (isBaseSectionMidi(name, 'B') && bCount < MIDI_SECTION_FILES) { areaIndex = MIDI_SECTION_FILES + bCount; entry = &bank->bFiles[bCount++]; }
      else if (isBaseSectionMidi(name, 'C') && cCount < MIDI_SECTION_FILES) { areaIndex = MIDI_SECTION_FILES * 2 + cCount; entry = &bank->cFiles[cCount++]; }
      if (entry != nullptr) {
        entry->size = f.size();
        entry->dataPhys = MP.Virt2Phys(bankAreas[1 + areaIndex].data);
        f.read(static_cast<uint8_t*>(bankAreas[1 + areaIndex].data), entry->size);
      }
      if (entry != nullptr) totalFiles++;
    }
    f.close();
  }
  dir.close();
  bootLog("BANK_READ_DONE");
  Serial.print("BANK_READY files="); Serial.print(totalFiles);
  Serial.print(" A="); Serial.print(aCount);
  Serial.print(" B="); Serial.print(bCount);
  Serial.print(" C="); Serial.println(cCount);
  return totalFiles == MIDI_BANK_MAX_FILES && aCount == 10 && bCount == 10 && cCount == 10;
}

// ---------------- MIDI parse & AMY scheduling ----------------

struct PlaybackEvent { uint32_t tick; uint8_t status; uint8_t note; uint8_t velocity; };
static const uint16_t MAX_EVENTS = 4096;
static PlaybackEvent events[MAX_EVENTS];
static uint16_t eventCount = 0;
static uint16_t eventIndex = 0;
static uint16_t division = 480;
static uint32_t microsPerQuarter = 500000;
static uint32_t playbackStartedAt = 0;
static bool playbackActive = false;
static uint32_t songDurationUs = 0;
static const int32_t AMY_MIN_FREE_DELTAS = 16;
static const float AMY_EVENT_GAIN = 2.0f;
static const uint8_t AMY_VOICE_COUNT = 10;
static const uint8_t AMY_OSCILLATOR_COUNT = 10;
static int8_t noteVoices[16][128];
static bool voiceInUse[AMY_VOICE_COUNT];

uint32_t readU32BE(const uint8_t* data) {
  return ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) | ((uint32_t)data[2] << 8) | data[3];
}

bool readVlq(const uint8_t* data, size_t end, size_t& position, uint32_t& value) {
  value = 0;
  for (uint8_t count = 0; count < 4 && position < end; count++) {
    uint8_t byteValue = data[position++];
    value = (value << 7) | (byteValue & 0x7F);
    if ((byteValue & 0x80) == 0) return true;
  }
  return false;
}

void sortEvents() {
  for (uint16_t index = 1; index < eventCount; index++) {
    PlaybackEvent value = events[index];
    uint16_t insertAt = index;
    while (insertAt > 0 && events[insertAt - 1].tick > value.tick) {
      events[insertAt] = events[insertAt - 1];
      insertAt--;
    }
    events[insertAt] = value;
  }
}

bool parseMidi(const uint8_t* data, size_t size) {
  if (size < 14 || memcmp(data, "MThd", 4) != 0 || readU32BE(data + 4) != 6) return false;
  uint16_t trackCount = ((uint16_t)data[10] << 8) | data[11];
  division = ((uint16_t)data[12] << 8) | data[13];
  if (division == 0 || (division & 0x8000)) return false;
  microsPerQuarter = 500000;
  eventCount = 0;
  size_t position = 14;
  for (uint16_t track = 0; track < trackCount && position + 8 <= size; track++) {
    if (memcmp(data + position, "MTrk", 4) != 0) return false;
    uint32_t trackLength = readU32BE(data + position + 4);
    position += 8;
    if (trackLength > size - position) return false;
    size_t trackEnd = position + trackLength;
    uint32_t tick = 0;
    uint8_t runningStatus = 0;
    while (position < trackEnd) {
      uint32_t delta = 0;
      if (!readVlq(data, trackEnd, position, delta)) return false;
      tick += delta;
      if (position >= trackEnd) return false;
      uint8_t status = data[position];
      if (status & 0x80) { position++; runningStatus = status; }
      else if (runningStatus != 0) status = runningStatus;
      else return false;
      if (status == 0xFF) {
        if (position >= trackEnd) return false;
        uint8_t type = data[position++];
        uint32_t length = 0;
        if (!readVlq(data, trackEnd, position, length) || length > trackEnd - position) return false;
        if (type == 0x51 && length == 3) microsPerQuarter = ((uint32_t)data[position] << 16) | ((uint32_t)data[position + 1] << 8) | data[position + 2];
        position += length;
        continue;
      }
      if (status == 0xF0 || status == 0xF7) {
        uint32_t length = 0;
        if (!readVlq(data, trackEnd, position, length) || length > trackEnd - position) return false;
        position += length;
        continue;
      }
      uint8_t command = status & 0xF0;
      if (command < 0x80 || command > 0xE0 || position >= trackEnd) return false;
      uint8_t note = data[position++];
      uint8_t velocity = 0;
      if (command != 0xC0 && command != 0xD0) {
        if (position >= trackEnd) return false;
        velocity = data[position++];
      }
      if ((command == 0x90 || command == 0x80) && eventCount < MAX_EVENTS) events[eventCount++] = {tick, status, note, velocity};
    }
  }
  for (uint16_t index = 1; index < eventCount; index++) {
    PlaybackEvent value = events[index];
    uint16_t insertAt = index;
    while (insertAt > 0 && events[insertAt - 1].tick > value.tick) {
      events[insertAt] = events[insertAt - 1];
      insertAt--;
    }
    events[insertAt] = value;
  }
  songDurationUs = 0;
  for (uint16_t index = 0; index < eventCount; index++) {
    uint32_t eventTime = (uint32_t)(((uint64_t)events[index].tick * microsPerQuarter) / division);
    if (eventTime > songDurationUs) songDurationUs = eventTime;
  }
  Serial.print("MAIN,PARSE_DONE events="); Serial.println(eventCount);
  return eventCount > 0;
}

void startPlayback() {
  memset(noteVoices, -1, sizeof(noteVoices));
  memset(voiceInUse, 0, sizeof(voiceInUse));
  eventIndex = 0;
  playbackStartedAt = micros();
  playbackActive = true;
  Serial.print("MAIN,PLAYBACK_STARTED events="); Serial.println(eventCount);
}

int8_t allocateVoice(uint8_t channel, uint8_t note) {
  for (uint8_t voice = 0; voice < AMY_VOICE_COUNT; voice++) {
    if (!voiceInUse[voice]) {
      voiceInUse[voice] = true;
      noteVoices[channel][note] = voice;
      return voice;
    }
  }
  if (channel == 0 && !voiceInUse[0]) {
    voiceInUse[0] = true;
    noteVoices[channel][note] = 0;
    return 0;
  }
  uint8_t voice = (channel + note) % AMY_VOICE_COUNT;
  for (uint8_t mappedChannel = 0; mappedChannel < 16; mappedChannel++) {
    for (uint8_t mappedNote = 0; mappedNote < 128; mappedNote++) {
      if (noteVoices[mappedChannel][mappedNote] == voice) noteVoices[mappedChannel][mappedNote] = -1;
    }
  }
  noteVoices[channel][note] = voice;
  return voice;
}

bool configureDrumEvent(amy_event* event, uint8_t note) {
  if (note == 36) {
    event->wave = PCM;
    event->preset = 1;
    event->midi_note = 39;
    return true;
  }
  if (note == 38) {
    event->wave = PCM;
    event->preset = 2;
    event->midi_note = 45;
    return true;
  }
  if (note == 42) {
    event->wave = PCM;
    event->preset = 6;
    event->midi_note = 53;
    return true;
  }
  return false;
}

void updatePlayback() {
  if (!playbackActive) return;
  uint32_t now = micros();
  uint32_t elapsed = (uint32_t)(now - playbackStartedAt);
  while (eventIndex < eventCount) {
    const PlaybackEvent& event = events[eventIndex];
    uint32_t eventTime = (uint32_t)(((uint64_t)event.tick * microsPerQuarter) / division);
    if (elapsed < eventTime) break;
    if (delta_num_free() < AMY_MIN_FREE_DELTAS) break;
    uint8_t channel = event.status & 0x0F;
    bool noteOff = (event.status & 0xF0) == 0x80 || event.velocity == 0;
    if (!noteOff && noteVoices[channel][event.note] >= 0) {
      amy_event stopEvent = amy_default_event();
      stopEvent.time = amy_sysclock();
      stopEvent.osc = noteVoices[channel][event.note];
      stopEvent.midi_note = event.note;
      stopEvent.velocity = 0.0f;
      amy_add_event(&stopEvent);
      voiceInUse[noteVoices[channel][event.note]] = false;
      noteVoices[channel][event.note] = -1;
    }
    int8_t voice = noteOff ? noteVoices[channel][event.note] : allocateVoice(channel, event.note);
    if (voice < 0) {
      eventIndex++;
      continue;
    }
    amy_event amyEvent = amy_default_event();
    amyEvent.time = amy_sysclock();
    amyEvent.osc = voice;
    amyEvent.midi_note = event.note;
    if (!noteOff) {
      if (channel == 9 && configureDrumEvent(&amyEvent, event.note)) {
        // PCM drums are one-shot samples; their MIDI note-off is ignored below.
      } else if (channel == 0) {
        amyEvent.wave = TRIANGLE;
        amyEvent.filter_type = FILTER_LPF;
        float velocityLevel = event.velocity / 127.0f;
        amyEvent.filter_freq_coefs[COEF_CONST] = 2600.0f + velocityLevel * 4200.0f;
        amyEvent.filter_freq_coefs[COEF_EG1] = 3.5f;
        amyEvent.eg0_times[0] = 2;
        amyEvent.eg0_times[1] = 140;
        amyEvent.eg0_times[2] = 500;
        amyEvent.eg0_values[0] = 1.0f;
        amyEvent.eg0_values[1] = 0.30f;
        amyEvent.eg0_values[2] = 0.0f;
        amyEvent.eg1_times[0] = 2;
        amyEvent.eg1_times[1] = 100;
        amyEvent.eg1_times[2] = 220;
        amyEvent.eg1_values[0] = 1.0f;
        amyEvent.eg1_values[1] = 0.28f;
        amyEvent.eg1_values[2] = 0.0f;
      } else if (channel == 1) {
        amyEvent.wave = SAW_DOWN;
        amyEvent.eg0_times[0] = 12;
        amyEvent.eg0_times[1] = 420;
        amyEvent.eg0_times[2] = 190;
        amyEvent.eg0_values[0] = 0.78f;
        amyEvent.eg0_values[1] = 0.16f;
        amyEvent.eg0_values[2] = 0.0f;
      } else {
        amyEvent.wave = SINE;
      }
    }
    float velocity = event.velocity / 127.0f;
    if (channel == 0 && !noteOff) velocity = min(1.0f, velocity * 1.35f);
    if (channel == 1 && !noteOff) velocity *= 0.45f;
    if (channel == 9 && !noteOff) velocity = min(1.0f, velocity * 3.0f);
    velocity = min(1.0f, velocity * AMY_EVENT_GAIN);
    amyEvent.velocity = noteOff ? 0.0f : velocity;
    amy_add_event(&amyEvent);
    if (noteOff) {
      noteVoices[channel][event.note] = -1;
      voiceInUse[voice] = false;
    }
    eventIndex++;
  }
  if (eventIndex >= eventCount && elapsed > 1000000UL) {
    playbackActive = false;
    Serial.println("MAIN,PLAYBACK_COMPLETE");
    if (!generationPending) requestGeneratedSong();
  }
}

void setup() {
  Serial.begin(115200); bootStartedAt = millis();
  Serial.print("MAIN_FIRMWARE="); Serial.println(MAIN_GENERATOR_VERSION);
  bootLog("SERIAL_READY");

  amy_config_t config = amy_default_config();
  config.max_oscs = AMY_OSCILLATOR_COUNT;
  config.max_voices = AMY_VOICE_COUNT;
  config.max_synths = 1;
  config.max_memory_patches = 0;
  config.max_sequencer_tags = 1;
  config.ks_oscs = 0;
  config.features.reverb = 0;
  config.features.echo = 0;
  config.features.chorus = 0;
  config.features.partials = 0;
  config.features.custom = 0;
  config.features.startup_bleep = 0;
  config.features.default_synths = 0;
  config.audio = AMY_AUDIO_IS_NONE;
  config.midi = AMY_MIDI_IS_NONE;
  amy_start(config);
  bootLog("AMY_START_DONE");

  int sub1BeginResult = MP.begin(SUBCORE_ID);
  Serial.print("MAIN_MP_BEGIN_SUB1="); Serial.println(sub1BeginResult);
  bootLog("MP_READY");
  MP.RecvTimeout(1);

  SharedLayoutArea requestLayout[1];
  requestLayout[0].size = sizeof(GenerateRequest); requestLayout[0].count = 1;
  if (!allocator.alloc(requestLayout, 1, &requestArea)) { Serial.println("ERR,REQUEST_SHARED_ALLOC"); return; }

  SharedLayoutArea resultLayout[2];
  SharedMemoryArea pair[2];
  resultLayout[0].size = sizeof(SharedBlob); resultLayout[0].count = 1;
  resultLayout[1].size = RESULT_CAPACITY; resultLayout[1].count = 1;
  if (!allocator.alloc(resultLayout, 2, pair)) { Serial.println("ERR,RESULT_SHARED_ALLOC"); return; }
  resultMetaArea = pair[0];
  resultDataArea = pair[1];
  resultBlob = static_cast<SharedBlob*>(resultMetaArea.data);
  resultBlob->size = 0;
  resultBlob->chunkSize = RESULT_CAPACITY;
  resultBlob->chunkCount = 1;
  resultBlob->chunks[0] = MP.Virt2Phys(resultDataArea.data);
  bootLog("RESULT_ALLOC_DONE");

  if (!SD.begin()) { Serial.println("ERR,SD_BEGIN"); return; }
  bootLog("SD_BEGIN_DONE");
  if (!loadBank()) { Serial.println("ERR,BANK_LOAD"); return; }

  Serial.println("MAIN,BANK_SEND_BEGIN");
  int bankSendRet = MP.Send(MSG_BANK_READY, MP.Virt2Phys(bank), SUBCORE_ID);
  Serial.print("MAIN,BANK_SEND_RET="); Serial.println(bankSendRet);
  requestGeneratedSong();
  Serial.println("READY,MAINCORE_SINGLECORE_AMY");
}

void loop() {
  updatePlayback();
  if (mixerStarted) renderPcmIfNeeded();

  static unsigned long lastLoopLog = 0;
  bool countersChanged = pcmUnderrunCount != lastLoggedUnderrunCount || mixerAttentionCount != lastLoggedAttentionCount;
  bool alertDue = countersChanged && millis() - lastAlertLogMs >= 5000;
  if (alertDue || millis() - lastLoopLog >= 30000) {
    lastLoopLog = millis();
    if (alertDue) {
      lastAlertLogMs = millis();
      Serial.print("MAIN,ALERT");
      lastLoggedUnderrunCount = pcmUnderrunCount;
      lastLoggedAttentionCount = mixerAttentionCount;
    } else {
      Serial.print("MAIN,STATUS");
    }
    Serial.print(" gen="); Serial.print(generationPending ? 1 : 0);
    Serial.print(" playback="); Serial.print(playbackActive ? 1 : 0);
    Serial.print(" eventIndex="); Serial.print(eventIndex);
    Serial.print("/"); Serial.print(eventCount);
    Serial.print(" pcmQ="); Serial.print(pcmQueueCount());
    Serial.print(" rendered="); Serial.print(pcmRenderedCount);
    Serial.print(" callback="); Serial.print(mixerCallbackCount);
    Serial.print(" sent="); Serial.print(pcmSentCount);
    Serial.print(" underrun="); Serial.print(pcmUnderrunCount);
    Serial.print(" attention="); Serial.println(mixerAttentionCount);
  }

  int8_t msgid = 0; uint32_t phys = 0;
  int recvRet = MP.Recv(&msgid, &phys, SUBCORE_ID);
  if (recvRet >= 0 && msgid == MSG_GENERATE_RESULT) {
    Serial.println("MAIN,RESULT_RECEIVED");
    generationPending = false;
    if (resultBlob->size > 0 && parseMidi(reinterpret_cast<const uint8_t*>(resultDataArea.data), resultBlob->size)) {
      startPlayback();
      if (!mixerStarted) {
        renderPcmIfNeeded();
        if (!startMixer()) {
          Serial.println("ERR,MIXER_START");
          return;
        }
        mixerStarted = true;
        bootLog("MIXER_START_DONE");
      }
    } else {
      Serial.println("MAIN,PARSE_FAILED");
      requestGeneratedSong();
    }
  }

  if (generationPending && millis() - generationRequestedAtMs > GENERATION_TIMEOUT_MS) {
    generationTimeoutCount++;
    Serial.print("MAIN,GEN_TIMEOUT count="); Serial.println(generationTimeoutCount);
    generationPending = false;
    requestGeneratedSong();
  }

}
