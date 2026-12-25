# Arduino IDE instructions - Fingerprint Attendance System

Package M1_TO_M13 v2  |  LCD 16x2  |  server M8 v2.7  |  7 December 2026

## Parts

| Part | Qty | Status |
|---|---|---|
| ESP32 30-pin development board, CP2102 USB chip | 1 | OK |
| R307 fingerprint module | 1 | OK |
| LCD 16x2 with I2C backpack | 1 | OK - firmware built for 16x2 |
| RTC DS3231 + AT24C32 (I2C) | 1 | OK - see battery note |
| Breadboard, jumper wires M-M, M-F, F-F | - | OK |
| Buzzer | 1 | OK |
| LED 5 mm green + red | 1 + 1 | OK |
| Resistor 220-330 ohm (one per LED) | 2 | BUY - not in the list |
| USB data cable + 5 V 2 A adapter | 1 + 1 | OK |


## Pin map (main/config.h)

| Part | Signal | ESP32 pin |
|---|---|---|
| R307 | sensor TX -> ESP32 RX2 | GPIO16 |
| R307 | sensor RX <- ESP32 TX2 | GPIO17 |
| LCD + RTC (I2C) | SDA | GPIO21 |
| LCD + RTC (I2C) | SCL | GPIO22 |
| Green LED | through the resistor | GPIO25 |
| Red LED | through the resistor | GPIO26 |
| Buzzer | + | GPIO27 |
| LCD 16x2 | I2C address | 0x27 (some: 0x3F) |
| DS3231 | I2C address | 0x68 |


# 4. Arduino IDE - step by step


## 4.1 Install the software (once)

1. Install Arduino IDE 2 from arduino.cc/en/software.
2. Install the CP2102 USB driver (Silicon Labs "CP210x USB to UART Bridge VCP driver"). Plug in the ESP32: Windows Device Manager -> Ports must show "Silicon Labs CP210x ... (COMx)".
3. Arduino IDE -> File -> Preferences -> "Additional boards manager URLs" -> add:

```
https://raw.githubusercontent.com/espressif/arduino-esp32/gh-pages/package_esp32_index.json
```

4. Tools -> Board -> Boards Manager -> search "esp32" -> install "esp32 by Espressif Systems" (tested with 3.0.7; 2.0.17 also works).
5. Tools -> Manage Libraries -> install these 3 (accept "Install all" for dependencies):

| Library (Library Manager name) | Author | Used by |
|---|---|---|
| ArduinoJson | Benoit Blanchon | M6 sync |
| LiquidCrystal I2C | Frank de Brabander | M7 LCD, hw_test |
| Adafruit Fingerprint Sensor Library | Adafruit | M2 (real sensor), hw_test |


## 4.2 Board settings (every time you upload)

| Tools menu | Value |
|---|---|
| Board | ESP32 Dev Module |
| Port | the COM port of the CP2102 |
| Upload Speed | 921600 (use 115200 if uploads fail) |
| Flash Size | 4MB (32Mb) |
| Partition Scheme | Default 4MB with spiffs (1.2MB APP/1.5MB SPIFFS) |
| Serial Monitor | 115200 baud, line ending "Newline" |


## 4.3 First: the hardware test (simulation/hw_test)

1. Open the folder simulation/hw_test. In config.h change  #define SIMULATION 1  to  #define SIMULATION 0.
2. In hw_test/sync_config.h put your 2.4 GHz Wi-Fi: #define WIFI_SSID "name" and #define WIFI_PASSWORD "password".
3. File -> Open -> simulation/hw_test/hw_test.ino -> Upload (arrow button).
4. Tools -> Serial Monitor (115200). Expected: M12 RESULT: 9 passed, 0 failed. The LCD shows two test rows, the green then the red LED light, the buzzer beeps once, case 7 says the R307 answers.
5. Press the EN (reset) button twice more: "clean streak 3 / 3". Fix any FAIL before going on.


## 4.4 The real firmware (main/)

1. The folder must be called main and contain main.ino (Arduino rule: folder name = .ino name).
2. main/config.h: #define SIMULATION 0 (real sensor, real clock).
3. main/sync_config.h: set your Wi-Fi; keep SYNC_URL, SYNC_KEY and DEVICE_ID as they are:

```
#define WIFI_SSID       "YourWiFi"            // 2.4 GHz only
#define WIFI_PASSWORD   "YourPassword"
#define SYNC_URL        "https://script.google.com/macros/s/AKfy.../exec"   // keep yours
#define SYNC_KEY        "CHANGE_ME"           // = Script Property SYNC_KEY
#define DEVICE_ID       "ESP32-01"
```

Your SYNC_URL is already correct in the package (the full address is in section 5.2, WEBAPP_URL). Letters are case-sensitive: copy it, never retype it.

4. File -> Open -> main/main.ino. All files appear as tabs (admin, attendance, config.h, ... ui.h).
5. Verify (check button) -> "Done compiling", about 88 % of program space. Then Upload.
6. Upload stops at "Connecting...": hold the BOOT button on the ESP32 until it starts writing.


## 4.5 First start (Serial Monitor, 115200, Newline)

| Type | Expected |
|---|---|
| STORE FORMAT YES | [M5] Flash formatted, storage ready (first time only - erases the board memory) |
| SYNC   (or SETTIME 2026-12-07 09:00:00) | clock set (NTP over Wi-Fi, or by hand) |
| WIFI STATUS | CONNECTED |
| WIFI HELLO | a new row in the Sheet tab Device_Log |
| ENROLL 1 900000001 H2 Student One | LCD "ENROLL slot 1" / "Place finger 1/2": put the finger, lift, put it again -> "Enrolled OK" (one line per student: simulation/enroll_20_students.txt) |
| LIST | the enrolled students |
| STATUS | every module OK |


## 4.6 Serial command reference

| Command | What it does |
|---|---|
| HELP | list of commands |
| ENROLL <slot> <9-digit ID> <group> <name> | enroll a student (slot 1-20) |
| DELETE <slot> / LIST | remove a student / show all |
| SETTIME YYYY-MM-DD HH:MM:SS / TIME / SYNC | set, show, or set from the Internet |
| STATUS | system health |
| ATT STATE \| ATT LOG \| ATT TEST | attendance state, last events, M4 self-test |
| STORE STATUS \| STORE LOG \| STORE TEST \| STORE FORMAT YES | storage |
| WIFI STATUS \| HELLO \| NOW \| PULL \| OFF \| ON \| TEST | Wi-Fi and sync (NOW = send the queue now) |
| UI TEST \| UI SHOW <1-9> \| UI STATUS | LCD screens (M7) |
| SELFTEST \| FP TEST | M3 / M2 self-tests |
| SCAN <n> \| SIM TEST \| SIM LIST \| SIM PLAY S01 FAST \| SIM STOP | SIMULATION 1 only: mock finger, M13 playback |


## 4.7 What the LCD shows (16x2)

| Screen | Row 1 | Row 2 |
|---|---|---|
| Idle | 12-07  10:20:05 | Place finger  <->  WiFi:ON  Q:3 (every 3 s) |
| Check in (green, 1 beep) | CHECK IN   09:00 | student name |
| Check out (green, 2 beeps) | CHECK OUT  10:30 | student name |
| Duplicate (red, silent) | Already scanned | student name |
| Unknown finger (red, long beep) | UNKNOWN FINGER | Not enrolled |
| Storage / sync | Mem:OK Q:37 | WiFi:ON  S:25s |
| Enrollment | ENROLL slot 5 | Place finger 1/2 ... |
| Clock not set | CLOCK NOT SET! | Use SETTIME/SYNC |


## 4.8 Without hardware (SIMULATION 1)

With #define SIMULATION 1 the board (or any ESP32 alone) uses a mock sensor and a mock clock: SCAN 1 = finger 1. SIM TEST plays 3 of the M13 scenarios and must print "M13 SIM RESULT: 3 passed, 0 failed". A playback switches Wi-Fi sync off and removes its own scans, so nothing reaches the course Sheet; type WIFI ON and SETTIME after it.


Full guide: Setup_and_User_Guide.pdf
