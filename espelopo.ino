#include <Arduino.h>

#if ARDUINO_USB_MODE
#warning This sketch should be used when USB is in OTG mode
void setup() {}
void loop() {}
#else

#include "USB.h"
#include "USBMIDI.h"
USBMIDI MIDI;
// Paramètres du séquenceur
const uint16_t BPM = 120;
const uint32_t BEAT_MS = 60000UL / BPM;
// MIDI
const uint8_t NOTE_C4 = 56;
const uint8_t VELOCITY = 100;
const uint8_t CHANNEL = 0;
// Durée de la note
const uint16_t NOTE_DURATION_MS = 100;
// Timing
uint32_t lastBeat = 0;
uint32_t noteOffTime = 0;
bool notePlaying = false;
// Clock MIDI : 24 impulsions par noire
uint32_t lastClock = 0;
const uint32_t CLOCK_INTERVAL_US = 60000000UL / (BPM * 24UL);

void sendClock() {
  // MIDI Timing Clock = 0xF8
  MIDI.write(0xF8);
}

void sendNoteOn() {
  MIDI.write(0x90 | CHANNEL);
  MIDI.write(NOTE_C4);
  MIDI.write(VELOCITY);
}

void sendNoteOff() {
  MIDI.write(0x80 | CHANNEL);
  MIDI.write(NOTE_C4);
  MIDI.write(0);
}

void setup() {

  USB.productName("ESPELOPO");
  USB.manufacturerName("ProfGra");

  Serial.begin(115200);
  MIDI.begin();
  USB.begin();

  lastBeat = millis();
  lastClock = micros();
  // Première note immédiatement
  sendNoteOn();
  notePlaying = true;
  noteOffTime = millis() + NOTE_DURATION_MS;
}

void loop() {
  uint32_t nowMs = millis();
  uint32_t nowUs = micros();
  // 1. Génération de l'horloge MIDI
  if ((int32_t)(nowUs - lastClock) >= (int32_t)CLOCK_INTERVAL_US) {
    lastClock += CLOCK_INTERVAL_US;
    sendClock();
  }
  // 2. Séquenceur : une note par noire
  if ((uint32_t)(nowMs - lastBeat) >= BEAT_MS) {
    lastBeat += BEAT_MS;
    sendNoteOn();
    notePlaying = true;
    noteOffTime = nowMs + NOTE_DURATION_MS;
  }
  // 3. Extinction de la note
  if (notePlaying && (int32_t)(nowMs - noteOffTime) >= 0) {
    sendNoteOff();
    notePlaying = false;
  }
  // 4. Réception du MIDI USB
  midiEventPacket_t packet;
  while (MIDI.readPacket(&packet)) {
    // On ignore les événements non MIDI classiques
    uint8_t cin = MIDI_EP_HEADER_CIN_GET(packet.header);
    switch (cin) {
      case 0x2:
        MIDI.write(packet.byte1); 
        MIDI.write(packet.byte2);
        break;
      case 0x3:
        MIDI.write(packet.byte1);
        MIDI.write(packet.byte2);
        MIDI.write(packet.byte3);
        break;
      case 0x4:
        MIDI.write(packet.byte1);
        MIDI.write(packet.byte2);
        MIDI.write(packet.byte3);
        break;
      case 0x5:
        MIDI.write(packet.byte1);
        break;
      case 0x6:
        MIDI.write(packet.byte1);
        MIDI.write(packet.byte2);
        break;
      case 0x7:
        MIDI.write(packet.byte1);
        MIDI.write(packet.byte2);
        MIDI.write(packet.byte3);
        break;
      case 0xF:
        MIDI.write(packet.byte1);
        break;
      }
    }
  }

#endif /* ARDUINO_USB_MODE */