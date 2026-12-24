/*
 *  MainCore.ino - Spresense MIDI generator Main Core implementation.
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

#ifdef SUBCORE
#error "MainCore must be built with Core=Main (SUBCORE not defined)"
#endif

#include <SDHCI.h>
#include <MP.h>
#include <USBSerial.h>
#include <SharedMemoryAllocator.h>
#include "SharedData.h"

#define MAIN_GENERATOR_VERSION "SPLIT_MAIN_V4_1712"

SDClass SD;
USBSerial UsbSerial;
static SharedMemoryAllocator allocator;
static SharedMemoryArea bankAreas[1 + MIDI_BANK_MAX_FILES];
static SharedMemoryArea requestArea;
static SharedMemoryArea resultAreas[2];
static SharedBlob* resultBlob = nullptr;
static const size_t RESULT_CAPACITY = 65536;
static SharedMidiBank* bank = nullptr;
static bool usbReady = false;
static const char* errorName = nullptr;
static const char* basePath = "/midi/base";
static const char* debugSetupStage = "SETUP_NOT_ENTERED";

void writeU32(uint8_t* p, uint32_t v) { p[0]=v>>24; p[1]=v>>16; p[2]=v>>8; p[3]=v; }
uint32_t readU32(const uint8_t* p) { return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3]; }

bool parseBaseSectionMidi(const String& fileName, char& section, size_t& index) {
  String name = fileName;
  name = name.substring(name.lastIndexOf('/') + 1);
  name.toUpperCase();

  if (name.length() < 5) return false;
  if (!name.endsWith(".MID") && !name.endsWith(".MIDI")) return false;

  section = name.charAt(0);
  if (section != 'A' && section != 'B' && section != 'C') return false;
  if (!isDigit(name.charAt(1)) || !isDigit(name.charAt(2))) return false;

  int number = (name.charAt(1) - '0') * 10 + (name.charAt(2) - '0');
  if (number < 1 || number > MIDI_SECTION_FILES) return false;

  index = number - 1;
  return true;
}

bool loadBank() {
  Serial.println("BANK_SCAN_START");
  File dir = SD.open(basePath);
  if (!dir || !dir.isDirectory()) return false;
  size_t aSizes[MIDI_SECTION_FILES] = {};
  size_t bSizes[MIDI_SECTION_FILES] = {};
  size_t cSizes[MIDI_SECTION_FILES] = {};
  bool aSeen[MIDI_SECTION_FILES] = {};
  bool bSeen[MIDI_SECTION_FILES] = {};
  bool cSeen[MIDI_SECTION_FILES] = {};
  while (true) {
    File f = dir.openNextFile();
    if (!f) break;
    if (!f.isDirectory()) {
      char section;
      size_t index;
      if (parseBaseSectionMidi(f.name(), section, index)) {
        bool* seen = section == 'A' ? aSeen : (section == 'B' ? bSeen : cSeen);
        size_t* sizes = section == 'A' ? aSizes : (section == 'B' ? bSizes : cSizes);
        if (seen[index]) {
          Serial.print("ERR,DUPLICATE_BANK_FILE name="); Serial.println(f.name());
          f.close();
          dir.close();
          return false;
        }
        seen[index] = true;
        sizes[index] = f.size();
      }
    }
    f.close();
  }
  dir.close();
  Serial.println("BANK_SIZES_DONE");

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
  for (size_t i = 0; i < MIDI_SECTION_FILES; i++) {
    if (!aSeen[i] || !bSeen[i] || !cSeen[i]) return false;
  }
  if (!allocator.alloc(layout, 1 + MIDI_BANK_MAX_FILES, bankAreas)) return false;
  bank = static_cast<SharedMidiBank*>(bankAreas[0].data);
  uint32_t totalFiles = 0;
  bool aRead[MIDI_SECTION_FILES] = {};
  bool bRead[MIDI_SECTION_FILES] = {};
  bool cRead[MIDI_SECTION_FILES] = {};

  dir = SD.open(basePath);
  while (true) {
    File f = dir.openNextFile();
    if (!f) break;
    if (!f.isDirectory()) {
      String name = f.name();
      name = name.substring(name.lastIndexOf('/') + 1);
      char section;
      size_t index;
      MidiBankEntry* entry = nullptr;
      uint32_t areaIndex = 0;
      bool* read = nullptr;
      if (parseBaseSectionMidi(name, section, index)) {
        if (section == 'A') { areaIndex = index; entry = &bank->aFiles[index]; read = aRead; }
        else if (section == 'B') { areaIndex = MIDI_SECTION_FILES + index; entry = &bank->bFiles[index]; read = bRead; }
        else { areaIndex = MIDI_SECTION_FILES * 2 + index; entry = &bank->cFiles[index]; read = cRead; }
        if (read[index]) {
          Serial.print("ERR,DUPLICATE_BANK_FILE name="); Serial.println(name);
          f.close();
          dir.close();
          return false;
        }
      }
      if (entry != nullptr) {
        entry->size = f.size();
        entry->dataPhys = MP.Virt2Phys(bankAreas[1 + areaIndex].data);
        size_t readSize = f.read(static_cast<uint8_t*>(bankAreas[1 + areaIndex].data), entry->size);
        if (readSize != entry->size) {
          Serial.print("ERR,BANK_FILE_READ name="); Serial.println(name);
          f.close();
          dir.close();
          return false;
        }
        read[index] = true;
      }
      if (entry != nullptr) totalFiles++;
    }
    f.close();
  }
  dir.close();
  Serial.println("BANK_READ_DONE");
  Serial.print("BANK_READY files="); Serial.print(totalFiles);
  Serial.print(" A="); Serial.print(MIDI_SECTION_FILES);
  Serial.print(" B="); Serial.print(MIDI_SECTION_FILES);
  Serial.print(" C="); Serial.println(MIDI_SECTION_FILES);
  for (size_t i = 0; i < MIDI_SECTION_FILES; i++) {
    if (!aRead[i] || !bRead[i] || !cRead[i]) return false;
  }
  return totalFiles == MIDI_BANK_MAX_FILES;
}

void sendResponsePacket(const uint8_t* data, size_t size) {
  if (!usbReady) return;
  UsbSerial.write("SPRS", 4); uint8_t len[4]; writeU32(len, size); UsbSerial.write(len,4); UsbSerial.write(data,size); UsbSerial.write("END\n",4); UsbSerial.flush();
}

void requestGeneration() {
  GenerateRequest* request = static_cast<GenerateRequest*>(requestArea.data);
  memset(request, 0, sizeof(*request));
  request->resultBlobPhys = MP.Virt2Phys(resultBlob);
  int ret = MP.Send(MSG_GENERATE_REQUEST, MP.Virt2Phys(request), SUBCORE_ID);
  Serial.print("MAIN,GEN_REQUEST ret="); Serial.println(ret);
  if (ret < 0) {
    errorLoop("GENERATE_REQUEST_SEND", "ERR,GENERATE_REQUEST_SEND");
  }
}

void setup() {
  debugSetupStage = "SERIAL_BEGIN";
  Serial.begin(115200);
  delay(100);
  debugSetupStage = "SETUP_ENTERED";
  Serial.println("DEBUG_MAIN_SETUP_ENTER");
  Serial.print("MAIN_FIRMWARE="); Serial.println(MAIN_GENERATOR_VERSION);
  Serial.print("MAIN_BUILD_DATE="); Serial.println(__DATE__);
  Serial.print("MAIN_BUILD_TIME="); Serial.println(__TIME__);
  debugSetupStage = "BEFORE_USB";
  Serial.println("DEBUG_MAIN_BEFORE_USB");
  usbReady = false;
  for (int attempt = 1; attempt <= 10 && !usbReady; attempt++) {
    UsbSerial.begin(921600);
    delay(1000);
    usbReady = (bool)UsbSerial;
    Serial.print("USBSERIAL_ATTEMPT="); Serial.print(attempt);
    Serial.print(" open="); Serial.println(usbReady ? 1 : 0);
  }
  if (!usbReady) {
    Serial.println("ERR,USBSERIAL_BEGIN_RETRY_IN_LOOP");
  }
  debugSetupStage = "BEFORE_MP_BEGIN";
  Serial.println("DEBUG_MAIN_BEFORE_MP_BEGIN");
  int subcoreBeginResult = MP.begin(SUBCORE_ID);
  Serial.print("MAIN_MP_BEGIN_SUB1="); Serial.println(subcoreBeginResult);
  if (subcoreBeginResult < 0) {
    errorLoop("SUBCORE_BEGIN", "ERR,SUBCORE_BEGIN");
  }
  MP.RecvTimeout(50);
  debugSetupStage = "BEFORE_ALLOC";
  Serial.println("DEBUG_MAIN_BEFORE_ALLOC");
  Serial.println("DEBUG_MAIN_BANK_READY_SENT");
  Serial.println("MAIN,WAIT_GENERATOR_READY");
  Serial.println("MAIN,SUBCORE_READY_ACK");
  SharedLayoutArea requestLayout[1];
  requestLayout[0].size = sizeof(GenerateRequest); requestLayout[0].count = 1;
  if (!allocator.alloc(requestLayout, 1, &requestArea)) {
    errorLoop("REQUEST_SHARED_ALLOC", "ERR,REQUEST_SHARED_ALLOC");
  }
  SharedLayoutArea resultLayout[2];
  resultLayout[0].size = sizeof(SharedBlob); resultLayout[0].count = 1;
  resultLayout[1].size = RESULT_CAPACITY; resultLayout[1].count = 1;
  if (!allocator.alloc(resultLayout, 2, resultAreas)) {
    errorLoop("RESULT_SHARED_ALLOC", "ERR,RESULT_SHARED_ALLOC");
  }
  resultBlob = static_cast<SharedBlob*>(resultAreas[0].data);
  resultBlob->chunkSize = RESULT_CAPACITY;
  resultBlob->chunkCount = 1;
  resultBlob->chunks[0] = MP.Virt2Phys(resultAreas[1].data);
  debugSetupStage = "BEFORE_SD";
  Serial.println("DEBUG_MAIN_BEFORE_SD");
  bool sdReady = false;
  int sdAttempts = 0;
  while (sdAttempts < 3 && !sdReady) {
    sdAttempts++;
    sdReady = SD.begin();
  }
  if (!sdReady) {
    errorLoop("SD_BEGIN", "ERR,SD_BEGIN");
  }
  Serial.println("BOOT,SD_READY");
  if (!loadBank()) {
    errorLoop("BANK_LOAD", "ERR,BANK_LOAD");
  }
  debugSetupStage = "READY";
  Serial.println("MAIN,WAIT_GENERATOR_BANK_ACK");
}

void errorLoop(const char* errorCode, const char* errorMessage) {
  errorName = errorCode;
  Serial.println(errorMessage);

  unsigned long lastErrorHeartbeat = millis();
  for (;;) {
    if (millis() - lastErrorHeartbeat >= 2000) {
      lastErrorHeartbeat = millis();
      Serial.print("ERR_LOOP_ERROR=");
      Serial.println(errorName);
      Serial.print("ERR_LOOP_STAGE=");
      Serial.println(debugSetupStage);
    }
    delay(10);
  }
}

void loop() {
  static unsigned long lastUsbRetry = 0;
  if (!usbReady && millis() - lastUsbRetry >= 5000) {
    lastUsbRetry = millis();
    UsbSerial.begin(921600);
    usbReady = (bool)UsbSerial;
    if (usbReady) Serial.println("MAIN,USBSERIAL_READY_RETRY");
  }

  static unsigned long lastDebugHeartbeat = 0;
  static unsigned long nextGenerationAt = 0;
  static bool generationScheduled = false;
  if (generationScheduled && (long)(millis() - nextGenerationAt) >= 0) {
    generationScheduled = false;
    requestGeneration();
  }
  if (millis() - lastDebugHeartbeat >= 2000) {
    lastDebugHeartbeat = millis();
    Serial.print("DEBUG_MAIN_LOOP_ALIVE stage=");
    Serial.println(debugSetupStage);
  }
  int8_t msgid = 0; uint32_t phys = 0;
  int recvRet = MP.Recv(&msgid, &phys, SUBCORE_ID);
  if (recvRet >= 0 && msgid == MSG_SUBCORE_READY) {
    Serial.println("DEBUG_MAIN_RECV_GENERATOR_READY");
    int bankSendRet = MP.Send(MSG_BANK_READY, MP.Virt2Phys(bank), SUBCORE_ID);
    if (bankSendRet < 0) {
      errorLoop("BANK_SEND", "ERR,BANK_SEND");
    }
  } else if (recvRet >= 0 && msgid == MSG_BANK_ACK) {
    Serial.println("DEBUG_MAIN_RECV_BANK_ACK");
    Serial.println("MAIN,BANK_ACK_RECEIVED");
    Serial.println("READY,MAINCORE_GENERATOR_SPLIT");
    requestGeneration();
  } else if (recvRet >= 0 && msgid == MSG_GENERATE_RESULT) {
    Serial.print("DEBUG_MAIN_RECV_GENERATE_RESULT phys="); Serial.println((unsigned long)phys);
    if (phys == 0) {
      errorLoop("GENERATE_RESULT_NULL", "ERR,GENERATE_RESULT_NULL");
    }
    resultBlob = reinterpret_cast<SharedBlob*>(phys);
    if (resultBlob->chunkCount != 1 ||
        resultBlob->size == 0 ||
        resultBlob->size > RESULT_CAPACITY ||
        resultBlob->chunks[0] == 0) {
      errorLoop("GENERATE_RESULT_INVALID", "ERR,GENERATE_RESULT_INVALID");
    }
    Serial.println("MAIN,RESULT_RECEIVED");
    uint8_t* data = reinterpret_cast<uint8_t*>(resultBlob->chunks[0]);
    sendResponsePacket(data, resultBlob->size);
    nextGenerationAt = millis() + 5000;
    generationScheduled = true;
  } else if (recvRet >= 0 && msgid == MSG_GENERATE_FAILED) {
    errorLoop("GENERATION_FAILED", "ERR,GENERATION_FAILED");
  }
}
