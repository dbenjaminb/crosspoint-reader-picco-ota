#include <PiccoAbMarker.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <string>

using picco_ab_marker::MARKER;
using picco_ab_marker::markerLen;
using picco_ab_marker::Scanner;

namespace {

bool scan(const std::string& image, size_t chunk) {
  Scanner s;
  const auto* p = reinterpret_cast<const uint8_t*>(image.data());
  for (size_t off = 0; off < image.size(); off += chunk) {
    s.feed(p + off, std::min(chunk, image.size() - off));
  }
  return s.found();
}

const std::string kMarker(MARKER);

}  // namespace

TEST(PiccoAbMarker, MarkerText) {
  EXPECT_EQ(kMarker, "CROSSPOINT-AB-V1:picco;");
  EXPECT_EQ(markerLen(), kMarker.size());
  // The scanner's single-byte restart is exact only if the first character does not recur.
  EXPECT_EQ(kMarker.find(kMarker[0], 1), std::string::npos);
}

TEST(PiccoAbMarker, FoundInImage) {
  const std::string image = std::string(5000, '\xff') + kMarker + std::string(3000, '\0');
  EXPECT_TRUE(scan(image, 4096));
}

TEST(PiccoAbMarker, AbsentInUpstreamLikeImage) {
  // An upstream Picco build carries the board tag, not the marker.
  const std::string image = std::string(100, '\0') + "CROSSPOINT-BOARD-V1:picco;" + std::string(100, '\0');
  EXPECT_FALSE(scan(image, 4096));
}

TEST(PiccoAbMarker, SplitAcrossEveryChunkBoundary) {
  const std::string image = "xx" + kMarker + "yy";
  for (size_t chunk = 1; chunk <= image.size(); chunk++) {
    EXPECT_TRUE(scan(image, chunk)) << "chunk " << chunk;
  }
}

TEST(PiccoAbMarker, RestartAfterPartialMatch) {
  // A failed partial match that ends on the first character must restart there.
  EXPECT_TRUE(scan("CROSSPOINT-ACROSSPOINT-AB-V1:picco;", 4096));
  EXPECT_TRUE(scan("CROSSPOINT-BOARD-V1:picco;CROSSPOINT-AB-V1:picco;", 7));
  EXPECT_TRUE(scan("CCCROSSPOINT-AB-V1:picco;", 4096));
}

TEST(PiccoAbMarker, NearMissesAreNotFound) {
  EXPECT_FALSE(scan("CROSSPOINT-AB-V1:picco", 4096));    // no terminator
  EXPECT_FALSE(scan("CROSSPOINT-AB-V2:picco;", 4096));   // another contract version
  EXPECT_FALSE(scan("CROSSPOINT-AB-V1:piccoX;", 4096));  // another board
  EXPECT_FALSE(scan("", 4096));
}

TEST(PiccoAbMarker, StaysFoundAfterMoreData) {
  Scanner s;
  s.feed(reinterpret_cast<const uint8_t*>(kMarker.data()), kMarker.size());
  ASSERT_TRUE(s.found());
  const std::string tail = "CROSSPOINT-garbage";
  s.feed(reinterpret_cast<const uint8_t*>(tail.data()), tail.size());
  EXPECT_TRUE(s.found());
}
