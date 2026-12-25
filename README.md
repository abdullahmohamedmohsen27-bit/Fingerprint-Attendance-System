# Smart Fingerprint-Based Student Attendance System

An IoT attendance system for Computer Architecture lectures. An **ESP32** and an **R307 fingerprint sensor** record check-in and check-out, a **DS3231** clock stamps the time, and **Google Sheets** calculates each student's duration, marking them present if they stay at least 50% of their group's average time.

![The device mounted next to a lecture-room door](docs/device.jpg)

*Team 26 — CSC2104 Computer Architecture*

---

## Features

- **Fingerprint identification:** each enrolled fingerprint is linked to the student's full name, university ID and group.
- **Automatic check-in / check-out:** no buttons. The first scan of the day is a check-in, the next a check-out, and so on; repeated scans within 10 seconds are ignored.
- **Accurate time:** the DS3231 real-time clock keeps the date and time, even without Wi-Fi.
- **Instant feedback:** a 16×2 LCD shows the name and result; a green LED means accepted, red means unknown finger.
- **Offline-safe:** up to 2000 scans are stored on the board and uploaded when Wi-Fi returns, each keeping its original time.
- **Automatic marks:** after each lecture, the Sheet calculates every student's minutes and the group average. Students who stay at least 50% of the average get the mark (the percentage can be changed in the Sheet).
- **Built to scale:** whole-class import from Excel, 6 subjects in one Sheet, weekly lectures (W1–W12) per group, students repeating a course, and up to 999 students on each of two boards.
- **Live dashboard** for the instructor.

## How it works

```mermaid
flowchart LR
    F[Finger on R307] --> E[ESP32<br/>IN / OUT decision]
    R[DS3231 clock] --> E
    E --> L[LCD + LEDs]
    E --> Q[(Flash queue<br/>2000 scans)]
    Q -- HTTPS POST --> G[Google Apps Script<br/>web app]
    G --> S[(Google Sheet)]
    S --> D[Live dashboard<br/>and attendance tabs]
    S -- student list, 20 per page --> E
```

## Hardware

| Part | Role | Connection |
|---|---|---|
| ESP32 DevKit (30-pin) | Runs the firmware, Wi-Fi, flash storage | USB 5 V |
| R307 fingerprint sensor | Captures, stores and matches fingerprints (up to 1000) | UART, 57600 baud |
| LCD 16×2 with I2C backpack | Prompts, names, results | I2C, address 0x27 |
| DS3231 RTC | Battery-backed date and time | I2C, address 0x68 |
| Green and red LEDs | Accepted / rejected | GPIO, with 220–330 Ω resistors |

The exact pins are set in [`main/config.h`](main/config.h). If the sensor does not respond, swap the RX/TX pin numbers there (or the two wires).

## Repository layout

```
main/        ESP32 firmware (Arduino sketch: open main/main.ino)
cloud/       Google Apps Script files (web app, marks, class import, dashboard)
tools/       Small sketches to test the R307 sensor and the ESP32 pins
docs/        Paper, presentation, user guides and the device photo
```

## Setup

### 1. Google Sheet and Apps Script
1. Create a Google Sheet, then open **Extensions → Apps Script**.
2. Copy every file from `cloud/` into the Apps Script project (same names).
3. In **Project Settings → Script Properties**, add `SYNC_KEY` with a secret value of your choice.
4. **Deploy → New deployment → Web app** (execute as *Me*, access *Anyone*). Copy the web-app URL.
5. Reload the Sheet and use the new menu to import your class list from Excel.

### 2. Firmware
1. Install the **Arduino IDE** and the **ESP32** board package (Espressif, core 3.x).
2. Install the libraries **Adafruit Fingerprint Sensor Library**, **LiquidCrystal I2C** and **ArduinoJson**.
3. Open `main/main.ino` and edit `main/sync_config.h`:
   - `WIFI_SSID` / `WIFI_PASSWORD`: your 2.4 GHz Wi-Fi or phone hotspot
   - `SYNC_URL`: the web-app URL from step 1
   - `SYNC_KEY`: the same secret as in Script Properties
   - `DEVICE_ID`: `ESP32-01` for board 1, `ESP32-02` for board 2
4. Board: **ESP32 Dev Module**, then **Upload**. Keep *Erase All Flash Before Sketch Upload* **disabled**.

### 3. Enrol students (Serial Monitor, 115200 baud)
```
WIFI PULL                 download this board's students from the Sheet
GROUPS                    list the groups
LIST H2                   students of group H2 and their slots
ENROLL ALL H2             enrol everyone in H2 without a fingerprint
ENROLL 474 476 488        enrol only these slots, one after another
```

### 4. Run a lecture
In the **Lectures** tab, set the cell for the subject, group and week (e.g. *SA / H2 / W1*) to **Ready** when the lecture starts and **Closed** when it ends. Minutes and marks appear in that subject's attendance tab.

## Testing

The firmware and cloud scripts were tested with host-based unit tests, a regression oracle of 25 marking scenarios, a simulated full term (53,724 scans) and on the real board with a class list of 741 students. See [`docs/TEST_REPORT.md`](docs/TEST_REPORT.md) and the paper in [`docs/Paper_IEEE.pdf`](docs/Paper_IEEE.pdf).

## Documents

- [Paper (IEEE format)](docs/Paper_IEEE.pdf)
- [Presentation (PDF)](docs/Presentation.pdf) · [PowerPoint](docs/Presentation.pptx)
- [Setup guide for all subjects — English](docs/guides/All_Subjects_Guide_v6_EN.pdf) · [Arabic](docs/guides/All_Subjects_Guide_v6_AR.pdf)
- [Arduino IDE instructions](docs/ARDUINO_IDE_INSTRUCTIONS.md)

## Team

Team 26 — CSC2104 Computer Architecture

- Abdullah Mohamed 692501239
- Mustafa Sadek 692501335
- Nour Ali 692500506
- Mohamed Ahmed 692501267
- Huda Mahmoud 692501209

## Security note

Never commit your real `SYNC_URL`, `SYNC_KEY` or Wi-Fi password. If a key is ever published, change it in Script Properties and in `sync_config.h`, then upload the firmware again.
