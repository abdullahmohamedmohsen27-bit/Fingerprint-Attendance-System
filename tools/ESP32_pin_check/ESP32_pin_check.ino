// ESP32_pin_check.ino - tests the ESP32's own UART2 pins (GPIO16 / GPIO17) WITHOUT the R307.
//
// 1) Unplug the R307 cable at the SENSOR end (the small white connector on the sensor).
// 2) Put ONE jumper wire between the ESP32 pins RX2 (GPIO16) and TX2 (GPIO17).
//    On the 30-pin board they are next to each other.
// 3) Upload, open Serial Monitor (New Line, 115200 baud), press EN.
// 4) Then take the jumper off: the message must change to "NOTHING BACK".

void setup()
{
    Serial.begin(115200);
    delay(1000);
    Serial.println();
    Serial.println("=== ESP32 PIN CHECK (GPIO16 <-> GPIO17) ===");
    Serial2.begin(57600, SERIAL_8N1, 16, 17);   // RX2 = GPIO16, TX2 = GPIO17 (same as the project)
}

void loop()
{
    while (Serial2.available()) Serial2.read();     // clear old bytes

    const char *msg = "HELLO123";
    Serial2.print(msg);                             // send out of GPIO17
    delay(100);

    char got[16] = {0};
    int n = 0;
    while (Serial2.available() && n < 15) got[n++] = (char)Serial2.read();   // read on GPIO16

    if (n == 8 && strcmp(got, msg) == 0)
        Serial.println("LOOPBACK OK  -> ESP32 pins 16/17 work. The problem is the R307 or its wires.");
    else if (n == 0)
        Serial.println("NOTHING BACK -> is the jumper on RX2-TX2? If yes and firm: ESP32 pins 16/17 are damaged.");
    else
    {
        Serial.print("WRONG BYTES (");
        Serial.print(n);
        Serial.println(") -> loose jumper or noise; press the jumper firmly and watch again.");
    }
    delay(1000);
}
