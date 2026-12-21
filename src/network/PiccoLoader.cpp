#include "PiccoLoader.h"

#if FREEINK_DEVICE_PICCO

#include <Logging.h>
#include <esp_app_desc.h>
#include <esp_flash.h>
#include <spi_flash_mmap.h>

#include <cstring>

namespace picco_loader {

namespace {

int findRunningSlot() {
  // The app descriptor sits at a fixed offset from the image start, so its flash
  // address gives the image base (an address elsewhere in the image would not).
  const size_t phys = spi_flash_cache2phys(esp_app_get_description());
  if (phys == SPI_FLASH_CACHE2PHYS_FAIL) return kNoSlot;
  return slotOfAppDesc(static_cast<uint32_t>(phys));
}

}  // namespace

int runningSlot() {
  // The running copy cannot change until the next boot. Found once, because the
  // write-permission wrap asks on every flash erase and write, and the lookup
  // takes the MMU mutex. Two tasks racing here both store the same value.
  static int slot = kSlotUnknown;
  if (slot == kSlotUnknown) slot = findRunningSlot();
  return slot;
}

bool isPresent() { return runningSlot() != kNoSlot; }

bool loaderVersion(char* out, size_t outSize) {
  if (out == nullptr || outSize == 0) return false;
  out[0] = '\0';
  if (!isPresent()) return false;
  // Read only: no write-permission wrap needed. esp_app_desc_t's layout is the
  // same one the loader's stage1.c fills in (it pins it with a static_assert).
  esp_app_desc_t desc;
  if (esp_flash_read(nullptr, &desc, kLoaderAddr + kAppDescOffset, sizeof(desc)) != ESP_OK) {
    LOG_ERR("PLDR", "loader app descriptor read failed");
    return false;
  }
  if (desc.magic_word != ESP_APP_DESC_MAGIC_WORD) return false;
  if (strncmp(desc.project_name, "picco-ab-loader", sizeof(desc.project_name)) != 0) return false;
  desc.version[sizeof(desc.version) - 1] = '\0';
  strncpy(out, desc.version, outSize - 1);
  out[outSize - 1] = '\0';
  return out[0] != '\0';
}

bool readState(BootState& out) {
  for (int i = 0; i < 2; ++i) {
    if (esp_flash_read(nullptr, &out.records[i], kStateSector[i], sizeof(BootRecord)) != ESP_OK) {
      LOG_ERR("PLDR", "boot-state read failed (sector %d)", i);
      return false;
    }
  }
  out.newest = pickNewest(out.records[0], out.records[1]);
  return true;
}

bool writeRecord(BootState& current, BootRecord& rec) {
  if (!isPresent()) {
    LOG_ERR("PLDR", "not running under the loader; boot state not written");
    return false;
  }
  seal(rec);
  if (!isValid(rec)) {
    LOG_ERR("PLDR", "refusing invalid record (active=%u state=%u fallback=%u)", rec.active, rec.state, rec.fallback);
    return false;
  }
  // A record that would not outrank the newest one would be written but never used.
  if (current.newest >= 0 && rec.seq <= current.records[current.newest].seq) {
    LOG_ERR("PLDR", "refusing seq=%u: newest is seq=%u", static_cast<unsigned>(rec.seq),
            static_cast<unsigned>(current.records[current.newest].seq));
    return false;
  }

  const int sector = targetSector(current.newest);
  const uint32_t addr = kStateSector[sector];
  if (esp_flash_erase_region(nullptr, addr, kSectorSize) != ESP_OK ||
      esp_flash_write(nullptr, &rec, addr, sizeof(rec)) != ESP_OK) {
    LOG_ERR("PLDR", "boot-state write failed (sector %d)", sector);
    return false;
  }
  BootRecord back;
  if (esp_flash_read(nullptr, &back, addr, sizeof(back)) != ESP_OK || memcmp(&back, &rec, sizeof(rec)) != 0) {
    LOG_ERR("PLDR", "boot-state read-back mismatch (sector %d)", sector);
    return false;
  }
  current.records[sector] = rec;
  current.newest = sector;
  LOG_INF("PLDR", "wrote seq=%u active=%u state=%u fallback=%u to sector %d", static_cast<unsigned>(rec.seq),
          rec.active, rec.state, rec.fallback, sector);
  return true;
}

bool canStartTrial(BootState& state) {
  if (!isPresent() || !readState(state)) return false;
  if (runningOnTrial(state.records, state.newest, runningSlot())) {
    LOG_ERR("PLDR", "running copy is still on trial (seq=%u); not starting another update",
            static_cast<unsigned>(state.records[state.newest].seq));
    return false;
  }
  return true;
}

bool trialPending() {
  BootState state;
  return isPresent() && readState(state) && runningOnTrial(state.records, state.newest, runningSlot());
}

bool confirm() {
  BootState state;
  if (!isPresent()) return true;
  if (!readState(state)) return false;
  if (!runningOnTrial(state.records, state.newest, runningSlot())) return true;
  BootRecord rec = confirmRecord(state.records, state.newest);
  if (!writeRecord(state, rec)) return false;
  LOG_INF("PLDR", "copy %c confirmed (seq=%u)", 'A' + runningSlot(), static_cast<unsigned>(rec.seq));
  return true;
}

bool startTrial(BootState& state, uint32_t len, const uint8_t sha256[32]) {
  BootRecord rec = trialRecord(state.records, state.newest, runningSlot(), len, sha256);
  return writeRecord(state, rec);
}

}  // namespace picco_loader

// ESP-IDF's check before every erase or write of the main flash. The prebuilt core
// has CONFIG_SPI_FLASH_DANGEROUS_WRITE_ABORTS=y and treats the whole `app`
// partition (loader, boot state and both copies) as the running image, so any
// write there aborts. The picco* environments link with
// -Wl,--wrap=esp_partition_main_flash_region_safe so calls from libspi_flash land
// here. It runs before the flash cache is disabled, so it may live in flash.
extern "C" bool __real_esp_partition_main_flash_region_safe(size_t addr, size_t size);

extern "C" bool __wrap_esp_partition_main_flash_region_safe(size_t addr, size_t size) {
  if (picco_loader::writeAllowed(picco_loader::runningSlot(), static_cast<uint32_t>(addr),
                                 static_cast<uint32_t>(size))) {
    return true;
  }
  return __real_esp_partition_main_flash_region_safe(addr, size);
}

#endif  // FREEINK_DEVICE_PICCO
