#pragma once
#include "attendance.h"
#include "admin.h"
const uint16_t STORE_CAPACITY = 2000;
bool storeInit();
bool storeReady();
bool storeLoadRoster();
bool storeReadStudent(uint16_t slot, StudentRecord& out);
bool storeSaveStudent(const StudentRecord& student);
bool storeDeleteStudent(uint16_t slot);
// v5: true = keep roster writes in RAM (a Sheet pull), false = write them now
bool storeRosterBatch(bool on);
bool storeLoadStates(AttStudentState* states, uint16_t maxSlot);
bool storeSaveState(uint16_t slot, const AttStudentState& state);
AttStoreResult storeAppend(const AttendanceEvent& event);
uint16_t storePendingCount();
uint16_t storeReadBatch(AttendanceEvent* out, uint16_t limit);
bool storeAck(const String* ids, size_t count);
// Test namespace only; never erases production files.
bool storeTestBegin();
bool storeTestEnd();
bool storeTestTornTail();

bool storeMemOk();      // v6: the state cache got its memory
