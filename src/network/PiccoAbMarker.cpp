#include "PiccoAbMarker.h"

#if FREEINK_DEVICE_PICCO

namespace picco_ab_marker {

const char MARKER[] = "CROSSPOINT-AB-V1:picco;";

size_t markerLen() { return sizeof(MARKER) - 1; }

void Scanner::feed(const uint8_t* data, size_t len) {
  const size_t n = markerLen();
  for (size_t i = 0; i < len && matched < n; i++) {
    const char c = static_cast<char>(data[i]);
    if (c == MARKER[matched]) {
      matched++;
    } else {
      matched = (c == MARKER[0]) ? 1 : 0;
    }
  }
}

}  // namespace picco_ab_marker

#endif  // FREEINK_DEVICE_PICCO
