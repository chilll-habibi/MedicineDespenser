/* =====================================================================
   EE-490 Project I - Component bring-up test, Arduino UNO R3
   Tests one part at a time from a keypad menu

   MISSING Pins: LEDs.
   Kept: LCD, keypad, speaker, servo, stepper, Bluetooth.

   PIN MAP (Uno)
     LCD 16x2 I2C ....... A4 (SDA), A5 (SCL)   address LCD_ADDR
     Keypad rows ........ A0, A1, A2, A3 (used as digital pins)
     Keypad columns ..... D2, D3, D4, D5
     Servo (lid) ........ D6   (power from separate 5 V supply)
     Speaker/buzzer ..... D7
     A4988 STEP ......... D8; fixed DIR and microstep mode on PCB
     HM-10 TXD .......... D12 (Arduino RX)
     HM-10 RXD .......... D13 (Arduino TX, through 5 V -> 3.3 V divider)
     D0/D1 stay free for USB. HM-10 and Arduino grounds must be common.
   All grounds (Arduino, servo supply, stepper supply) must be common.

   LIBRARIES (Library Manager): Keypad (Stanly & Brevig), LiquidCrystal (Brabander),
     Adafruit PCF8574; Servo, Wire, SoftwareSerial come with the IDE.

   TESTING MENU:  1 LCD   2 Keypad   3 Speaker   4 Servo   5 Stepper
                 6 Bluetooth (USB serial bridge; ~ or keypad # exits)
   ===================================================================== */

#include <Wire.h>
#include <EEPROM.h>
#include <stddef.h>
#include <Servo.h>
#include <Keypad.h>
#include <LiquidCrystal_I2C.h>
#include <Adafruit_PCF8574.h>
#include <SoftwareSerial.h>

// ------------------------------ configuration ------------------------
#define LCD_ADDR          0x27     // try 0x3F if the screen stays blank
const byte MICROSTEPS = 1; // Match MS1/MS2/MS3 on the installed A4988.
static_assert(MICROSTEPS == 1 || MICROSTEPS == 2 || MICROSTEPS == 4 ||
              MICROSTEPS == 8 || MICROSTEPS == 16, "Unsupported A4988 resolution");
const byte POSITIONS = 29; // 28 pockets plus the blank at position zero
int8_t diskPosition = -1;  // Needs physical alignment after reset.

#define LID_CLOSED_ANGLE  0
#define LID_OPEN_ANGLE    90
#define BLUETOOTH_BAUD    9600    // must match the HM-10's stored UART baud rate

// ------------------------------ pins ---------------------------------
const uint8_t PIN_SERVO   = 6;
const uint8_t PIN_SPEAKER = 7;
const byte PIN_STEP = 8;
const uint8_t PIN_BT_RX = 12;     // connected to HM-10 TXD
const uint8_t PIN_BT_TX = 13;     // connected to HM-10 RXD through divider

// ------------------------------ hardware objects ---------------------
LiquidCrystal_I2C lcd(LCD_ADDR, 16, 2);
Servo lid;
SoftwareSerial bluetooth(PIN_BT_RX, PIN_BT_TX);

const byte ROWS = 4, COLS = 4;
char keyMap[ROWS][COLS] = {
  {'1', '2', '3', 'A'},
  {'4', '5', '6', 'B'},
  {'7', '8', '9', 'C'},
  {'*', '0', '#', 'D'}
};
byte rowPins[ROWS] = {A0, A1, A2, A3};
byte colPins[COLS] = {2, 3, 4, 5};
Keypad keypad = Keypad(makeKeymap(keyMap), rowPins, colPins, ROWS, COLS);

Adafruit_PCF8574 pcf8574;
bool pcfReady = false;
bool bluetoothTestActive = false;
// ====================================================================
//                            helpers
// ====================================================================
void show(const __FlashStringHelper* l1, const __FlashStringHelper* l2) {
  lcd.clear();
  lcd.setCursor(0, 0); lcd.print(l1);
  lcd.setCursor(0, 1); lcd.print(l2);  
}

void lcdText(uint8_t row, const char* s) {
  char b[17];
  snprintf(b, sizeof(b), "%-16s", s);
  lcd.setCursor(0, row);
  lcd.print(b);
}

void printMenu() {
  Serial.println(F("\n1 LCD | 2 Keypad | 3 Speaker | 4 Servo | 5 Stepper | 6 Bluetooth | A confirm blank | P park after 28"));
}

// Poll once so other work can continue while the menu is idle.
char readMenuKey() {
  char k = keypad.getKey();
  if (k) return k;
  if (Serial.available()) {
    char c = Serial.read();
    if (c != '\n' && c != '\r') return c;
  }
  return 0;
}

void servicePCF() {
  static uint32_t lastPoll = 0;
  if (!pcfReady || millis() - lastPoll < 100UL) return;
  lastPoll = millis();
  bool buttonState = pcf8574.digitalRead(0);
  pcf8574.digitalWrite(7, !buttonState);
}

uint8_t countBits(uint16_t v) {
  uint8_t c = 0;
  while (v) { c += v & 1; v >>= 1; }
  return c;
}

int keyIndex(char k) {
  for (uint8_t r = 0; r < ROWS; r++)
    for (uint8_t c = 0; c < COLS; c++)
      if (keyMap[r][c] == k) return r * COLS + c;
  return -1;
}

// Rounded absolute targets distribute fractional steps around the disk.
int targetPulse(byte position) {
  return (200L * MICROSTEPS * position + POSITIONS / 2) / POSITIONS;
}

void moveOnePitch() {
  int pulses = targetPulse(diskPosition + 1) - targetPulse(diskPosition);
  for (int i = 0; i < pulses; ++i) {
    digitalWrite(PIN_STEP, HIGH);
    delayMicroseconds(5);
    digitalWrite(PIN_STEP, LOW);
    delayMicroseconds(10000 / MICROSTEPS);
  }
  ++diskPosition;
}

bool advanceOneCompartment() {
  if (diskPosition < 0) { reply(F("ALIGN BLANK")); return false; }
  if (diskPosition >= POSITIONS - 1) { reply(F("REFILL REQUIRED")); return false; }
  moveOnePitch();
  return true;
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
    int minute = h*60 + m;
    for (byte i = 0; i < next.count; ++i)
      if (next.minutes[i] == minute) return false;
    next.minutes[next.count++] = minute;
    s += 5;
    if (!*s) return true;
    if (*s++ != ',') return false;
  }
  return false;
}

void handleCommand() {
  uint32_t stamp;
  int minute;
  if (!strncmp(command, "CLOCK ", 6)) {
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
  if (!next.count) reply(F("CLEARED"));
  for (byte i = 0; i < next.count; ++i) timedReply("SAVED", next.minutes[i]);
}

void serviceCommands() {
  if (bluetooth.overflow() ||
      (commandLength && millis() - lastByteAt > 5000UL)) discardCommand = true;
  while (bluetooth.available()) {
    char c = bluetooth.read();
    lastByteAt = millis();
    if (c == ';' || c == '\n') {
      if (discardCommand) reply(F("RESEND COMMAND"));
      else if (commandLength) {
        command[commandLength] = 0;
        handleCommand();
      }
      commandLength = 0;
      discardCommand = false;
    } else if (c != '\r') {
      if (commandLength >= sizeof(command)-1 || c < ' ' || c > '~') discardCommand = true;
      else if (!discardCommand) command[commandLength++] = c;
    }
  }
}

void serviceSchedule() {
  static unsigned long lastPoll = 0;
  if (!schedule.count || millis() - lastPoll < 250UL) return;
  lastPoll = millis();
  uint32_t stamp;
  int minute;
  if (!readClock(stamp, minute) || stamp <= schedule.lastClaim) return;
  for (byte i = 0; i < schedule.count; ++i) {
    if (schedule.minutes[i] != minute) continue;
    ScheduleRecord next = schedule;
    next.lastClaim = stamp;
    if (!saveSchedule(next)) { reply(F("SAVE FAILED")); return; }
    timedReply("EVENT DUE", minute);
    if (advanceOneCompartment()) {
      timedReply("CYCLE DONE", minute);
    }
    return;
  }
}


// ====================================================================
//                              TESTS
// ====================================================================
// 1) LCD: full-width pattern + backlight blink
void testLCD() {
  lcd.clear();
  lcd.setCursor(0, 0); lcd.print(F("0123456789ABCDEF"));
  lcd.setCursor(0, 1); lcd.print(F("LCD OK  16x2    "));
  for (uint8_t i = 0; i < 3; i++) {
    lcd.noBacklight(); delay(250);
    lcd.backlight();   delay(250);
  }
  Serial.println(F("LCD: all 32 characters should be visible"));
  delay(1500);
}

// 2) Keypad: press all 16 keys; ends when all seen or after 10 s idle
void testKeypad() {
  uint16_t seen = 0;
  show(F("Press all 16"), F("keys..."));
  uint32_t last = millis();
  while (seen != 0xFFFF && millis() - last<10000UL){
    serviceSchedule();
    serviceCommands();
    char k = keypad.getKey();
    if (!k) continue;
    last = millis();
    int idx = keyIndex(k);
    if (idx >= 0) seen |= (1U << idx);
    Serial.print(F("Key: "));
    Serial.println(k);
    char b[17];
    snprintf(b, sizeof(b), "Key %c seen %d/16", k, countBits(seen));
    lcdText(1, b);
  }
  if (seen == 0xFFFF) {
    show(F("ALL 16 KEYS OK"), F(""));
    Serial.println(F("Keypad: all 16 keys OK"));
  } else {
    show(F("KEYPAD TIMEOUT"), F("see Serrial Mon."));
    Serial.print(F("Keypad: never saw:"));
    for (uint8_t i = 0; i < 16; i++)
      if (!((seen >> i) & 1)) {
        Serial.print(' ');
        Serial.print(keyMap[i / 4][i % 4]);
      }
    Serial.println();
  }
  delay(2000);
}

// 3) Speaker: the two category tones used by the dispenser
void testSpeaker() {
}

// 4) Servo (lid): slow sweep closed -> open -> closed
void testServo() {
}

// 5) Exercise the same one-compartment movement used by the scheduler.
void testStepper() {
  if (advanceOneCompartment()) {
    Serial.print(F("Check alignment at pocket "));
    Serial.println(diskPosition);
  }
}

// 6) Manual AT commands when disconnected; short text messages when connected.
// No AT commands or persistent configuration changes are sent automatically.
void testBluetooth() {
  commandLength = 0;
  discardCommand = false;
  bluetooth.listen();
  bluetoothTestActive = true;
  Serial.print(F("\nHM-10 bridge active: module UART at "));
  Serial.println(BLUETOOTH_BAUD);
  Serial.println(F("Serial Monitor: 4800 baud, No line ending."));
  Serial.println(F("Disconnect phone, then send AT; expect OK."));
  Serial.println(F("Connect a BLE app to exchange short text messages."));
  Serial.println(F("Exit: send ~ over USB or press # on the keypad."));
}

void serviceBluetooth() {
  // A keypad escape still works when the module is absent or silent.
  if (keypad.getKey() == '#') {
    bluetoothTestActive = false;
  }
  if (bluetoothTestActive && Serial.available()) {
    char c = Serial.read();
    if (c == '~') bluetoothTestActive = false;
    else bluetooth.write(c);
  }
  while (bluetooth.available()) {
    Serial.write(bluetooth.read());
  }
  if (bluetooth.overflow()) {
    Serial.println(F("\nBluetooth receive overflow: resend a shorter message."));
  }
  if (!bluetoothTestActive) printMenu();
}

// ====================================================================
//                           setup / loop
// ====================================================================
void setup() {
  Serial.begin(4800);
  bluetooth.begin(BLUETOOTH_BAUD);
  Wire.begin();
  loadSchedule();
  digitalWrite(PIN_STEP, LOW);
  pinMode(PIN_STEP, OUTPUT);

  pinMode(PIN_SPEAKER, OUTPUT);

  while (!Serial) {delay(10);}
  Serial.println("PCF Initialization");
  pcfReady = pcf8574.begin(0x20, &Wire);
  if (pcfReady) {
    Serial.println(F("PCF Initialization successful"));
    pcf8574.pinMode(0, INPUT_PULLUP);
    pcf8574.pinMode(7, OUTPUT);
  } else {
    Serial.println(F("PCF not found; PCF test disabled. Bluetooth remains available."));
  }
  printMenu();
}

void loop() {
  servicePCF();
  serviceSchedule();
  if (bluetoothTestActive) {
    serviceBluetooth();
    return;
  }

  serviceCommands();
  char k = readMenuKey();
  switch (k) {
    case 'A':
      diskPosition = 0;
      Serial.println(F("Blank registered. Next advance goes to pocket 1."));
      break;
    case 'P':
      if (diskPosition == POSITIONS - 1) {
        moveOnePitch();
        diskPosition = -1;
        Serial.println(F("At blank. Refill, verify alignment, then confirm A."));
      }
      break;
    case '1': testLCD();     break;
    case '2': testKeypad();  break;
    case '3': testSpeaker(); break;
    case '4': testServo();   break;
    case '5': testStepper(); break;
    case '6': testBluetooth(); return;
    default:  break;
  }
  if (k >= '1' && k <= '5') printMenu();
}
