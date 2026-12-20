#include <OtaVersion.h>
#include <gtest/gtest.h>

TEST(OtaVersion, NumericCorePrecedence) {
  EXPECT_TRUE(ota_version::isNewerThan("2.1.1", "2.1.0"));
  EXPECT_TRUE(ota_version::isNewerThan("2.2.0", "2.1.0"));
  EXPECT_TRUE(ota_version::isNewerThan("3.0.0", "2.1.0"));
  EXPECT_TRUE(ota_version::isNewerThan("2.10.0", "2.9.9"));

  EXPECT_FALSE(ota_version::isNewerThan("2.1.0", "2.1.0"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0", "2.1.1"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.9", "2.2.0"));
  EXPECT_FALSE(ota_version::isNewerThan("2.9.9", "3.0.0"));
}

TEST(OtaVersion, PrereleasePrecedence) {
  EXPECT_TRUE(ota_version::isNewerThan("2.1.0", "2.1.0-dev"));
  EXPECT_TRUE(ota_version::isNewerThan("2.1.0", "2.1.0-dev-develop-abc1234"));
  EXPECT_TRUE(ota_version::isNewerThan("2.1.0", "2.1.0-rc+abc1234"));
  EXPECT_TRUE(ota_version::isNewerThan("2.1.0", "2.1.0-rc+"));
  EXPECT_TRUE(ota_version::isNewerThan("2.1.0+build1", "2.1.0-beta"));

  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-rc+abc1234", "2.1.0"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-dev", "2.1.0"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-rc+abc1234", "2.1.0-dev"));
}

TEST(OtaVersion, BuildMetadataDoesNotAffectPrecedence) {
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0", "2.1.0+slim"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0+slim", "2.1.0"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0", "2.1.0+slim-c3"));
  EXPECT_TRUE(ota_version::isNewerThan("2.1.1", "2.1.0+slim"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0", "2.1.1+slim"));
}

TEST(OtaVersion, PrereleaseSeriesOrdering) {
  // This fork's release series: 2.1.0-ab.1 < 2.1.0-ab.2 < 2.1.0-ab.10 < 2.1.0.
  EXPECT_TRUE(ota_version::isNewerThan("2.1.0-ab.2", "2.1.0-ab.1"));
  EXPECT_TRUE(ota_version::isNewerThan("2.1.0-ab.10", "2.1.0-ab.9"));
  EXPECT_TRUE(ota_version::isNewerThan("2.1.0", "2.1.0-ab.10"));
  EXPECT_TRUE(ota_version::isNewerThan("2.2.0-ab.1", "2.1.0-ab.7"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-ab.1", "2.1.0-ab.2"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-ab.9", "2.1.0-ab.10"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-ab.10", "2.1.0"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-ab.7", "2.2.0-ab.1"));
}

TEST(OtaVersion, PrereleaseSemverRulesWithinSeries) {
  // SemVer 11.4: more identifiers win when the rest are equal; numeric < alphanumeric.
  EXPECT_TRUE(ota_version::isNewerThan("2.1.0-ab.1", "2.1.0-ab"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-ab", "2.1.0-ab.1"));
  EXPECT_TRUE(ota_version::isNewerThan("2.1.0-ab.1.1", "2.1.0-ab.1"));
  EXPECT_TRUE(ota_version::isNewerThan("2.1.0-ab.x", "2.1.0-ab.9"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-ab.9", "2.1.0-ab.x"));
  EXPECT_TRUE(ota_version::isNewerThan("2.1.0-ab.beta", "2.1.0-ab.alpha"));
  EXPECT_TRUE(ota_version::isNewerThan("2.1.0-ab.alpha2", "2.1.0-ab.alpha"));
  EXPECT_TRUE(ota_version::isNewerThan("2.1.0-ab.12345678901234567890", "2.1.0-ab.9"));
}

TEST(OtaVersion, PrereleaseSeriesIgnoresBuildMetadata) {
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-ab.2+abc", "2.1.0-ab.2"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-ab.2", "2.1.0-ab.2+def"));
  EXPECT_TRUE(ota_version::isNewerThan("2.1.0-ab.3+abc", "2.1.0-ab.2+def"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-ab.2.1+x", "2.1.0-ab.2.1"));
}

TEST(OtaVersion, DifferentPrereleaseSeriesAreNotOrdered) {
  // Kept from before: pre-releases of different series never update to each other.
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-rc", "2.1.0-dev"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-dev", "2.1.0-rc"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-ab.5", "2.1.0-rc+abc1234"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-ab.5", "2.1.0-dev-picco-ota-abc1234"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-dev-picco-ota-def5678", "2.1.0-dev-picco-ota-abc1234"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-rc+def", "2.1.0-rc+abc"));
}

TEST(OtaVersion, MalformedInputs) {
  EXPECT_FALSE(ota_version::isNewerThan(nullptr, "2.1.0"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0", nullptr));
  EXPECT_FALSE(ota_version::isNewerThan("latest", "2.1.0"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1", "2.1.0"));
  // Unchanged: a bare '-' (no pre-release text) counts as a release.
  EXPECT_TRUE(ota_version::isNewerThan("2.1.0-", "2.1.0-ab.1"));
  // An empty identifier is not valid SemVer: never newer, in either direction.
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-ab..1", "2.1.0-ab.1"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-ab.1", "2.1.0-ab..1"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-ab.1", "2.1.0-ab."));  // trailing dot
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-ab.", "2.1.0-ab.1"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-ab.2.", "2.1.0-ab.1"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-ab.1..", "2.1.0-ab.1"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-.1", "2.1.0-.0"));  // leading dot
  // A release is still newer than a malformed pre-release of the same version (as before).
  EXPECT_TRUE(ota_version::isNewerThan("2.1.0", "2.1.0-ab..1"));
}

TEST(OtaVersion, NumericIdentifierDetails) {
  // Leading zeros compare by value: equal, so neither is newer.
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-ab.01", "2.1.0-ab.1"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-ab.1", "2.1.0-ab.01"));
  EXPECT_TRUE(ota_version::isNewerThan("2.1.0-ab.002", "2.1.0-ab.1"));
  // Mixed numeric/alphanumeric, both directions.
  EXPECT_TRUE(ota_version::isNewerThan("2.1.0-ab.1a", "2.1.0-ab.9"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-ab.9", "2.1.0-ab.1a"));
}

TEST(OtaVersion, ForkDevAndRcBuildShapes) {
  // Dev builds on a pre-release base (scripts/git_branch.py dev_version()):
  // 2.1.0-ab.1.dev-<branch>-<sha> sorts after ab.1 and before ab.2.
  const char* dev = "2.1.0-ab.1.dev-picco-ota-abc1234";
  EXPECT_TRUE(ota_version::isNewerThan("2.1.0-ab.2", dev));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-ab.1", dev));
  EXPECT_TRUE(ota_version::isNewerThan(dev, "2.1.0-ab.1"));
  EXPECT_FALSE(ota_version::isNewerThan(dev, "2.1.0-ab.2"));
  // The release-candidate environments append "-rc+<hash>": on a pre-release base
  // "1-rc" is one alphanumeric identifier, which SemVer sorts above every number,
  // so such a build would never be offered the next release. The fork does not
  // use release-candidate builds (docs/picco-ab-updates.md, step 3).
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-ab.2", "2.1.0-ab.1-rc+abc1234"));
  EXPECT_FALSE(ota_version::isNewerThan("2.1.0-ab.2", "2.1.0-ab.2-rc+abc1234"));
}
