#include "storage_test.h"
#include "storage.h"
#include <stdio.h>
#include <stdlib.h>
static AttendanceEvent eventFor(unsigned i){AttendanceEvent e{};e.slot=1+i%MAX_STUDENTS;e.epoch=1796292000u+i*11;char id[20];attMakeEventId(e.epoch,e.slot,id,sizeof(id));e.eventId=id;e.status=(i/MAX_STUDENTS)%2?AttendanceStatus::ATT_OUT:AttendanceStatus::ATT_IN;return e;}
static unsigned passed,failed;
static void check(bool ok,const char* label){if(ok)passed++;else failed++;Serial.printf("%s %s\n",ok?"PASS":"FAIL",label);}
bool storeSelfTest(){passed=failed=0;if(!storeTestBegin()){Serial.println("FAIL test namespace init");storeTestEnd();attInit();return false;}
 bool ok=true;for(unsigned i=0;i<500;i++)if(storeAppend(eventFor(i))!=AttStoreResult::OK){ok=false;break;}AttendanceEvent batch[20];ok=ok&&storePendingCount()==500&&storeReadBatch(batch,20)==20;for(unsigned i=0;i<20&&ok;i++)ok=batch[i].eventId==eventFor(i).eventId;check(ok,"1: 500 writes and batch read");
 ok=true;for(unsigned i=0;i<10;i++){if(!storeTestTornTail()||!storeInit()||storePendingCount()!=500){ok=false;break;}}check(ok,"2: 10 torn-tail recovery cycles (simulated)");
 String ids[100];for(unsigned i=0;i<100;i++)ids[i]=eventFor(i*2).eventId;ok=storeAck(ids,100)&&storePendingCount()==400&&storeReadBatch(batch,20)==20&&batch[0].eventId==eventFor(1).eventId;ok=ok&&storeAck(ids,100)&&storePendingCount()==400;check(ok,"3: exact and idempotent ACK of 100 IDs");
 ok=true;for(unsigned i=0;i<1600;i++)if(storeAppend(eventFor(i+500))!=AttStoreResult::OK){ok=false;break;}check(ok&&storePendingCount()==2000&&storeAppend(eventFor(2200))==AttStoreResult::FULL,"4: 2000 cap");
 AttStudentState* states=(AttStudentState*)calloc(MAX_STUDENTS+1,sizeof(AttStudentState)); /* v5: heap, only during the test */ AttStudentState a{true,true,1796292000u,20791u};ok=states&&storeSaveState(1,a)&&storeInit()&&storeLoadStates(states,MAX_STUDENTS)&&states[1].valid&&states[1].inside&&states[1].lastEpoch==a.lastEpoch&&states[1].day==a.day;free(states);check(ok,"5: state save and reload");
 StudentRecord r{};r.slot=1;r.uid=202600001;r.active=true;r.enrolled=true;r.group="G1";r.name="Test Student";StudentRecord restored{};check(storeSaveStudent(r)&&storeInit()&&storeReadStudent(1,restored)&&restored.uid==r.uid&&restored.group==r.group&&restored.name==r.name&&restored.enrolled&&storeDeleteStudent(1)&&!storeReadStudent(1,restored),"6: roster write/reload/delete (isolated)");
 // Start clean for M4 integration. No admin table changes.
 ok=storeTestEnd()&&storeTestBegin()&&attInit();AttendanceEvent e;ok=ok&&attProcessAt(1,1796292000u,e)==AttendanceStatus::ATT_IN&&attProcessAt(1,1796292003u,e)==AttendanceStatus::ATT_DUPLICATE&&storeInit()&&attInit()&&attProcessAt(1,1796292011u,e)==AttendanceStatus::ATT_OUT&&storePendingCount()==2;check(ok,"7: M4 IN / duplicate / reboot / OUT");
 ok=storeTestEnd()&&attInit();check(ok,"8: production namespace restored");Serial.printf("[M5] %u passed, %u failed\n",passed,failed);return failed==0;}
