#include <Arduino.h>
#include "USB.h"
#include "USBMIDI.h"

// =====================================================
// USB MIDI
// =====================================================

USBMIDI MIDI("ESP32-S3 Sequencer");

// =====================================================
// LAUNCHPAD CONFIGURATION
// =====================================================

#define LP_LED_CHANNEL 1

#define COLOR_OFF     0
#define COLOR_ON      21
#define COLOR_PAGE    45

#define LEFT_ARROW_CC 93

#define BEAT_FLASH_MS 40

// 8 x 8 pads
bool padState[8][8];

// =====================================================
// SEQUENCER STATES (future use)
// =====================================================

bool playing = false;

uint32_t midiTicks = 0;

uint8_t currentPage = 0;

uint16_t flashDuration = 40;

bool beatLedActive = false;
uint32_t beatLedStart = 0;

// =====================================================
// MIDI OUTPUT
// =====================================================

void sendMidi3(uint8_t status,
               uint8_t data1,
               uint8_t data2) {

  MIDI.write(status);
  MIDI.write(data1);
  MIDI.write(data2);
}

// =====================================================
// LAUNCHPAD LED CONTROL
// =====================================================

// Static LED color on channel 1
void setPadLED(uint8_t note, uint8_t color) {

  sendMidi3(
    0x90,
    note,
    color
  );
}

// Control Change LED
void setButtonLED(uint8_t cc, uint8_t color) {

  sendMidi3(
    0xB0,
    cc,
    color
  );
}

// =====================================================
// INITIALIZE LAUNCHPAD
// =====================================================

void sendSysEx(const uint8_t* data, size_t length) {

  for (size_t i = 0; i < length; i++) {
    MIDI.write(data[i]);
  }
}

void launchpadHandshake() {

  const uint8_t programmerMode[] = {
    0xF0,
    0x00, 0x20, 0x29,
    0x02, 0x0E,
    0x0E,
    0x01,
    0xF7
  };

  sendSysEx(programmerMode, sizeof(programmerMode));

  Serial.println("Launchpad: Programmer Mode requested");
}

void initializeLaunchpad() {
  // Turn off all 64 pads
  for (int row = 0; row < 8; row++) {
    for (int col = 0; col < 8; col++) {
      uint8_t note = (8 - row) * 10 + col + 1;
      padState[row][col] = false;
      setPadLED(note, COLOR_OFF);
    }
  }

  // Left arrow ON
  setButtonLED(LEFT_ARROW_CC, COLOR_PAGE);
  Serial.println("Launchpad initialized");
}

// =====================================================
// PAD MANAGEMENT
// =====================================================

void processPad(uint8_t note, uint8_t velocity) {

  if (velocity == 0) return;

  // Programmer layout:
  // Top row:    81 - 88
  // Bottom row: 11 - 18

  uint8_t rowNumber = note / 10;
  uint8_t colNumber = note % 10;

  if (rowNumber < 1 || rowNumber > 8) return;
  if (colNumber < 1 || colNumber > 8) return;

  uint8_t row = 8 - rowNumber;
  uint8_t col = colNumber - 1;

  padState[row][col] = !padState[row][col];

  setPadLED(
    note,
    padState[row][col] ? COLOR_ON : COLOR_OFF
  );

  Serial.printf(
    "PAD: note=%d row=%d col=%d state=%d\n",
    note,
    row,
    col,
    padState[row][col]
  );
}

// =====================================================
// MIDI EVENTS
// =====================================================

void processMidiPacket(midiEventPacket_t &packet) {

  uint8_t cin = MIDI_EP_HEADER_CIN_GET(packet.header);

  uint8_t status = packet.byte1;
  uint8_t data1 = packet.byte2;
  uint8_t data2 = packet.byte3;

  // -------------------------
  // NOTE ON
  // -------------------------

  if (cin == MIDI_CIN_NOTE_ON) {

    processPad(data1, data2);

    return;
  }

  // -------------------------
  // CONTROL CHANGE
  // -------------------------

  if (cin == MIDI_CIN_CONTROL_CHANGE) {

    Serial.printf(
      "CC: %d = %d\n",
      data1,
      data2
    );

    return;
  }

  // -------------------------
  // MIDI REALTIME
  // -------------------------

  if (cin == MIDI_CIN_1BYTE_DATA) {

    switch (status) {

      case 0xFA: // START

        playing = true;
        midiTicks = 0;

        // Flash immédiat
        digitalWrite(LED_BUILTIN, HIGH);
        beatLedActive = true;
        beatLedStart = millis();

        Serial.println("MIDI START");
        break;

      case 0xFB: // CONTINUE

        playing = true;

        Serial.println("MIDI CONTINUE");
        break;

      case 0xFC: // STOP

        playing = false;
        digitalWrite(LED_BUILTIN, LOW);
        beatLedActive = false;
        Serial.println("MIDI STOP");
        break;

      case 0xF8:

  if (playing) {

    midiTicks++;

    // Une noire = 24 ticks MIDI
    if (midiTicks % 24 == 0) {

      digitalWrite(LED_BUILTIN, HIGH);

      beatLedActive = true;
      beatLedStart = millis();
    }
  }

  break;
    }
  }
}

void updateBeatLED() {

  if (beatLedActive &&
      millis() - beatLedStart >= BEAT_FLASH_MS) {

    digitalWrite(LED_BUILTIN, LOW);

    beatLedActive = false;
  }
}

// =====================================================
// SETUP
// =====================================================

void setup() {

  Serial.begin(115200);

  delay(500);

  pinMode(LED_BUILTIN, OUTPUT);
  digitalWrite(LED_BUILTIN, LOW);
  
  Serial.println();
  Serial.println("ESP32-S3 MIDI SEQUENCER");
  Serial.println("----------------------");

  MIDI.begin();

  USB.begin();

  delay(500);


  launchpadHandshake();

  delay(100);

  initializeLaunchpad();
  Serial.println("USB MIDI READY");
}

// =====================================================
// LOOP
// =====================================================

void loop() {

  midiEventPacket_t packet;

  while (MIDI.readPacket(&packet)) {
    processMidiPacket(packet);
  }

  updateBeatLED();
}