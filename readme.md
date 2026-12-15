# Medicine dispenser | Arduino Uno R3

This bench prototype uses a DS3231 clock, an HM-10 and a 28-pocket carousel.
The LCD shows only the local time in 24-hour format, including seconds.
At a scheduled time the buzzer beeps every two seconds. The carousel stays
still until someone enters the four correct digits on the physical keypad.
The phone can set a PIN and schedule independently in either order.

**Use an empty disk for tests.** Anyone with write access to the HM-10 can
replace the PIN or schedule, including during an alert. The PIN is stored
in readable EEPROM. Use a test PIN you do not use elsewhere. There is no
sensor to verify motion, delivery or pickup. Do not use this prototype
to manage real medication.

## Upload and check the hardware

1. Open only `AutoDrugDispencer/AutoDrugDispencer.ino` in Arduino IDE.
   Let the IDE create that folder if you downloaded just the .ino file.
   Select Arduino Uno. The build was checked with Arduino AVR Boards 1.8.8,
   I2CKeyPad 0.5.2 by Rob Tillaart and LiquidCrystal I2C 1.1.2 by Frank de Brabander.
   Wire, EEPROM and SoftwareSerial come with the AVR core.
2. Start with motor power off. Open Serial Monitor at **4800 baud, No line ending**.
   Look for `LCD OK 0x27` and `KEYPAD OK 0x20`. These check I²C addresses.
   Confirm that the screen actually shows advancing seconds. Dashes indicate
   that the clock needs attention. Verify with `NOW;` in LightBlue.
3. For a fresh bench test, send `CLEAR;` in LightBlue only if it is OK to erase
   the old daily times. USB `2` with an empty schedule prints test keys for
   15 seconds. Press 1 through 9, then 0, and verify each digit appears once.
   Avoid entering a private PIN during this diagnostic. USB `3` plays a short beep.
4. Check the motor setup below. With power off, align the middle of the blank
   with the outlet. Restore power, confirm alignment and send uppercase `A`
   in Serial Monitor. This registers the blank without moving the motor.
   Do this after **every reset**, including a reset caused by opening the monitor.
   Keep the monitor open. `STATUS;` should report `DISK READY`.
5. In LightBlue send `NOW;`. If it returns `NOW 14:20`, send `DAILY 14:22;`
   and `PIN 0427;` as separate writes. Substitute a time two minutes ahead
   of the actual clock. Confirm both replies. Try the PIN before the event
   and verify no motion.
6. Wait for `EVENT DUE 14:22` and repeating beeps. Enter `1111` on the keypad.
   Expect `WRONG PIN`, continued beeps and no motion. Then enter `0427`.
   The buzzer stops and the driver receives one pocket's pulses. Check the
   physical alignment. Look for `CYCLE DONE 14:22` and verify another entry
   does nothing. Send `CLEAR;` to remove the test schedule.

This version always listens for commands. It replaces the old component menu,
including the raw Bluetooth bridge and manual movement shortcuts. Do not
send 6. The keypad never selects a motor test. USB digits cannot unlock a pocket.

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

## Wiring used for this build

| Part | Uno connection |
| --- | --- |
| DS3231 0x68, LCD 0x27, PCF8574 0x20 | Share A4 SDA, A5 SCL and common ground. Use the appropriate supply for each board. |
| Keypad | James's expander wiring, P0–P3 rows and P4–P7 columns. Fourth column unused. |
| Passive buzzer | D7, using the team's tested circuit |
| A4988 | STEP on D8. Direction and step mode set on the PCB. |
| HM-10 TXD | D12 |
| HM-10 RXD | D13 through 1 kΩ to RXD, with 2 kΩ from RXD to ground |
| HM-10 VCC and GND | 5 V for the tested DSD TECH 3.6–6 V carrier, common ground. Module UART 9600. |

The [Pololu #1208 motor](https://www.pololu.com/product/1208) drives the
carousel directly, with 200 full steps per revolution. The disk has 29
positions including the blank. In full-step mode the code distributes six
and seven pulses across the moves. Verify full-step mode and the current
limit for the 0.5 A/phase motor using the [A4988 carrier instructions](https://www.pololu.com/product/1182).
Keep the motor connected while the driver is powered. D8 only controls STEP.
The driver can keep the coils energized while stationary. Disconnect motor
power after bench tests. After 28 pockets, power down and manually return
the empty disk to the blank before the next run.
