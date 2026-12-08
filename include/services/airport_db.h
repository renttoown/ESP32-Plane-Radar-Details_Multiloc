#pragma once

#include <stddef.h>
#include <stdint.h>

namespace services::airport_db {

struct AirportInfo {
  char ident[9];
  char iata[4];
  char label[16];
  double lat;
  double lon;
  float distance_km;
  uint16_t freq_offset;
  uint8_t freq_count;
};

struct AirportFreq {
  const char* type_label;  // "TWR", "ATIS", "GND", "APP", "CTAF"
  uint32_t freq_khz;       // e.g. 118400 for 118.400 MHz
};

/** Finds the closest large/medium airport within max_radius_km (returns false if none). */
bool findNearest(double lat, double lon, float max_radius_km, AirportInfo* out);

/** Loads up to max_out frequencies for an airport from PROGMEM. */
size_t getFrequencies(const AirportInfo& ap, AirportFreq* out, size_t max_out);

/** Writes up to max_results matching airports as a JSON array into out_json. */
size_t searchJson(const char* query, char* out_json, size_t out_size, size_t max_results = 10);

}  // namespace services::airport_db