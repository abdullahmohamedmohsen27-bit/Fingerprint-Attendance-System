// R307_check.ino  -  finds out whether the ESP32 or the R307 is the problem.
// Upload it ALONE (it is not part of the attendance program), open the Serial
// Monitor at 115200 and read the verdict. Then upload main.ino again.
//
// It tries the sensor on BOTH pin orders (16/17 and 17/16) and at 5 speeds,
// so a swapped wire or a changed baud rate is also found.

#include <Adafruit_Fingerprint.h>

Adafruit_Fingerprint finger(&Serial2);

const int  PIN_A = 16;               // RX2
const int  PIN_B = 17;               // TX2
const long BAUDS[] = { 57600, 9600, 19200, 38400, 115200 };

bool tryOnce(int rxPin, int txPin, long baud)
{
    Serial2.end();
    delay(50);
    Serial2.begin(baud, SERIAL_8N1, rxPin, txPin);
    delay(300);
    while (Serial2.available()) Serial2.read();      // clear noise
    return finger.verifyPassword();
}

void setup()
{
    Serial.begin(115200);
    delay(1500);
    Serial.println();
    Serial.println("=== R307 CHECK ===");
    Serial.println("1) ESP32: if you can read this, the ESP32 runs and its USB works. OK");
    Serial.println("2) Waiting 2 s for the sensor to finish starting...");
    delay(2000);

    // Does the sensor send ANYTHING on its own at power-up?
    Serial2.begin(57600, SERIAL_8N1, PIN_A, PIN_B);
    delay(200);

    Serial.println("3) Looking for the R307 (both pin orders, 5 speeds)...");
    const int orders[2][2] = { { PIN_A, PIN_B }, { PIN_B, PIN_A } };
    for (int o = 0; o < 2; o++)
    {
        for (unsigned b = 0; b < sizeof(BAUDS) / sizeof(BAUDS[0]); b++)
        {
            int rx = orders[o][0], tx = orders[o][1];
            Serial.print("   RX=GPIO"); Serial.print(rx);
            Serial.print(" TX=GPIO");    Serial.print(tx);
            Serial.print(" @ ");         Serial.print(BAUDS[b]);
            Serial.print(" ... ");
            if (tryOnce(rx, tx, BAUDS[b]))
            {
                Serial.println("FOUND");
                finger.getTemplateCount();
                Serial.println();
                Serial.print(">>> SENSOR IS ALIVE. Templates stored: ");
                Serial.println(finger.templateCount);
                if (o == 1)
                    Serial.println(">>> But the yellow/green wires are SWAPPED: yellow must go to RX2, green to TX2.");
                if (BAUDS[b] != 57600)
                {
                    Serial.print(">>> But it talks at ");
                    Serial.print(BAUDS[b]);
                    Serial.println(" baud: set FINGERPRINT_BAUD to this value in config.h.");
                }
                if (o == 0 && BAUDS[b] == 57600)
                    Serial.println(">>> Wiring and speed are correct. Upload main.ino again; the sensor should work.");
                Serial.println(">>> Now place a finger: the sensor light should come on.");
                return;
            }
            Serial.println("no answer");
        }
    }

    Serial.println();
    Serial.println(">>> NO ANSWER on any pins or speed.");
    Serial.println(">>> Check with a multimeter (power ON):");
    Serial.println("    - R307 red wire to black wire: about 4.5-5 V?  If ~3.3 V or 0 V -> power problem, not a dead part.");
    Serial.println("    - Every R307 wire firmly soldered / plugged at BOTH ends?");
    Serial.println(">>> If power is fine and wires are fine: the R307 (or the ESP32 pins 16/17) is damaged.");
    Serial.println("    Test the sensor on two other free pins (e.g. GPIO18 and GPIO19) by changing PIN_A / PIN_B.");
}

void loop()
{
    // After FOUND, show the sensor working: its light turns on for each picture.
    static uint32_t last = 0;
    if (millis() - last > 500)
    {
        last = millis();
        uint8_t p = finger.getImage();
        if (p == FINGERPRINT_OK) Serial.println("Finger seen!");
    }
}
