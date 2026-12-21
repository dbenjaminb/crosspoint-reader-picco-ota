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

// The loader's version string (its esp_app_desc_t.version, e.g. "20261221-picco"),
// read from its image at kLoaderAddr. False without the loader (0xE0000 then holds
// this firmware) or when the descriptor there is not the loader's.
bool loaderVersion(char* out, size_t outSize);

// Seals `rec`, erases the sector that does not hold `current`'s newest record,
// writes `rec` there and reads it back. Refuses without the loader, because
// then the boot-state sectors lie inside the running image. Needs the
// write-permission wrap in PiccoLoader.cpp (picco* environments). On success `current`
// is updated to include `rec`, so it can serve the next write.
bool writeRecord(BootState& current, BootRecord& rec);

// An update, in two steps around writing the inactive copy. canStartTrial()
// reads the boot state into `state` and refuses (false, logged) when it can't be
// read or when the running copy is itself still on trial (see runningOnTrial()).
// Call it before touching the inactive copy. After the copy has been written and
// checked, startTrial() writes the TRIAL record naming it, with the image's
// length (appended hash included) and appended SHA-256.
bool canStartTrial(BootState& state);

// A trial copy confirms itself: when the newest record is a TRIAL of the running
// copy, trialPending() is true and confirm() writes the same record as VALID
// (seq + 1), so the loader keeps booting this copy without counting tries.
// confirm() returns true when there is nothing to confirm (no loader, no trial
// of this copy). Callers must not confirm after a crash: a copy that crashed at
// start-up has to use up its tries and roll back.
bool trialPending();
bool confirm();
bool startTrial(BootState& state, uint32_t len, const uint8_t sha256[32]);

}  // namespace picco_loader
