#include "FirmwareFlasher.h"

#include <Arduino.h>
#include <BoardConfig.h>
#include <HalStorage.h>
#include <Logging.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <mbedtls/sha256.h>
#include <spi_flash_mmap.h>

#include <algorithm>
#include <cstring>
#include <memory>

#include "FirmwareBoardTag.h"
#include "OtaBootSwitch.h"
#if FREEINK_DEVICE_PICCO
#include <esp_flash.h>

#include "PiccoAbMarker.h"
#include "PiccoLoader.h"
#endif

namespace firmware_flash {

namespace {
constexpr uint8_t ESP_IMAGE_MAGIC = 0xE9;
constexpr size_t MIN_FIRMWARE_SIZE = 64 * 1024;
constexpr size_t SEC = SPI_FLASH_SEC_SIZE;  // 4 KiB
constexpr size_t BLK = 64 * 1024;           // 64 KiB block-erase granularity
constexpr size_t CHUNK = 4096;
constexpr size_t SHA_TRAILER = 32;
constexpr uint8_t CHECKSUM_SEED = 0xEF;
constexpr size_t HEADER_SIZE = 24;
constexpr size_t SEG_HEADER_SIZE = 8;
}  // namespace

const char* resultName(Result r) {
  switch (r) {
    case Result::OK:
      return "OK";
    case Result::OPEN_FAIL:
      return "OPEN_FAIL";
    case Result::TOO_SMALL:
      return "TOO_SMALL";
    case Result::TOO_LARGE:
      return "TOO_LARGE";
    case Result::BAD_MAGIC:
      return "BAD_MAGIC";
    case Result::BAD_SEGMENTS:
      return "BAD_SEGMENTS";
    case Result::BAD_CHECKSUM:
      return "BAD_CHECKSUM";
    case Result::BAD_SHA:
      return "BAD_SHA";
    case Result::BAD_CHIP:
      return "BAD_CHIP";
    case Result::WRONG_BOARD:
      return "WRONG_BOARD";
    case Result::BAD_SIZE:
      return "BAD_SIZE";
    case Result::NO_PARTITION:
      return "NO_PARTITION";
    case Result::OOM:
      return "OOM";
    case Result::READ_FAIL:
      return "READ_FAIL";
    case Result::ERASE_FAIL:
      return "ERASE_FAIL";
    case Result::WRITE_FAIL:
      return "WRITE_FAIL";
    case Result::OTADATA_FAIL:
      return "OTADATA_FAIL";
    case Result::NO_HASH:
      return "NO_HASH";
    case Result::VERIFY_FAIL:
      return "VERIFY_FAIL";
    case Result::BOOT_STATE_FAIL:
      return "BOOT_STATE_FAIL";
    case Result::NOT_AB_CAPABLE:
      return "NOT_AB_CAPABLE";
  }
  return "?";
}

bool sdUpdateAvailable() {
#if FREEINK_DEVICE_PICCO
  if (BoardConfig::isPicco()) return picco_loader::isPresent();
#endif
  return !BoardConfig::isPicco();
}

bool wifiUpdateAvailable() { return sdUpdateAvailable(); }

Result preflight() {
#if FREEINK_DEVICE_PICCO
  if (picco_loader::isPresent()) {
    picco_loader::BootState state;
    if (!picco_loader::canStartTrial(state)) return Result::BOOT_STATE_FAIL;
  }
#endif
  return Result::OK;
}

size_t updateSizeLimit() {
#if FREEINK_DEVICE_PICCO
  if (picco_loader::isPresent()) return picco_loader::kSlotSize;
#endif
  const esp_partition_t* dest = esp_ota_get_next_update_partition(nullptr);
  return dest ? dest->size : 0;
}

uint16_t runningPartitionChipId() {
  // esp_partition_read hits SPI flash; cache the running slot's chip_id so we
  // only pay that cost once per boot. The running image is immutable at
  // runtime, so a function-local static is safe here.
  static uint16_t cached = [] {
    const esp_partition_t* run = esp_ota_get_running_partition();
    if (!run) return static_cast<uint16_t>(0xFFFF);
    uint16_t id = 0xFFFF;
    // chip_id sits at offset 12 of esp_image_header_t. memcpy target is a
    // uint16_t local, so RISC-V alignment is guaranteed.
    if (esp_partition_read(run, 12, &id, sizeof(id)) != ESP_OK) return static_cast<uint16_t>(0xFFFF);
    return id;
  }();
  return cached;
}

namespace {
// Markers scanned from the segment stream the hash pass already reads, so the
// checks cost no extra I/O: the board tag everywhere, the A/B marker on the Picco.
struct ImageScanners {
  board_tag::Scanner tag;
#if FREEINK_DEVICE_PICCO
  picco_ab_marker::Scanner ab;
#endif
  void feed(const uint8_t* data, size_t len) {
    tag.feed(data, len);
#if FREEINK_DEVICE_PICCO
    ab.feed(data, len);
#endif
  }
};

// Stream `length` bytes from `file` starting at the current read offset, feeding them through
// both the XOR-checksum and SHA256 accumulators. Used by validateImageFile so the whole image
// is verified end-to-end without holding it in RAM (ESP32-C3 only has ~380 KB).
Result feedHashAndChecksum(HalFile& file, size_t length, uint8_t* xorAccum, mbedtls_sha256_context* sha, uint8_t* buf,
                           ImageScanners* scanners) {
  size_t remaining = length;
  while (remaining > 0) {
    const size_t want = std::min<size_t>(CHUNK, remaining);
    const int got = file.read(buf, want);
    if (got <= 0 || static_cast<size_t>(got) != want) return Result::READ_FAIL;
    if (sha) mbedtls_sha256_update(sha, buf, want);
    if (scanners) scanners->feed(buf, want);
    if (xorAccum) {
      uint8_t acc = *xorAccum;
      for (size_t i = 0; i < want; i++) acc ^= buf[i];
      *xorAccum = acc;
    }
    remaining -= want;
  }
  return Result::OK;
}
}  // namespace

Result validateImageFile(const char* sdPath, size_t partitionSize) {
  HalFile file;
  if (!Storage.openFileForRead("FLASH", sdPath, file) || !file) {
    LOG_ERR("FLASH", "validate: open failed: %s", sdPath);
    return Result::OPEN_FAIL;
  }

  const size_t fileSize = file.fileSize();
  if (fileSize < MIN_FIRMWARE_SIZE) {
    LOG_ERR("FLASH", "validate: too small: %u", static_cast<unsigned>(fileSize));
    file.close();
    return Result::TOO_SMALL;
  }
  if (partitionSize > 0 && fileSize > partitionSize) {
    LOG_ERR("FLASH", "validate: too large: %u > %u", static_cast<unsigned>(fileSize),
            static_cast<unsigned>(partitionSize));
    file.close();
    return Result::TOO_LARGE;
  }

  uint8_t header[HEADER_SIZE];
  if (file.read(header, HEADER_SIZE) != static_cast<int>(HEADER_SIZE)) {
    LOG_ERR("FLASH", "validate: header read failed");
    file.close();
    return Result::READ_FAIL;
  }
  if (header[0] != ESP_IMAGE_MAGIC) {
    LOG_ERR("FLASH", "validate: bad magic 0x%02X", header[0]);
    file.close();
    return Result::BAD_MAGIC;
  }
  // Reject an image built for a different MCU family before it can brick the
  // device. chip_id lives at esp_image_header_t offset 12; compare it against
  // the running slot's own chip_id (self-describing, no chip enumeration).
  uint16_t imageChip;
  std::memcpy(&imageChip, header + 12, sizeof(imageChip));
  const uint16_t deviceChip = runningPartitionChipId();
  if (deviceChip != 0xFFFF && imageChip != deviceChip) {
    LOG_ERR("FLASH", "validate: wrong chip: image=0x%04X device=0x%04X", imageChip, deviceChip);
    file.close();
    return Result::BAD_CHIP;
  }
  const uint8_t segCount = header[1];
  const bool hashAppended = header[23] != 0;
#if FREEINK_DEVICE_PICCO
  if (!hashAppended && picco_loader::isPresent()) {
    LOG_ERR("FLASH", "validate: no appended SHA-256 (the A/B loader needs it)");
    file.close();
    return Result::NO_HASH;
  }
#endif

  auto buf = std::unique_ptr<uint8_t[]>(new (std::nothrow) uint8_t[CHUNK]);
  if (!buf) {
    file.close();
    return Result::OOM;
  }

  mbedtls_sha256_context shaCtx;
  mbedtls_sha256_init(&shaCtx);
  mbedtls_sha256_starts(&shaCtx, /*is224=*/0);
  mbedtls_sha256_update(&shaCtx, header, HEADER_SIZE);

  uint8_t xorAccum = CHECKSUM_SEED;
  size_t pos = HEADER_SIZE;
  // Board tag: only a present-and-mismatched tag rejects; untagged images
  // (forks, other projects) pass. A/B marker: see the check before OK below.
  ImageScanners scanners;

  for (uint8_t i = 0; i < segCount; i++) {
    if (pos + SEG_HEADER_SIZE > fileSize) {
      LOG_ERR("FLASH", "validate: seg %u header overruns EOF at %u", i, static_cast<unsigned>(pos));
      mbedtls_sha256_free(&shaCtx);
      file.close();
      return Result::BAD_SEGMENTS;
    }
    uint8_t segHdr[SEG_HEADER_SIZE];
    if (file.read(segHdr, SEG_HEADER_SIZE) != static_cast<int>(SEG_HEADER_SIZE)) {
      mbedtls_sha256_free(&shaCtx);
      file.close();
      return Result::READ_FAIL;
    }
    mbedtls_sha256_update(&shaCtx, segHdr, SEG_HEADER_SIZE);
    pos += SEG_HEADER_SIZE;

    uint32_t dataLen;
    std::memcpy(&dataLen, segHdr + 4, sizeof(dataLen));
    if (pos + dataLen > fileSize) {
      LOG_ERR("FLASH", "validate: seg %u data overruns EOF (%u + %u > %u)", i, static_cast<unsigned>(pos),
              static_cast<unsigned>(dataLen), static_cast<unsigned>(fileSize));
      mbedtls_sha256_free(&shaCtx);
      file.close();
      return Result::BAD_SEGMENTS;
    }

    const Result feedRes = feedHashAndChecksum(file, dataLen, &xorAccum, &shaCtx, buf.get(), &scanners);
    if (feedRes != Result::OK) {
      mbedtls_sha256_free(&shaCtx);
      file.close();
      return feedRes;
    }
    pos += dataLen;
  }

  if (scanners.tag.mismatch()) {
    LOG_ERR("FLASH", "validate: wrong board: image=%s device=%.*s", scanners.tag.foundName(),
            static_cast<int>(board_tag::boardNameLen()), board_tag::boardName());
    mbedtls_sha256_free(&shaCtx);
    file.close();
    return Result::WRONG_BOARD;
  }

  // pad_end is the 16-byte aligned offset at which the checksum byte sits at pad_end - 1.
  const size_t padEnd = (pos + 16) & ~static_cast<size_t>(15);
  const size_t expectedTotal = padEnd + (hashAppended ? SHA_TRAILER : 0);
  if (expectedTotal != fileSize) {
    LOG_ERR("FLASH", "validate: size mismatch body+pad=%u sha=%u expected=%u actual=%u", static_cast<unsigned>(padEnd),
            static_cast<unsigned>(hashAppended ? SHA_TRAILER : 0), static_cast<unsigned>(expectedTotal),
            static_cast<unsigned>(fileSize));
    mbedtls_sha256_free(&shaCtx);
    file.close();
    return Result::BAD_SIZE;
  }

  // Read the padding bytes (which include the stored checksum at the last byte) into the SHA stream.
  const size_t padLen = padEnd - pos;
  uint8_t padBuf[16];
  if (padLen > sizeof(padBuf)) {
    mbedtls_sha256_free(&shaCtx);
    file.close();
    return Result::BAD_SIZE;
  }
  if (padLen > 0 && file.read(padBuf, padLen) != static_cast<int>(padLen)) {
    mbedtls_sha256_free(&shaCtx);
    file.close();
    return Result::READ_FAIL;
  }
  mbedtls_sha256_update(&shaCtx, padBuf, padLen);

  const uint8_t storedChecksum = padBuf[padLen - 1];
  if ((xorAccum & 0xFF) != storedChecksum) {
    LOG_ERR("FLASH", "validate: checksum mismatch computed=0x%02X stored=0x%02X", xorAccum, storedChecksum);
    mbedtls_sha256_free(&shaCtx);
    file.close();
    return Result::BAD_CHECKSUM;
  }

  if (hashAppended) {
    uint8_t computed[SHA_TRAILER];
    mbedtls_sha256_finish(&shaCtx, computed);
    uint8_t stored[SHA_TRAILER];
    if (file.read(stored, SHA_TRAILER) != static_cast<int>(SHA_TRAILER)) {
      mbedtls_sha256_free(&shaCtx);
      file.close();
      return Result::READ_FAIL;
    }
    if (std::memcmp(computed, stored, SHA_TRAILER) != 0) {
      LOG_ERR("FLASH", "validate: SHA256 mismatch");
      mbedtls_sha256_free(&shaCtx);
      file.close();
      return Result::BAD_SHA;
    }
  }

  mbedtls_sha256_free(&shaCtx);
  file.close();

#if FREEINK_DEVICE_PICCO
  // Under the A/B loader, an image without the marker would boot on trial, never
  // confirm and roll back after three starts: refuse it. Checked last, so a
  // damaged or wrong-board file reports that first.
  if (picco_loader::isPresent() && !scanners.ab.found()) {
    LOG_ERR("FLASH", "validate: no A/B marker (%s): not a build for the A/B loader", picco_ab_marker::MARKER);
    return Result::NOT_AB_CAPABLE;
  }
#endif
  return Result::OK;
}

#if FREEINK_DEVICE_PICCO
namespace {

// SHA-256 of the first `len` bytes of flash from `addr`, read back over SPI (not
// through the cache, which may hold stale data for the freshly written range).
bool hashFlash(uint32_t addr, size_t len, uint8_t* buf, uint8_t out[SHA_TRAILER]) {
  mbedtls_sha256_context sha;
  mbedtls_sha256_init(&sha);
  mbedtls_sha256_starts(&sha, /*is224=*/0);
  bool ok = true;
  for (size_t pos = 0; pos < len;) {
    const size_t want = std::min<size_t>(CHUNK, len - pos);
    if (esp_flash_read(nullptr, buf, addr + pos, want) != ESP_OK) {
      ok = false;
      break;
    }
    mbedtls_sha256_update(&sha, buf, want);
    pos += want;
    if ((pos & (BLK - 1)) == 0) delay(1);
  }
  if (ok) mbedtls_sha256_finish(&sha, out);
  mbedtls_sha256_free(&sha);
  return ok;
}

// Picco under the A/B loader: write the inactive copy, check it, then hand the
// next boot to it on trial. Nothing that decides the next boot changes until the
// copy has read back correctly: a failure before the record write leaves the
// running copy in charge.
Result flashInactiveCopy(const char* sdPath, ProgressCb onProgress, void* ctx, bool alreadyValidated) {
  const int running = picco_loader::runningSlot();
  const int target = 1 - running;
  const uint32_t base = picco_loader::kSlotAddr[target];

  // Before anything is erased: the boot state must be readable, and the running
  // copy must not itself be on trial (its record's fallback is the copy we would
  // overwrite).
  picco_loader::BootState state;
  if (!picco_loader::canStartTrial(state)) return Result::BOOT_STATE_FAIL;

  if (!alreadyValidated) {
    const Result validateRes = validateImageFile(sdPath, picco_loader::kSlotSize);
    if (validateRes != Result::OK) {
      LOG_ERR("FLASH", "image validation failed: %s", resultName(validateRes));
      return validateRes;
    }
  }

  HalFile file;
  if (!Storage.openFileForRead("FLASH", sdPath, file) || !file) {
    LOG_ERR("FLASH", "open failed: %s", sdPath);
    return Result::OPEN_FAIL;
  }
  const size_t imageSize = file.fileSize();
  if (imageSize < MIN_FIRMWARE_SIZE || imageSize > picco_loader::kSlotSize) {
    LOG_ERR("FLASH", "size %u outside a copy", static_cast<unsigned>(imageSize));
    file.close();
    return imageSize < MIN_FIRMWARE_SIZE ? Result::TOO_SMALL : Result::TOO_LARGE;
  }
  LOG_INF("FLASH", "src=%s size=%u -> copy %c @0x%x (running %c)", sdPath, static_cast<unsigned>(imageSize),
          'A' + target, static_cast<unsigned>(base), 'A' + running);

  auto buffer = std::unique_ptr<uint8_t[]>(new (std::nothrow) uint8_t[CHUNK]);
  if (!buffer) {
    LOG_ERR("FLASH", "OOM");
    file.close();
    return Result::OOM;
  }

  size_t streamPos = 0;
  size_t erasedUpto = 0;
  while (streamPos < imageSize) {
    if (streamPos >= erasedUpto) {
      const size_t eraseLen = std::min<size_t>(BLK, picco_loader::kSlotSize - streamPos);
      if (esp_flash_erase_region(nullptr, base + streamPos, eraseLen) != ESP_OK) {
        LOG_ERR("FLASH", "erase @0x%x (len=%u) failed", static_cast<unsigned>(base + streamPos),
                static_cast<unsigned>(eraseLen));
        file.close();
        return Result::ERASE_FAIL;
      }
      erasedUpto = streamPos + eraseLen;
    }
    const size_t want = std::min<size_t>(CHUNK, imageSize - streamPos);
    const int read = file.read(buffer.get(), want);
    if (read <= 0 || static_cast<size_t>(read) != want) {
      LOG_ERR("FLASH", "read @%u: got=%d want=%u", static_cast<unsigned>(streamPos), read, static_cast<unsigned>(want));
      file.close();
      return Result::READ_FAIL;
    }
    if (esp_flash_write(nullptr, buffer.get(), base + streamPos, want) != ESP_OK) {
      LOG_ERR("FLASH", "write @0x%x failed", static_cast<unsigned>(base + streamPos));
      file.close();
      return Result::WRITE_FAIL;
    }
    streamPos += want;
    if (onProgress) onProgress(streamPos, imageSize, ctx);
    delay(1);
  }
  file.close();

  // Read the copy back from flash: the SHA-256 of its body must equal the hash
  // stored after it (the image's appended hash), which is the loader's own check
  // before it boots a copy. A bad write to either part makes them differ.
  uint8_t digest[SHA_TRAILER];
  uint8_t trailer[SHA_TRAILER];
  if (!hashFlash(base, imageSize - SHA_TRAILER, buffer.get(), digest) ||
      esp_flash_read(nullptr, trailer, base + imageSize - SHA_TRAILER, SHA_TRAILER) != ESP_OK ||
      std::memcmp(digest, trailer, SHA_TRAILER) != 0) {
    LOG_ERR("FLASH", "copy %c does not read back with the image's SHA-256; not switching", 'A' + target);
    return Result::VERIFY_FAIL;
  }

  if (!picco_loader::startTrial(state, static_cast<uint32_t>(imageSize), trailer)) return Result::BOOT_STATE_FAIL;
  LOG_INF("FLASH", "copy %c written and verified; it boots on trial after restart", 'A' + target);
  return Result::OK;
}

}  // namespace
#endif  // FREEINK_DEVICE_PICCO

Result flashFromSdPath(const char* sdPath, ProgressCb onProgress, void* ctx, bool alreadyValidated) {
#if FREEINK_DEVICE_PICCO
  if (picco_loader::isPresent()) return flashInactiveCopy(sdPath, onProgress, ctx, alreadyValidated);
#endif

  // Resolve destination first so we can size-check during validation. The full image-integrity
  // pass below verifies header, segment table, XOR checksum and SHA256 trailer end-to-end before
  // we touch otadata, so a truncated/corrupted .bin can never become the next boot target.
  const esp_partition_t* dest = esp_ota_get_next_update_partition(nullptr);
  if (!dest) {
    LOG_ERR("FLASH", "no next-update partition");
    return Result::NO_PARTITION;
  }

  // When the caller already ran validateImageFile() against this same partition
  // size (e.g. SdFirmwareUpdateActivity validates before the confirmation
  // prompt), skip the redundant integrity scan. We still keep the partition
  // lookup so the rest of the flashing path stays unchanged.
  if (!alreadyValidated) {
    const Result validateRes = validateImageFile(sdPath, dest->size);
    if (validateRes != Result::OK) {
      LOG_ERR("FLASH", "image validation failed: %s", resultName(validateRes));
      return validateRes;
    }
  }

  HalFile file;
  if (!Storage.openFileForRead("FLASH", sdPath, file) || !file) {
    LOG_ERR("FLASH", "open failed: %s", sdPath);
    return Result::OPEN_FAIL;
  }

  const size_t firmwareSize = file.fileSize();
  LOG_INF("FLASH", "src=%s size=%u dest=%s @0x%x partsize=%u", sdPath, static_cast<unsigned>(firmwareSize), dest->label,
          static_cast<unsigned>(dest->address), static_cast<unsigned>(dest->size));

  auto buffer = std::unique_ptr<uint8_t[]>(new (std::nothrow) uint8_t[CHUNK]);
  if (!buffer) {
    LOG_ERR("FLASH", "OOM");
    file.close();
    return Result::OOM;
  }

  // Interleave erase + write so the progress bar advances 0→100% smoothly
  // rather than stalling for several seconds during a single up-front erase.
  size_t streamPos = 0;
  size_t erasedUpto = 0;
  while (streamPos < firmwareSize) {
    if (streamPos >= erasedUpto) {
      size_t eraseLen = std::min<size_t>(BLK, dest->size - streamPos);
      eraseLen = (eraseLen + SEC - 1) & ~(SEC - 1);
      eraseLen = std::min<size_t>(eraseLen, dest->size - streamPos);
      if (esp_partition_erase_range(dest, streamPos, eraseLen) != ESP_OK) {
        LOG_ERR("FLASH", "erase @%u (len=%u) failed", static_cast<unsigned>(streamPos),
                static_cast<unsigned>(eraseLen));
        file.close();
        return Result::ERASE_FAIL;
      }
      erasedUpto = streamPos + eraseLen;
    }

    const size_t want = std::min<size_t>(CHUNK, firmwareSize - streamPos);
    const int read = file.read(buffer.get(), want);
    if (read <= 0 || static_cast<size_t>(read) != want) {
      LOG_ERR("FLASH", "read @%u: got=%d want=%u", static_cast<unsigned>(streamPos), read, static_cast<unsigned>(want));
      file.close();
      return Result::READ_FAIL;
    }
    if (esp_partition_write(dest, streamPos, buffer.get(), want) != ESP_OK) {
      LOG_ERR("FLASH", "write @%u failed", static_cast<unsigned>(streamPos));
      file.close();
      return Result::WRITE_FAIL;
    }
    streamPos += want;
    if (onProgress) onProgress(streamPos, firmwareSize, ctx);
    delay(1);
  }
  file.close();

  if (!ota_boot::switchTo(dest)) {
    LOG_ERR("FLASH", "otadata switch failed");
    return Result::OTADATA_FAIL;
  }
  return Result::OK;
}

}  // namespace firmware_flash
