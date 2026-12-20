#pragma once

#include <cstddef>
#include <cstdint>

// Flash a firmware image from an SD-card path into the next OTA app
// partition, then switch otadata so the X3/X4 stock bootloader picks it up
// on next boot. Mirrors the web flasher: raw esp_partition_erase_range +
// esp_partition_write + ota_boot::switchTo (no Arduino Update class, no
// esp_image_verify — those reject our patched image on X4 silicon).
//
// The SD update activity lands here, and so does the Wi-Fi update on a Picco
// (OtaUpdater downloads the release asset to an SD-card file first). Other
// boards' Wi-Fi updates stream straight into the OTA partition instead.

namespace firmware_flash {

enum class Result {
  OK,
  OPEN_FAIL,
  TOO_SMALL,
  TOO_LARGE,
  BAD_MAGIC,
  BAD_SEGMENTS,  // segment table malformed or runs past EOF
  BAD_CHECKSUM,  // ESP image XOR checksum mismatch
  BAD_SHA,       // SHA256 trailer mismatch (hash_appended images)
  BAD_CHIP,      // image chip_id doesn't match the running MCU family
  WRONG_BOARD,   // image carries a board tag naming a different board
  BAD_SIZE,      // body+pad+sha length doesn't match file size
  NO_PARTITION,
  OOM,
  READ_FAIL,
  ERASE_FAIL,
  WRITE_FAIL,
  OTADATA_FAIL,
  NO_HASH,          // Picco A/B: image has no appended SHA-256, which the loader requires
  VERIFY_FAIL,      // Picco A/B: the written copy does not read back with the image's hash
  BOOT_STATE_FAIL,  // Picco A/B: the TRIAL boot-state record could not be read or written
  NOT_AB_CAPABLE,   // Picco A/B: image lacks the A/B marker (PiccoAbMarker.h), so it would never confirm
};

// Progress callback: called after every chunk write. `written`/`total` are bytes.
using ProgressCb = void (*)(size_t written, size_t total, void* ctx);

// Open `sdPath`, validate it looks like an ESP32 image, then stream it into the
// next OTA app partition with interleaved 64 KiB erase + sector writes. On
// success switches otadata via ota_boot::switchTo. Caller is responsible for
// ESP.restart() afterwards.
//
// Picco under the A/B loader (picco_loader::isPresent()): writes the inactive
// copy instead, reads it back from flash and checks its SHA-256 against the
// image's appended hash, then writes a TRIAL boot-state record naming the new
// copy (fallback: the running one). otadata is not touched. The loader boots the
// new copy on trial after the caller's restart; see docs/picco-ab-updates.md.
//
// `alreadyValidated` lets callers that have just run `validateImageFile()`
// themselves (e.g. SdFirmwareUpdateActivity, which validates before showing
// the user the confirmation prompt) skip the redundant second pass. Defaults
// to false so callers without prior validation (any future entry point) keep
// the defense-in-depth check.
Result flashFromSdPath(const char* sdPath, ProgressCb onProgress, void* ctx, bool alreadyValidated = false);

// Full-image integrity check that mirrors the bootloader's verification:
// header magic, segment table walk, XOR checksum, and SHA256 trailer (when
// hash_appended == 1). Also scans for the embedded board tag (see
// FirmwareBoardTag.h) and rejects an image tagged for a different board.
// Run this before flashing a candidate firmware so a truncated/corrupted/
// wrong-board .bin never reaches otadata.
// On a Picco under the A/B loader it also requires the appended SHA-256 (NO_HASH),
// which the loader checks before it boots a copy, and the A/B marker
// (NOT_AB_CAPABLE, checked last), without which the new copy would never confirm.
//
// `partitionSize` is the size of the destination OTA partition; pass 0 to
// skip the size-fits-partition check (e.g. when validating ahead of partition
// lookup). Streams the file in CHUNK-sized reads; the file is rewound on
// success so the caller can immediately reread it for flashing.
Result validateImageFile(const char* sdPath, size_t partitionSize);

const char* resultName(Result r);

// Whether this device offers the SD-card update: every board except the Picco,
// and the Picco only under the A/B loader (its stock layout has one app slot).
bool sdUpdateAvailable();

// Whether this device offers the Wi-Fi update (Check for updates): the same
// devices as the SD-card update, since a Picco's Wi-Fi update downloads to the
// SD card and then takes the SD path.
bool wifiUpdateAvailable();

// Checks that need no image, for callers to run before the long validation pass.
// On a Picco under the A/B loader: the boot state must be readable and the
// running copy must not itself be on trial (picco_loader::canStartTrial()), else
// BOOT_STATE_FAIL; a restart settles either. OK everywhere else.
// flashFromSdPath() repeats the check before it erases anything.
Result preflight();

// Size limit for an update image on this device: the inactive copy on a Picco
// under the A/B loader, else the next OTA app partition. 0 when there is no
// place to update to.
size_t updateSizeLimit();

// Returns the chip_id (esp_image_header_t offset 12) of the currently-running
// image, or 0xFFFF if it cannot be read. Because the running slot booted
// successfully, its chip_id is authoritative for the current CPU, so a
// candidate image must match it to be safe to flash.
uint16_t runningPartitionChipId();

}  // namespace firmware_flash
