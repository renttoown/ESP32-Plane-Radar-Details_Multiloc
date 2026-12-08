#include "services/airport_db.h"

#include <pgmspace.h>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "data/airport_db_data.h"

namespace services::airport_db {

namespace {

constexpr const char* kTypeLabels[] = {
    "TWR", "ATIS", "GND", "APP", "CTAF"
};

constexpr double kDegToRad = 3.14159265358979323846 / 180.0;

uint32_t decodeFreqKhz(uint16_t encoded) {
  if ((encoded & 0x8000u) == 0) {
    return 100000u + static_cast<uint32_t>(encoded);
  }
  return 225000u + static_cast<uint32_t>(encoded & 0x7FFFu) * 5u;
}

void readAirportAt(size_t idx, AirportInfo* out, float dist_km) {
  detail::PackedAirport raw;
  memcpy_P(&raw, &detail::kAirports[idx], sizeof(raw));
  std::memcpy(out->ident, raw.ident, 8);
  out->ident[8] = '\0';
  std::memcpy(out->iata, raw.iata, 3);
  out->iata[3] = '\0';
  std::memcpy(out->label, raw.label, 15);
  out->label[15] = '\0';
  out->lat = static_cast<double>(raw.lat_e5) / 100000.0;
  out->lon = static_cast<double>(raw.lon_e5) / 100000.0;
  out->distance_km = dist_km;
  out->freq_offset = raw.freq_offset;
  out->freq_count = raw.freq_count;
}

bool containsIgnoreCase(const char* haystack, const char* needle_upper) {
  if (!needle_upper[0]) return false;
  const size_t nlen = std::strlen(needle_upper);
  const size_t hlen = std::strlen(haystack);
  if (nlen > hlen) return false;
  for (size_t i = 0; i <= hlen - nlen; ++i) {
    bool match = true;
    for (size_t j = 0; j < nlen; ++j) {
      if (std::toupper(static_cast<unsigned char>(haystack[i + j])) != needle_upper[j]) {
        match = false;
        break;
      }
    }
    if (match) return true;
  }
  return false;
}

}  // namespace

bool findNearest(double lat, double lon, float max_radius_km, AirportInfo* out) {
  if (!out) return false;
  const double cos_lat = std::cos(lat * kDegToRad);
  const double deg_box = static_cast<double>(max_radius_km) / 111.0 + 0.05;
  const int32_t min_lat_e5 = static_cast<int32_t>((lat - deg_box) * 100000.0);
  const int32_t max_lat_e5 = static_cast<int32_t>((lat + deg_box) * 100000.0);

  int best_idx = -1;
  float best_dist = max_radius_km;

  for (size_t i = 0; i < detail::kAirportCount; ++i) {
    const int32_t ap_lat_e5 = static_cast<int32_t>(pgm_read_dword(&detail::kAirports[i].lat_e5));
    if (ap_lat_e5 < min_lat_e5 || ap_lat_e5 > max_lat_e5) continue;

    const int32_t ap_lon_e5 = static_cast<int32_t>(pgm_read_dword(&detail::kAirports[i].lon_e5));
    const double dlat_km = (static_cast<double>(ap_lat_e5) / 100000.0 - lat) * 111.132;
    const double dlon_km = (static_cast<double>(ap_lon_e5) / 100000.0 - lon) * 111.320 * cos_lat;
    const float dist = static_cast<float>(std::sqrt(dlat_km * dlat_km + dlon_km * dlon_km));
    if (dist <= best_dist) {
      best_dist = dist;
      best_idx = static_cast<int>(i);
    }
  }

  if (best_idx < 0) return false;
  readAirportAt(static_cast<size_t>(best_idx), out, best_dist);
  return true;
}

size_t getFrequencies(const AirportInfo& ap, AirportFreq* out, size_t max_out) {
  if (!out || max_out == 0 || ap.freq_count == 0) return 0;
  const size_t count = ap.freq_count < max_out ? ap.freq_count : max_out;
  for (size_t i = 0; i < count; ++i) {
    const size_t idx = static_cast<size_t>(ap.freq_offset) + i;
    if (idx >= detail::kFreqCount) return i;
    detail::PackedFreq pf;
    memcpy_P(&pf, &detail::kFreqs[idx], sizeof(pf));
    out[i].type_label = (pf.type_id < 5) ? kTypeLabels[pf.type_id] : "MISC";
    out[i].freq_khz = decodeFreqKhz(pf.freq_khz_offset);
  }
  return count;
}

size_t searchJson(const char* query, char* out_json, size_t out_size, size_t max_results) {
  if (!out_json || out_size < 4) return 0;
  char q_upper[24] = {0};
  size_t qlen = 0;
  if (query) {
    while (query[qlen] && qlen < sizeof(q_upper) - 1) {
      q_upper[qlen] = static_cast<char>(std::toupper(static_cast<unsigned char>(query[qlen])));
      ++qlen;
    }
  }
  if (qlen < 2) {
    std::strcpy(out_json, "[]");
    return 0;
  }

  // Pass 1: exact IATA or ICAO matches first; Pass 2: prefix/substring label matches
  size_t found = 0;
  size_t pos = 0;
  out_json[pos++] = '[';

  for (int pass = 0; pass < 2 && found < max_results; ++pass) {
    for (size_t i = 0; i < detail::kAirportCount && found < max_results; ++i) {
      detail::PackedAirport raw;
      memcpy_P(&raw, &detail::kAirports[i], sizeof(raw));
      char ident[9] = {0};
      char iata[4] = {0};
      char label[16] = {0};
      std::memcpy(ident, raw.ident, 8);
      std::memcpy(iata, raw.iata, 3);
      std::memcpy(label, raw.label, 15);

      const bool exact = (std::strcmp(iata, q_upper) == 0 || std::strcmp(ident, q_upper) == 0);
      if (pass == 0 && !exact) continue;
      if (pass == 1 && (exact || !containsIgnoreCase(label, q_upper))) continue;

      char item[120];
      const int n = snprintf(
          item, sizeof(item),
          "%s{\"ident\":\"%s\",\"iata\":\"%s\",\"label\":\"%s\",\"lat\":%.5f,\"lon\":%.5f}",
          found > 0 ? "," : "", ident, iata, label,
          static_cast<double>(raw.lat_e5) / 100000.0,
          static_cast<double>(raw.lon_e5) / 100000.0);
      if (n <= 0 || pos + static_cast<size_t>(n) + 2 >= out_size) break;
      std::memcpy(out_json + pos, item, static_cast<size_t>(n));
      pos += static_cast<size_t>(n);
      ++found;
    }
  }

  out_json[pos++] = ']';
  out_json[pos] = '\0';
  return found;
}

}  // namespace services::airport_db