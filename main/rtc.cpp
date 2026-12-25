// ======================================================
// M3 - CLOCK (DS3231 + mock)
// ======================================================
//
// One shared logic layer (software clock, monotonic guard,
// formatting, NTP) on top of two small drivers:
//
//   SIMULATION == 0 : DS3231 over I2C (Wire)
//   SIMULATION == 1 : mock chip counting from build time
// ======================================================

#include "rtc.h"
#include <stdio.h>
#include <time.h>
#include <WiFi.h>

#if !SIMULATION
#include <Wire.h>
#endif


// ======================================================
// SHARED STATE
// ======================================================

static const int32_t  TZ_SECONDS      = (int32_t)TIMEZONE_OFFSET_HOURS * 3600L;

// Small backward steps (read jitter) are held; a bigger
// jump back means the chip was reset and is accepted.
static const uint32_t MAX_BACKSTEP_S  = 60;

// 2000-01-01 00:00:00 and 2099-12-31 23:59:59 (UTC)
static const uint32_t EPOCH_2000      = 946684800UL;
static const uint32_t EPOCH_2099_END  = 4102444799UL;

static bool     hwPresent    = false;
static bool     lostPower    = false;
static bool     everSet      = false;

// Software clock: time = baseEpoch + (millis - baseMillis) / 1000
static uint32_t baseEpoch    = 0;
static uint32_t baseMillis   = 0;
static uint32_t lastHwReadMs = 0;
static bool     haveHwRead   = false;
static uint32_t lastReturned = 0;

static bool     ntpActive    = false;
static uint32_t ntpStartMs   = 0;


// ======================================================
// PURE DATE HELPERS
// ======================================================
// Algorithms from Howard Hinnant's "chrono-compatible
// low-level date algorithms" (public domain).

bool rtcIsLeapYear(uint16_t y)
{
    return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}


uint8_t rtcDaysInMonth(uint16_t y, uint8_t m)
{
    static const uint8_t days[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };

    if (m < 1 || m > 12) return 0;
    if (m == 2 && rtcIsLeapYear(y)) return 29;

    return days[m - 1];
}


static int32_t daysFromCivil(int32_t y, uint32_t m, uint32_t d)
{
    y -= (m <= 2) ? 1 : 0;

    const int32_t  era = (y >= 0 ? y : y - 399) / 400;
    const uint32_t yoe = (uint32_t)(y - era * 400);
    const uint32_t mp  = (m > 2) ? (m - 3) : (m + 9);
    const uint32_t doy = (153 * mp + 2) / 5 + d - 1;
    const uint32_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;

    return era * 146097 + (int32_t)doe - 719468;
}


uint32_t rtcToEpoch(const RtcDateTime& dt)
{
    int32_t days = daysFromCivil(dt.year, dt.month, dt.day);

    return (uint32_t)days * 86400U
         + (uint32_t)dt.hour * 3600U
         + (uint32_t)dt.minute * 60U
         + (uint32_t)dt.second;
}


void rtcFromEpoch(uint32_t epoch, RtcDateTime& dt)
{
    uint32_t days = epoch / 86400U;
    uint32_t secs = epoch % 86400U;

    dt.hour   = (uint8_t)(secs / 3600);
    dt.minute = (uint8_t)((secs % 3600) / 60);
    dt.second = (uint8_t)(secs % 60);

    const uint32_t z   = days + 719468;
    const uint32_t era = z / 146097;
    const uint32_t doe = z - era * 146097;
    const uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const uint32_t mp  = (5 * doy + 2) / 153;
    const uint32_t d   = doy - (153 * mp + 2) / 5 + 1;
    const uint32_t m   = (mp < 10) ? mp + 3 : mp - 9;
    const uint32_t y   = yoe + era * 400 + ((m <= 2) ? 1 : 0);

    dt.year  = (uint16_t)y;
    dt.month = (uint8_t)m;
    dt.day   = (uint8_t)d;
}


static bool validDateTime(const RtcDateTime& dt)
{
    return dt.month >= 1 && dt.month <= 12 &&
           dt.day   >= 1 && dt.day <= rtcDaysInMonth(dt.year, dt.month) &&
           dt.hour  <= 23 && dt.minute <= 59 && dt.second <= 59;
}


// Local time of the moment the sketch was compiled
static uint32_t buildEpochUtc()
{
    static const char* months = "JanFebMarAprMayJunJulAugSepOctNovDec";

    const char* date = __DATE__;   // "Dec  3 2026"
    const char* tim  = __TIME__;   // "14:02:11"

    RtcDateTime dt;
    dt.month = 1;

    for (uint8_t i = 0; i < 12; i++)
    {
        if (date[0] == months[i * 3] && date[1] == months[i * 3 + 1] && date[2] == months[i * 3 + 2])
        {
            dt.month = (uint8_t)(i + 1);
            break;
        }
    }

    dt.day    = (uint8_t)((date[4] == ' ' ? 0 : (date[4] - '0') * 10) + (date[5] - '0'));
    dt.year   = (uint16_t)((date[7] - '0') * 1000 + (date[8] - '0') * 100 + (date[9] - '0') * 10 + (date[10] - '0'));
    dt.hour   = (uint8_t)((tim[0] - '0') * 10 + (tim[1] - '0'));
    dt.minute = (uint8_t)((tim[3] - '0') * 10 + (tim[4] - '0'));
    dt.second = (uint8_t)((tim[6] - '0') * 10 + (tim[7] - '0'));

    if (!validDateTime(dt)) return EPOCH_2000;

    return (uint32_t)((int64_t)rtcToEpoch(dt) - TZ_SECONDS);
}


// ======================================================
// REAL DRIVER  (DS3231, SIMULATION == 0)
// ======================================================
#if !SIMULATION

static const uint8_t DS_REG_TIME    = 0x00;
static const uint8_t DS_REG_CONTROL = 0x0E;
static const uint8_t DS_REG_STATUS  = 0x0F;
static const uint8_t DS_OSF         = 0x80;   // oscillator stopped = lost power
static const uint8_t DS_EOSC        = 0x80;   // 1 = oscillator off on battery

static uint8_t bcd2bin(uint8_t v) { return (uint8_t)((v >> 4) * 10 + (v & 0x0F)); }
static uint8_t bin2bcd(uint8_t v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }


static bool dsRead(uint8_t reg, uint8_t* buf, uint8_t n)
{
    Wire.beginTransmission((uint8_t)RTC_I2C_ADDRESS);
    Wire.write(reg);

    if (Wire.endTransmission() != 0) return false;

    if (Wire.requestFrom((uint8_t)RTC_I2C_ADDRESS, n) != n) return false;

    for (uint8_t i = 0; i < n; i++) buf[i] = (uint8_t)Wire.read();

    return true;
}


static bool dsWrite(uint8_t reg, const uint8_t* buf, uint8_t n)
{
    Wire.beginTransmission((uint8_t)RTC_I2C_ADDRESS);
    Wire.write(reg);

    for (uint8_t i = 0; i < n; i++) Wire.write(buf[i]);

    return Wire.endTransmission() == 0;
}


static bool drvBegin()
{
    Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN);

    Wire.beginTransmission((uint8_t)RTC_I2C_ADDRESS);

    return Wire.endTransmission() == 0;
}


static bool drvRead(uint32_t& epoch)
{
    uint8_t r[7];

    if (!dsRead(DS_REG_TIME, r, 7)) return false;

    RtcDateTime dt;

    dt.second = bcd2bin(r[0] & 0x7F);
    dt.minute = bcd2bin(r[1] & 0x7F);

    if (r[2] & 0x40)    // 12-hour mode (we always write 24-hour)
    {
        uint8_t h = (uint8_t)(bcd2bin(r[2] & 0x1F) % 12);
        dt.hour = (uint8_t)((r[2] & 0x20) ? h + 12 : h);
    }
    else
    {
        dt.hour = bcd2bin(r[2] & 0x3F);
    }

    dt.day   = bcd2bin(r[4] & 0x3F);
    dt.month = bcd2bin(r[5] & 0x1F);
    dt.year  = (uint16_t)(2000 + bcd2bin(r[6]));

    if (!validDateTime(dt)) return false;

    epoch = rtcToEpoch(dt);
    return true;
}


static bool drvWrite(uint32_t epoch)
{
    RtcDateTime dt;
    rtcFromEpoch(epoch, dt);

    if (dt.year < 2000 || dt.year > 2099) return false;

    uint8_t r[7];

    r[0] = bin2bcd(dt.second);
    r[1] = bin2bcd(dt.minute);
    r[2] = bin2bcd(dt.hour);                                 // 24-hour
    r[3] = (uint8_t)(((epoch / 86400U) + 4) % 7 + 1);       // 1 = Sunday
    r[4] = bin2bcd(dt.day);
    r[5] = bin2bcd(dt.month);
    r[6] = bin2bcd((uint8_t)(dt.year - 2000));

    if (!dsWrite(DS_REG_TIME, r, 7)) return false;

    // Keep the oscillator running on battery
    uint8_t ctrl;
    if (dsRead(DS_REG_CONTROL, &ctrl, 1) && (ctrl & DS_EOSC))
    {
        ctrl = (uint8_t)(ctrl & ~DS_EOSC);
        dsWrite(DS_REG_CONTROL, &ctrl, 1);
    }

    // Clear the lost-power flag
    uint8_t st;
    if (!dsRead(DS_REG_STATUS, &st, 1)) return false;

    st = (uint8_t)(st & ~DS_OSF);

    return dsWrite(DS_REG_STATUS, &st, 1);
}


static bool drvLostPower()
{
    uint8_t st;

    if (!dsRead(DS_REG_STATUS, &st, 1)) return false;

    return (st & DS_OSF) != 0;
}


// ======================================================
// MOCK DRIVER  (SIMULATION == 1)
// ======================================================
#else

static bool     simPresent    = true;
static bool     simLost       = false;
static bool     simStarted    = false;
static uint32_t simBaseEpoch  = 0;
static uint32_t simBaseMillis = 0;
static int32_t  simOffset     = 0;


static bool drvBegin()
{
    if (!simStarted)
    {
        simStarted    = true;
        simBaseEpoch  = buildEpochUtc();
        simBaseMillis = millis();
    }

    return simPresent;
}


static bool drvRead(uint32_t& epoch)
{
    if (!simPresent) return false;

    epoch = (uint32_t)((int64_t)simBaseEpoch + (millis() - simBaseMillis) / 1000 + simOffset);
    return true;
}


static bool drvWrite(uint32_t epoch)
{
    if (!simPresent) return false;

    simBaseEpoch  = epoch;
    simBaseMillis = millis();
    simOffset     = 0;
    simLost       = false;
    return true;
}


static bool drvLostPower()
{
    return simPresent && simLost;
}


void rtcSimSetPresent(bool present)
{
    simPresent = present;
}


void rtcSimPowerLoss()
{
    // A DS3231 without battery restarts at 2000-01-01
    simLost       = true;
    simBaseEpoch  = EPOCH_2000;
    simBaseMillis = millis();
    simOffset     = 0;
    lostPower     = true;
}


void rtcSimAdvance(int32_t seconds)
{
    simOffset += seconds;
}

#endif  // SIMULATION


// ======================================================
// CORE API
// ======================================================

bool rtcInit()
{
    hwPresent    = drvBegin();
    lostPower    = false;
    everSet      = false;
    haveHwRead   = false;
    lastReturned = 0;
    ntpActive    = false;

    baseEpoch    = buildEpochUtc();
    baseMillis   = millis();

    char text[RTC_DATETIME_LEN];

    if (!hwPresent)
    {
        Serial.println("[M3] DS3231 not found - using software clock (set it with SETTIME)");
        return false;
    }

    lostPower = drvLostPower();

    uint32_t hw;

    if (drvRead(hw))
    {
        baseEpoch    = hw;
        baseMillis   = millis();
        lastHwReadMs = baseMillis;
        haveHwRead   = true;
    }
    else
    {
        lostPower = true;   // registers hold garbage
    }

    rtcFormat(baseEpoch, text, sizeof(text));

    Serial.print("[M3] DS3231 OK, time: ");
    Serial.println(text);

    if (lostPower)
    {
        Serial.println("[M3] WARNING: RTC lost power - time is wrong. Use SETTIME or SYNC.");
    }

    return true;
}


uint32_t rtcNow()
{
    uint32_t now = millis();

#if SIMULATION
    bool refresh = hwPresent;   // mock chip is free to read
#else
    bool refresh = hwPresent && (!haveHwRead || now - lastHwReadMs >= RTC_REFRESH_MS);
#endif

    if (refresh)
    {
        uint32_t hw;

        if (drvRead(hw))
        {
            baseEpoch  = hw;
            baseMillis = now;
            haveHwRead = true;
        }

        lastHwReadMs = now;
    }

    uint32_t t = baseEpoch + (now - baseMillis) / 1000;

    if (t < lastReturned)
    {
        uint32_t back = lastReturned - t;

        if (back <= MAX_BACKSTEP_S)
        {
            t = lastReturned;          // hold: never go backwards
        }
        else
        {
            Serial.print("[M3] WARNING: clock jumped back ");
            Serial.print((unsigned long)back);
            Serial.println(" s (RTC reset?)");
        }
    }

    lastReturned = t;
    return t;
}


bool rtcSet(uint32_t utcEpoch)
{
    if (utcEpoch < EPOCH_2000 || utcEpoch > EPOCH_2099_END) return false;

    if (hwPresent && !drvWrite(utcEpoch)) return false;

    baseEpoch    = utcEpoch;
    baseMillis   = millis();
    lastHwReadMs = baseMillis;
    haveHwRead   = hwPresent;
    lastReturned = utcEpoch;
    lostPower    = false;
    everSet      = true;

    return true;
}


bool rtcIsPresent()
{
    return hwPresent;
}


bool rtcLostPower()
{
    return lostPower;
}


bool rtcTimeValid()
{
    return hwPresent ? !lostPower : everSet;
}


// ======================================================
// FORMATTING / PARSING
// ======================================================

static void localParts(uint32_t utcEpoch, RtcDateTime& dt)
{
    rtcFromEpoch((uint32_t)((int64_t)utcEpoch + TZ_SECONDS), dt);
}


void rtcFormat(uint32_t utcEpoch, char* buf, size_t len)
{
    RtcDateTime dt;
    localParts(utcEpoch, dt);

    snprintf(buf, len, "%04u-%02u-%02u %02u:%02u:%02u",
             (unsigned)dt.year, (unsigned)dt.month, (unsigned)dt.day,
             (unsigned)dt.hour, (unsigned)dt.minute, (unsigned)dt.second);
}


void rtcFormatDate(uint32_t utcEpoch, char* buf, size_t len)
{
    RtcDateTime dt;
    localParts(utcEpoch, dt);

    snprintf(buf, len, "%04u-%02u-%02u",
             (unsigned)dt.year, (unsigned)dt.month, (unsigned)dt.day);
}


void rtcFormatTime(uint32_t utcEpoch, char* buf, size_t len)
{
    RtcDateTime dt;
    localParts(utcEpoch, dt);

    snprintf(buf, len, "%02u:%02u:%02u",
             (unsigned)dt.hour, (unsigned)dt.minute, (unsigned)dt.second);
}


// Reads exactly n digits
static bool readDigits(const char*& p, uint8_t n, uint16_t& out)
{
    out = 0;

    for (uint8_t i = 0; i < n; i++)
    {
        if (p[i] < '0' || p[i] > '9') return false;
        out = (uint16_t)(out * 10 + (p[i] - '0'));
    }

    p += n;
    return true;
}


bool rtcParse(const char* text, uint32_t& utcEpoch)
{
    if (text == nullptr) return false;

    const char* p = text;
    uint16_t y, mo, d, h, mi, s;

    if (!readDigits(p, 4, y))  return false;
    if (*p++ != '-')           return false;
    if (!readDigits(p, 2, mo)) return false;
    if (*p++ != '-')           return false;
    if (!readDigits(p, 2, d))  return false;
    if (*p != ' ' && *p != 'T') return false;
    p++;
    if (!readDigits(p, 2, h))  return false;
    if (*p++ != ':')           return false;
    if (!readDigits(p, 2, mi)) return false;
    if (*p++ != ':')           return false;
    if (!readDigits(p, 2, s))  return false;
    if (*p != '\0')            return false;

    if (y < RTC_MIN_YEAR || y > RTC_MAX_YEAR) return false;

    RtcDateTime dt;
    dt.year   = y;
    dt.month  = (uint8_t)mo;
    dt.day    = (uint8_t)d;
    dt.hour   = (uint8_t)h;
    dt.minute = (uint8_t)mi;
    dt.second = (uint8_t)s;

    if (!validDateTime(dt)) return false;

    utcEpoch = (uint32_t)((int64_t)rtcToEpoch(dt) - TZ_SECONDS);
    return true;
}


// ======================================================
// NTP
// ======================================================

bool rtcNtpStart()
{
    if (ntpActive) return true;

    if (WiFi.status() != WL_CONNECTED) return false;

    // UTC: the timezone is applied only when formatting
    configTime(0, 0, "pool.ntp.org", "time.google.com");

    ntpActive  = true;
    ntpStartMs = millis();
    return true;
}


bool rtcNtpActive()
{
    return ntpActive;
}


void rtcUpdate()
{
    if (!ntpActive) return;

    time_t t = time(nullptr);

    if (t > (time_t)1700000000)     // system clock has real time
    {
        ntpActive = false;

        if (rtcSet((uint32_t)t))
        {
            char text[RTC_DATETIME_LEN];
            rtcFormat((uint32_t)t, text, sizeof(text));

            Serial.print("[M3] NTP sync OK: ");
            Serial.println(text);
        }
        else
        {
            Serial.println("[M3] NTP sync: could not write the RTC");
        }
    }
    else if (millis() - ntpStartMs >= RTC_NTP_TIMEOUT_MS)
    {
        ntpActive = false;
        Serial.println("[M3] NTP sync timed out");
    }
}
