#pragma once

#include <cstddef>
#include <cstdio>
#include <cstring>

namespace ota_version {

namespace detail {

// Pre-release identifiers of a version suffix: after '-', up to '+' or the end.
// Empty when there is none (no '-', or "-+..." / "-"): the version is a release.
struct Identifiers {
  const char* p;
  size_t n;
};

inline Identifiers prerelease(const char* suffix) {
  if (suffix[0] != '-') return {suffix, 0};
  const char* begin = suffix + 1;
  const char* plus = std::strchr(begin, '+');
  return {begin, plus ? static_cast<size_t>(plus - begin) : std::strlen(begin)};
}

// No empty identifier: no leading, trailing or doubled '.'.
inline bool wellFormed(Identifiers ids) {
  if (ids.n == 0) return true;
  if (ids.p[0] == '.' || ids.p[ids.n - 1] == '.') return false;
  for (size_t i = 1; i < ids.n; i++) {
    if (ids.p[i] == '.' && ids.p[i - 1] == '.') return false;
  }
  return true;
}

// Takes the next identifier off a well-formed, non-empty `ids`.
inline Identifiers take(Identifiers& ids) {
  const void* dot = std::memchr(ids.p, '.', ids.n);
  const size_t len = dot ? static_cast<size_t>(static_cast<const char*>(dot) - ids.p) : ids.n;
  const Identifiers id{ids.p, len};
  ids.p += len;
  ids.n -= len;
  if (ids.n > 0) ids.p++, ids.n--;  // the '.'
  return id;
}

inline bool isNumeric(Identifiers id) {
  for (size_t i = 0; i < id.n; i++) {
    if (id.p[i] < '0' || id.p[i] > '9') return false;
  }
  return id.n > 0;
}

// SemVer 11.4 for one identifier pair: numeric by value, numeric < alphanumeric,
// alphanumeric in ASCII order. Returns <0, 0 or >0.
inline int compareIdentifier(Identifiers a, Identifiers b) {
  const bool aNum = isNumeric(a), bNum = isNumeric(b);
  if (aNum && bNum) {
    while (a.n > 1 && *a.p == '0') a.p++, a.n--;  // tolerate leading zeros
    while (b.n > 1 && *b.p == '0') b.p++, b.n--;
    if (a.n != b.n) return a.n < b.n ? -1 : 1;
    return std::strncmp(a.p, b.p, a.n);
  }
  if (aNum != bNum) return aNum ? -1 : 1;
  const int c = std::strncmp(a.p, b.p, a.n < b.n ? a.n : b.n);
  if (c != 0) return c;
  return a.n == b.n ? 0 : (a.n < b.n ? -1 : 1);
}

}  // namespace detail

// Returns true when `candidate` is strictly newer than `current` under SemVer
// precedence for major.minor.patch and pre-release vs stable (a.b.c-d < a.b.c).
// Build metadata (`+...`, e.g. `2.1.0+slim`) does not affect precedence.
//
// Two pre-releases of the same version are ordered only when their first
// identifier matches (a release series such as `2.1.0-ab.1` < `2.1.0-ab.2` <
// `2.1.0-ab.10`); the remaining identifiers then follow SemVer 11.4. Different
// series (`-rc` vs `-dev`, or dev builds named after a branch and commit) are
// never newer than each other, so a device on one does not update to the other.
// A pre-release with an empty identifier (`ab..1`, `ab.`) is never newer, and only a
// release or a higher version is newer than it; a bare `-` counts as a release.
inline bool isNewerThan(const char* candidate, const char* current) {
  if (!candidate || !current || std::strcmp(candidate, current) == 0) return false;

  int candMajor = 0, candMinor = 0, candPatch = 0, candEnd = 0;
  int curMajor = 0, curMinor = 0, curPatch = 0, curEnd = 0;
  if (std::sscanf(candidate, "%d.%d.%d%n", &candMajor, &candMinor, &candPatch, &candEnd) != 3) return false;
  if (std::sscanf(current, "%d.%d.%d%n", &curMajor, &curMinor, &curPatch, &curEnd) != 3) return false;

  if (candMajor != curMajor) return candMajor > curMajor;
  if (candMinor != curMinor) return candMinor > curMinor;
  if (candPatch != curPatch) return candPatch > curPatch;

  detail::Identifiers cand = detail::prerelease(candidate + candEnd);
  detail::Identifiers cur = detail::prerelease(current + curEnd);
  if (cur.n == 0) return false;  // current is a release: nothing of the same version is newer
  if (cand.n == 0) return true;  // a release is newer than its pre-releases
  if (!detail::wellFormed(cand) || !detail::wellFormed(cur)) return false;

  // Both pre-releases: only within one series (same first identifier).
  if (detail::compareIdentifier(detail::take(cand), detail::take(cur)) != 0) return false;
  while (cand.n > 0 && cur.n > 0) {
    const int c = detail::compareIdentifier(detail::take(cand), detail::take(cur));
    if (c != 0) return c > 0;
  }
  return cand.n > 0;  // equal so far: more identifiers win
}

}  // namespace ota_version
