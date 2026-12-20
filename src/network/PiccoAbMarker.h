#pragma once

#include <cstddef>
#include <cstdint>

// "A/B-capable" marker of Picco builds, plus a streaming scanner that
// firmware_flash::validateImageFile() uses, under the A/B loader, to refuse an
// image without it. Picco builds only; versioning rules in
// docs/picco-ab-updates.md.
//
// The marker promises that the image follows the A/B loader's contract: it
// confirms its own trial copy (picco_loader::confirm() from loop() in main.cpp)
// and writes updates to the inactive copy (flashInactiveCopy() in
// FirmwareFlasher.cpp). An image without it would boot on trial, never confirm,
// and roll back after three starts.

namespace picco_ab_marker {

// "CROSSPOINT-AB-V1:picco;", stored once in .rodata. The scanner's needle is
// this array, so every build that checks for the marker also carries it. Its
// first character must not recur in it: the scanner restarts a failed match
// with a single-byte lookback, which is only exact then.
extern const char MARKER[];
size_t markerLen();

// Feed every byte of a candidate image in stream order, then check found().
// State persists across feed() calls, so a marker split across chunks counts.
class Scanner {
 public:
  void feed(const uint8_t* data, size_t len);
  bool found() const { return matched == markerLen(); }

 private:
  size_t matched = 0;
};

}  // namespace picco_ab_marker
