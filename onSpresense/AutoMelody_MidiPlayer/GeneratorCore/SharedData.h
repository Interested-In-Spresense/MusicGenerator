/*
 *  SharedData.h - Spresense MIDI generator shared data definitions for SubCore 1.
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

#ifndef SPRESENSE_GENERATOR_SHARED_DATA_H
#define SPRESENSE_GENERATOR_SHARED_DATA_H
#include <stdint.h>
#if !defined(SUBCORE) || SUBCORE != 1
#error "GeneratorCore must be built with Core=Sub1 (SUBCORE=1)"
#endif
#define MSG_BANK_READY 40
#define MSG_GENERATE_REQUEST 41
#define MSG_GENERATE_RESULT 42
#define MSG_SUBCORE_READY 45
#define MSG_BANK_ACK 46
#define MSG_GENERATE_FAILED 47
#define MIDI_BANK_MAX_FILES 30
#define MIDI_SECTION_FILES 10
#define REQUEST_TEXT_BYTES 96
#define MIDI_MAX_CHUNKS 64
struct SharedBlob { uint32_t size; uint32_t chunkSize; uint32_t chunkCount; uint32_t chunks[MIDI_MAX_CHUNKS]; } __attribute__((packed));
struct MidiBankEntry { uint32_t dataPhys; uint32_t size; } __attribute__((packed));
struct SharedMidiBank { MidiBankEntry aFiles[MIDI_SECTION_FILES]; MidiBankEntry bFiles[MIDI_SECTION_FILES]; MidiBankEntry cFiles[MIDI_SECTION_FILES]; } __attribute__((packed));
struct GenerateRequest { char requestId[REQUEST_TEXT_BYTES]; uint32_t resultBlobPhys; } __attribute__((packed));
#endif
