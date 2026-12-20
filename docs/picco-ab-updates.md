# A/B updates on the Boox Picco: reference for this fork

This page is the working reference for the CrossPoint side of the
[Picco A/B loader](https://github.com/dbenjaminb/PiccoLoader). The README section
*This fork: A/B updates on the Boox Picco* gives the overview; this page has the numbered list
of changes (step 2 of the implementation plan: "change N" is step 2.N), the decisions behind
them, the code they touch and how to check each one.

Sources: the loader's [plan draft 0.2](https://github.com/dbenjaminb/PiccoLoader/blob/main/docs/plan-draft-0.2.md)
(section 5 is the CrossPoint side; section numbers below refer to it) and
`common/boot_state/include/boot_state.h`.

**Status (2026-12-20):** changes 2.1–2.9 are implemented, reviewed and built for the Picco,
host-tested where testable, and merged into `develop`. Releases `2.1.0-ab.1` and `2.1.0-ab.3` are
published (step 3). On hardware (step 4): phase 6a passed on a dev board; on the Picco, install,
reading, sleep/wake, an SD update and a Wi-Fi update pass; a broken build's rollback is next.

## Flash layout with the loader

Boox's bootloader (ESP-IDF 5.5.4, logging compiled out), partition table, otadata, NVS and the
`safeboot` recovery partition stay as they are. Only the `app` slot (0xE0000, 0xE70000 bytes)
changes:

| Offset | Size | Contents |
|---|---|---|
| 0xE0000 | 64 KB | Loader image (61,504 bytes). Boox's bootloader verifies and starts it like any app. |
| 0xF0000 | 4 KB | Boot-state sector 0 |
| 0xF1000 | 4 KB | Boot-state sector 1 |
| 0xF2000 | 56 KB | Unused |
| 0x100000 | 0x720000 (7.125 MiB) | Copy A |
| 0x820000 | 0x720000 (7.125 MiB) | Copy B |

A CrossPoint image must fit in 7.125 MiB. CrossPoint 2.1.0 for the Picco is 5,358,560 bytes.

## Boot-state record

One record at the start of each boot-state sector. The newest valid record wins: valid means
the magic, format and CRC-32 are right, `active` and `fallback` are 0 or 1, and `state` is 1 or 2;
of two valid records, the higher `seq` wins. Little-endian, 96 bytes:

| Offset | Field | Type | Meaning |
|---|---|---|---|
| 0 | `magic` | u32 | `0x52444C50` ("PLDR") |
| 4 | `format` | u32 | 1 |
| 8 | `seq` | u32 | +1 on every new record |
| 12 | `active` | u8 | Copy to boot: 0 = A, 1 = B |
| 13 | `state` | u8 | 1 = VALID, 2 = TRIAL |
| 14 | `fallback` | u8 | Copy to go back to if a trial fails |
| 15 | `max_tries` | u8 | Trial boots allowed (3) |
| 16 | `len[2]` | u32 × 2 | Image length per copy, including the 32-byte appended hash (0 = unknown) |
| 24 | `sha256[2]` | 32 B × 2 | esptool's appended image hash per copy (the last 32 bytes of the `.bin`) |
| 88 | `crc32` | u32 | CRC-32 over bytes 0–87: zlib's `crc32`, which equals `esp_rom_crc32_le(0, …)` |
| 92 | `tries` | u32 | Starts at 0xFFFFFFFF. **Not covered by the CRC.** The loader clears one bit per trial boot. |

Rules for writing a record (CrossPoint and the loader follow the same ones):

1. Read both sectors, pick the newest valid record as above.
2. Copy it, change what is needed, set `seq` to its `seq` + 1, `tries` to 0xFFFFFFFF, and compute
   `crc32`.
3. Erase the **other** sector (the older or invalid one), write the 96 bytes, read them back
   and compare.

A power cut at any point of step 3 leaves the older record in charge: an erased or half-written
sector fails its magic or CRC check. This was tested in phase 5 (records left erased or half
written, and random cuts during the ~17 ms erase-and-write).

## What the loader does at boot (plan §4.2)

- **No valid record:** boot copy A if its header looks right, else copy B.
- **VALID:** quick check of `active` (header: magic, chip id and revision, segment count, hash
  appended; segment table). Pass: boot it. Fail: fully check the other copy, write a VALID record
  for it, boot it.
- **TRIAL:**
  - All `max_tries` used: write a VALID record for `fallback` and boot it (rollback).
  - Otherwise clear one bit of `tries` first, then fully check `active`: quick check, SHA-256
    over the whole image against its appended hash, and against the record's `len` and `sha256`.
    Pass: boot it. Fail: fall back as above.
- The loader never writes otadata and never touches anything outside the two boot-state
  sectors.

So a trial copy has three boots to confirm itself. A crash, a watchdog reset or a power cut
before the confirm uses up a try.

## The update, step by step (plan §5)

| Step | Who | What | Power cut here |
|---|---|---|---|
| 1 | CrossPoint | Check the image file: header, segments, checksum, SHA-256 trailer, board tag, size ≤ 7.125 MiB | Nothing written yet |
| 2 | CrossPoint | Erase and write the **inactive** copy, 64 KB at a time (only the blocks the image needs) | Record still names the running copy: it boots as before |
| 3 | CrossPoint | Read the inactive copy back from flash; SHA-256 must equal the image's appended hash | Same as 2 |
| 4 | CrossPoint | Write a TRIAL record: `active` = new copy, `fallback` = running copy, `len` = file size, `sha256` = appended hash; restart | Torn record: the old one wins. Complete record: trial boots. |
| 5 | Loader | Trial boot: use a try, full check, start the new copy | Try used; next boot tries again |
| 6 | New copy | Confirm: write a VALID record for itself | Torn confirm: the TRIAL record wins, the trial is retried and confirmed |

Measured on the ESP32-S3 dev board with a 5.25 MB image: erase 1.7 s (mostly blank) to 12.3 s
(all written); read-back SHA-256 1.6 s; the loader's trial-boot SHA-256 about 0.4 s (once);
writing one record about 17 ms. Phase 4 measured a full update over a 921600-baud UART at
121 s; SD and Wi-Fi will differ.

**Confirm before deep sleep.** A trial copy that goes to deep sleep before confirming spends a
try and a full SHA-256 on every wake, and the third sleep rolls the update back.

## Toolchain facts that shape the design

Checked on this fork's `picco` environment:

- Platform `espressif32` 55.03.311 (pioarduino), Arduino core 3.3.11, **ESP-IDF 5.5.5**. The
  `picco` environments extend `[base]` only: they use the prebuilt core libraries, with no
  `custom_sdkconfig`. The Arduino variant for the Picco (`memory_type = dio_opi`) is
  `framework-arduinoespressif32-libs/esp32s3/dio_opi/`.
- The prebuilt `esp32s3/sdkconfig` has `CONFIG_SPI_FLASH_DANGEROUS_WRITE_ABORTS=y`.
  `esp_flash_write()` / `esp_flash_erase_region()` (and the `esp_partition_*` calls on top of
  them) **abort** on any range inside the running partition. On the Picco the running partition
  is the whole `app` slot: the loader, the boot state and both copies.
- `custom_sdkconfig` is not an option for the Picco: the custom core rebuild drops the TinyUSB
  component graph that USB mass storage (`FREEINK_CAP_USB_MSC`) needs (see the comment above
  `[firmware_tuned]` in `platformio.ini`).
- The check is `esp_partition_main_flash_region_safe(addr, size)`. It is **defined** in
  `libesp_partition.a` (`partition_target.c.obj`) and **called** from `libspi_flash.a`
  (`spi_flash_os_func_app.c.obj`, `main_flash_region_protected()`). Because the call crosses
  archives, `-Wl,--wrap=esp_partition_main_flash_region_safe` redirects it. The wrapper should:
  - return true only for a range that lies entirely inside the inactive copy, or entirely inside
    the two boot-state sectors, and only when the loader is present;
  - otherwise return `__real_esp_partition_main_flash_region_safe(addr, size)`, so every other
    write inside the running image still aborts.
- The same sdkconfig has `CONFIG_APP_ROLLBACK_ENABLE=y`. Start-up code may mark the running
  OTA entry valid in otadata. The loader never reads otadata, so this is harmless.

**After any core or platform update**, check that the wrap still takes effect: `--wrap` only
redirects calls between object files, so a core that merged or inlined the caller and the check
would bypass it without a build error. After `pio run -e picco`:
`xtensa-esp32s3-elf-objdump -d --disassemble=main_flash_region_protected .pio/build/picco/firmware.elf`
must show a call to `__wrap_esp_partition_main_flash_region_safe`. Also re-check that ESP-IDF
still calls the region check before it disables the flash cache (`CHECK_WRITE_ADDRESS` in
`esp_flash_api.c`), since the wrapper lives in flash. `scripts/check_picco_wrap.py` stops the
build when a Picco environment lacks the link flag.

The loader's own test app proves the write path works when the check allows it
(`CONFIG_SPI_FLASH_DANGEROUS_WRITE_ALLOWED=y` there): phase 4 passed 9/9, including a 5.25 MB
image and 20 updates in a row, and phase 5 passed 190 power cuts.

## Code this touches

"Today" is upstream as forked (`develop` at 7afd5445); line numbers are as of `2.1.0-ab.1`.

| Place | Today | With the loader |
|---|---|---|
| `src/activities/settings/SettingsActivity.cpp:211` | Hides *Check for updates* and *SD firmware update* on the Picco | *SD firmware update* where `firmware_flash::sdUpdateAvailable()` (the Picco: only under the loader) (change 5, done); *Check for updates* where `firmware_flash::wifiUpdateAvailable()`, the same devices (change 7, done) |
| `src/network/FirmwareFlasher.cpp` `flashFromSdPath()` | Writes `esp_ota_get_next_update_partition()` with `esp_partition_erase_range/write`, then `ota_boot::switchTo()` (otadata) | Picco: write the inactive copy, read it back, write a TRIAL record (change 3, done) |
| `src/network/FirmwareFlasher.cpp` `validateImageFile()` | Checks the file; size limit = destination partition | Size limit = 7.125 MiB on the Picco; under the loader the appended SHA-256 is required (change 3, done) |
| `src/activities/settings/SdFirmwareUpdateActivity.cpp` `validateFirmware()` | Size limit from `esp_ota_get_next_update_partition()` (none on the Picco) | `firmware_flash::updateSizeLimit()`: the copy's size under the loader (change 3, done); `firmware_flash::preflight()` first: refuses while the running copy is on trial, before the long check, with "Restart the device, then try again" (change 5, done) |
| `src/network/OtaUpdater.cpp` `installUpdate()` | Streams into `esp_ota_begin/write/end`, `esp_ota_set_boot_partition()` | Picco: `installFromSdCard()`: `preflight()`, download to `/.crosspoint/tmp/firmware-update.bin`, `validateImageFile()`, `flashFromSdPath()`, delete the file (change 7, done) |
| `src/network/FirmwareFlasher.h` | Comment said Wi-Fi updates go through an SD file first (untrue upstream) | Now says so for the Picco only; other boards stream (change 7, done) |
| `src/network/OtaUpdater.cpp` `latestReleaseUrl` | Upstream's latest release, asset `crosspoint-<version>-picco.bin` | This fork's releases on Picco builds, repo from `CROSSPOINT_OTA_REPO` (upstream builds can't confirm); a tag too long for the asset name is refused (change 7, done) |
| `src/network/OtaVersion.h` `isNewerThan()` | Compares major.minor.patch and pre-release vs stable only | Orders pre-releases of one series (`2.1.0-ab.1` < `2.1.0-ab.2` < `2.1.0`); other orderings unchanged (change 9, done) |
| `src/network/FirmwareBoardTag.*` | Board tag embedded in the image and checked before flashing | Model for the A/B marker (`src/network/PiccoAbMarker.*`), required under the loader by `validateImageFile()` (change 6, done) |
| `src/main.cpp` end of `setup()` (~line 964) | Picks the first screen; `rebootedFromPanic` shows the crash report | Confirm a trial copy after the first screen, not after a panic (change 4, done: `loop()`) |
| `src/main.cpp:605` `enterDeepSleep()` | The only deep-sleep path | Retry a failed confirm before sleeping (change 4, done) |
| `src/main.cpp:782` `recoveryFirmwareMode` | Button held at power-on opens the SD firmware picker; off on the Picco | Stays off: the loader's rollback covers a bad copy, and the SD update is in Settings. (The SDK's `RecoveryBoot` library, which switches otadata, is not called from `src/`.) |
| `src/activities/settings/AboutActivity.cpp` | Device, firmware and hardware rows; a *Display Panel* row on the Picco | Picco: *Firmware Copy* row (A, B, "(on trial)", or Single without the loader) (change 8, done) |
| `src/network/FirmwareFlasher.cpp` `runningPartitionChipId()` | Reads the chip id at the start of `app` | That is the loader's header; same chip id (ESP32-S3), so no change |
| `scripts/app_only_upload.py` | USB upload writes at 0xE0000 | Overwrites the loader: document; maybe a loader-aware upload later |

Not found: `ESP.getSketchSize()`, `ESP.getSketchMD5()`, other `esp_ota_*` users on the Picco
path.

## Implementation plan

The steps to bring A/B updates into this fork, in order. Each firmware step is one commit on a
feature branch, goes through this repository's `firmware-handoff` process (see `CLAUDE.md`),
and is committed only with the maintainer's approval. "Change N" in this page and in the
commit history is step 2.N below.

### Step 0: decisions (maintainer)

**Decided (2026-12-19):** confirm once the first screen is shown (not after a panic) and before
deep sleep; Wi-Fi updates go through an SD-card file; *About* shows the running copy (A or B;
"Single" on a plain install, the maintainer's choice at step 2.8); a loader-aware USB upload later; extend the version comparison to order
pre-release suffixes (`2.1.0-ab.1` < `2.1.0-ab.2` < `2.1.0`). The two items below are the
reasons the last decisions were needed.

- **Where Picco updates come from.** Before step 2.7, `OtaUpdater.cpp` fetched upstream's latest
  release (`crosspoint-reader/crosspoint-reader`) and its `crosspoint-<version>-picco.bin`.
  Upstream builds have no confirm step: on a Picco with the loader, such a copy would boot on
  trial, never confirm, and roll back after three starts; the A/B marker check (step 2.6)
  refuses it. Picco builds of this fork now update from **this fork's** releases (step 2.7).
- **A version scheme for this fork.** `ota_version::isNewerThan()` (`src/network/OtaVersion.h`)
  compared major.minor.patch and only whether a version is a pre-release (`2.1.0-ab.1` and
  `2.1.0-ab.2` counted as equal). Decided: order pre-releases of one series; done in change 9.
  The fork's builds (`2.1.0-ab.N`) sort before upstream's `2.1.0` on purpose: they are
  pre-releases of the upstream version they are based on, Picco builds fetch only this fork's
  releases (step 2.7), and the A/B marker refuses upstream images anyway. `N` starts again at 1
  when the fork moves to a new upstream version (`2.2.0-ab.1` > `2.1.0-ab.9`).

### Step 1: baseline

- Build the unchanged fork: `pio run -e picco`. Record the image size; it must fit in
  7.125 MiB.

  **Done (2026-12-19, `develop` at 7afd5445):** builds with no warnings. `firmware.bin` is
  5,407,024 bytes, 72.4% of a copy (2.06 MB to spare; CrossPoint 2.1.0 for the Picco was
  5,358,560). esptool `image-info`: checksum and appended SHA-256 valid, ESP-IDF v5.5.5,
  7 segments. Built on a Raspberry Pi 4 (Linux aarch64) with the pinned pioarduino core 6.1.19:
  41 minutes from scratch, including package downloads and a 5-minute link; later builds reuse
  the cache. The link line already uses `-Wl,--wrap=` (for example `panic_print_backtrace`,
  `panic_abort`), so the wrap planned in step 2 fits the existing build.
- Branch `feat/picco-ab-updates` from `develop`.

### Step 2: firmware changes (one commit each)

1. **Boot-state module** (Picco builds only): `src/network/PiccoBootRecord.{h,cpp}` holds the
   record rules with no SDK calls, so host tests (`test/picco_boot_record`) run them against
   records made by the loader repository's `mkstate.py`: layout and CRC with `static_assert`s
   matching the loader's `boot_state.h`, picking the newest valid record, the next record and
   its sector. `src/network/PiccoLoader.{h,cpp}` reads both sectors, finds the running copy
   from the flash address of the app descriptor (image start + 0x20: exactly 0x100020 is A,
   0x820020 is B, anything else, such as 0xE0020 for a plain install, means no loader), and
   writes to the other sector with a read-back check. A range check would not do: a plain image
   at 0xE0000 reaches well into copy A's range.
2. **Write permission:** the `-Wl,--wrap=esp_partition_main_flash_region_safe` link flag in the
   `picco*` environments, and the wrapper (`src/network/PiccoLoader.cpp`). The rule is the pure
   `writeAllowed()` in `PiccoBootRecord` (host-tested): only when running under the loader
   (`runningSlot()`, change 1's exact-base check), and only a non-empty range entirely inside the
   inactive copy or entirely inside the two boot-state sectors. Everything else goes to ESP-IDF's
   own check and still aborts inside `app`. ESP-IDF calls the check at the start of
   `esp_flash_erase_region`/`esp_flash_write`, before the flash cache is disabled, so the
   wrapper lives in flash.
3. **SD update path:** a Picco branch in `firmware_flash::flashFromSdPath()`, taken when
   `picco_loader::isPresent()`. First `picco_loader::canStartTrial()`: the boot state must be
   readable, and the running copy must not itself be on trial (`BOOT_STATE_FAIL` otherwise:
   that record's fallback is the copy an update overwrites, and the loader's rollback boots a
   fallback without a full check, so a failed update could leave it pointing at a broken copy).
   Then validate the file with the copy's size (7.125 MiB) as the limit and, under the loader,
   require the appended SHA-256 (`NO_HASH` otherwise: the loader refuses a copy without it);
   erase and write the inactive copy with `esp_flash_*`, 64 KB at a time; read the copy back
   from flash and check that the SHA-256 of its body equals the hash stored after it, the
   loader's own check (`VERIFY_FAIL` otherwise, nothing switched); then `startTrial()` writes
   the TRIAL record (`trialRecord()`: active = new copy, fallback = running copy, 3 tries, the
   image's length and hash; host-tested to be byte-identical to `mkstate.py`'s) and the caller
   restarts. otadata is not touched. A failure before the record write leaves the newest record
   as it was, so a confirmed (VALID) running copy stays in charge. `firmware_flash::updateSizeLimit()` gives the SD update screen the same
   limit, since the Picco has no second OTA partition. Without the loader nothing changes.
4. **Confirm:** `picco_loader::confirm()` writes the newest record again as `VALID` with
   seq + 1 (`confirmRecord()`), only when that record is a `TRIAL` of the running copy
   (`runningOnTrial()`); otherwise it does nothing. At the end of `setup()`, a boot that does not
   follow a panic checks `trialPending()` (normal boots pay this one read of the two records,
   and nothing before sleep). On a trial boot, `loop()` confirms once the first real screen
   (Home or the reader, not the boot splash) has painted and the render task is idle
   (`ActivityManager::isScreenPainted()`), so a build that crashes opening Home or the last book
   still rolls back; the flash erase does not interrupt a refresh (at most it delays a repaint
   requested in the same pass, once). If that write fails,
   `enterDeepSleep()` retries it after the radios are off. A copy that never painted a screen is
   not confirmed. Limits, accepted: a boot whose SD card fails to start stops before the confirm,
   and a short power-button wake goes back to sleep without one; each uses up a try, so a copy
   that keeps meeting them rolls back to the old one.
5. **Show the update actions** when the loader is present (`SettingsActivity.cpp:211`):
   *SD firmware update* where `firmware_flash::sdUpdateAvailable()` (on the Picco,
   `picco_loader::isPresent()`); before the long file check, `firmware_flash::preflight()`
   refuses while the running copy is on trial ("Restart the device, then try again"). *Check
   for updates* followed in step 2.7.
   `USER_GUIDE.md` describes the SD update on the Picco.
6. **Refuse images that can't confirm:** Picco builds carry the marker `CROSSPOINT-AB-V1:picco;`
   (`src/network/PiccoAbMarker.*`, host-tested), stored once in `.rodata` as the scanner's own
   needle, like the board tag (`src/network/FirmwareBoardTag.*`). It promises the A/B contract:
   the image confirms its own trial (2.4) and updates the inactive copy (2.3). Under the loader,
   `validateImageFile()` scans the segments for it in the same pass as the hash and board tag,
   and refuses a file without it (`NOT_AB_CAPABLE`, "Firmware does not support A/B updates"),
   checked last so a damaged or wrong-board file reports that first. Otherwise an upstream
   `.bin` would install, boot on trial, never confirm and roll back after three starts. Builds
   of changes 1–5 carry no marker; none was released.

   Versions: the image only promises a contract; the running firmware decides which versions it
   accepts (today exactly V1). An incompatible change to the contract gets `-V2`, which V1
   devices then refuse. A build that is still compatible with V1 carries both markers; each
   needs its own scanner (or other use in code), or the linker drops the unreferenced array.
   The marker is checked by the updater only: the loader does not look for it, so an image
   written over USB or with esptool is not checked.
7. **Wi-Fi path:** on Picco builds `latestReleaseUrl` points at this fork's releases
   (`dbenjaminb/crosspoint-reader-picco-ota`), and *Check for updates* shows where
   `firmware_flash::wifiUpdateAvailable()` (the same devices as the SD update). On the Picco,
   `OtaUpdater::installUpdate()` calls `installFromSdCard()`: `firmware_flash::preflight()`
   (refuses a trial copy before the download, "Restart the device, then try again"), the
   asset's size against `updateSizeLimit()`, the usual TLS heap floor, then
   `HttpDownloader::downloadToFile()` to `/.crosspoint/tmp/firmware-update.bin` (staged as
   `.part`; a dropped connection resumes within the download, a failed download is
   discarded), `validateImageFile()` (hash, board tag, A/B marker) and `flashFromSdPath()`
   with `alreadyValidated`; the file is deleted afterwards, whatever the result. The progress
   bar runs 0–50% for the download and 50–100% for the write. Errors map to the SD path's
   messages (wrong device, "Firmware does not support A/B updates", "Restart the device, then
   try again", "Invalid firmware file", "Firmware write failed"). No marker scanner in the
   streaming write: a missing marker is only known at the end. `checkForUpdate()` refuses a
   release tag too long for the asset name (the parser keeps 31 characters;
   `crosspoint-<tag>-picco.bin` must fit 47, so a tag of at most 26) instead of matching a
   cut-off name; on Picco builds only. Other boards keep the streaming path unchanged.
8. **About:** a Picco-only row *Firmware Copy*, after *Display Panel*, shows the running copy
   (`picco_loader::runningSlot()`): `A` or `B` under the loader, `A (on trial)` / `B (on trial)`
   while the newest record is still a TRIAL of this copy (`picco_loader::trialPending()`, two
   96-byte reads when About opens; normally only after a crash or a failed confirm, since a
   trial copy confirms after its first screen), and `Single (no A/B loader)` for a plain
   install. Hardcoded English like the other About rows (support reads screenshots).
9. **Version comparison:** `ota_version::isNewerThan()` (`src/network/OtaVersion.h`) orders two
   pre-releases of the same version when their first identifier matches (one release series):
   the rest follow SemVer 11.4 (numeric identifiers by value, numeric < alphanumeric, more
   identifiers win), so `2.1.0-ab.1` < `2.1.0-ab.2` < `2.1.0-ab.10` < `2.1.0`. Pre-releases of
   different series (`-rc` and `-dev`, or dev builds named after a branch and commit) are still
   never newer than each other, as before, so a dev build does not update itself to a release
   candidate; a pre-release with an empty identifier (`ab..1`, `ab.`) is never newer, and
   nothing is newer than it except a release. Build metadata is ignored. Shared by all boards:
   every earlier ordering is kept (the old tests pass unchanged, and the old code passes the new
   tests for unchanged cases); upstream's own version strings (`-rc+<hash>`,
   `-dev-<branch>-<sha>`, `+slim`) usually have a single pre-release identifier (a dev build of
   a branch whose name contains a dot has more), so nothing changes for them.
   `scripts/git_branch.py` names dev builds on a pre-release base `2.1.0-ab.1.dev-<branch>-<sha>`
   (a dot, not a hyphen), which sorts after `-ab.1` and before `-ab.2`, so a dev build is still
   offered the next release; on a plain base (`2.1.0`) nothing changes. Host tests:
   `test/ota_version`, 10 groups.

### Step 3: releases on this fork

- GitHub Actions is enabled on this fork. `.github/workflows/release.yml` builds
  `picco-gh_release` (and the other boards) when a release is published and uploads
  `crosspoint-<version>-picco.bin`. **Done (2026-12-20):** first release
  [`2.1.0-ab.1`](https://github.com/dbenjaminb/crosspoint-reader-picco-ota/releases/tag/2.1.0-ab.1),
  on the commit that sets the version. The fork has no `FREEINK_LCP_RELEASE_KEY` secret, so its
  release builds lack LCP, like self-builds.
- Rules for every release, in the version scheme from step 0:
  - Set `version` in `platformio.ini`'s `[crosspoint]` section (the first `version =` line,
    which `release.yml` reads) to `2.1.0-ab.1`; the tag must equal it.
  - Picco builds fetch the releases of `CROSSPOINT_OTA_REPO` (default
    `dbenjaminb/crosspoint-reader-picco-ota`, in `OtaUpdater.cpp`); another fork sets
    `-DCROSSPOINT_OTA_REPO=\"owner/repo\"` in the Picco envs of `platformio.ini`.
  - Tag exactly `2.1.0-ab.1`, without a leading `v`, at most 26 characters (the asset name
    `crosspoint-<tag>-picco.bin` must fit the updater's 47; longer tags are refused):
    `release.yml` would strip a `v`, but the updater compares the release's `tag_name` as it
    is and cannot parse `v2.1.0-ab.1`.
  - Publish it as a **normal** release, not a GitHub pre-release: for pre-releases
    `release.yml` expects the tag `<version>rc`, and the updater's `/releases/latest` skips them.
  - Later releases count up (`-ab.2`, …); `N` starts at 1 again on a new upstream version.
  - The fork does not use release-candidate builds: their version (`2.1.0-ab.2-rc+<hash>`)
    sorts above every `-ab.N` (an alphanumeric identifier beats a number in SemVer), so such a
    device would never be offered the next release. Update those by hand if ever built.
  - Start the phase 7 Wi-Fi update test from a release build (or a dev build, which on the
    pre-release base is named `-ab.N.dev-…` and updates), never from an RC build.

### Step 4: tests

- **Unit tests** (`test/`): record CRC and picking, and the version comparison; check the
  records against ones made by the loader repository's `tools/mkstate.py`.
- **Phase 6, dev board:** this fork's build in copy A behind the loader; check that it starts.
- **Phase 7, Picco** (maintainer): full backup; install the loader with this build in copy A;
  read and sleep/wake 50 times; an SD update; a Wi-Fi update from this fork's release; then a
  deliberately broken build that must roll back by itself.

### Step 5: documentation

Update the README status and this page as each step lands.

## Installing and removing the loader (plan §8.2, §8.3)

Install and removal steps, including the two full flash backups to take first, are in the
loader repository's [README, sections 8.2 and 8.3](https://github.com/dbenjaminb/PiccoLoader#82-boox-picco-only-after-the-dev-board-phases-pass) (the plan's sections of the same
numbers summarise them). Copy A gets this fork's latest Picco release image.

> [!WARNING]
> On a Picco with the loader, the web installer and `pio run -e picco -t upload` write CrossPoint
> at 0xE0000. That replaces the loader with a plain install. It is a safe way back, but A/B
> updates stop until the loader is installed again.

## How to verify each change

Every change goes through this repository's `firmware-handoff` process (see `CLAUDE.md`).
Checks that apply to these changes:

| Change | Check |
|---|---|
| Loader detection | Plain install (no loader): no update actions on the Picco, as today. With the loader: *SD firmware update* and *Check for updates* appear, from copy A and from copy B. Detection depends only on where the running image starts: with the loader, a blank or corrupted record area still counts as present (the loader boots copy A). |
| Write permission (wrap) | Under the loader, running A: erasing and writing the state sector 0xF1000 (96 bytes, read back) and a 64 KB block at 0x820000 succeed; erasing 0x100000 (the running copy) aborts with ESP-IDF's unsafe-write message, before anything is erased. Running B: the mirror image (0x100000 allowed, 0x820000 aborts). The loader area (0xE0000), the gap at 0xF2000 and the bootloader and partition table still abort too. Plain install at 0xE0000: `writeRecord` refuses and a direct erase at 0xF0000 aborts, as on stock firmware. Writes outside `app` behave as before: NVS settings save, the font cache rebuild (spiffs) and the otadata write still work. Optional: 1,000 calls of the wrapper take a few µs each. |
| SD update | Update from copy A to B, then back to A: the log names the target copy, the record after the update is TRIAL (active = new copy, fallback = old, seq + 1) in the other sector, and the loader boots the new copy on trial. A truncated, wrong-board or corrupted file is refused before anything is written; a file without an appended SHA-256 is refused (`NO_HASH`). Starting an update while the running copy is still on trial (newest record TRIAL, active = running copy) is refused before the file check (`BOOT_STATE_FAIL`, "Restart the device, then try again"), and nothing is written. A normal update confirms at the first screen, so this needs a trial copy that crashed (debug build that panics) or a forced confirm failure. A failed TRIAL record write after the copy is written shows the same message; the old copy stays active. A file without the appended SHA-256 shows "Invalid firmware file". The progress bar steps 1% at a time during the write: check the screen keeps up without stutter or ghosting (else use 10% steps, as on the A4). The file is read twice before the write (check, then the re-check at flash time): note the total time. A power cut during the write leaves the old copy running. Expected (not yet measured): the write time plus about 2 s for the read-back of a 5.4 MB image, with the bar at 100% meanwhile; record the time from the last progress step to "written and verified". An image near the 7.125 MiB limit completes with no task-watchdog message. Debug build: log `uxTaskGetStackHighWaterMark(nullptr)` at the end of the update. |
| A/B marker | Under the loader: this fork's Picco build (`firmware.bin` holds `CROSSPOINT-AB-V1:picco;` once) installs; upstream CrossPoint 2.1.0 for the Picco (board tag `picco`, no marker; it can be cut from the stock dump to the image's exact length, appended SHA-256 included, else it reports "Invalid firmware file" first) is refused with "Firmware does not support A/B updates" after the file check, before anything is erased, and the log reads `validate: no A/B marker`. A truncated upstream file still reports "Invalid firmware file". Without the loader the marker is not checked (no SD update is offered then). |
| Read-back check | Corrupt the written copy before the check (debug build): `VERIFY_FAIL`, no TRIAL record is written, the device keeps running the old copy. |
| Trial and confirm | After an update the new copy boots on trial; once Home (or the reader) has painted, and not before, the log reads `copy X confirmed (seq=N)` and the newest record is `VALID`, seq + 1, in the other sector. A second update is then allowed. A normal (non-trial) boot writes nothing. A build that crashes at start-up rolls back after three boots. A debug build that panics in `HomeActivity::onEnter()` never logs `confirmed` and rolls back. |
| Confirm after a crash | On a trial copy, force a panic (debug build): the crash report shows and nothing is confirmed, also not when the device then sleeps; the next clean boot confirms. Three crashing boots roll back. After one crash only one try may be left: a short power-button wake that goes straight back to sleep also uses one. Booting a trial copy with no working SD card three times rolls it back (accepted limit). |
| Deep sleep | Update, then sleep and wake more than three times: the new copy stays. |
| About | Settings → About on the Picco: *Firmware Copy* reads `A` when copy A runs and `B` after an update to B; right after a crash on a trial copy (debug build that panics), `A (on trial)` / `B (on trial)` until the next clean boot confirms; a plain install (no loader) reads `Single (no A/B loader)`. |
| Wi-Fi update | Needs a release of this fork newer than the running build in the same series (a device on `2.1.0-ab.1`, release `2.1.0-ab.2`; a build from the fork's `-ab.N` base updates, a plain `2.1.0-dev-…` build, another series, sees no update). *Check for updates* finds it, the bar runs to 50% during the download and on to 100% during the write, the device restarts into the other copy on trial, and `/.crosspoint/tmp/firmware-update.bin` is gone afterwards. Pull Wi-Fi mid-download: "Update failed", nothing written, the old copy keeps running. A release whose Picco asset lacks the marker: "Firmware does not support A/B updates" after the download, before anything is erased. On a trial copy (after a crash): "Restart the device, then try again" before any download. A damaged asset (wrong size or hash): "Invalid firmware file"; a failed write or read-back: "Firmware write failed"; an SD card with less than about 6 MB free: "Update failed" partway through the download. The bytes line is hidden on the Picco (the bar spans download and write). Note the download time and peak heap. |
| Power cuts | Covered by the loader's phase 5 for the write order; repeat a few on the Picco by holding power off during an update. |

Hardware checks on the Picco are the human's (plan phase 7): install, read and sleep/wake
50 times, an SD update, a Wi-Fi update, then a deliberately broken build that must roll back.

**Results on the Picco (2026-12-20, one device; full log in the [loader README](https://github.com/dbenjaminb/PiccoLoader#phase-7-on-the-picco-2026-12-20-in-progress)):**

| Check | Result |
|---|---|
| Loader detection | Pass: under the loader both *SD firmware update* and *Check for updates* appear; the SD update ran from copy A, the Wi-Fi update from copy B |
| SD update | Pass, A to B: a local `2.1.0-ab.2` build from the card; log names copy B, written and verified in 25 s, TRIAL seq 2 in sector 1, loader booted B on trial. Back to A was done by the Wi-Fi update below, not by SD. Refused images not tried yet |
| A/B marker | This fork's builds install; refusing an upstream image not tried yet |
| Trial and confirm | Pass, twice: `copy B confirmed (seq=3)` at 4.1 s and `copy A confirmed (seq=5)` at 3.1 s after the restart, VALID in the other sector |
| About | Pass: *Firmware Copy* A after install, B after the SD update, A after the Wi-Fi update, with the right version each time |
| Wi-Fi update | Pass, B to A: *Check for Updates* on `2.1.0-ab.2` offered the published `2.1.0-ab.3`; downloaded to `/.crosspoint/tmp/firmware-update.bin` (5,367,984 bytes), written to copy A and verified in 29 s, TRIAL seq 4, confirmed |
| Deep sleep | Sleep and wake on battery work (each wake restarts through the loader). On USB power CrossPoint only light-sleeps, which does not reach the loader. 50 cycles after an update still to do |
| Confirm after a crash, broken build rolls back | To do (needs a test-only build) |
| Read-back check, write permission, power cuts | Not tried on the Picco (debug builds or deliberate cuts); covered on the dev board by the loader's phases 4 and 5 |
