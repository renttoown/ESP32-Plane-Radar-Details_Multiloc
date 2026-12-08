#pragma once

#include <cstddef>
#include <cstdint>

namespace services::location {

constexpr size_t kMaxLocations = 6;
constexpr size_t kMaxLabelLen = 16;  // 15 chars + null terminator (fits curved arc cleanly)

struct LocationSlot {
  char label[kMaxLabelLen];
  double lat;
  double lon;
  bool valid;
};

/** Load saved locations from NVS, or seed Slot 0 with config defaults. */
void init();

/** Active location coordinates and label (used by radar, runways, and ADS-B fetch). */
double lat();
double lon();
const char* label();

/** Active slot index (0 .. count()-1) and total active slot count (1 .. kMaxLocations). */
size_t activeIndex();
size_t count();
LocationSlot slotAt(size_t index);

/** Cycle active location forward (swipe up) or backward (swipe down) and persist index. */
void next();
void prev();
bool selectIndex(size_t index);

/** Legacy single-coordinate save (updates Slot 0). */
bool saveFromStrings(const char* lat_str, const char* lon_str);

/** Save all 6 slots from the web portal (newline-delimited "label|lat|lon" rows). */
bool saveSlotsEncoded(const char* encoded);

/** Format all 6 slots for GET /api/general JSON ("label|lat|lon\n..."). */
void formatSlotsEncoded(char* out, size_t out_len);

/** Clear stored coordinates (e.g. with WiFi credential reset). */
void clear();

}  // namespace services::location