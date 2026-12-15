// EMPTY CAROUSEL BENCH TEST ONLY. No PIN or schedule in this sketch.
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

void setup() {
  initMotor();
  Serial.begin(4800);
  Serial.println(F("EMPTY TEST ONLY. Mark blank, then send A. Send 5 for one pitch."));
}
void loop() {
  if (!Serial.available()) return;
  char c = Serial.read();
  if (c == 'A' && diskPosition < 0) {
    diskPosition = 0;
    Serial.println(F("Ready. Send 5 once per move."));
  } else if (c == '5' && diskPosition >= 0) {
    moveOnePitch();
    Serial.print(F("Commanded position ")); Serial.println((int)diskPosition);
    if (diskPosition == POSITIONS) {
      diskPosition = -1;
      Serial.println(F("Check return to blank. Send A to repeat."));
    }
    while (Serial.available()) Serial.read();
  }
}

