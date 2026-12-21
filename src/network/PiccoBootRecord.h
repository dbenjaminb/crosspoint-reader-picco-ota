#pragma once

#include <cstddef>
#include <cstdint>

// Boot-state record of the Picco A/B loader. The loader repository's
// common/boot_state/include/boot_state.h is the reference; the asserts pin the
// shared layout. See docs/picco-ab-updates.md.
namespace picco_loader {

inline constexpr uint32_t kMagic = 0x52444C50;  // "PLDR"
inline constexpr uint32_t kFormat = 1;

inline constexpr uint32_t kStateSector[2] = {0xF0000, 0xF1000};
inline constexpr uint32_t kSectorSize = 0x1000;
inline constexpr uint32_t kSlotAddr[2] = {0x100000, 0x820000};
inline constexpr uint32_t kSlotSize = 0x720000;
// The loader's own image (stage 1 + embedded stage 2), where Boox's bootloader
// starts the app partition.
inline constexpr uint32_t kLoaderAddr = 0xE0000;
// esp_app_desc_t's offset in an ESP-IDF app image: 24-byte image header, 8-byte
// segment header, then the first DROM segment, which starts with .flash.appdesc.
inline constexpr uint32_t kAppDescOffset = 0x20;

inline constexpr int kSlotA = 0;
inline constexpr int kSlotB = 1;
inline constexpr int kNoSlot = -1;
inline constexpr int kSlotUnknown = -2;  // internal: running copy not looked up yet

inline constexpr uint8_t kStateValid = 1;
inline constexpr uint8_t kStateTrial = 2;
inline constexpr uint8_t kDefaultMaxTries = 3;

struct BootRecord {
  uint32_t magic;
  uint32_t format;
  uint32_t seq;  // the higher of two valid records wins
  uint8_t active;
  uint8_t state;
  uint8_t fallback;  // copy to boot when a trial runs out of tries or fails its check
  uint8_t maxTries;
  uint32_t len[2];        // image length per copy, 0 if unknown
  uint8_t sha256[2][32];  // esptool's appended image hash per copy
  uint32_t crc32;         // zlib CRC-32 of every field above
  uint32_t tries;         // not covered by crc32: the loader clears one bit per trial boot
};
static_assert(sizeof(BootRecord) == 96, "BootRecord must match the loader's boot_state_t");
static_assert(offsetof(BootRecord, len) == 16, "BootRecord must match the loader's boot_state_t");
static_assert(offsetof(BootRecord, sha256) == 24, "BootRecord must match the loader's boot_state_t");
static_assert(offsetof(BootRecord, crc32) == 88, "BootRecord must match the loader's boot_state_t");
static_assert(offsetof(BootRecord, tries) == 92, "BootRecord must match the loader's boot_state_t");

uint32_t recordCrc(const BootRecord& r);

// The loader's rule: magic, format and CRC match, and active, fallback and state are in range.
bool isValid(const BootRecord& r);

// Index (0 or 1) of the newest valid record, or -1 when neither is valid. A tie picks 0.
int pickNewest(const BootRecord& r0, const BootRecord& r1);

int triesUsed(const BootRecord& r);

// Copy (kSlotA or kSlotB) that holds flash address `addr`, or kNoSlot. Not a
// loader test: a plain install at 0xE0000 extends into copy A's range.
int slotOf(uint32_t addr);

// Copy whose image starts at the running app descriptor's flash address `phys`
// (kSlotAddr + kAppDescOffset), or kNoSlot: a plain install at 0xE0000 gives
// 0xE0020, so no loader.
int slotOfAppDesc(uint32_t phys);

// Whether firmware running from copy `running` may erase or write [addr, addr + size):
// only when it runs under the loader (kSlotA or kSlotB), and only a non-empty range
// entirely inside the other copy or entirely inside the two boot-state sectors.
// Everything else stays with ESP-IDF's own check (which aborts inside the app partition).
bool writeAllowed(int running, uint32_t addr, uint32_t size);

// Base for the next record: the newest valid record with seq + 1, or a fresh
// VALID record for copy A with seq 1 when `newest` is -1.
BootRecord nextRecord(const BootRecord records[2], int newest);

// Whether the copy `running` is itself on trial: the newest record is TRIAL with
// `running` active. Such a copy must confirm (confirmRecord()) before an update
// may overwrite the other copy: that record's fallback is the other copy, and the
// loader's rollback boots a fallback without a full check, so a failed update
// there could leave a record pointing at a broken copy.
bool runningOnTrial(const BootRecord records[2], int newest, int running);

// The record that confirms the newest one (a TRIAL of the running copy): the same
// record, VALID, with seq + 1. Not sealed.
BootRecord confirmRecord(const BootRecord records[2], int newest);

// The record that hands the next boot to the copy other than `running`, on trial
// (kDefaultMaxTries), falling back to `running`; `len` and `sha256` are the new
// image's length and appended hash, which the loader checks before booting it.
// Built on nextRecord(), so the running copy's entry is kept. Not sealed.
BootRecord trialRecord(const BootRecord records[2], int newest, int running, uint32_t len, const uint8_t sha256[32]);

// A new record goes to the sector that does not hold the newest one, so a torn
// write leaves the newest record in charge.
int targetSector(int newest);

// Resets tries and fills crc32; call after the last field change.
void seal(BootRecord& r);

}  // namespace picco_loader
