#pragma once

#include <string>

class OtaUpdater {
  bool updateAvailable = false;
  std::string latestVersion;
  std::string otaUrl;
  size_t otaSize = 0;
  size_t processedSize = 0;
  size_t totalSize = 0;

 public:
  using ProgressCallback = void (*)(void* ctx);

  enum OtaUpdaterError {
    OK = 0,
    NO_UPDATE,
    HTTP_ERROR,
    JSON_PARSE_ERROR,
    UPDATE_OLDER_ERROR,
    INTERNAL_UPDATE_ERROR,
    OOM_ERROR,
    WRONG_DEVICE_ERROR,
    NOT_AB_CAPABLE_ERROR,    // Picco A/B: the image lacks the A/B marker (PiccoAbMarker.h)
    RESTART_FIRST_ERROR,     // Picco A/B: the running copy is still on trial, or its boot state is unreadable
    INVALID_FIRMWARE_ERROR,  // Picco A/B: the downloaded file failed the image check
    WRITE_FAILED_ERROR,      // Picco A/B: erasing, writing or reading back the inactive copy failed
  };

  size_t getProcessedSize() const { return processedSize; }

  size_t getTotalSize() const { return totalSize; }

  OtaUpdater() = default;
  bool isUpdateNewer() const;
  const std::string& getLatestVersion() const;
  OtaUpdaterError checkForUpdate();
  OtaUpdaterError installUpdate(ProgressCallback onProgress = nullptr, void* ctx = nullptr);

// FREEINK_DEVICE_PICCO comes from the build flags (BoardConfig.h, which defaults
// it to 0, pulls Arduino.h, kept out of this header).
#if defined(FREEINK_DEVICE_PICCO) && FREEINK_DEVICE_PICCO
 private:
  // Picco: download to the SD card, then firmware_flash's checked SD update path.
  OtaUpdaterError installFromSdCard(ProgressCallback onProgress, void* ctx);
#endif
};
