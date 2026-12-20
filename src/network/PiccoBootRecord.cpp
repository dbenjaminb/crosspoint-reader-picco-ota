#include "PiccoBootRecord.h"

#if FREEINK_DEVICE_PICCO

#include <bit>
#include <cstring>

namespace picco_loader {

namespace {

// Bitwise zlib CRC-32 (the same as esp_rom_crc32_le(0, ...)), so host tests run this code.
uint32_t crc32(const uint8_t* data, size_t len) {
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < len; ++i) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
  }
  return ~crc;
}

}  // namespace

uint32_t recordCrc(const BootRecord& r) {
  return crc32(reinterpret_cast<const uint8_t*>(&r), offsetof(BootRecord, crc32));
}

bool isValid(const BootRecord& r) {
  return r.magic == kMagic && r.format == kFormat && r.active <= kSlotB && r.fallback <= kSlotB &&
         (r.state == kStateValid || r.state == kStateTrial) && r.crc32 == recordCrc(r);
}

int pickNewest(const BootRecord& r0, const BootRecord& r1) {
  const bool v0 = isValid(r0);
  const bool v1 = isValid(r1);
  if (v0 && v1) return r1.seq > r0.seq ? 1 : 0;
  if (v0) return 0;
  if (v1) return 1;
  return -1;
}

int triesUsed(const BootRecord& r) { return std::popcount(~r.tries); }

int slotOf(uint32_t addr) {
  for (int slot = kSlotA; slot <= kSlotB; ++slot) {
    if (addr >= kSlotAddr[slot] && addr - kSlotAddr[slot] < kSlotSize) return slot;
  }
  return kNoSlot;
}

int slotOfAppDesc(uint32_t phys) {
  for (int slot = kSlotA; slot <= kSlotB; ++slot) {
    if (phys == kSlotAddr[slot] + kAppDescOffset) return slot;
  }
  return kNoSlot;
}

namespace {

bool within(uint32_t addr, uint32_t size, uint32_t start, uint32_t len) {
  const uint64_t end = static_cast<uint64_t>(addr) + size;
  return addr >= start && end <= static_cast<uint64_t>(start) + len;
}

}  // namespace

bool writeAllowed(int running, uint32_t addr, uint32_t size) {
  if ((running != kSlotA && running != kSlotB) || size == 0) return false;
  const int inactive = 1 - running;
  return within(addr, size, kSlotAddr[inactive], kSlotSize) || within(addr, size, kStateSector[0], 2 * kSectorSize);
}

BootRecord nextRecord(const BootRecord records[2], int newest) {
  if (newest == 0 || newest == 1) {
    BootRecord r = records[newest];
    ++r.seq;
    return r;
  }
  BootRecord r = {};
  r.magic = kMagic;
  r.format = kFormat;
  r.seq = 1;
  r.active = kSlotA;
  r.state = kStateValid;
  r.fallback = kSlotA;
  r.maxTries = kDefaultMaxTries;
  return r;
}

bool runningOnTrial(const BootRecord records[2], int newest, int running) {
  if (newest != 0 && newest != 1) return false;
  const BootRecord& r = records[newest];
  return isValid(r) && r.state == kStateTrial && r.active == running;
}

BootRecord confirmRecord(const BootRecord records[2], int newest) {
  BootRecord r = nextRecord(records, newest);
  r.state = kStateValid;
  return r;
}

BootRecord trialRecord(const BootRecord records[2], int newest, int running, uint32_t len, const uint8_t sha256[32]) {
  const int target = 1 - running;
  BootRecord r = nextRecord(records, newest);
  r.active = static_cast<uint8_t>(target);
  r.fallback = static_cast<uint8_t>(running);
  r.state = kStateTrial;
  r.maxTries = kDefaultMaxTries;
  r.len[target] = len;
  std::memcpy(r.sha256[target], sha256, sizeof(r.sha256[target]));
  return r;
}

int targetSector(int newest) { return newest == 0 ? 1 : 0; }

void seal(BootRecord& r) {
  r.tries = 0xFFFFFFFFu;
  r.crc32 = recordCrc(r);
}

}  // namespace picco_loader

#endif  // FREEINK_DEVICE_PICCO
