/*
 * File: MidiPlayer.pde
 * Description: Receives and plays MIDI songs from Spresense over USB.
 * Author: Intersted_in_Spresense
 * License: MIT
 */
import processing.serial.*;
import javax.sound.midi.*;
import java.io.ByteArrayInputStream;
import java.io.PrintWriter;
import java.io.FileWriter;
import java.io.BufferedWriter;

Serial usbPort;
Sequencer midiSequencer;
Synthesizer midiSynth;
MidiChannel[] midiChannels;

final int MAX_QUEUE = 3;
final String PORT_NAME = "COM50";
final int BAUD_RATE = 921600;
final long GENERATION_TIMEOUT_MS = 10000;

final int PACKET_HEADER_LEN = 4;
final int PACKET_SIZE_LEN = 4;
final int PACKET_FOOTER_LEN = 4;
final byte[] HEADER_FROM_SPRESENSE = new byte[] { 'S', 'P', 'R', 'S' };
final byte[] FOOTER = new byte[] { 'E', 'N', 'D', '\n' };

ArrayList<SongEnvelope> playbackQueue = new ArrayList<SongEnvelope>();
SongEnvelope currentSong = null;
Sequence activeSequence = null;
String lastRequestId = "";
long lastMidiArrivalMs = 0;
byte[] rxBuffer = new byte[65536];
int rxLen = 0;
PrintWriter debugLog = null;

class SongEnvelope {
  String requestId;
  String mood;
  String meter;
  int bpm;
  String profile;
  byte[] midiBytes;
  String label;

  SongEnvelope(String rid, String m, String mt, int bp, String pf, byte[] data, String lab) {
    requestId = rid;
    mood = m;
    meter = mt;
    bpm = bp;
    profile = pf;
    midiBytes = data;
    label = lab;
  }
}

void setup() {
  size(520, 260);
  background(20);
  println("Playback controller startup");

  try {
    debugLog = new PrintWriter(new BufferedWriter(new FileWriter(sketchPath("midi-player-debug.log"), true)), true);
  } catch (Exception e) {
    println("Debug log open failed: " + e.getMessage());
  }

  logDebug("Playback controller startup");

  try {
    midiSequencer = MidiSystem.getSequencer(false);
    midiSynth = MidiSystem.getSynthesizer();
    midiSynth.open();
    midiChannels = midiSynth.getChannels();
    Soundbank defaultSoundbank = midiSynth.getDefaultSoundbank();
    int loadedBefore = midiSynth.getLoadedInstruments().length;
    if (defaultSoundbank != null && loadedBefore == 0) {
      midiSynth.loadAllInstruments(defaultSoundbank);
    }
    int loadedAfter = midiSynth.getLoadedInstruments().length;
    midiSequencer.open();
    midiSequencer.getTransmitter().setReceiver(midiSynth.getReceiver());
    logDebug("MIDI playback ready synthOpen=" + midiSynth.isOpen() +
      " channels=" + midiChannels.length + " sequencerOpen=" + midiSequencer.isOpen() +
      " soundbank=" + (defaultSoundbank != null) +
      " loadedInstruments=" + loadedBefore + "->" + loadedAfter);
  } catch (Exception e) {
    logDebug("MIDI playback initialization failed: " + e.getMessage());
  }

  try {
    usbPort = new Serial(this, PORT_NAME, BAUD_RATE);
    usbPort.buffer(8192);
    usbPort.clear();
    logDebug("Serial port opened: " + PORT_NAME + " @ " + BAUD_RATE);
  } catch (Exception e) {
    logDebug("Serial port open failed: " + e.getMessage());
  }
}

void logDebug(String message) {
  String line = millis() + "ms " + message;
  println(line);
  if (debugLog != null) {
    debugLog.println(line);
    debugLog.flush();
  }
}

void draw() {
  background(20);
  fill(255);
  text("Queue: " + playbackQueue.size() + " / " + MAX_QUEUE, 20, 30);
  text("Current: " + (currentSong != null ? currentSong.label : "none"), 20, 60);
  text("Last midi: " + (millis() - lastMidiArrivalMs) + "ms", 20, 150);

  while (usbPort != null && usbPort.available() > 0) {
    int raw = usbPort.read();
    appendRxByte((byte)raw);
  }

  processPacketQueue();
  updatePlaybackQueue();
}

void updatePlaybackQueue() {
  if (currentSong != null && midiSequencer != null && !midiSequencer.isRunning()) {
    println("Playback finished: " + currentSong.requestId);
    currentSong = null;
    activeSequence = null;
  }

  startNextQueuedSong();
}

void appendRxByte(byte b) {
  if (rxLen >= rxBuffer.length) {
    rxLen = 0;
  }
  rxBuffer[rxLen++] = b;
}

void processPacketQueue() {
  while (true) {
    if (rxLen < PACKET_HEADER_LEN + PACKET_SIZE_LEN + PACKET_FOOTER_LEN) {
      return;
    }

    if (!startsWith(rxBuffer, HEADER_FROM_SPRESENSE, PACKET_HEADER_LEN)) {
      shiftRxBuffer(1);
      if (rxLen == 0) {
        return;
      }
      continue;
    }

    int payloadLen = readU32BE(rxBuffer, PACKET_HEADER_LEN);
    int totalLen = PACKET_HEADER_LEN + PACKET_SIZE_LEN + payloadLen + PACKET_FOOTER_LEN;
    if (rxLen < totalLen) {
      return;
    }

    if (!endsWithFooter(rxBuffer, PACKET_HEADER_LEN + PACKET_SIZE_LEN + payloadLen)) {
      shiftRxBuffer(1);
      continue;
    }

    byte[] payload = new byte[payloadLen];
    arrayCopy(rxBuffer, PACKET_HEADER_LEN + PACKET_SIZE_LEN, payload, 0, payloadLen);
    handleMidiPacket(payload, payloadLen);
    shiftRxBuffer(totalLen);
  }
}

boolean startsWith(byte[] arr, byte[] prefix, int prefixLen) {
  if (prefixLen > arr.length) return false;
  for (int i = 0; i < prefixLen; i++) {
    if (arr[i] != prefix[i]) return false;
  }
  return true;
}

boolean endsWithFooter(byte[] arr, int startIndex) {
  int footerPos = startIndex;
  if (footerPos + PACKET_FOOTER_LEN > arr.length) return false;
  for (int i = 0; i < PACKET_FOOTER_LEN; i++) {
    if (arr[footerPos + i] != FOOTER[i]) return false;
  }
  return true;
}

int readU32BE(byte[] arr, int offset) {
  int v = 0;
  v = (v << 8) | (arr[offset] & 0xFF);
  v = (v << 8) | (arr[offset + 1] & 0xFF);
  v = (v << 8) | (arr[offset + 2] & 0xFF);
  v = (v << 8) | (arr[offset + 3] & 0xFF);
  return v;
}

void shiftRxBuffer(int count) {
  if (count <= 0 || count > rxLen) {
    rxLen = 0;
    return;
  }
  for (int i = 0; i < rxLen - count; i++) {
    rxBuffer[i] = rxBuffer[count + i];
  }
  rxLen -= count;
}

void handleMidiPacket(byte[] payload, int len) {
  logDebug("Packet received: " + len + " bytes");
  if (len <= 0) {
    return;
  }

  String payloadText = new String(payload, 0, min(len, 128));
  String requestId = "unknown";
  String firmwareInfo = "unknown";
  int nl = payloadText.indexOf('\n');
  if (nl >= 0) {
    String header = payloadText.substring(0, nl);
    if (header.startsWith("RID=")) {
      requestId = header.substring(4);
      println("Request ID: " + requestId);
    }
  }

  int metadataEnd = nl >= 0 ? payloadText.indexOf('\n', nl + 1) : -1;
  int generationEnd = metadataEnd >= 0 ? payloadText.indexOf('\n', metadataEnd + 1) : -1;
  int midiMetadataEnd = generationEnd >= 0 ? payloadText.indexOf('\n', generationEnd + 1) : -1;
  int baseMetadataEnd = midiMetadataEnd >= 0 ? payloadText.indexOf('\n', midiMetadataEnd + 1) : -1;
  if (metadataEnd >= 0) {
    String firmwareLine = payloadText.substring(nl + 1, metadataEnd);
    if (firmwareLine.startsWith("FW=")) {
      firmwareInfo = firmwareLine.substring(3);
      println("Spresense firmware: " + firmwareInfo);
    }
  }

  if (generationEnd >= 0) {
    String generationLine = payloadText.substring(metadataEnd + 1, generationEnd);
    if (generationLine.startsWith("GEN=")) {
      println("Spresense generation: " + generationLine.substring(4));
    }
  }

  if (baseMetadataEnd >= 0) {
    String baseLine = payloadText.substring(generationEnd + 1, midiMetadataEnd);
    if (baseLine.startsWith("BASE=")) {
      println("Spresense base MIDI: " + baseLine.substring(5));
    }
  }

  if (requestId.equals("TEXT")) {
    String errorText = new String(payload, 0, len).trim();
    println("Spresense response: " + errorText);
    return;
  }

  int midiOffset = findMidiHeader(payload);
  if (midiOffset < 0) {
    logDebug("MIDI payload has no MThd header for request " + requestId);
    return;
  }

  byte[] midiBytes = new byte[max(0, len - midiOffset)];
  for (int i = midiOffset; i < len; i++) {
    midiBytes[i - midiOffset] = payload[i];
  }

  lastMidiArrivalMs = millis();
  println("MIDI packet received: " + midiBytes.length + " bytes for request " + requestId + " firmware=" + firmwareInfo);
  SongEnvelope song = new SongEnvelope(requestId, "powerful", "4/4", 120, "A0/B0/C0", midiBytes, "incoming");
  if (playbackQueue.size() >= MAX_QUEUE) {
    println("Queue full; dropping response " + requestId);
    return;
  }
  playbackQueue.add(song);
  logDebug("MIDI queued: " + midiBytes.length + " bytes queue=" + playbackQueue.size());
  startNextQueuedSong();
}

int findMidiHeader(byte[] payload) {
  for (int i = 0; i + 4 <= payload.length; i++) {
    if (payload[i] == 'M' && payload[i + 1] == 'T' && payload[i + 2] == 'h' && payload[i + 3] == 'd') {
      return i;
    }
  }
  return -1;
}

void startNextQueuedSong() {
  if (currentSong != null || playbackQueue.size() == 0) {
    return;
  }

  SongEnvelope song = playbackQueue.remove(0);
  try {
    String midiError = inspectMidiBytes(song.midiBytes, song.requestId);
    if (midiError.length() > 0) {
      println("MIDI structure error for " + song.requestId + ": " + midiError);
    }
    Sequence sequence = MidiSystem.getSequence(new ByteArrayInputStream(song.midiBytes));
    inspectSequence(sequence, song.requestId);
    midiSequencer.stop();
    midiSequencer.setSequence(sequence);
    activeSequence = sequence;
    midiSequencer.setTickPosition(0);
    midiSequencer.start();
    currentSong = song;
    logDebug("Playback started: " + song.requestId + " ticks=" + sequence.getTickLength());
  } catch (Exception e) {
    logDebug("MIDI playback failed for " + song.requestId + ": " + e.getMessage());
    e.printStackTrace();
    currentSong = null;
    activeSequence = null;
  }
}

String inspectMidiBytes(byte[] data, String requestId) {
  if (data == null || data.length < 14) {
    println("MIDI bytes invalid: " + requestId + " len=" + (data == null ? -1 : data.length));
    return "too short";
  }
  println("MIDI header " + requestId + ": " + hexByte(data[0]) + " " + hexByte(data[1]) + " " + hexByte(data[2]) + " " + hexByte(data[3]) +
    " format=" + readU16BE(data, 8) + " tracks=" + readU16BE(data, 10) + " division=" + readU16BE(data, 12));
  if (data[0] != 'M' || data[1] != 'T' || data[2] != 'h' || data[3] != 'd') {
    return "missing MThd";
  }
  int headerLength = readU32BE(data, 4);
  if (headerLength < 6 || 8 + headerLength > data.length) {
    return "invalid MThd length=" + headerLength;
  }
  int position = 14;
  int declaredTracks = readU16BE(data, 10);
  for (int track = 0; track < declaredTracks && position + 8 <= data.length; track++) {
    if (data[position] != 'M' || data[position + 1] != 'T' || data[position + 2] != 'r' || data[position + 3] != 'k') {
      return "track=" + track + " offset=" + position + " missing MTrk";
    }
    int trackLength = readU32BE(data, position + 4);
    println("MIDI track " + track + ": offset=" + position + " length=" + trackLength);
    int trackDataStart = position + 8;
    int trackEnd = trackDataStart + trackLength;
    if (trackLength < 4 || trackEnd < trackDataStart || trackEnd > data.length) {
      return "track=" + track + " offset=" + position + " length exceeds payload";
    }
    String eventError = inspectMidiTrack(data, track, trackDataStart, trackEnd);
    if (eventError.length() > 0) {
      return eventError;
    }
    position = trackEnd;
  }
  println("MIDI end offset=" + position + " actual=" + data.length);
  if (position != data.length) {
    return "track table ends at " + position + " but payload is " + data.length;
  }
  return "";
}

String inspectMidiTrack(byte[] data, int track, int start, int end) {
  int position = start;
  int event = 0;
  int runningStatus = -1;
  boolean sawEot = false;
  while (position < end) {
    long deltaResult = readMidiVlq(data, position, end);
    if (deltaResult < 0) return "track=" + track + " event=" + event + " invalid delta VLQ at " + position;
    position = (int)(deltaResult >>> 32);
    int statusPosition = position;
    if (position >= end) return "track=" + track + " event=" + event + " missing status at " + position;
    int status = data[position] & 0xFF;
    if (status < 0x80) {
      if (runningStatus < 0) return "track=" + track + " event=" + event + " running status missing at " + statusPosition;
      status = runningStatus;
    } else {
      position++;
      if (status < 0xF0) runningStatus = status;
    }

    if (status == 0xFF) {
      if (position >= end) return "track=" + track + " event=" + event + " missing meta type";
      int metaType = data[position++] & 0xFF;
      long lengthResult = readMidiVlq(data, position, end);
      if (lengthResult < 0) return "track=" + track + " event=" + event + " invalid meta length";
      int lengthPosition = (int)(lengthResult >>> 32);
      int metaLength = (int)lengthResult;
      position = lengthPosition;
      if (position + metaLength > end) return "track=" + track + " event=" + event + " meta overrun type=" + hex(metaType, 2);
      position += metaLength;
      if (metaType == 0x2F) sawEot = true;
    } else if (status == 0xF0 || status == 0xF7) {
      long lengthResult = readMidiVlq(data, position, end);
      if (lengthResult < 0) return "track=" + track + " event=" + event + " invalid sysex length";
      int lengthPosition = (int)(lengthResult >>> 32);
      int sysexLength = (int)lengthResult;
      position = lengthPosition;
      if (position + sysexLength > end) return "track=" + track + " event=" + event + " sysex overrun";
      position += sysexLength;
    } else {
      int command = status & 0xF0;
      int bytes = (command == 0xC0 || command == 0xD0) ? 1 : 2;
      if (position + bytes > end) return "track=" + track + " event=" + event + " channel event overrun status=" + hex(status, 2);
      position += bytes;
    }
    event++;
  }
  if (!sawEot) return "track=" + track + " has no EOT meta event";
  return "";
}

long readMidiVlq(byte[] data, int start, int end) {
  int position = start;
  int value = 0;
  int count = 0;
  while (position < end && count < 4) {
    int current = data[position++] & 0xFF;
    value = (value << 7) | (current & 0x7F);
    count++;
    if ((current & 0x80) == 0) {
      return ((long)position << 32) | (value & 0xFFFFFFFFL);
    }
  }
  return -1;
}

String hexByte(byte value) {
  String text = hex(value & 0xFF, 2);
  return text;
}

int readU16BE(byte[] data, int offset) {
  return ((data[offset] & 0xFF) << 8) | (data[offset + 1] & 0xFF);
}

void inspectSequence(Sequence sequence, String requestId) {
  int melodyNotes = 0;
  int chordNotes = 0;
  int drumNotes = 0;
  int programChanges = 0;

  Track[] tracks = sequence.getTracks();
  for (int t = 0; t < tracks.length; t++) {
    Track track = tracks[t];
    for (int i = 0; i < track.size(); i++) {
      MidiMessage message = track.get(i).getMessage();
      if (!(message instanceof ShortMessage)) {
        continue;
      }
      ShortMessage shortMessage = (ShortMessage)message;
      int command = shortMessage.getCommand();
      int channel = shortMessage.getChannel();
      if (command == ShortMessage.PROGRAM_CHANGE) {
        programChanges++;
      }
      if (command == ShortMessage.NOTE_ON && shortMessage.getData2() > 0) {
        if (channel == 9) {
          drumNotes++;
        } else if (channel == 1) {
          chordNotes++;
        } else {
          melodyNotes++;
        }
      }
    }
  }

  logDebug("MIDI inspect " + requestId + ": tracks=" + tracks.length +
    " melody=" + melodyNotes + " chords=" + chordNotes +
    " drums=" + drumNotes + " programs=" + programChanges +
    " ticks=" + sequence.getTickLength());
}

