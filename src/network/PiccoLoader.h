#pragma once

#include "PiccoBootRecord.h"

// Flash access for the Picco A/B loader's boot state. Picco builds only.
namespace picco_loader {

struct BootState {
  BootRecord records[2];  // sector 0 and sector 1, as read
  int newest;             // pickNewest() of the two, or -1
};

// Copy this firmware runs from (its image starts at 0x100000 or 0x820000), or
// kNoSlot when it runs from anywhere else, such as 0xE0000 without the loader.
int runningSlot();

// The loader boots this firmware. A valid record is not required: with none, the loader boots copy A.
bool isPresent();

bool readState(BootState& out);

// Seals `rec`, erases the sector that does not hold `current`'s newest record,
// writes `rec` there and reads it back. Refuses without the loader, because
// then the boot-state sectors lie inside the running image. Needs the
// write-permission wrap in PiccoLoader.cpp (picco* environments). On success `current`
// is updated to include `rec`, so it can serve the next write.
bool writeRecord(BootState& current, BootRecord& rec);

}  // namespace picco_loader
