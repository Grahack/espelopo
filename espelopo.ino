#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <LittleFS.h>
#include <Wire.h>
#include <Arduino_GFX_Library.h>
#include "USB.h"
#include "USBMIDI.h"
#include "TCA9554.h"

bool has_LCD = false;  // set to true if haz LCD, see setup()
bool LPP_ok  = false;  // set to true if left page pressed

// =====================================================
// LAUNCHPAD CONFIGURATION
// =====================================================

#define CHANNEL_LPP_LEDS 0  // which is 1 for humans
#define CHANNEL_M8 9  // which is 10

#define LEFT_ARROW_CC  91
#define RIGHT_ARROW_CC 92

#define COLOR_OFF          0
#define COLOR_LENGTH_1    67
#define COLOR_LENGTH_2    53
#define COLOR_ON          13
#define COLOR_PLAYHEAD    17
#define COLOR_PLAY_ACTIVE  5
#define COLOR_PAGE_ACTIVE   17
#define COLOR_PAGE_INACTIVE  2

#define BEAT_FLASH_MS 40

// 8 x 8 pads
bool padState[8][8];

// =====================================================
// SEQUENCER DEFs
// =====================================================

#define NUM_TRACKS 4
#define NUM_STEPS 32

#define MIDI_CHANNEL 10

#define CLOCK_PER_BEAT 24

#define NOTE_DURATION_MS 80

#define HANDSHAKE_INTERVAL 2000
#define LED_SEND_INTERVAL_US 200

// =====================================================
// SCREEN THINGS
// =====================================================

#define GFX_BL 6

#define SPI_MISO 2
#define SPI_MOSI 1
#define SPI_SCLK 5

#define LCD_CS -1
#define LCD_DC 3
#define LCD_RST -1
#define LCD_HOR_RES 320
#define LCD_VER_RES 480

#define LCD_BRIGHTNESS 255  // 0 à 255

Arduino_DataBus* bus = new Arduino_ESP32SPI(LCD_DC, LCD_CS,
                                            SPI_SCLK, SPI_MOSI, SPI_MISO);

Arduino_GFX* gfx = new Arduino_ST7796(
  bus, LCD_RST, 0 /* rotation */, true /* IPS */, LCD_HOR_RES, LCD_VER_RES);

// =====================================================
// SEQUENCER STATES
// =====================================================

USBMIDI MIDI;

uint32_t lastHandshakeMillis = 0;

uint8_t clockPerStep = 6;
bool playing = false;
uint32_t midiTicks = 0;
uint8_t currentPage = 0;

bool beatLedActive = false;
uint32_t beatLedStart = 0;

uint8_t swingAmount = 0;
uint32_t lastClockMicros = 0;
float clockPeriodMicros = 20833.0f;
bool swingPending = false;
uint32_t swingTriggerMicros = 0;

struct Track {
  bool steps[NUM_STEPS];
  uint8_t length;
  uint8_t position;
  uint8_t note;
  uint8_t velo;
  bool noteActive;
  uint32_t noteStart;
  int8_t playhead;
};

Track tracks[NUM_TRACKS] = {
  {{false}, 16, 0, 7, 100, false, 0, -1}, // Hi-hat
  {{false}, 16, 0, 3, 100, false, 0, -1}, // Snare
  {{false}, 16, 0, 3,  50, false, 0, -1}, // Snare (ghost)
  {{false}, 16, 0, 1, 100, false, 0, -1}  // Kick
};

int8_t previousPosition[NUM_TRACKS] = {-1, -1, -1, -1};

uint32_t lastLedSendMicros = 0;
bool pendingPadLED[128] = {false};
uint8_t pendingPadColor[128] = {0};
bool pendingButtonLED[128] = {false};
uint8_t pendingButtonColor[128] = {0};

// =====================================================
// STORAGE
// =====================================================

#define PRESET_SIZE 22
#define MAX_PRESETS 127  // from 1 to 127

class PresetStorage {

public:

  bool begin() {
    if (!LittleFS.begin(false)) {
      Serial.println("Erreur dans begin (LittleFS)");
      return false;
      // Replace the line above by the ones below
      // if you want to format the FS when there is an error
      // if (!LittleFS.begin(true)) {
      //   Serial.println("Erreur begin LittleFS");
      //   return false;
      // } else {
      //   Serial.println("Formattage LittleFS");
      //   return true;
      // }
    }
    if (!LittleFS.exists("/presets")) {
      if (!LittleFS.mkdir("/presets"))
        return false;
    }
    if (!LittleFS.exists("/presets/count.dat")) {
      File f = LittleFS.open("/presets/count.dat", "w");
      if (!f) return false;
      uint8_t zero = 0;
      bool ok = f.write(&zero, 1) == 1;
      f.close();
      if (!ok) return false;
    }
    return true;
  }

  uint8_t count() {
    File f = LittleFS.open("/presets/count.dat", "r");
    if (!f) return 0;
    uint8_t n = 0;
    if (f.read(&n, 1) != 1)
      n = 0;
    f.close();
    return n;
  }

  void filename(uint8_t index, char* name) {
    sprintf(name, "/presets/%03u.dat", index);
  }

  void encode(
    const Track tracks[NUM_TRACKS],
    uint8_t swing,
    uint8_t ticks,
    uint8_t* buffer
  ) {
    memset(buffer, 0, PRESET_SIZE);

    uint16_t pos = 0;

    // Steps : 128 bits = 16 octets
    for (int t = 0; t < NUM_TRACKS; t++) {
      for (int s = 0; s < 32; s++) {
        if (tracks[t].steps[s])
          buffer[pos / 8] |= (1 << (pos % 8));

        pos++;
      }
    }

    // Length : 4 octets
    for (int t = 0; t < NUM_TRACKS; t++) {
      buffer[16 + t] = tracks[t].length;
    }

    buffer[20] = swing;
    buffer[21] = ticks;
  }

  bool decode(
    const uint8_t* buffer,
    Track tracks[NUM_TRACKS],
    uint8_t* swing,
    uint8_t* ticks
  ) {
    uint16_t pos = 0;

    // Steps
    for (int t = 0; t < NUM_TRACKS; t++) {
      for (int s = 0; s < 32; s++) {
        tracks[t].steps[s] =
          (buffer[pos / 8] >> (pos % 8)) & 1;
        pos++;
      }
    }

    // Length
    for (int t = 0; t < NUM_TRACKS; t++) {
      uint8_t length = buffer[16 + t];

      if (length < 1 || length > 32)
        return false;

      tracks[t].length = length;
    }

    *swing = buffer[20];
    *ticks = buffer[21];

    // Réinitialisation des états de lecture
    for (int t = 0; t < NUM_TRACKS; t++) {
      tracks[t].position = 0;
      tracks[t].noteActive = false;
      tracks[t].noteStart = 0;
      tracks[t].playhead = -1;
    }
    return true;
  }

  bool save(
    uint8_t index,  // 0 is for saving after the last preset
    const Track tracks[NUM_TRACKS],
    uint8_t swing,
    uint8_t ticks
  ) {
    if (index > MAX_PRESETS) {
      Serial.printf("Preset index out of range %d\n", index);
      return false;
    }

    uint8_t presets_count = count();

    if (index > presets_count + 1) {
      Serial.printf("Preset too high (%d > %d + 1)\n", index, presets_count);
      return false;
    }
    if (index == 0)
      index = presets_count + 1;

    // Vérification des données
    for (int t = 0; t < NUM_TRACKS; t++) {
      if (tracks[t].length < 1 || tracks[t].length > 32)
        return false;
    }

    uint8_t buffer[PRESET_SIZE];

    encode(tracks, swing, ticks, buffer);

    char name[32];
    filename(index, name);

    // Ecriture du preset
    File f = LittleFS.open(name, "w");
    if (!f) {
      Serial.println("Could not open the preset file");
      return false;
    }
    bool ok = f.write(buffer, PRESET_SIZE) == PRESET_SIZE;
    f.close();

    if (!ok) {
      Serial.println("Preset file write didn't go well");
      return false;
    }

    // Mise à jour du compteur après écriture
    if (index == presets_count + 1) {
      File c = LittleFS.open("/presets/count.dat", "w");
      if (!c) {
        Serial.println("Could not open the count file");
        return false;
      }

      uint8_t newCount = index;
      ok = c.write(&newCount, 1) == 1;
      c.close();

      if (!ok) {
        Serial.println("Count file write didn't go well");
      }
      return ok;
    }
  }

  bool load(
    uint8_t index,  // 0 is for loading the last preset in the files
    Track tracks[NUM_TRACKS],
    uint8_t* swing,
    uint8_t* ticks
  ) {
    uint8_t presets_count = count();

    if (index > presets_count) {
      Serial.println("Preset index out of range");
      return false;
    }
    if (index == 0)
      index = presets_count;
    char name[32];
    filename(index, name);
    File f = LittleFS.open(name, "r");
    if (!f) return false;
    if (f.size() != PRESET_SIZE) {
      f.close();
      return false;
    }

    uint8_t buffer[PRESET_SIZE];
    bool ok = f.read(buffer, PRESET_SIZE) == PRESET_SIZE;
    f.close();
    if (!ok) return false;

    return decode(buffer, tracks, swing, ticks);
  }
};

PresetStorage presets;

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

void setPadLED(uint8_t note, uint8_t color) {
  if (note > 127) return;
  pendingPadColor[note] = color;
  pendingPadLED[note] = true;
}

void setButtonLED(uint8_t cc, uint8_t color) {
  if (cc > 127) return;
  pendingButtonColor[cc] = color;
  pendingButtonLED[cc] = true;
}

void updatePageLEDs() {
  setButtonLED(LEFT_ARROW_CC,
               currentPage == 0 ? COLOR_PAGE_ACTIVE : COLOR_PAGE_INACTIVE);
  setButtonLED(RIGHT_ARROW_CC,
               currentPage == 1 ? COLOR_PAGE_ACTIVE : COLOR_PAGE_INACTIVE);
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

  setButtonLED(LEFT_ARROW_CC, COLOR_PAGE_ACTIVE);
  setButtonLED(RIGHT_ARROW_CC, COLOR_PAGE_INACTIVE);
  Serial.println("Launchpad initialized");
}

void triggerTrack(uint8_t index) {
  Track &t = tracks[index];
  if (!t.steps[t.position]) return;
  sendMidi3(
    0x90 + CHANNEL_M8,
    t.note,
    t.velo
  );

  t.noteActive = true;
  t.noteStart = millis();
}

// Convertit un instrument et un pas en note MIDI Launchpad
uint8_t getPadNote(uint8_t instrument, uint8_t step) {
  uint8_t spp = (clockPerStep == 8) ? 12 : 16;
  uint8_t localStep = step % spp;
  uint8_t row;
  uint8_t col;
  if (clockPerStep == 8) {
    row = instrument + (localStep / 6) * 4;
    col = (localStep % 6);
    if (col >= 3) col++;
  } else {
    row = instrument + (localStep / 8) * 4;
    col = localStep % 8;
  }
  return (8 - row) * 10 + col + 1;
}


uint8_t getPadColor(uint8_t instrument, uint8_t step) {
  Track &t = tracks[instrument];

  // Tête de lecture prioritaire
  if (t.playhead == step) {
    return t.steps[step] ? COLOR_PLAY_ACTIVE : COLOR_PLAYHEAD;
  }


  // Pas vide mais compris dans la longueur
  if (step < t.length) {
    // Pas programmé
    if (t.steps[step]) {
      return COLOR_ON;
    }
    uint32_t spp = (clockPerStep == 8)? 12 : 16;
    return (step % spp) < (spp / 2) ? COLOR_LENGTH_1 : COLOR_LENGTH_2;
  }

  // Hors longueur
  return COLOR_OFF;
}

void clearUnusedColumns() {
  if (clockPerStep != 8) return;
  for (int row = 0; row < 8; row++) {
    // Colonne 4
    uint8_t note4 = (8 - row) * 10 + 4;
    // Colonne 8
    uint8_t note8 = (8 - row) * 10 + 8;
    setPadLED(note4, COLOR_OFF);
    setPadLED(note8, COLOR_OFF);
  }
}

void refreshTrackLED(uint8_t instrument, uint8_t step) {
  uint32_t spp = (clockPerStep == 8)? 12 : 16;
  if (step / spp != currentPage) return;
  uint8_t note = getPadNote(instrument, step);
  setPadLED(note, getPadColor(instrument, step));
}

void refreshAllTrackLEDs() {
  uint32_t spp = (clockPerStep == 8)? 12 : 16;
  for (int instrument = 0; instrument < NUM_TRACKS; instrument++) {
    for (int step = currentPage * spp;
         step < currentPage * spp + spp;
         step++) {
      refreshTrackLED(instrument, step);
    }
  }
  clearUnusedColumns();
}

void updateClockPeriod() {
  uint32_t now = micros();
  if (lastClockMicros != 0) {
    uint32_t interval = now - lastClockMicros;
    // Filtre pour éviter les valeurs aberrantes
    if (interval > 1000 && interval < 1000000) {
      clockPeriodMicros =
        clockPeriodMicros * 0.75f +
        interval * 0.25f;
    }
  }
  lastClockMicros = now;
}

uint32_t getSwingDelay() {
  // Durée d'une double croche
  float sixteenthDuration = clockPeriodMicros * clockPerStep;
  // Position de la double croche swingée :
  // 50 % = droit
  // 66,667 % = triolet
  float swingRatio = 0.5f +
                     (swingAmount / 127.0f) * (1.0f / 3.0f);
  // Retard par rapport à la position droite
  float delay = sixteenthDuration * (swingRatio - 0.5f);
  return (uint32_t)delay;
}

void advanceSequencer() {
  for (int i = 0; i < NUM_TRACKS; i++) {
    Track &t = tracks[i];
    // Mémoriser l'ancienne position
    int8_t oldPosition = t.playhead;
    // Déclencher le pas courant
    triggerTrack(i);
    // La tête de lecture suit le pas déclenché
    t.playhead = t.position;
    // Restaurer l'apparence de l'ancien pas
    if (oldPosition >= 0) {
      refreshTrackLED(i, oldPosition);
    }
    // Afficher le nouveau pas
    refreshTrackLED(i, t.playhead);
    // Avancer
    t.position++;
    if (t.position >= t.length) {
      t.position = 0;
    }
  }
}

void scheduleSequencerStep() {
  // Une double croche sur deux est décalée
  bool offbeat = (midiTicks / clockPerStep) % 2 == 1;

  if (swingAmount == 0 || !offbeat) {
    advanceSequencer();
  } else {
    swingPending = true;
    swingTriggerMicros = micros() + getSwingDelay();
  }
}

void updateSwing() {
  if (!swingPending) return;
  if ((int32_t)(micros() - swingTriggerMicros) >= 0) {
    swingPending = false;
    advanceSequencer();
  }
}

void updateNotes() {
  for (int i = 0; i < NUM_TRACKS; i++) {
    Track &t = tracks[i];
    if (t.noteActive &&
        millis() - t.noteStart >= NOTE_DURATION_MS) {
      sendMidi3(
        0x80 + CHANNEL_M8,
        t.note,
        0
      );
      t.noteActive = false;
    }
  }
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

  // Identification de l'instrument
  uint8_t instrument = row % 4;

  // Première ou deuxième moitié de la page
  uint8_t stepsPerRow = (clockPerStep == 8) ? 6 : 8;
  uint8_t half = (row >= 4) ? stepsPerRow : 0;

  if (clockPerStep == 8) {
    // Colonnes physiques 4 et 8 inutilisées
    if (col == 3 || col == 7) return;
    // Conversion colonne physique -> step logique
    if (col > 3) col--;
  }
  uint8_t step = currentPage * (stepsPerRow * 2) + half + col;

  // Inversion de l'état
  tracks[instrument].steps[step] =
    !tracks[instrument].steps[step];

  refreshTrackLED(instrument, step);

  Serial.printf(
    "Track %d | Step %d | State %d\n",
    instrument,
    step + 1,
    tracks[instrument].steps[step]
  );
}

void changePage(uint8_t page) {
  if (page > 1) return;
  currentPage = page;
  refreshAllTrackLEDs();
  updatePageLEDs();
  Serial.printf("PAGE %d\n", currentPage + 1);
}

void fillRandom(bool tableau[NUM_STEPS], uint8_t proportion) {
    for (int i = 0; i < NUM_STEPS; i++) {
        tableau[i] = (random(127) < proportion);
    }
}

// =====================================================
// MIDI EVENTS
// =====================================================

void processCC(uint8_t cc, uint8_t value) {
  switch (cc) {
    case 91:
      if (value > 0) {
        changePage(0);
        LPP_ok = true;  // prevents sending handshake continuously
      }
      break;

    case 92:
      if (value > 0) {
        changePage(1);
      }
      break;

    case 1:
    case 2:
    case 3:
    case 4: {
      uint8_t index = cc - 1;
      uint8_t stepsNum = (clockPerStep == 8) ? 24 : 32;
      uint8_t newLength = constrain(value, 1, stepsNum);
      tracks[index].length = newLength;
      tracks[index].position %= newLength;

      uint8_t spp = (clockPerStep == 8) ? 12 : 16;
      // Rafraîchir les LED de cette piste
      for (int step = currentPage * spp;
          step < currentPage * spp + spp;
          step++) {
        refreshTrackLED(index, step);
      }

      Serial.printf(
        "Track %d length = %d\n", cc, tracks[index].length
      );
      break;
    }

    case 5:
      swingAmount = value;
      Serial.printf("Swing = %d\n", swingAmount);
      break;

    case 6:
      if (value == 6 || value == 8) {
        clockPerStep = value;
        refreshAllTrackLEDs();
        Serial.printf("Step ticks = %d\n", clockPerStep);
      } else {
        Serial.printf("Invalid step ticks (%d)\n", value);
      }
      break;

    case 7:
    case 8:
    case 9:
    case 10:
      fillRandom(tracks[cc - 7].steps, value);
      refreshAllTrackLEDs();
      Serial.printf("Randomized track %d\n", cc - 7);
      break;

    case 11:
    case 12:
    case 13:
    case 14: {
      Track &t = tracks[cc - 11];
      permutation_circulaire(t.steps, t.length, value-64, sizeof(t.steps[0]));
      refreshAllTrackLEDs();
      Serial.printf("Rotated track %d of %d steps\n", cc - 11, value);
      break;
    }
    case 15:
      for (int i = 0; i < 4; i++) {
        Track &t = tracks[i];
        permutation_circulaire(t.steps, t.length, value-64, sizeof(t.steps[0]));
      }
      refreshAllTrackLEDs();
      Serial.printf("Rotated all tracks of %d steps\n", value);
      break;

    case 20:
      // switch off all the notes
      for (int i = 0; i < NUM_TRACKS; i++) {
        Track &t = tracks[i];

        if (t.noteActive) {
          sendMidi3(0x80 + CHANNEL_M8, t.note, 0);
          t.noteActive = false;
        }
      }
      // actual loading
      if (presets.load(value, tracks, &swingAmount, &clockPerStep)) {
        refreshAllTrackLEDs();
        Serial.printf("Loaded preset %d\n",
                      value == 0 ? presets.count() : value);
      } else {
        Serial.println("Preset load error");
      }
      break;

    case 21:
      if (presets.save(value, tracks, swingAmount, clockPerStep)) {
        Serial.printf("Saved to preset %d\n",
                      value == 0 ? presets.count() : value);
      } else {
        Serial.println("Preset save error");
      }
      break;
  }
}

void processClock() {
  if (!playing) return;
  updateClockPeriod();
  midiTicks++;

  // Flash sur chaque noire
  if (midiTicks % CLOCK_PER_BEAT == 0) {
    beatLedActive = true;
    beatLedStart = millis();
    if (has_LCD) {
      ledcWrite(GFX_BL, LCD_BRIGHTNESS);
    } else {
      digitalWrite(LED_BUILTIN, HIGH);
    }
  }

  // Avancement sur chaque step
  if (midiTicks % clockPerStep == 0) {
    scheduleSequencerStep();
  }
}

void midiStart() {
  playing = true;
  midiTicks = 0;
  lastClockMicros = 0;
  swingPending = false;
  for (int i = 0; i < NUM_TRACKS; i++) {
    tracks[i].position = 0;
    tracks[i].playhead = -1;
  }

  refreshAllTrackLEDs();

  // Démarrage du seq + Flash immédiat sur PLAY
  advanceSequencer();
  if (has_LCD) {
    ledcWrite(GFX_BL, LCD_BRIGHTNESS);
  } else {
    digitalWrite(LED_BUILTIN, HIGH);
  }
  beatLedActive = true;
  beatLedStart = millis();

  Serial.println("PLAY");
}

void midiStop() {
  playing = false;
  swingPending = false;
  lastClockMicros = 0;
  if (has_LCD) {
    ledcWrite(GFX_BL, 0);
  } else {
    digitalWrite(LED_BUILTIN, LOW);
  }
  beatLedActive = false;
  for (int i = 0; i < NUM_TRACKS; i++) {
    Track &t = tracks[i];
    if (t.noteActive) {
      sendMidi3(0x80 + CHANNEL_M8, t.note, 0);
      t.noteActive = false;
    }
    t.position = 0;
  }
  for (int i = 0; i < NUM_TRACKS; i++) {
    tracks[i].playhead = -1;
  }

  refreshAllTrackLEDs();
  Serial.println("STOP");
}

void processMidiPacket(midiEventPacket_t &packet) {
  uint8_t cin = MIDI_EP_HEADER_CIN_GET(packet.header);
  uint8_t status = packet.byte1;
  uint8_t data1 = packet.byte2;
  uint8_t data2 = packet.byte3;

  if (cin == MIDI_CIN_NOTE_ON) {
    processPad(data1, data2);
    return;
  }

  if (cin == MIDI_CIN_CONTROL_CHANGE) {
    Serial.printf(
      "CC: %d = %d\n",
      data1,
      data2
    );
    processCC(data1, data2);
    return;
  }

  if (cin == MIDI_CIN_1BYTE_DATA) {
    switch (status) {
      case 0xFA:
        midiStart();
        break;

      case 0xFC:
        midiStop();
        break;

      case 0xF8:
        processClock();
        break;
    }
  }
}

void updateBeatLED() {
  if (beatLedActive &&
      millis() - beatLedStart >= BEAT_FLASH_MS) {
    if (has_LCD) {
      ledcWrite(GFX_BL, 0);
    } else {
      digitalWrite(LED_BUILTIN, LOW);
    }
    beatLedActive = false;
  }
}

void updateLEDOutput() {
  uint32_t now = micros();
  if (now - lastLedSendMicros < LED_SEND_INTERVAL_US) {
    return;
  }

  // Chercher un pad en attente
  for (int i = 0; i < 128; i++) {
    if (pendingPadLED[i]) {
      pendingPadLED[i] = false;
      sendMidi3(0x90 + CHANNEL_LPP_LEDS, i, pendingPadColor[i]);
      lastLedSendMicros = micros();
      return;
    }
  }

  // Chercher un bouton en attente
  for (int i = 0; i < 128; i++) {
    if (pendingButtonLED[i]) {
      pendingButtonLED[i] = false;
      sendMidi3(0xB0 + CHANNEL_LPP_LEDS, i, pendingButtonColor[i]);
      lastLedSendMicros = micros();
      return;
    }
  }
}

void permutation_circulaire(void *tableau,
                            size_t n,
                            ptrdiff_t decalage,
                            size_t taille_element)
{
    if (tableau == NULL || n < 2 || taille_element == 0)
      return;

    // Normalisation du décalage
    ptrdiff_t d = decalage % (ptrdiff_t)n;
    if (d < 0) d += n;
    if (d == 0) return;

    char *t = (char *)tableau;
    char *tmp = (char *)malloc(taille_element);
    if (tmp == NULL) return;

    // Inversion de l'ensemble du tableau
    for (size_t i = 0; i < n / 2; i++) {
      memcpy(tmp, t + i * taille_element, taille_element);
      memcpy(t + i * taille_element,
             t + (n - 1 - i) * taille_element,
             taille_element);
      memcpy(t + (n - 1 - i) * taille_element,
             tmp, taille_element);
    }

    // Inversion des d premiers éléments
    for (size_t i = 0; i < (size_t)d / 2; i++) {
      memcpy(tmp, t + i * taille_element, taille_element);
      memcpy(t + i * taille_element,
             t + ((size_t)d - 1 - i) * taille_element,
             taille_element);
      memcpy(t + ((size_t)d - 1 - i) * taille_element,
             tmp, taille_element);
    }

    // Inversion des éléments restants
    for (size_t i = 0; i < (n - (size_t)d) / 2; i++) {
      size_t debut = (size_t)d;
      size_t fin = n - 1;
      memcpy(tmp, t + (debut + i) * taille_element,
             taille_element);
      memcpy(t + (debut + i) * taille_element,
             t + (fin - i) * taille_element,
             taille_element);
      memcpy(t + (fin - i) * taille_element,
             tmp, taille_element);
    }
    free(tmp);
}

// =====================================================
// SETUP
// =====================================================
void setup() {

  Serial.begin(115200);

  delay(500);

  // Hardware detection
  bool ok = Wire.begin(8, 7, 100000);
  Serial.printf("Wire.begin : %s\n", ok ? "OK" : "ERREUR");
  Wire.beginTransmission(0x18);
  if (Wire.endTransmission() == 0) {
    has_LCD = true;
    ledcAttach(GFX_BL, 5000, 8);
    ledcWrite(GFX_BL, 0);
    TCA9554 TCA(0x20);
    TCA.begin();
    TCA.pinMode1(0, OUTPUT);
    gfx->begin();
    gfx->fillScreen(RGB565_WHITE);
    Serial.println("Hardware has LCD");
  } else {
    Serial.println("Hardware has no LCD");
  }

  delay(500);

  // PSRAM tests
  Serial.printf("PSRAM detectee : %s\n",
                psramFound() ? "OUI" : "NON");
  Serial.printf("PSRAM totale : %u octets\n",
                ESP.getPsramSize());
  Serial.printf("PSRAM libre : %u octets\n",
                ESP.getFreePsram());

  // Initialisation du stockage des presets
  if (!presets.begin()) {
    Serial.println("ERREUR LittleFS !");
  } else {
    Serial.printf(
      "%u presets disponibles\n",
      presets.count()
    );
  }
  
  MIDI.begin();

  USB.productName("ESPELOPO");
  USB.manufacturerName("ProfGra");
  USB.begin();

  delay(500);

  initializeLaunchpad();
  // load last preset
  if (presets.count() > 0) {
    presets.load(0, tracks, &swingAmount, &clockPerStep);
  }
  refreshAllTrackLEDs();
  updatePageLEDs();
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
  if (!LPP_ok && millis() - lastHandshakeMillis >= HANDSHAKE_INTERVAL) {
    // no ACK from LPP so continuous send
    launchpadHandshake();
    lastHandshakeMillis = millis();
  }
  updateLEDOutput();
  updateBeatLED();
  updateNotes();
  updateSwing();
}