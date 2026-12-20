#include "OtaUpdater.h"

// clang-format off
// HttpDownloader.h pulls Arduino/SdFat, whose macros collide with lwip's
// ip4_addr.h unless seen first. Pin this order; clang-format would otherwise sort
// the local header last and break the build.
#include "HttpDownloader.h"
#include <Logging.h>
#include <Memory.h>
#include <ReleaseJsonParser.h>
#include <esp_ota_ops.h>
// clang-format on

#include <algorithm>
#include <cstring>
#include <string>

#include "FirmwareBoardTag.h"
#include "FirmwareFlasher.h"
#if FREEINK_DEVICE_PICCO
#include <Arduino.h>
#include <BoardConfig.h>
#include <HalStorage.h>
#endif
#include "OtaVersion.h"

namespace {
#if FREEINK_DEVICE_PICCO
// Picco builds update from this fork's releases: only its Picco images carry the
// A/B marker that the updater requires under the loader (docs/picco-ab-updates.md).
// Another fork sets -DCROSSPOINT_OTA_REPO=\"owner/repo\" in platformio.ini.
#ifndef CROSSPOINT_OTA_REPO
#define CROSSPOINT_OTA_REPO "dbenjaminb/crosspoint-reader-picco-ota"
#endif
constexpr char latestReleaseUrl[] = "https://api.github.com/repos/" CROSSPOINT_OTA_REPO "/releases/latest";
constexpr char kDownloadDir[] = "/.crosspoint/tmp";
constexpr char kDownloadPath[] = "/.crosspoint/tmp/firmware-update.bin";
#else
constexpr char latestReleaseUrl[] = "https://api.github.com/repos/crosspoint-reader/crosspoint-reader/releases/latest";
#endif
}  // namespace

OtaUpdater::OtaUpdaterError OtaUpdater::checkForUpdate() {
  LOG_DBG("OTA", "Checking for update (current: %s)", CROSSPOINT_VERSION);

  // Stream the ~32KB release JSON straight into the parser as it arrives.
  // Buffering the whole body in a std::string would add a growing allocation
  // on top of the TLS session's heap during the fetch; with -fno-exceptions an
  // OOM there aborts. fetchUrl handles the verified-https GET, redirects, and
  // User-Agent (see HttpDownloader).
  // Heap-allocated: the parser embeds a 2 KB JSON token buffer.
  auto releaseParserPtr = makeUniqueNoThrow<ReleaseJsonParser>();
  if (!releaseParserPtr) {
    LOG_ERR("OTA", "OOM: release parser");
    return OOM_ERROR;
  }
  ReleaseJsonParser& releaseParser = *releaseParserPtr;
  releaseParser.setFirmwareAssetName("");
  // Each board updates from crosspoint-<version>-<device>.bin. The combined
  // C3 image uses x3-x4; other asset suffixes match their firmware board tag.
  const bool isX4 = board_tag::boardNameLen() == 2 && memcmp(board_tag::boardName(), "x4", 2) == 0;
  char assetSuffix[20] = "-x3-x4";
  if (!isX4) {
    snprintf(assetSuffix, sizeof(assetSuffix), "-%.*s", static_cast<int>(board_tag::boardNameLen()),
             board_tag::boardName());
  }
  char assetName[48] = {};
  bool assetNameSet = false;
  bool assetNameTooLong = false;
  const bool ok = HttpDownloader::fetchUrl(latestReleaseUrl, [&](const uint8_t* data, size_t len) {
    size_t offset = 0;
    while (!assetNameSet && offset < len) {
      releaseParser.feed(reinterpret_cast<const char*>(data + offset), 1);
      offset++;
      if (releaseParser.foundTag()) {
        const int n =
            snprintf(assetName, sizeof(assetName), "crosspoint-%s%s.bin", releaseParser.getTagName(), assetSuffix);
        assetNameTooLong = n < 0 || static_cast<size_t>(n) >= sizeof(assetName);
        releaseParser.setFirmwareAssetName(assetName);
        assetNameSet = true;
      }
    }
    if (offset < len) releaseParser.feed(reinterpret_cast<const char*>(data + offset), len - offset);
    return true;
  });
  if (!ok) {
    LOG_ERR("OTA", "Release check fetch failed");
    return HTTP_ERROR;
  }

  LOG_DBG("OTA", "Parser results: tag=%s firmware=%s", releaseParser.foundTag() ? "yes" : "no",
          releaseParser.foundFirmware() ? "yes" : "no");

  if (!releaseParser.foundTag()) {
    LOG_ERR("OTA", "No tag_name in release JSON");
    return JSON_PARSE_ERROR;
  }

#if FREEINK_DEVICE_PICCO
  // The parser keeps at most 31 characters of the tag, and the asset name has
  // room for fewer (a tag of at most 26 characters with "-picco"): refuse an
  // over-long tag instead of matching a cut-off name or comparing a cut-off
  // version. Picco builds only, so other boards behave exactly as upstream.
  if (assetNameTooLong) {
    LOG_ERR("OTA", "Release tag too long: %s...", releaseParser.getTagName());
    return JSON_PARSE_ERROR;
  }
#else
  (void)assetNameTooLong;
#endif

  if (!releaseParser.foundFirmware()) {
    LOG_INF("OTA", "No %s asset in latest release", assetName);
    return NO_UPDATE;
  }

  latestVersion = releaseParser.getTagName();
  otaUrl = releaseParser.getFirmwareUrl();
  otaSize = releaseParser.getFirmwareSize();
  totalSize = otaSize;
  updateAvailable = true;

  LOG_DBG("OTA", "Found update: tag=%s size=%zu", latestVersion.c_str(), otaSize);
  LOG_DBG("OTA", "Firmware URL: %s", otaUrl.c_str());
  return OK;
}

bool OtaUpdater::isUpdateNewer() const {
  if (!updateAvailable || latestVersion.empty()) {
    return false;
  }
  return ota_version::isNewerThan(latestVersion.c_str(), CROSSPOINT_VERSION);
}

const std::string& OtaUpdater::getLatestVersion() const { return latestVersion; }

OtaUpdater::OtaUpdaterError OtaUpdater::installUpdate(ProgressCallback onProgress, void* ctx) {
  if (!isUpdateNewer()) {
    return UPDATE_OLDER_ERROR;
  }

#if FREEINK_DEVICE_PICCO
  if (BoardConfig::isPicco()) return installFromSdCard(onProgress, ctx);
#endif

  // esp_https_ota is hardwired to esp-tls/mbedTLS, whose precompiled build on this
  // package can't negotiate TLS 1.3 (see SecureClient.h). Drive the OTA partition
  // ourselves and stream the firmware through HttpDownloader, which runs over
  // wolfSSL when FREEINK_NET_WOLFSSL is set, reusing its redirect handling for the
  // GitHub -> CDN hop.
  const esp_partition_t* updatePartition = esp_ota_get_next_update_partition(nullptr);
  if (!updatePartition) {
    LOG_ERR("OTA", "No OTA partition available");
    return INTERNAL_UPDATE_ERROR;
  }

  esp_ota_handle_t otaHandle = 0;
  esp_err_t esp_err = esp_ota_begin(updatePartition, OTA_SIZE_UNKNOWN, &otaHandle);
  if (esp_err != ESP_OK) {
    LOG_ERR("OTA", "esp_ota_begin failed: %s", esp_err_to_name(esp_err));
    return INTERNAL_UPDATE_ERROR;
  }

  processedSize = 0;
  int lastReportedPct = -1;
  bool flashOk = true;
  // The image streams in chunks; only the first bytes carry the header. Buffer
  // the first 14 bytes so we can read chip_id (esp_image_header_t offset 12)
  // and reject a wrong-MCU image before it overwrites the OTA partition.
  uint8_t hdr[14];
  size_t hdrLen = 0;
  bool wrongChip = false;
  // All S3 boards share a chip_id, so also scan the stream for the embedded
  // board tag (FirmwareBoardTag.h). An untagged image passes; a tag naming a
  // different board aborts the download. The wrong image may partially land in
  // the inactive OTA slot, but esp_ota_abort() below means it never becomes
  // the boot target.
  board_tag::Scanner tagScanner;
  const bool fetchOk = HttpDownloader::fetchUrl(otaUrl, [&](const uint8_t* data, size_t len) {
    if (hdrLen < sizeof(hdr)) {
      const size_t take = std::min(len, sizeof(hdr) - hdrLen);
      std::memcpy(hdr + hdrLen, data, take);
      hdrLen += take;
      if (hdrLen == sizeof(hdr)) {
        uint16_t imageChip;
        std::memcpy(&imageChip, hdr + 12, sizeof(imageChip));
        const uint16_t deviceChip = firmware_flash::runningPartitionChipId();
        if (deviceChip != 0xFFFF && imageChip != deviceChip) {
          LOG_ERR("OTA", "wrong chip: image=0x%04X device=0x%04X", imageChip, deviceChip);
          wrongChip = true;
          return false;  // abort the transfer
        }
      }
    }
    tagScanner.feed(data, len);
    if (tagScanner.mismatch()) {
      LOG_ERR("OTA", "wrong board: image=%s device=%.*s", tagScanner.foundName(),
              static_cast<int>(board_tag::boardNameLen()), board_tag::boardName());
      return false;  // abort the transfer
    }
    if (esp_ota_write(otaHandle, data, len) != ESP_OK) {
      flashOk = false;
      return false;  // abort the transfer
    }
    processedSize += len;
    // Fire the callback only on whole-percent change. Per-chunk updates wake the
    // render task, whose framebuffer work contends with TLS on the internal arena,
    // and e-ink can't repaint faster than a percent tick anyway.
    if (onProgress && totalSize > 0) {
      const int pct = static_cast<int>(static_cast<uint64_t>(processedSize) * 100 / totalSize);
      if (pct != lastReportedPct) {
        lastReportedPct = pct;
        onProgress(ctx);
      }
    }
    return true;
  });

  if (wrongChip || tagScanner.mismatch()) {
    LOG_ERR("OTA", "Firmware install aborted: wrong device");
    esp_ota_abort(otaHandle);
    return WRONG_DEVICE_ERROR;
  }

  if (!fetchOk || !flashOk) {
    LOG_ERR("OTA", "Firmware install failed (%s)", flashOk ? "download" : "flash write");
    esp_ota_abort(otaHandle);
    return flashOk ? HTTP_ERROR : INTERNAL_UPDATE_ERROR;
  }

  esp_err = esp_ota_end(otaHandle);  // verifies the written image
  if (esp_err != ESP_OK) {
    LOG_ERR("OTA", "esp_ota_end failed: %s", esp_err_to_name(esp_err));
    return INTERNAL_UPDATE_ERROR;
  }

  esp_err = esp_ota_set_boot_partition(updatePartition);
  if (esp_err != ESP_OK) {
    LOG_ERR("OTA", "esp_ota_set_boot_partition failed: %s", esp_err_to_name(esp_err));
    return INTERNAL_UPDATE_ERROR;
  }

  LOG_INF("OTA", "Update completed");
  return OK;
}

#if FREEINK_DEVICE_PICCO
namespace {
OtaUpdater::OtaUpdaterError fromFlashResult(const firmware_flash::Result r) {
  switch (r) {
    case firmware_flash::Result::OK:
      return OtaUpdater::OK;
    case firmware_flash::Result::BAD_CHIP:
    case firmware_flash::Result::WRONG_BOARD:
      return OtaUpdater::WRONG_DEVICE_ERROR;
    case firmware_flash::Result::NOT_AB_CAPABLE:
      return OtaUpdater::NOT_AB_CAPABLE_ERROR;
    case firmware_flash::Result::BOOT_STATE_FAIL:
      return OtaUpdater::RESTART_FIRST_ERROR;
    case firmware_flash::Result::OOM:
      return OtaUpdater::OOM_ERROR;
    case firmware_flash::Result::TOO_SMALL:
    case firmware_flash::Result::TOO_LARGE:
    case firmware_flash::Result::BAD_MAGIC:
    case firmware_flash::Result::BAD_SEGMENTS:
    case firmware_flash::Result::BAD_CHECKSUM:
    case firmware_flash::Result::BAD_SHA:
    case firmware_flash::Result::BAD_SIZE:
    case firmware_flash::Result::NO_HASH:
      return OtaUpdater::INVALID_FIRMWARE_ERROR;
    case firmware_flash::Result::ERASE_FAIL:
    case firmware_flash::Result::WRITE_FAIL:
    case firmware_flash::Result::VERIFY_FAIL:
      return OtaUpdater::WRITE_FAILED_ERROR;
    default:
      return OtaUpdater::INTERNAL_UPDATE_ERROR;
  }
}

// Progress across both phases: the download fills the first half of the bar,
// the flash write the second. Fires the callback only on whole-percent change,
// as the streaming path does.
struct TwoPhaseProgress {
  size_t* processed;
  size_t imageSize;
  size_t phaseBase;
  int lastPct;
  OtaUpdater::ProgressCallback onProgress;
  void* ctx;

  void report(const size_t phaseDone) {
    *processed = phaseBase + std::min(phaseDone, imageSize);
    if (!onProgress || imageSize == 0) return;
    const int pct = static_cast<int>(static_cast<uint64_t>(*processed) * 100 / (2 * static_cast<uint64_t>(imageSize)));
    if (pct != lastPct) {
      lastPct = pct;
      onProgress(ctx);
    }
  }
};
}  // namespace

// A Picco under the A/B loader must check the whole image (appended hash, board
// tag, A/B marker) before it erases the inactive copy, and a missing marker is
// only known at the end of the image. So the Wi-Fi update downloads the release
// asset to the SD card and then takes the SD update path, which checks the file
// and writes it like an SD-card update.
OtaUpdater::OtaUpdaterError OtaUpdater::installFromSdCard(ProgressCallback onProgress, void* ctx) {
  // Refuse before a 5 MB download when no update can start: the running copy
  // is still on trial, or its boot state cannot be read. A restart settles either.
  if (firmware_flash::preflight() != firmware_flash::Result::OK) {
    LOG_ERR("OTA", "Update refused: restart first");
    return RESTART_FIRST_ERROR;
  }
  const size_t limit = firmware_flash::updateSizeLimit();
  if (otaSize == 0 || limit == 0 || otaSize > limit) {
    LOG_ERR("OTA", "Release asset size %zu does not fit (limit %zu)", otaSize, limit);
    return INTERNAL_UPDATE_ERROR;
  }
  if (ESP.getFreeHeap() < HttpDownloader::MIN_TLS_FREE_HEAP ||
      ESP.getMaxAllocHeap() < HttpDownloader::MIN_TLS_MAX_ALLOC) {
    LOG_ERR("OTA", "Low heap for download (%u free, %u max block)", ESP.getFreeHeap(), ESP.getMaxAllocHeap());
    return OOM_ERROR;
  }
  if (!Storage.ensureDirectoryExists(kDownloadDir)) {
    LOG_ERR("OTA", "Cannot create %s", kDownloadDir);
    return INTERNAL_UPDATE_ERROR;
  }
  Storage.remove(kDownloadPath);

  processedSize = 0;
  totalSize = 2 * otaSize;
  TwoPhaseProgress progress{&processedSize, otaSize, 0, -1, onProgress, ctx};

  const auto dl = HttpDownloader::downloadToFile(
      otaUrl, kDownloadPath, [&progress](size_t downloaded, size_t) { progress.report(downloaded); });
  if (dl != HttpDownloader::OK) {
    LOG_ERR("OTA", "Firmware download failed: %d", static_cast<int>(dl));
    Storage.remove(kDownloadPath);
    return dl == HttpDownloader::FILE_ERROR ? INTERNAL_UPDATE_ERROR : HTTP_ERROR;
  }

  // Full check before anything is erased; flashFromSdPath() then skips its own pass.
  firmware_flash::Result r = firmware_flash::validateImageFile(kDownloadPath, limit);
  if (r == firmware_flash::Result::OK) {
    progress.phaseBase = otaSize;
    r = firmware_flash::flashFromSdPath(
        kDownloadPath, [](size_t written, size_t, void* c) { static_cast<TwoPhaseProgress*>(c)->report(written); },
        &progress,
        /*alreadyValidated=*/true);
  }
  Storage.remove(kDownloadPath);
  if (r != firmware_flash::Result::OK) {
    LOG_ERR("OTA", "Firmware install failed: %s", firmware_flash::resultName(r));
    return fromFlashResult(r);
  }
  LOG_INF("OTA", "Update completed");
  return OK;
}
#endif
