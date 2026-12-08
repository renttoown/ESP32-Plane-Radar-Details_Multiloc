#include "services/radar_location.h"

#include <Preferences.h>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "config.h"

namespace services::location {

namespace {

constexpr char kPrefsNamespace[] = "radar";
constexpr char kKeyLat[] = "lat";
constexpr char kKeyLon[] = "lon";
constexpr char kKeyActive[] = "loc_idx";

LocationSlot s_slots[kMaxLocations] = {};
size_t s_count = 1;
size_t s_active_idx = 0;

bool parseCoord(const char* text, double* out) {
  if (text == nullptr || text[0] == '\0') return false;
  char* end = nullptr;
  const double v = strtod(text, &end);
  if (end == text || (end != nullptr && *end != '\0')) return false;
  *out = v;
  return true;
}

bool validLatLon(double lat, double lon) {
  return lat >= -90.0 && lat <= 90.0 && lon >= -180.0 && lon <= 180.0;
}

void sanitizeLabel(const char* raw, char* out, size_t out_len, size_t fallback_idx) {
  size_t j = 0;
  if (raw != nullptr) {
    for (size_t i = 0; raw[i] != '\0' && j + 1 < out_len; ++i) {
      const unsigned char c = static_cast<unsigned char>(raw[i]);
      if (c >= 32 && c <= 126 && c != '|' && c != '"' && c != '\\') {
        out[j++] = static_cast<char>(std::toupper(c));
      }
    }
  }
  while (j > 0 && out[j - 1] == ' ') --j;
  out[j] = '\0';
  if (out[0] == '\0') {
    snprintf(out, out_len, "LOC %u", static_cast<unsigned>(fallback_idx + 1));
  }
}

void persistAll() {
  Preferences prefs;
  if (!prefs.begin(kPrefsNamespace, false)) return;
  for (size_t i = 0; i < kMaxLocations; ++i) {
    char k_lbl[12], k_lat[12], k_lon[12];
    snprintf(k_lbl, sizeof(k_lbl), "lbl%u", static_cast<unsigned>(i));
    snprintf(k_lat, sizeof(k_lat), "lat%u", static_cast<unsigned>(i));
    snprintf(k_lon, sizeof(k_lon), "lon%u", static_cast<unsigned>(i));
    if (i < s_count && s_slots[i].valid) {
      prefs.putString(k_lbl, s_slots[i].label);
      prefs.putDouble(k_lat, s_slots[i].lat);
      prefs.putDouble(k_lon, s_slots[i].lon);
    } else {
      prefs.remove(k_lbl);
      prefs.remove(k_lat);
      prefs.remove(k_lon);
    }
  }
  prefs.putUChar(kKeyActive, static_cast<uint8_t>(s_active_idx));
  // Keep legacy keys synced with Slot 0
  prefs.putDouble(kKeyLat, s_slots[0].lat);
  prefs.putDouble(kKeyLon, s_slots[0].lon);
  prefs.end();
}

void persistActiveIndex() {
  Preferences prefs;
  if (!prefs.begin(kPrefsNamespace, false)) return;
  prefs.putUChar(kKeyActive, static_cast<uint8_t>(s_active_idx));
  prefs.end();
}

}  // namespace

void init() {
  memset(s_slots, 0, sizeof(s_slots));
  s_count = 0;
  s_active_idx = 0;

  Preferences prefs;
  prefs.begin(kPrefsNamespace, true);

  for (size_t i = 0; i < kMaxLocations; ++i) {
    char k_lbl[12], k_lat[12], k_lon[12];
    snprintf(k_lbl, sizeof(k_lbl), "lbl%u", static_cast<unsigned>(i));
    snprintf(k_lat, sizeof(k_lat), "lat%u", static_cast<unsigned>(i));
    snprintf(k_lon, sizeof(k_lon), "lon%u", static_cast<unsigned>(i));

    if (prefs.isKey(k_lat) && prefs.isKey(k_lon)) {
      const double lat = prefs.getDouble(k_lat, 999.0);
      const double lon = prefs.getDouble(k_lon, 999.0);
      if (validLatLon(lat, lon)) {
        String lbl = prefs.getString(k_lbl, "");
        sanitizeLabel(lbl.c_str(), s_slots[s_count].label, kMaxLabelLen, s_count);
        s_slots[s_count].lat = lat;
        s_slots[s_count].lon = lon;
        s_slots[s_count].valid = true;
        ++s_count;
      }
    }
  }

  // Migrate legacy single-location keys if multi-slot keys don't exist yet
  if (s_count == 0) {
    double lat = config::kDefaultRadarLat;
    double lon = config::kDefaultRadarLon;
    if (prefs.isKey(kKeyLat) && prefs.isKey(kKeyLon)) {
      const double saved_lat = prefs.getDouble(kKeyLat, lat);
      const double saved_lon = prefs.getDouble(kKeyLon, lon);
      if (validLatLon(saved_lat, saved_lon)) {
        lat = saved_lat;
        lon = saved_lon;
      }
    }
    sanitizeLabel("HOME", s_slots[0].label, kMaxLabelLen, 0);
    s_slots[0].lat = lat;
    s_slots[0].lon = lon;
    s_slots[0].valid = true;
    s_count = 1;
  }

  const uint8_t saved_idx = prefs.getUChar(kKeyActive, 0);
  s_active_idx = (saved_idx < s_count) ? saved_idx : 0;
  prefs.end();
}

double lat() { return s_slots[s_active_idx].lat; }
double lon() { return s_slots[s_active_idx].lon; }
const char* label() { return s_slots[s_active_idx].label; }
size_t activeIndex() { return s_active_idx; }
size_t count() { return s_count; }

LocationSlot slotAt(size_t index) {
  if (index < s_count) return s_slots[index];
  return LocationSlot{"", 0.0, 0.0, false};
}

void next() {
  if (s_count <= 1) return;
  s_active_idx = (s_active_idx + 1) % s_count;
  persistActiveIndex();
}

void prev() {
  if (s_count <= 1) return;
  s_active_idx = (s_active_idx + s_count - 1) % s_count;
  persistActiveIndex();
}

bool selectIndex(size_t index) {
  if (index >= s_count) return false;
  s_active_idx = index;
  persistActiveIndex();
  return true;
}

bool saveFromStrings(const char* lat_str, const char* lon_str) {
  double new_lat = 0.0;
  double new_lon = 0.0;
  if (!parseCoord(lat_str, &new_lat) || !parseCoord(lon_str, &new_lon)) {
    return false;
  }
  if (!validLatLon(new_lat, new_lon)) return false;

  s_slots[0].lat = new_lat;
  s_slots[0].lon = new_lon;
  s_slots[0].valid = true;
  if (s_slots[0].label[0] == '\0') {
    sanitizeLabel("HOME", s_slots[0].label, kMaxLabelLen, 0);
  }
  if (s_count == 0) s_count = 1;
  persistAll();
  return true;
}

bool saveSlotsEncoded(const char* encoded) {
  if (encoded == nullptr) return false;

  LocationSlot parsed[kMaxLocations] = {};
  size_t parsed_count = 0;

  char buf[320];
  strncpy(buf, encoded, sizeof(buf) - 1);
  buf[sizeof(buf) - 1] = '\0';

  char* save_line = nullptr;
  char* line = strtok_r(buf, "\r\n", &save_line);
  while (line != nullptr && parsed_count < kMaxLocations) {
    char* p1 = strchr(line, '|');
    char* p2 = p1 ? strchr(p1 + 1, '|') : nullptr;
    if (p1 && p2) {
      *p1 = '\0';
      *p2 = '\0';
      const char* lbl_str = line;
      const char* lat_str = p1 + 1;
      const char* lon_str = p2 + 1;

      if (lat_str[0] != '\0' || lon_str[0] != '\0') {
        double lat_v = 0.0, lon_v = 0.0;
        if (!parseCoord(lat_str, &lat_v) || !parseCoord(lon_str, &lon_v) ||
            !validLatLon(lat_v, lon_v)) {
          return false;  // Reject malformed non-empty row
        }
        sanitizeLabel(lbl_str, parsed[parsed_count].label, kMaxLabelLen, parsed_count);
        parsed[parsed_count].lat = lat_v;
        parsed[parsed_count].lon = lon_v;
        parsed[parsed_count].valid = true;
        ++parsed_count;
      }
    }
    line = strtok_r(nullptr, "\r\n", &save_line);
  }

  if (parsed_count == 0) return false;  // Must keep at least 1 valid location

  memcpy(s_slots, parsed, sizeof(s_slots));
  s_count = parsed_count;
  if (s_active_idx >= s_count) s_active_idx = 0;
  persistAll();
  return true;
}

void formatSlotsEncoded(char* out, size_t out_len) {
  if (!out || out_len == 0) return;
  size_t pos = 0;
  out[0] = '\0';
  for (size_t i = 0; i < s_count; ++i) {
    if (!s_slots[i].valid) continue;
    const int n = snprintf(out + pos, out_len - pos, "%s%s|%.6f|%.6f",
                           (pos > 0) ? "\\n" : "",
                           s_slots[i].label, s_slots[i].lat, s_slots[i].lon);
    if (n < 0 || static_cast<size_t>(n) >= out_len - pos) break;
    pos += static_cast<size_t>(n);
  }
}

void clear() {
  Preferences prefs;
  prefs.begin(kPrefsNamespace, false);
  prefs.remove(kKeyLat);
  prefs.remove(kKeyLon);
  prefs.remove(kKeyActive);
  for (size_t i = 0; i < kMaxLocations; ++i) {
    char k_lbl[12], k_lat[12], k_lon[12];
    snprintf(k_lbl, sizeof(k_lbl), "lbl%u", static_cast<unsigned>(i));
    snprintf(k_lat, sizeof(k_lat), "lat%u", static_cast<unsigned>(i));
    snprintf(k_lon, sizeof(k_lon), "lon%u", static_cast<unsigned>(i));
    prefs.remove(k_lbl);
    prefs.remove(k_lat);
    prefs.remove(k_lon);
  }
  prefs.end();
  init();
}

}  // namespace services::location