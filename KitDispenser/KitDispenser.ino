/*
  EE-490 | Uno R3, 28-pocket carousel and one blank.
  James's PCF8574 keypad (0x20), 16x2 LCD (0x27) and DS3231 (0x68)
  share A4/SDA and A5/SCL. Passive buzzer D7. ULN2003 IN1-IN4 on D8-D11.
  HM-10 TXD -> D12, RXD <- D13 via divider. USB 4800, HM-10 9600.
  Libraries: I2CKeyPad by Rob Tillaart, LiquidCrystal I2C by Frank de Brabander.
  Empty-disk demonstration only. No position or pill feedback.
*/
#include <Wire.h>
#include <EEPROM.h>
#include <stddef.h>
#include <I2CKeyPad.h>
#include <LiquidCrystal_I2C.h>
#include <SoftwareSerial.h>

const byte LCD_ADDR = 0x27;
const byte KEYPAD_EXP_ADDR = 0x20;
const byte PIN_SPEAKER = 7;
const byte PIN_BT_RX = 12, PIN_BT_TX = 13;
const unsigned long BLUETOOTH_BAUD = 9600;
const unsigned long ENTRY_TIMEOUT_MS = 15000UL;
// Prototype limit on how long a pending event can unlock a compartment.
const unsigned long EVENT_TIMEOUT_MS = 15UL * 60UL * 1000UL;

LiquidCrystal_I2C lcd(LCD_ADDR, 16, 2);
I2CKeyPad keypad(KEYPAD_EXP_ADDR);
SoftwareSerial bluetooth(PIN_BT_RX, PIN_BT_TX);
bool lcdReady = false;
const char keyMap[17] = "123 456 789 *0# "; // James's raw indices, fourth column unused

bool pending = false;
unsigned long dueAt = 0;
int dueMinute = 0;
char entered[4] = {};
byte digits = 0;
unsigned long lastDigitAt = 0;
bool buzzing = false;
bool keyTest = false;
unsigned long keyTestAt = 0;
bool requireRelease = true;
int clockSecond = 0;
void reply(const __FlashStringHelper *msg);
void timedReply(const char *label, int minute);

// 5 V 28BYJ-48 with ULN2003. Disconnect the original A4988 entirely.
// IN1, IN2, IN3, IN4 respectively. Adjust BOTH sketches after calibration.
const byte coils[] = {8, 9, 10, 11};
const int FULL_STEPS = 2038; // Some gearboxes use 2048. Verify over all 29 moves.
const int DIRECTION = 1; // Change to -1 if needed.
const byte STEP_MS = 6;
const byte POSITIONS = 29;
int8_t diskPosition = -1;
byte phase = 0;

void releaseMotor() {
  for (byte i=0; i<4; ++i) digitalWrite(coils[i], LOW);
}

void initMotor() {
  releaseMotor();
  for (byte i=0; i<4; ++i) pinMode(coils[i], OUTPUT);
}

int targetStep(byte pos) {
  return ((long)FULL_STEPS * pos + POSITIONS/2) / POSITIONS;
}

void moveOnePitch() {
  const byte pattern[] = {3, 6, 12, 9}; // adjacent pairs, bit 0 is IN1
  int steps = targetStep(diskPosition+1) - targetStep(diskPosition);
  for (int s=0; s<steps; ++s) {
    phase = (phase + 4 + DIRECTION) % 4;
    for (byte i=0; i<4; ++i)
      digitalWrite(coils[i], (pattern[phase] >> i) & 1);
    delay(STEP_MS);
  }
  releaseMotor(); // No holding current. Check for drift on the actual assembly.
  ++diskPosition;
}

// Each EEPROM slot is committed last, so a reset during an update preserves
// the previous complete record. The claim is stored before moving the motor.
const byte MAX_EVENTS = 8;
const byte VALID_RECORD = 0xD7;
struct __attribute__((packed)) ScheduleRecord {
  uint8_t version;
  uint32_t sequence;
  uint32_t lastClaim;  // minutes since 2000-01-01 plus one (zero = no claim)
  uint8_t count;
  uint16_t minutes[MAX_EVENTS];
  uint16_t checksum;
};
uint16_t recordChecksum(const ScheduleRecord &record);
bool readRecord(byte slot, ScheduleRecord &record);
bool saveSchedule(ScheduleRecord next);
bool parseDaily(const char *s, ScheduleRecord &next);
ScheduleRecord schedule = {};
int activeSlot = -1;
char command[64];
byte commandLength = 0;
bool discardCommand = false;
unsigned long lastByteAt = 0;

uint16_t recordChecksum(const ScheduleRecord &record) {
  uint16_t crc = 0xFFFF;
  const byte *data = reinterpret_cast<const byte*>(&record);
  for (size_t i = 0; i < offsetof(ScheduleRecord, checksum); ++i) {
    crc ^= data[i];
    for (byte bit = 0; bit < 8; ++bit)
      crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
  }
  return crc;
}

bool readRecord(byte slot, ScheduleRecord &record) {
  int base = slot * (1 + sizeof(record));
  if (EEPROM.read(base) != VALID_RECORD) return false;
  EEPROM.get(base + 1, record);
  return record.version == 1 && record.count <= MAX_EVENTS &&
         record.checksum == recordChecksum(record);
}

void loadSchedule() {
  ScheduleRecord candidate;
  for (byte i = 0; i < 2; ++i) {
    if (readRecord(i, candidate) &&
        (activeSlot < 0 || (int32_t)(candidate.sequence - schedule.sequence) > 0)) {
      schedule = candidate;
      activeSlot = i;
    }
  }
}

bool saveSchedule(ScheduleRecord next) {
  byte slot = activeSlot == 0 ? 1 : 0;
  int base = slot * (1 + sizeof(next));
  next.version = 1;
  next.sequence = schedule.sequence + 1;
  next.checksum = recordChecksum(next);
  EEPROM.update(base, 0);
  EEPROM.put(base + 1, next);
  EEPROM.update(base, VALID_RECORD);
  ScheduleRecord check;
  if (!readRecord(slot, check) || memcmp(&check, &next, sizeof(next))) return false;
  activeSlot = slot;
  schedule = next;
  return true;
}

const byte RTC_ADDRESS = 0x68;
bool readRegisters(byte reg, byte *data, byte count) {
  Wire.beginTransmission(RTC_ADDRESS);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0 ||
      Wire.requestFrom(RTC_ADDRESS, count) != count) return false;
  for (byte i = 0; i < count; ++i) data[i] = Wire.read();
  return true;
}

int decimalBCD(byte b) {
  if ((b & 15) > 9 || (b >> 4) > 9) return -1;
  return 10 * (b >> 4) + (b & 15);
}

byte toBCD(byte n) { return (n / 10) * 16 + n % 10; }

int pairValue(const char *s) {
  if (s[0] < '0' || s[0] > '9' || s[1] < '0' || s[1] > '9') return -1;
  return (s[0] - '0') * 10 + s[1] - '0';
}

// DS3231 local calendar, years 2000 through 2099.
long dayNumber(int y, int m, int d) {
  const byte lengths[] = {31,28,31,30,31,30,31,31,30,31,30,31};
  if (y < 0 || y > 99 || m < 1 || m > 12 || d < 1 ||
      d > lengths[m-1] + (m == 2 && y % 4 == 0)) return -1;
  long day = 365L*y + (y+3)/4 + d-1;
  for (int i = 1; i < m; ++i) day += lengths[i-1] + (i == 2 && y % 4 == 0);
  return day;
}

bool readClock(uint32_t &stamp, int &minute) {
  byte status, t[7];
  if (!readRegisters(0x0F, &status, 1) || (status & 0x80) ||
      !readRegisters(0, t, 7) || (t[5] & 0x80)) return false;
  int h = decimalBCD(t[2] & 0x3F);
  if (t[2] & 0x40) {
    h = decimalBCD(t[2] & 0x1F);
    if (h < 1 || h > 12) return false;
    h = h % 12 + ((t[2] & 0x20) ? 12 : 0);
  }
  int seconds = decimalBCD(t[0]);
  if (seconds < 0 || seconds > 59) return false;
  clockSecond = seconds;
  int m = decimalBCD(t[1]);
  long day = dayNumber(decimalBCD(t[6]), decimalBCD(t[5]), decimalBCD(t[4]));
  if (day < 0 || h < 0 || h > 23 || m < 0 || m > 59) return false;
  minute = 60*h + m;
  stamp = day*1440UL + minute + 1;
  return true;
}

bool setClock(const char *s) {
  if (strlen(s) != 10) return false;
  int y = pairValue(s), m = pairValue(s+2), d = pairValue(s+4);
  int h = pairValue(s+6), n = pairValue(s+8);
  long day = dayNumber(y,m,d);
  byte status;
  if (day < 0 || h < 0 || h > 23 || n < 0 || n > 59 ||
      !readRegisters(0x0F, &status, 1)) return false;
  Wire.beginTransmission(RTC_ADDRESS);
  Wire.write((byte)0);
  Wire.write((byte)0); // seconds
  Wire.write(toBCD(n)); Wire.write(toBCD(h));
  Wire.write((byte)((day + 6) % 7 + 1)); // Sunday = 1
  Wire.write(toBCD(d)); Wire.write(toBCD(m)); Wire.write(toBCD(y));
  if (Wire.endTransmission() != 0) return false;
  Wire.beginTransmission(RTC_ADDRESS);
  Wire.write(0x0F); Wire.write(status & 0x7F);
  if (Wire.endTransmission() != 0) return false;
  uint32_t stamp;
  int minute;
  return readClock(stamp, minute) && stamp == day*1440UL + 60*h + n + 1;
}

void reply(const __FlashStringHelper *msg) {
  bluetooth.println(msg);
  Serial.println(msg);
}

void timedReply(const char *label, int minute) {
  char line[24];
  snprintf(line, sizeof(line), "%s %02d:%02d", label, minute / 60, minute % 60);
  bluetooth.println(line);
  Serial.println(line);
}

bool parseDaily(const char *s, ScheduleRecord &next) {
  next.count = 0;
  while (next.count < MAX_EVENTS && strlen(s) >= 5 && s[2] == ':') {
    int h = pairValue(s), m = pairValue(s+3);
    if (h < 0 || h > 23 || m < 0 || m > 59) return false;
    uint16_t minute = h*60 + m;
    for (byte i = 0; i < next.count; ++i)
      if (next.minutes[i] == minute) return false;
    next.minutes[next.count++] = minute;
    s += 5;
    if (!*s) return true;
    if (*s++ != ',') return false;
  }
  return false;
}

// Keep both v1 schedule records intact when upgrading an existing Uno.
// A PIN is exactly four ASCII digits, including leading zeros. Never log it.
// This is a prototype keypad check. EEPROM and BLE are not secure storage.
const int PIN_BASE = 64;
static_assert(2 * (sizeof(ScheduleRecord) + 1) <= PIN_BASE, "EEPROM overlap");
const byte PIN_VALID = 0xB4;
char storedPin[4] = {};
bool pinSet = false;

bool loadPin() {
  if (EEPROM.read(PIN_BASE) != PIN_VALID) return false;
  for (byte i = 0; i < 4; ++i) {
    byte c = EEPROM.read(PIN_BASE + 1 + i);
    if (c < '0' || c > '9' || EEPROM.read(PIN_BASE + 5 + i) != byte(~c))
      return false;
    storedPin[i] = c;
  }
  return true;
}

void resetEntry() {
  memset(entered, 0, sizeof(entered));
  digits = 0;
  requireRelease = true;
}

void setPin(const char *s) {
  if (strlen(s) != 4 || pairValue(s) < 0 || pairValue(s+2) < 0) {
    reply(F("PIN NEEDS 4 DIGITS"));
    return;
  }
  resetEntry();
  keyTest = false;
  if (!pinSet || memcmp(storedPin, s, 4)) {
    // A torn write leaves the keypad locked until a verified PIN is set.
    pinSet = false;
    EEPROM.update(PIN_BASE, 0);
    for (byte i = 0; i < 4; ++i) {
      EEPROM.update(PIN_BASE + 1 + i, s[i]);
      EEPROM.update(PIN_BASE + 5 + i, byte(~s[i]));
    }
    EEPROM.update(PIN_BASE, PIN_VALID);
    pinSet = loadPin() && memcmp(storedPin, s, 4) == 0;
  }
  if (pinSet) reply(F("PIN SAVED"));
  else reply(F("PIN SAVE FAILED"));
}

void setBuzz(bool on) {
  if (buzzing == on) return;
  buzzing = on;
  if (on) tone(PIN_SPEAKER, 1500);
  else noTone(PIN_SPEAKER);
}

void endEvent() {
  pending = false;
  setBuzz(false);
  resetEntry();
}

void missEvent() {
  endEvent();
  // A missed pocket needs a physical check before later pockets can be used.
  diskPosition = -1;
  reply(F("MISSED CHECK DISK"));
}

void serviceAlarm() {
  if (!pending) return;
  unsigned long age = millis() - dueAt;
  if (age >= EVENT_TIMEOUT_MS) { missEvent(); return; }
  if (digits && millis() - lastDigitAt >= ENTRY_TIMEOUT_MS) resetEntry();
  setBuzz(age % 2000UL < 250UL);
}

void handleCommand() {
  uint32_t stamp;
  int minute;
  if (!strncmp(command, "PIN ", 4)) { setPin(command + 4); return; }
  if (!strcmp(command, "STATUS")) {
    if (pending) timedReply("EVENT DUE", dueMinute);
    else reply(F("IDLE"));
    if (!pinSet) reply(F("SET PIN"));
    else reply(F("PIN SET"));
    if (diskPosition < 0) reply(F("ALIGN BLANK"));
    else if (diskPosition >= POSITIONS-1) reply(F("REFILL REQUIRED"));
    else reply(F("DISK READY"));
    return;
  }
  if (!strncmp(command, "CLOCK ", 6)) {
    if (pending) { reply(F("EVENT ACTIVE")); return; }
    if (setClock(command+6)) reply(F("CLOCK SET"));
    else reply(F("CHECK CLOCK/FORMAT"));
    return;
  }
  if (!strcmp(command, "NOW")) {
    if (readClock(stamp, minute)) timedReply("NOW", minute);
    else reply(F("CHECK RTC"));
    return;
  }
  ScheduleRecord next = schedule;
  if (!strcmp(command, "CLEAR")) next.count = 0;
  else {
    if (strncmp(command, "DAILY ", 6) || !parseDaily(command+6, next)) {
      reply(F("INVALID COMMAND/TIME"));
      return;
    }
    if (!readClock(stamp, minute)) { reply(F("CHECK RTC")); return; }
  }
  if (!saveSchedule(next)) { reply(F("SAVE FAILED")); return; }
  keyTest = false;
  if (!next.count) {
    if (pending) missEvent();
    reply(F("CLEARED"));
  }
  for (byte i = 0; i < next.count; ++i) timedReply("SAVED", next.minutes[i]);
}

void serviceCommands() {
  if (bluetooth.overflow() ||
      (commandLength && millis() - lastByteAt > 5000UL)) discardCommand = true;
  while (bluetooth.available()) {
    char c = bluetooth.read();
    lastByteAt = millis();
    if (c == ';' || c == '\n' || c == '\r') {
      if (discardCommand) reply(F("RESEND COMMAND"));
      else if (commandLength) {
        command[commandLength] = 0;
        handleCommand();
        memset(command, 0, sizeof(command));
      }
      commandLength = 0;
      discardCommand = false;
    } else {
      if (commandLength >= sizeof(command)-1 || c < ' ' || c > '~') discardCommand = true;
      else if (!discardCommand) command[commandLength++] = c;
    }
  }
}

// The display stays on the clock during alerts and PIN entry.
void displayClock(int minute) {
  static int previousMinute = -2;
  static int previousSecond = -1;
  if (!lcdReady || (minute == previousMinute &&
                    (minute < 0 || clockSecond == previousSecond))) return;
  previousMinute = minute;
  previousSecond = clockSecond;
  lcd.setCursor(4, 0);
  if (minute < 0) { lcd.print(F("--:--:--")); return; }
  char timeText[9];
  snprintf(timeText, sizeof(timeText), "%02d:%02d:%02d",
           minute / 60, minute % 60, clockSecond);
  lcd.print(timeText);
}

void serviceSchedule() {
  static unsigned long lastPoll = 0;
  if (millis() - lastPoll < 250UL) return;
  lastPoll = millis();
  uint32_t stamp;
  int minute;
  if (!readClock(stamp, minute)) {
    displayClock(-1);
    if (pending) { missEvent(); reply(F("CHECK RTC")); }
    return;
  }
  displayClock(minute);
  if (stamp <= schedule.lastClaim) return;
  for (byte i = 0; i < schedule.count; ++i) {
    if (schedule.minutes[i] != uint16_t(minute)) continue;
    // Persist before sounding the alarm. A reset cannot replay this minute.
    ScheduleRecord next = schedule;
    next.lastClaim = stamp;
    if (!saveSchedule(next)) {
      if (pending) missEvent();
      diskPosition = -1;
      reply(F("SAVE FAILED"));
      return;
    }
    timedReply("EVENT DUE", minute);
    if (pending) { missEvent(); return; } // never queue up multiple pockets
    if (diskPosition < 0) { reply(F("ALIGN BLANK")); return; }
    if (diskPosition >= POSITIONS - 1) { reply(F("REFILL REQUIRED")); return; }
    keyTest = false;
    resetEntry();
    pending = true;
    dueAt = millis();
    dueMinute = minute;
    setBuzz(true);
    if (!pinSet) reply(F("SET PIN"));
    return;
  }
}

// Accept one stable press, then wait for a stable release. A key held at
// the start of an event or across a PIN change cannot supply a digit.
char readKeypad() {
  static unsigned long lastScan = 0, changedAt = 0;
  static byte raw = I2C_KEYPAD_FAIL;
  unsigned long now = millis();
  if (now - lastScan < 10UL) return 0;
  lastScan = now;
  byte idx = keypad.getKey();
  if (idx == I2C_KEYPAD_THRESHOLD) return 0;
  if (idx > I2C_KEYPAD_NOKEY) {
    raw = I2C_KEYPAD_FAIL;
    resetEntry();
    return 0;
  }
  if (idx != raw) { raw = idx; changedAt = now; return 0; }
  if (now - changedAt < 30UL) return 0;
  if (idx == I2C_KEYPAD_NOKEY) { requireRelease = false; return 0; }
  if (requireRelease) return 0;
  requireRelease = true;
  return keyMap[idx];
}

void onKey(char k) {
  if (keyTest && !schedule.count && !pending) {
    Serial.print(F("Key test: "));
    Serial.println(k);
    return;
  }
  if (!pending || !pinSet) return;
  if (k < '0' || k > '9') { resetEntry(); return; }
  entered[digits++] = k;
  lastDigitAt = millis();
  if (digits < 4) return;
  bool match = !memcmp(storedPin, entered, sizeof(entered));
  resetEntry();
  if (!match) { reply(F("WRONG PIN")); return; }

  // Final interlock at the only call site that drives the coils.
  uint32_t stamp;
  int minute;
  if (!readClock(stamp, minute) || stamp < schedule.lastClaim ||
      stamp - schedule.lastClaim >= EVENT_TIMEOUT_MS / 60000UL ||
      millis() - dueAt >= EVENT_TIMEOUT_MS ||
      diskPosition < 0 || diskPosition >= POSITIONS-1) {
    missEvent();
    return;
  }
  endEvent();
  moveOnePitch();
  timedReply("CYCLE DONE", dueMinute);
  if (diskPosition == POSITIONS-1) reply(F("REFILL REQUIRED"));
}

// USB has no motion commands. The keypad never feeds the component menu.
void serviceUSB() {
  if (keyTest && millis() - keyTestAt >= 15000UL) {
    keyTest = false;
    Serial.println(F("Key test ended"));
  }
  if (!Serial.available()) return;
  char c = Serial.read();
  if (pending) return;
  if (c == 'A' && (diskPosition < 0 || diskPosition == POSITIONS-1)) {
    diskPosition = 0;
    Serial.println(F("Blank registered. Next pocket is 1."));
  } else if (c == '2' && !schedule.count) {
    keyTest = true;
    keyTestAt = millis();
    Serial.println(F("15s key test. Use test digits only."));
  } else if (c == '3') {
    tone(PIN_SPEAKER, 1500, 200);
  } else if (c == '5' || c == 'P') {
    Serial.println(F("Manual movement disabled."));
  }
}

void setup() {
  initMotor();
  pinMode(PIN_SPEAKER, OUTPUT);
  digitalWrite(PIN_SPEAKER, LOW);
  Serial.begin(4800);
  bluetooth.begin(BLUETOOTH_BAUD);
  Wire.begin();
  Wire.setWireTimeout(25000UL, true);
  loadSchedule();
  pinSet = loadPin();
  Wire.beginTransmission(LCD_ADDR);
  lcdReady = Wire.endTransmission() == 0;
  if (lcdReady) {
    lcd.init();
    lcd.backlight();
    Serial.println(F("LCD OK 0x27"));
  } else Serial.println(F("CHECK LCD 0x27"));
  if (keypad.begin()) Serial.println(F("KEYPAD OK 0x20"));
  else Serial.println(F("CHECK KEYPAD 0x20"));
  Serial.println(F("A confirm blank | 2 key test (no schedule) | 3 buzzer"));
  Serial.println(F("LightBlue commands active. Align blank after every reset."));
}

void loop() {
  serviceCommands();
  serviceUSB();
  serviceSchedule();
  serviceAlarm();
  char key = readKeypad();
  if (key) onKey(key);
}

