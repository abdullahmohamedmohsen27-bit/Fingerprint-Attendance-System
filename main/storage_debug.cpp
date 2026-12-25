#include "storage_debug.h"
#include "storage_test.h"
#include "storage.h"
#include "rtc.h"
#include <string.h>
#include <LittleFS.h>

// Upper-case, trimmed copy so "store status" works like other commands
static void upperCopy(const char* in, char* out, size_t n)
{
    size_t k = 0;
    while (*in == ' ') in++;
    while (*in && k + 1 < n) { char c = *in++; out[k++] = (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c; }
    while (k > 0 && out[k - 1] == ' ') k--;
    out[k] = '\0';
}

bool storeDebugCommand(const char* raw){if(!raw)return false;char line[32];upperCopy(raw,line,sizeof(line));if(strncmp(line,"STORE",5)|| (line[5]&&line[5]!=' '))return false;
 // STORE FORMAT YES: first-time setup of a blank ESP32 / Wokwi flash. Erases all M5 data.
 if(!strcmp(line,"STORE FORMAT")){Serial.println("[M5] This ERASES the roster, state and unsent queue. Type: STORE FORMAT YES");return true;}
 if(!strcmp(line,"STORE FORMAT YES")){
   if(adminBusy()){Serial.println("[M5] Enrollment busy");return true;}
   bool ok=LittleFS.format()&&storeInit();
   attInit();
   Serial.println(ok?"[M5] Flash formatted, storage ready. Restart the ESP32 (EN button) so every module starts clean."
                    :"[M5] Format FAILED - check Tools > Partition Scheme has a SPIFFS/LittleFS partition");
   return true;}
 if(!strcmp(line,"STORE STATUS")){Serial.printf("[M5] ready=%d pending=%u/%u students=%u\n",storeReady(),storePendingCount(),STORE_CAPACITY,adminStudentCount());}
 else if(!strcmp(line,"STORE LOG")){AttendanceEvent batch[20];uint16_t n=storeReadBatch(batch,20);for(uint16_t i=0;i<n;i++){char t[RTC_DATETIME_LEN];rtcFormat(batch[i].epoch,t,sizeof(t));Serial.printf("%s slot=%u %s %s\n",batch[i].eventId.c_str(),batch[i].slot,t,attStatusText(batch[i].status));}Serial.printf("Showing %u of %u pending\n",n,storePendingCount());}
 else if(!strcmp(line,"STORE TEST")){if(adminBusy())Serial.println("[M5] Enrollment busy");else storeSelfTest();}
 else { Serial.println("STORE STATUS | STORE LOG | STORE TEST | STORE FORMAT"); }
 return true;
}
