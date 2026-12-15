# Uno kit backup for the 5 V 28BYJ-48 and ULN2003

Use the two folders below. The root AutoDrugDispencer.ino is the older A4988 version.

1. [KitMotorTest](KitMotorTest/KitMotorTest.ino) is for an empty disk only. No PIN protection. Open Serial Monitor at 4800 baud, No line ending. Mark the blank, send A, then send 5 once per move. Verify the alignment after each move and return to the blank after 29 moves.
2. [KitDispenser](KitDispenser/KitDispenser.ino) includes the clock, keypad, alarm, PIN and LightBlue commands. Install I2CKeyPad by Rob Tillaart and LiquidCrystal I2C by Frank de Brabander. Align the blank and send USB A after each reset. USB 5 does not move this version.

Disconnect the old driver including D8 and the old supply. With power off, connect ULN2003 IN1 through IN4 to D8 through D11 in order. Use a separate regulated 5 V supply for the 5 V kit motor board, sharing ground with the Uno. Leave the Uno on USB. Do not use 12 V.

Both sketches start at 2038 full steps per revolution. If the disk consistently falls slightly short after 29 moves, try 2048 in both. Change DIRECTION to -1 in both if needed. Verify there is no slip or drift when coils release. There is no position or delivery sensor. Empty-disk demonstration only.

## LightBlue on iPhone

Connect to the HM-10, open FFE0 → FFE1 and subscribe to notifications.
Choose UTF-8 text. Write one uppercase command at a time with its final
semicolon and wait for the reply. The clock and keypad still work offline.
Notifications appear on a live subscribed connection. There is no remote
push service or message history for disconnected phones.

| Write | Result |
| --- | --- |
| `PIN 0427;` | `PIN SAVED` sets or replaces the PIN without changing times. Exactly four digits, including leading zeros. |
| `DAILY 08:00,22:25;` | Replaces all daily times. Expect one `SAVED HH:MM` per time. The PIN stays in place. |
| `NOW;` | Reads the current time from the DS3231. |
| `STATUS;` | Shows idle or due, whether a PIN exists and disk readiness. |
| `CLOCK 2612141420;` | Example for Dec 14, 2026 at 14:20. Substitute current local YYMMDDHHMM. Seconds start at zero. Blocked during an alert. |
| `CLEAR;` | Removes the schedule and cancels a pending event. Keeps the PIN and last claimed minute. |

Up to eight unique 24-hour times fit in a DAILY command. For a long command,
send pieces of at most 20 ASCII characters less than five seconds apart.
Only the last piece gets the semicolon. Send a semicolon to discard a timed-out
partial command before retrying. Schedule and PIN survive reset. The DS3231
needs a valid clock for DAILY and a suitable backup battery to keep time
without power. Adjust local time manually for daylight saving changes.

## Alert behavior

- The first four digits submit automatically. Release each key between presses.
  A non-digit such as * or # clears a partial entry. After 15 seconds without
  a digit the partial entry expires. A wrong attempt clears all four digits.
- An aligned disk with no PIN still alerts, but stays locked. Send a valid PIN
  from LightBlue, then type it on the keypad. Setting a PIN clears partial
  input. Changing DAILY updates future events and leaves a pending alert active.
- An unaligned or exhausted disk reports `ALIGN BLANK` or `REFILL REQUIRED`
  and skips the event. Before retrying, inspect the disk, align the blank,
  send USB A and choose a new future minute.
- The prototype allows up to 15 minutes for the PIN. Timeout, an overlapping
  event, RTC failure or CLEAR during an alert stops the alarm and locks motion
  with `MISSED CHECK DISK`. Inspect the disk and re-establish the blank before
  sending A. No missed events are queued.
- A claim is saved before the alarm starts. A reset cancels any alert and
  requires inspection and alignment. Events at or before the last claimed
  minute are suppressed, even after CLEAR or a clock rollback. The time in
  CYCLE DONE identifies the scheduled event. It confirms only that pulses ended.

