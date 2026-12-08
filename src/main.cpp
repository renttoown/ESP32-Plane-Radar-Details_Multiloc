/*
 * Plane Radar — WiFi setup, radar UI, and flicker-free touch plane details
 * with live ADSBdb origin/destination route lookup, FlightAware QR codes,
 * and 6-location swipe switching.
 */

#include <Arduino.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_heap_caps.h>
#include <esp32-hal-cpu.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdint>

#include "config.h"
#include "firmware_version.h"
#include "hardware/display.h"
#include "qrcodegen.h"
#include "services/adsb_client.h"
#include "services/airport_db.h"
#include "services/radar_location.h"
#include "services/wifi_setup.h"
#include "ui/aircraft_altitude_units.h"
#include "ui/airline_logos.h"
#include "ui/radar_display.h"
#include "ui/radar_range.h"
#include "ui/status_screens.h"

namespace {

enum class ScreenView {
  kRadar,
  kPlaneDetail,
  kAirportFreqs
};

struct SortedPlane {
  services::adsb::Aircraft data;
  float distance_km;
  float bearing_deg;
};

struct RouteCacheEntry {
  char callsign[10];
  char route[24];      // e.g., "YYC -> YVR" or "Route N/A"
  char airline[28];    // Airline name from ADSBdb or local table
  bool valid;
};

struct AirlineEntry {
  const char* icao;
  const char* name;
};

constexpr AirlineEntry kAirlines[] = {
    {"ACA", "Air Canada"},      {"ROU", "Air Canada Rouge"},
    {"JZA", "Jazz Aviation"},   {"WJA", "WestJet"},
    {"WEN", "WestJet Encore"},  {"POE", "Porter Airlines"},
    {"FLE", "Flair Airlines"},  {"TSC", "Air Transat"},
    {"SWG", "Sunwing"},         {"CNK", "Sunwest Aviation"},
    {"KBA", "Kenn Borek Air"},  {"CJT", "Cargojet"},
    {"UAL", "United Airlines"}, {"DAL", "Delta Air Lines"},
    {"AAL", "American Airlines"},{"SWA", "Southwest"},
    {"ASA", "Alaska Airlines"}, {"JBU", "JetBlue"},
    {"SKW", "SkyWest"},         {"RPA", "Republic Airways"},
    {"ENY", "Envoy Air"},       {"UPS", "UPS Airlines"},
    {"FDX", "FedEx Express"},   {"GTI", "Atlas Air"},
    {"BAW", "British Airways"}, {"DLH", "Lufthansa"},
    {"KLM", "KLM Royal Dutch"}, {"AFR", "Air France"},
    {"ANA", "All Nippon"},      {"JAL", "Japan Airlines"},
    {"CPA", "Cathay Pacific"},  {"QFA", "Qantas"},
    {"UAE", "Emirates"},        {"QTR", "Qatar Airways"},
    {"CFC", "Canadian Forces"}, {"RCH", "US Air Force AMC"}
};

constexpr size_t kRouteCacheSize = 16;
RouteCacheEntry g_route_cache[kRouteCacheSize] = {};
size_t g_route_cache_next = 0;

portMUX_TYPE g_route_mux = portMUX_INITIALIZER_UNLOCKED;

// Pending callsign requested by the UI for the background task to look up
char g_pending_route_callsign[10] = {0};
std::atomic<bool> g_route_updated_flag{false};
std::atomic<bool> g_force_immediate_fetch{false};
bool g_location_loading = false;
unsigned long g_location_load_start_ms = 0;
unsigned long g_location_prev_adsb_ms = 0;

ScreenView g_current_view = ScreenView::kRadar;
bool g_detail_qr_mode = false;
int g_selected_plane_idx = 0;
unsigned long g_last_detail_adsb_ms = 0;

SortedPlane g_sorted_planes[services::adsb::kMaxAircraft];
size_t g_sorted_count = 0;

bool g_radar_visible = false;
unsigned long g_wifi_down_since = 0;
unsigned long g_last_reconnect_ms = 0;
unsigned long g_last_redraw_ms = 0;
bool g_was_wifi_paused = false;

// Touch gesture tracking
bool g_is_touching = false;
bool g_long_press_handled = false;
int g_last_wifi_reset_rem_sec = -1;
bool g_wifi_reset_countdown_active = false;
uint16_t g_touch_start_x = 0;
uint16_t g_touch_start_y = 0;
uint16_t g_touch_last_x = 0;
uint16_t g_touch_last_y = 0;
unsigned long g_touch_start_ms = 0;

constexpr int kSwipeThresholdPx = 35;
constexpr unsigned long kLongPressMs = 600;
constexpr unsigned long kWifiResetTouchHoldMs = 5000;
constexpr uint16_t kBottomBezelTouchMinY = 180;
constexpr double kDegToRad = 3.14159265358979323846 / 180.0;
constexpr double kRadToDeg = 180.0 / 3.14159265358979323846;

bool isCommercialCallsign(const char* cs) {
  return std::isalpha(static_cast<unsigned char>(cs[0])) &&
         std::isalpha(static_cast<unsigned char>(cs[1])) &&
         std::isalpha(static_cast<unsigned char>(cs[2])) &&
         std::isdigit(static_cast<unsigned char>(cs[3]));
}

const char* lookupLocalAirlineName(const services::adsb::Aircraft& ac) {
  if (ac.isMilitary) return "Military Aircraft";
  const char* cs = ac.callsign;
  if (cs[0] == '\0') return "Unknown Operator";
  if (isCommercialCallsign(cs)) {
    for (const auto& entry : kAirlines) {
      if (std::strncmp(cs, entry.icao, 3) == 0) {
        return entry.name;
      }
    }
    return "Commercial Airline";
  }
  return ac.isHelicopter ? "Private / Rotorcraft" : "Private / General";
}

bool findCachedRouteCopy(const char* callsign, RouteCacheEntry* out_copy) {
  if (!callsign || callsign[0] == '\0') return false;
  portENTER_CRITICAL(&g_route_mux);
  for (size_t i = 0; i < kRouteCacheSize; ++i) {
    if (g_route_cache[i].valid &&
        std::strncmp(g_route_cache[i].callsign, callsign, 9) == 0) {
      if (out_copy) *out_copy = g_route_cache[i];
      portEXIT_CRITICAL(&g_route_mux);
      return true;
    }
  }
  portEXIT_CRITICAL(&g_route_mux);
  return false;
}

void storeCachedRoute(const char* callsign, const char* route, const char* airline) {
  portENTER_CRITICAL(&g_route_mux);
  RouteCacheEntry& slot = g_route_cache[g_route_cache_next];
  g_route_cache_next = (g_route_cache_next + 1) % kRouteCacheSize;
  std::strncpy(slot.callsign, callsign, sizeof(slot.callsign) - 1);
  slot.callsign[sizeof(slot.callsign) - 1] = '\0';
  std::strncpy(slot.route, route, sizeof(slot.route) - 1);
  slot.route[sizeof(slot.route) - 1] = '\0';
  std::strncpy(slot.airline, airline, sizeof(slot.airline) - 1);
  slot.airline[sizeof(slot.airline) - 1] = '\0';
  slot.valid = true;
  portEXIT_CRITICAL(&g_route_mux);
}

// Queries api.adsbdb.com for origin & destination IATA/ICAO codes (runs inside adsbFetchTask)
void fetchRouteFromAdsbdb(const char* callsign) {
  if (!callsign || callsign[0] == '\0' || findCachedRouteCopy(callsign, nullptr)) {
    return;
  }

  // Trim trailing spaces from callsign
  char clean_cs[10] = {0};
  size_t len = 0;
  for (size_t i = 0; i < 8 && callsign[i] != '\0'; ++i) {
    if (!std::isspace(static_cast<unsigned char>(callsign[i]))) {
      clean_cs[len++] = callsign[i];
    }
  }
  clean_cs[len] = '\0';

  if (!isCommercialCallsign(clean_cs)) {
    storeCachedRoute(callsign, "Local / Private", "");
    return;
  }

  WiFiClientSecure client;
  client.setInsecure();
  client.setHandshakeTimeout(5);
  client.setTimeout(4000);

  HTTPClient http;
  char url[64];
  snprintf(url, sizeof(url), "https://api.adsbdb.com/v0/callsign/%s", clean_cs);

  if (!http.begin(client, url)) {
    Serial.printf("ADSBdb [%s] -> http.begin failed (free heap: %u)\r\n",
                  clean_cs, static_cast<unsigned>(ESP.getFreeHeap()));
    storeCachedRoute(callsign, "Route N/A", "");
    return;
  }

  http.addHeader("User-Agent", "PlaneRadar-ESP32/1.0");
  http.setTimeout(4000);
  const int code = http.GET();
  Serial.printf("ADSBdb [%s] -> HTTP %d (free heap: %u)\r\n",
                clean_cs, code, static_cast<unsigned>(ESP.getFreeHeap()));

  if (code == 200) {
    // Filter only the needed fields so ArduinoJson uses minimal heap on ESP32-C3
    JsonDocument filter;
    filter["response"]["flightroute"]["origin"]["iata_code"] = true;
    filter["response"]["flightroute"]["origin"]["icao_code"] = true;
    filter["response"]["flightroute"]["destination"]["iata_code"] = true;
    filter["response"]["flightroute"]["destination"]["icao_code"] = true;
    filter["response"]["flightroute"]["airline"]["name"] = true;

    JsonDocument doc;
    const DeserializationError err =
        deserializeJson(doc, http.getStream(), DeserializationOption::Filter(filter));
    if (!err) {
      JsonObject fr = doc["response"]["flightroute"];
      const char* orig = fr["origin"]["iata_code"] | (fr["origin"]["icao_code"] | "");
      const char* dest = fr["destination"]["iata_code"] | (fr["destination"]["icao_code"] | "");
      const char* air_name = fr["airline"]["name"] | "";

      char route_buf[24];
      if (orig[0] != '\0' && dest[0] != '\0') {
        snprintf(route_buf, sizeof(route_buf), "%s -> %s", orig, dest);
      } else {
        snprintf(route_buf, sizeof(route_buf), "Route N/A");
      }
      storeCachedRoute(callsign, route_buf, air_name);
    } else {
      Serial.printf("ADSBdb [%s] -> JSON error: %s\r\n", clean_cs, err.c_str());
      storeCachedRoute(callsign, "Route N/A", "");
    }
  } else {
    storeCachedRoute(callsign, "Route N/A", "");
  }
  http.end();
}

void computeDistanceAndBearing(double lat1, double lon1, double lat2, double lon2,
                               float* out_dist_km, float* out_bearing_deg) {
  const double dlat = (lat2 - lat1) * kDegToRad;
  const double dlon = (lon2 - lon1) * kDegToRad;
  const double rlat1 = lat1 * kDegToRad;
  const double rlat2 = lat2 * kDegToRad;

  const double a = sin(dlat * 0.5) * sin(dlat * 0.5) +
                   cos(rlat1) * cos(rlat2) * sin(dlon * 0.5) * sin(dlon * 0.5);
  const double c = 2.0 * atan2(sqrt(a), sqrt(1.0 - a));
  *out_dist_km = static_cast<float>(6371.0 * c);

  const double y = sin(dlon) * cos(rlat2);
  const double x = cos(rlat1) * sin(rlat2) - sin(rlat1) * cos(rlat2) * cos(dlon);
  double brng = atan2(y, x) * kRadToDeg;
  if (brng < 0.0) brng += 360.0;
  *out_bearing_deg = static_cast<float>(brng);
}

const char* cardinalFromBearing(float deg) {
  static const char* kDirs[] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
  const int idx = static_cast<int>((deg + 22.5f) / 45.0f) & 7;
  return kDirs[idx];
}

void refreshSortedPlanes() {
  services::adsb::Aircraft raw[services::adsb::kMaxAircraft];
  unsigned long last_ms = 0;
  const size_t count =
      services::adsb::snapshotAircraft(raw, services::adsb::kMaxAircraft, &last_ms);

  const double home_lat = services::location::lat();
  const double home_lon = services::location::lon();

  g_sorted_count = count;
  for (size_t i = 0; i < count; ++i) {
    g_sorted_planes[i].data = raw[i];
    computeDistanceAndBearing(home_lat, home_lon, raw[i].lat, raw[i].lon,
                              &g_sorted_planes[i].distance_km,
                              &g_sorted_planes[i].bearing_deg);
  }

  std::sort(g_sorted_planes, g_sorted_planes + g_sorted_count,
            [](const SortedPlane& a, const SortedPlane& b) {
              return a.distance_km < b.distance_km;
            });

  if (g_sorted_count == 0) {
    g_selected_plane_idx = 0;
  } else if (g_selected_plane_idx >= static_cast<int>(g_sorted_count)) {
    g_selected_plane_idx = static_cast<int>(g_sorted_count) - 1;
  }
}

// Clears the exact horizontal text strip before drawing so shorter strings never leave pixel artifacts
void drawCenteredLine(const char* text, int y, uint8_t font, uint8_t size,
                      uint16_t fg, uint16_t bg, uint16_t pad_px) {
  tft.setTextFont(font);
  tft.setTextSize(size);
  const int h = tft.fontHeight() + 2;
  int w = static_cast<int>(pad_px);

  // Clamp clear width so it never clips the outer circular border (radius 117 at center 120,120)
  const int dy = abs(y - 120);
  if (dy < 114) {
    const int max_half_w = static_cast<int>(sqrt(114.0 * 114.0 - dy * dy)) - 2;
    if (w > max_half_w * 2) {
      w = max_half_w * 2;
    }
  }

  tft.fillRect(120 - w / 2, y - h / 2, w, h, bg);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(fg, bg);
  tft.drawString(text, 120, y);
  tft.setTextFont(1);
}

const uint8_t* findAirlineLogo(const char* callsign) {
  if (!callsign || !isCommercialCallsign(callsign)) {
    return nullptr;
  }
  for (const auto& entry : kAirlineLogos) {
    if (std::strncmp(callsign, entry.icao, 3) == 0) {
      return entry.bitmap;
    }
  }
  return nullptr;
}

void drawLogo20x20(int x, int y, const uint8_t* bitmap, uint16_t fg, uint16_t bg) {
  tft.fillRect(x, y, 20, 20, bg);
  if (!bitmap) {
    return;
  }
  for (int row = 0; row < 20; ++row) {
    for (int col = 0; col < 20; ++col) {
      const int bit_index = row * 20 + col;
      const uint8_t byte_val = pgm_read_byte(&bitmap[bit_index / 8]);
      const uint8_t mask = static_cast<uint8_t>(0x80U >> (bit_index % 8));
      if ((byte_val & mask) != 0) {
        tft.drawPixel(x + col, y + row, fg);
      }
    }
  }
}

void buildFlightAwareUrl(const services::adsb::Aircraft& ac,
                         char* out, size_t out_len) {
  char clean_id[12] = {0};
  const char* raw_id = (ac.callsign[0] != '\0') ? ac.callsign
                       : (ac.registration[0] != '\0') ? ac.registration
                                                      : ac.hex;
  size_t len = 0;
  for (size_t i = 0; i < sizeof(clean_id) - 1 && raw_id[i] != '\0'; ++i) {
    if (!std::isspace(static_cast<unsigned char>(raw_id[i]))) {
      clean_id[len++] = raw_id[i];
    }
  }
  clean_id[len] = '\0';
  snprintf(out, out_len, "https://www.flightaware.com/live/flight/%s", clean_id);
}

void drawFlightAwareQrCard(const services::adsb::Aircraft& ac) {
  const uint16_t kBgColor = tft.color565(8, 18, 36);
  const uint16_t kAccentColor = tft.color565(0, 220, 180);

  char url[96];
  buildFlightAwareUrl(ac, url, sizeof(url));

  static uint8_t qr_buf[qrcodegen_BUFFER_LEN_MAX];
  static uint8_t temp_buf[qrcodegen_BUFFER_LEN_MAX];
  const bool ok = qrcodegen_encodeText(
      url, temp_buf, qr_buf, qrcodegen_Ecc_LOW,
      qrcodegen_VERSION_MIN, 10,
      qrcodegen_Mask_AUTO, true);

  tft.startWrite();
  tft.fillScreen(kBgColor);

  const char* label = (ac.callsign[0] != '\0') ? ac.callsign : ac.hex;
  drawCenteredLine(label, 16, 2, 1, TFT_WHITE, kBgColor, 160);
  drawCenteredLine("FlightAware", 34, 1, 1, kAccentColor, kBgColor, 140);

  if (!ok) {
    drawCenteredLine("QR Encode Error", 112, 2, 1, TFT_ORANGE, kBgColor, 180);
    drawCenteredLine("Tap: Card | Hold: Exit", 214, 1, 1, TFT_LIGHTGREY, kBgColor, 180);
    tft.endWrite();
    return;
  }

  const int size = qrcodegen_getSize(qr_buf);
  const int max_box = 148;
  const int scale = std::max(1, max_box / size);
  const int qr_px = size * scale;
  const int pad = 6;
  const int box_size = qr_px + pad * 2;
  const int box_x = (240 - box_size) / 2;
  const int box_y = 48;

  tft.fillRect(box_x, box_y, box_size, box_size, TFT_WHITE);
  const int origin_x = box_x + pad;
  const int origin_y = box_y + pad;

  for (int y = 0; y < size; ++y) {
    for (int x = 0; x < size; ++x) {
      if (qrcodegen_getModule(qr_buf, x, y)) {
        tft.fillRect(origin_x + x * scale, origin_y + y * scale,
                     scale, scale, TFT_BLACK);
      }
    }
  }

  drawCenteredLine("Tap: Card | Hold: Exit", 216, 1, 1, TFT_LIGHTGREY, kBgColor, 180);
  tft.endWrite();
}

void drawSelectedPlaneCard(bool full_clear) {
  refreshSortedPlanes();
  g_last_detail_adsb_ms = services::adsb::lastUpdateMs();

  const uint16_t kBgColor = tft.color565(8, 18, 36);
  const uint16_t kRingColor = tft.color565(30, 90, 70);
  const uint16_t kAccentColor = tft.color565(0, 220, 180);

  tft.startWrite();
  if (full_clear) {
    tft.fillScreen(kBgColor);
    tft.drawCircle(120, 120, 117, kRingColor);
    tft.drawCircle(120, 120, 118, kRingColor);
  }

  if (g_sorted_count == 0) {
    drawCenteredLine("No Aircraft", 108, 2, 1, TFT_WHITE, kBgColor, 140);
    drawCenteredLine("Hold to exit", 142, 1, 1, TFT_LIGHTGREY, kBgColor, 120);
    tft.endWrite();
    return;
  }

  const SortedPlane& sp = g_sorted_planes[g_selected_plane_idx];
  const services::adsb::Aircraft& ac = sp.data;

  // Check route cache; queue background lookup if missing
  RouteCacheEntry cached = {};
  const bool has_cached = findCachedRouteCopy(ac.callsign, &cached);
  if (!has_cached && ac.callsign[0] != '\0') {
    portENTER_CRITICAL(&g_route_mux);
    std::strncpy(g_pending_route_callsign, ac.callsign, sizeof(g_pending_route_callsign) - 1);
    g_pending_route_callsign[sizeof(g_pending_route_callsign) - 1] = '\0';
    portEXIT_CRITICAL(&g_route_mux);
  }

  // 1. Top counter ("PLANE 1 OF 6")
  char idx_buf[24];
  snprintf(idx_buf, sizeof(idx_buf), "PLANE %d OF %u", g_selected_plane_idx + 1,
           static_cast<unsigned>(g_sorted_count));
  drawCenteredLine(idx_buf, 24, 1, 1, TFT_LIGHTGREY, kBgColor, 110);

  // 2. Callsign / Flight Number (Font 2 @ Size 1 = crisp 16px)
  const char* id_str = (ac.callsign[0] != '\0') ? ac.callsign : ac.hex;
  drawCenteredLine(id_str, 43, 2, 1, ac.isMilitary ? TFT_ORANGE : TFT_WHITE, kBgColor, 140);

  // 3. Departure -> Destination Route (e.g., "YYC -> YVR")
  const char* route_str = has_cached ? cached.route : "Looking up route...";
  const uint16_t route_color = (has_cached && std::strstr(cached.route, "->") != nullptr)
                                   ? TFT_GREENYELLOW
                                   : TFT_LIGHTGREY;
  drawCenteredLine(route_str, 62, 1, 1, route_color, kBgColor, 160);

  // 4. Airline / Operator Name + Optional 20x20 Logo
  const char* airline_str = (has_cached && cached.airline[0] != '\0')
                                ? cached.airline
                                : lookupLocalAirlineName(ac);
  const uint8_t* logo_bmp = findAirlineLogo(ac.callsign);
  if (logo_bmp != nullptr) {
    drawLogo20x20(34, 67, logo_bmp, kAccentColor, kBgColor);
    drawCenteredLine(airline_str, 77, 1, 1, kAccentColor, kBgColor, 140);
  } else {
    drawLogo20x20(34, 67, nullptr, kAccentColor, kBgColor);
    drawCenteredLine(airline_str, 77, 1, 1, kAccentColor, kBgColor, 180);
  }

  // 5. Aircraft Model + Tail Registration + Hex
  char model_buf[36];
  const char* type_str = (ac.type[0] != '\0') ? ac.type : (ac.isHelicopter ? "HELI" : "ACFT");
  if (ac.registration[0] != '\0') {
    snprintf(model_buf, sizeof(model_buf), "%s | %s | %s", type_str, ac.registration, ac.hex);
  } else {
    snprintf(model_buf, sizeof(model_buf), "Type: %s | Hex: %s", type_str, ac.hex);
  }
  drawCenteredLine(model_buf, 92, 1, 1, TFT_LIGHTGREY, kBgColor, 190);

  if (full_clear) {
    tft.drawFastHLine(30, 103, 180, kRingColor);
  }

  // 6. Distance & Bearing
  char dist_buf[36];
  snprintf(dist_buf, sizeof(dist_buf), "%.1f km  %s (%.0f deg)",
           sp.distance_km, cardinalFromBearing(sp.bearing_deg), sp.bearing_deg);
  drawCenteredLine(dist_buf, 118, 1, 1, TFT_YELLOW, kBgColor, 180);

  // 7. Altitude & Ground Speed (respects web metric altitude toggle)
  char alt_spd_buf[40];
  char alt_display[20];
  if (ac.alt[0] != '\0') {
    if (ui::altitude_units::meters() && std::strstr(ac.alt, "ft") != nullptr) {
      const long feet = std::atol(ac.alt);
      const long metres = lroundf(static_cast<float>(feet) * 0.3048f);
      snprintf(alt_display, sizeof(alt_display), "%ld m", metres);
    } else {
      snprintf(alt_display, sizeof(alt_display), "%s", ac.alt);
    }
  } else {
    snprintf(alt_display, sizeof(alt_display), "---");
  }
  snprintf(alt_spd_buf, sizeof(alt_spd_buf), "ALT %s | %.0f kt", alt_display, ac.gs_knots);
  drawCenteredLine(alt_spd_buf, 136, 1, 1, TFT_WHITE, kBgColor, 190);

  // 8. Heading & Category
  char hdg_buf[36];
  const char* cat_str = ac.isMilitary ? "MIL" : (ac.isHelicopter ? "ROTOR" : "CIVIL");
  snprintf(hdg_buf, sizeof(hdg_buf), "HDG %.0f deg | %s", ac.track_deg, cat_str);
  drawCenteredLine(hdg_buf, 154, 1, 1, TFT_CYAN, kBgColor, 170);

  if (full_clear) {
    tft.drawFastHLine(46, 170, 148, kRingColor);
    drawCenteredLine("Swipe | Tap: QR | Hold: Exit", 190, 1, 1,
                     TFT_LIGHTGREY, kBgColor, 185);
  }

  tft.endWrite();
}

void renderActivePlaneDetail(bool full_clear) {
  refreshSortedPlanes();
  if (g_sorted_count == 0) {
    g_detail_qr_mode = false;
    drawSelectedPlaneCard(full_clear);
    return;
  }
  if (g_detail_qr_mode) {
    drawFlightAwareQrCard(g_sorted_planes[g_selected_plane_idx].data);
  } else {
    drawSelectedPlaneCard(full_clear);
  }
}

void exitToRadar() {
  g_detail_qr_mode = false;
  g_current_view = ScreenView::kRadar;
  ui::radarDisplayInvalidateSlowLayer();
  ui::radarDisplayDraw();
  g_last_redraw_ms = millis();
}

void drawAirportFrequenciesCard() {
  const uint16_t kBgColor = tft.color565(8, 18, 36);
  const uint16_t kRingColor = tft.color565(30, 90, 70);
  const uint16_t kAccentColor = tft.color565(0, 220, 180);

  tft.startWrite();
  tft.fillScreen(kBgColor);
  tft.drawCircle(120, 120, 117, kRingColor);
  tft.drawCircle(120, 120, 118, kRingColor);

  services::airport_db::AirportInfo ap = {};
  if (!services::airport_db::findNearest(services::location::lat(),
                                         services::location::lon(),
                                         15.0f, &ap)) {
    drawCenteredLine("No Airport < 15km", 108, 2, 1, TFT_WHITE, kBgColor, 170);
    drawCenteredLine("Tap to return", 142, 1, 1, TFT_LIGHTGREY, kBgColor, 120);
    tft.endWrite();
    return;
  }

  services::airport_db::AirportFreq freqs[5];
  const size_t total = services::airport_db::getFrequencies(ap, freqs, 5);

  char header[28];
  if (ap.iata[0] != '\0') {
    snprintf(header, sizeof(header), "%s (%s)  %.1fkm", ap.ident, ap.iata, ap.distance_km);
  } else {
    snprintf(header, sizeof(header), "%s  %.1fkm", ap.ident, ap.distance_km);
  }
  drawCenteredLine(header, 28, 1, 1, kAccentColor, kBgColor, 140);
  drawCenteredLine(ap.label, 44, 2, 1, TFT_WHITE, kBgColor, 165);
  tft.drawFastHLine(34, 57, 172, kRingColor);

  if (total == 0) {
    drawCenteredLine("No frequencies listed", 115, 1, 1, TFT_LIGHTGREY, kBgColor, 160);
    drawCenteredLine("Tap to return", 190, 1, 1, TFT_LIGHTGREY, kBgColor, 130);
    tft.endWrite();
    return;
  } else {
    int y = 74;
    for (size_t i = 0; i < total; ++i) {
      char line[32];
      const unsigned long whole = freqs[i].freq_khz / 1000u;
      const unsigned long frac = freqs[i].freq_khz % 1000u;
      snprintf(line, sizeof(line), "%-4s  %3lu.%03lu MHz", freqs[i].type_label, whole, frac);
      const uint16_t color = (std::strcmp(freqs[i].type_label, "TWR") == 0)
                                 ? TFT_GREENYELLOW
                                 : (std::strcmp(freqs[i].type_label, "ATIS") == 0 ? TFT_CYAN : TFT_WHITE);
      drawCenteredLine(line, y, 1, 1, color, kBgColor, 175);
      y += 19;
    }
  }

  tft.drawFastHLine(46, 174, 148, kRingColor);
  drawCenteredLine("Tap to return", 191, 1, 1, TFT_LIGHTGREY, kBgColor, 130);
  tft.endWrite();
}

void showRadarIfConnected() {
  if (WiFi.status() != WL_CONNECTED) {
    g_radar_visible = false;
    return;
  }
  if (g_current_view == ScreenView::kRadar) {
    ui::radarDisplayDraw();
  } else if (g_current_view == ScreenView::kPlaneDetail) {
    renderActivePlaneDetail(true);
  } else {
    drawAirportFrequenciesCard();
  }
  g_last_redraw_ms = millis();
  g_radar_visible = true;
}

void onRangeTap() {
  ui::radar::rangeNext();
  char range_label[12];
  ui::radar::formatCurrentRing3Label(range_label, sizeof(range_label));
  Serial.printf("Range: %s (outer ~%.0f km)\r\n", range_label,
                ui::radar::rangeCurrent().outer_km);

  if (!wifiRadarWorkPaused() && g_radar_visible && WiFi.status() == WL_CONNECTED &&
      g_current_view == ScreenView::kRadar) {
    ui::radarDisplayDraw();
    g_last_redraw_ms = millis();
  }
}

void handleBootButton() {
  bootButtonPollLongPress();
  if (bootButtonConsumeTap()) {
    onRangeTap();
  }
}

void handleTouchGestures() {
  uint16_t tx = 0, ty = 0;
  const bool touched_now = tft.getTouch(&tx, &ty);

  if (touched_now && !g_is_touching) {
    g_is_touching = true;
    g_long_press_handled = false;
    g_wifi_reset_countdown_active = false;
    g_last_wifi_reset_rem_sec = -1;
    g_touch_start_x = g_touch_last_x = tx;
    g_touch_start_y = g_touch_last_y = ty;
    g_touch_start_ms = millis();
  } else if (touched_now && g_is_touching) {
    g_touch_last_x = tx;
    g_touch_last_y = ty;

    const int dx = abs(static_cast<int>(g_touch_last_x) - static_cast<int>(g_touch_start_x));
    const int dy = abs(static_cast<int>(g_touch_last_y) - static_cast<int>(g_touch_start_y));
    const unsigned long held_ms = millis() - g_touch_start_ms;

    if (dx < kSwipeThresholdPx && dy < kSwipeThresholdPx) {
      if (g_current_view == ScreenView::kRadar) {
        if (g_touch_start_y >= kBottomBezelTouchMinY) {
          // Bottom bezel hold: 5-second Wi-Fi reset with centered, non-flickering countdown
          if (held_ms >= 1000UL && held_ms < kWifiResetTouchHoldMs) {
            g_wifi_reset_countdown_active = true;
            const int rem_sec =
                static_cast<int>((kWifiResetTouchHoldMs - held_ms + 999UL) / 1000UL);
            if (rem_sec != g_last_wifi_reset_rem_sec) {
              g_last_wifi_reset_rem_sec = rem_sec;
              char banner[28];
              snprintf(banner, sizeof(banner), "Wi-Fi Reset in %ds", rem_sec);

              const uint16_t kBoxBg = tft.color565(28, 10, 10);
              const int box_w = 186;
              const int box_h = 34;
              const int box_x = 120 - (box_w / 2);
              const int box_y = 120 - (box_h / 2);

              tft.startWrite();
              tft.fillRect(box_x, box_y, box_w, box_h, kBoxBg);
              tft.drawRect(box_x, box_y, box_w, box_h, TFT_ORANGE);
              drawCenteredLine(banner, 120, 1, 1, TFT_ORANGE, kBoxBg, box_w - 8);
              tft.endWrite();
            }
          } else if (!g_long_press_handled && held_ms >= kWifiResetTouchHoldMs) {
            g_wifi_reset_countdown_active = false;
            g_last_wifi_reset_rem_sec = -1;
            g_long_press_handled = true;
            wifiForgetAllAndOpenPortal();
          }
        } else if (!g_long_press_handled && held_ms >= kLongPressMs) {
          // Anywhere else on radar: 0.6s hold cycles radar range
          g_long_press_handled = true;
          onRangeTap();
        }
      } else if (g_current_view == ScreenView::kPlaneDetail) {
        // Hold on Plane Detail or QR card: exit back to radar
        if (!g_long_press_handled && held_ms >= kLongPressMs) {
          g_long_press_handled = true;
          exitToRadar();
        }
      }
    }
  } else if (!touched_now && g_is_touching) {
    const int delta_x = static_cast<int>(g_touch_last_x) - static_cast<int>(g_touch_start_x);
    const int delta_y = static_cast<int>(g_touch_last_y) - static_cast<int>(g_touch_start_y);
    const unsigned long duration = millis() - g_touch_start_ms;

    // If user released early during a bottom-bezel Wi-Fi reset countdown, redraw radar cleanly
    if (g_current_view == ScreenView::kRadar &&
        g_touch_start_y >= kBottomBezelTouchMinY &&
        duration >= 1000UL && !g_long_press_handled) {
      g_wifi_reset_countdown_active = false;
      g_last_wifi_reset_rem_sec = -1;
      ui::radarDisplayInvalidateSlowLayer();
      ui::radarDisplayDraw();
      g_last_redraw_ms = millis();
      g_is_touching = false;
      return;
    }

    g_wifi_reset_countdown_active = false;
    g_last_wifi_reset_rem_sec = -1;

    if (!g_long_press_handled && duration >= 30) {
      if (g_current_view == ScreenView::kRadar &&
          abs(delta_y) >= kSwipeThresholdPx && abs(delta_y) > abs(delta_x)) {
        // Swipe Up / Down on Radar: cycle saved locations
        if (services::location::count() > 1) {
          if (delta_y < 0) {
            services::location::next();
          } else {
            services::location::prev();
          }
          Serial.printf("Location switched [%u/%u]: %s (%.4f, %.4f)\r\n",
                        static_cast<unsigned>(services::location::activeIndex() + 1),
                        static_cast<unsigned>(services::location::count()),
                        services::location::label(),
                        services::location::lat(),
                        services::location::lon());
          services::adsb::clear();
          g_location_prev_adsb_ms = services::adsb::lastUpdateMs();
          g_location_load_start_ms = millis();
          g_location_loading = true;
          g_force_immediate_fetch.store(true, std::memory_order_release);
          ui::radarDisplayInvalidateSlowLayer();
          ui::radarDisplayDraw();
          g_last_redraw_ms = millis();
        }
      } else if (g_current_view == ScreenView::kPlaneDetail &&
                 abs(delta_x) >= kSwipeThresholdPx && abs(delta_x) > abs(delta_y)) {
        // Swipe Left / Right on Plane Detail (or QR screen): cycle aircraft & show detail card
        if (g_sorted_count > 0) {
          if (delta_x < 0) {
            g_selected_plane_idx =
                (g_selected_plane_idx + 1) % static_cast<int>(g_sorted_count);
          } else {
            g_selected_plane_idx =
                (g_selected_plane_idx - 1 + static_cast<int>(g_sorted_count)) %
                static_cast<int>(g_sorted_count);
          }
          const bool was_qr = g_detail_qr_mode;
          g_detail_qr_mode = false;
          drawSelectedPlaneCard(was_qr);
          g_last_redraw_ms = millis();
        }
      } else {
        // Tap handling
        if (g_current_view == ScreenView::kRadar) {
          if (g_touch_start_y >= kBottomBezelTouchMinY) {
            // Quick tap on bottom bezel / city name -> Airport Frequencies card
            g_current_view = ScreenView::kAirportFreqs;
            drawAirportFrequenciesCard();
            g_last_redraw_ms = millis();
          } else {
            // Tap main radar -> Closest aircraft detail card
            refreshSortedPlanes();
            if (g_sorted_count > 0) {
              g_selected_plane_idx = 0;
              g_detail_qr_mode = false;
              g_current_view = ScreenView::kPlaneDetail;
              drawSelectedPlaneCard(true);
              g_last_redraw_ms = millis();
            }
          }
        } else if (g_current_view == ScreenView::kPlaneDetail) {
          // Tap on Plane Detail <-> toggle FlightAware QR screen
          g_detail_qr_mode = !g_detail_qr_mode;
          renderActivePlaneDetail(true);
          g_last_redraw_ms = millis();
        } else {
          // Tap on Airport Frequencies card -> return to Radar
          exitToRadar();
        }
      }
    }
    g_is_touching = false;
  }
}

void adsbFetchTask(void*) {
  unsigned long last_radar_fetch_ms = 0;

  for (;;) {
    if (WiFi.status() == WL_CONNECTED && !wifiRadarWorkPaused()) {
      // 1. Prioritize on-demand route lookup when the user is viewing a plane card
      char target[10] = {0};
      portENTER_CRITICAL(&g_route_mux);
      if (g_pending_route_callsign[0] != '\0') {
        std::strncpy(target, g_pending_route_callsign, sizeof(target) - 1);
        g_pending_route_callsign[0] = '\0';
      }
      portEXIT_CRITICAL(&g_route_mux);

      if (target[0] != '\0') {
        if (wifiTryBeginAdsbFetch()) {
          fetchRouteFromAdsbdb(target);
          g_route_updated_flag.store(true, std::memory_order_release);
          wifiEndAdsbFetch();
        } else {
          portENTER_CRITICAL(&g_route_mux);
          if (g_pending_route_callsign[0] == '\0') {
            std::strncpy(g_pending_route_callsign, target, sizeof(g_pending_route_callsign) - 1);
          }
          portEXIT_CRITICAL(&g_route_mux);
        }
      }

      // 2. Run standard 5-second radar position fetch (or immediate fetch after location swipe)
      if (g_force_immediate_fetch.load(std::memory_order_acquire) ||
          (millis() - last_radar_fetch_ms >= config::kAdsbFetchIntervalMs)) {
        if (wifiTryBeginAdsbFetch()) {
          g_force_immediate_fetch.store(false, std::memory_order_release);
          const size_t heap_before = ESP.getFreeHeap();
          const size_t block_before = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
          const bool ok = services::adsb::fetchUpdate(services::location::lat(),
                                                       services::location::lon(),
                                                       ui::radar::fetchRadiusKm());
          last_radar_fetch_ms = millis();

          static uint32_t last_memory_log_ms = 0;
          static bool previous_fetch_failed = false;
          const uint32_t now = millis();
          const bool first_failure = !ok && !previous_fetch_failed;
          if (first_failure ||
              static_cast<uint32_t>(now - last_memory_log_ms) >= 300000u) {
            const size_t heap_after = ESP.getFreeHeap();
            const size_t block_after = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
            Serial.printf("adsb memory (%s): free %u -> %u, largest %u -> %u, min %u bytes\r\n",
                          ok ? "ok" : "failed",
                          static_cast<unsigned>(heap_before),
                          static_cast<unsigned>(heap_after),
                          static_cast<unsigned>(block_before),
                          static_cast<unsigned>(block_after),
                          static_cast<unsigned>(ESP.getMinFreeHeap()));
            last_memory_log_ms = now;
          }
          previous_fetch_failed = !ok;
          wifiEndAdsbFetch();
        }
      }
      vTaskDelay(pdMS_TO_TICKS(100));
    } else {
      vTaskDelay(pdMS_TO_TICKS(250));
    }
  }
}

}  // namespace

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println();
  Serial.printf("Plane Radar %s\r\n", firmware::kVersion);
  const bool clock_ok = setCpuFrequencyMhz(160);
  Serial.printf("CPU fixed target: 160 MHz, reported=%lu MHz (%s)\r\n",
                static_cast<unsigned long>(getCpuFrequencyMhz()),
                clock_ok ? "configured" : "set failed");

  bootButtonInit();
  displayInit();
  if (wifiShowsSetupScreenOnBoot()) {
    statusScreenPortal();
  }
  services::location::init();
  ui::radar::rangeInit();
  services::adsb::init();

  if (wifiSetupConnect()) {
    showRadarIfConnected();
  }

  xTaskCreatePinnedToCore(adsbFetchTask, "adsb", 12288, nullptr, 1, nullptr, 0);
}

void loop() {
  handleBootButton();
  wifiLoop();

  const bool wifi_paused = wifiRadarWorkPaused();
  if (wifi_paused) {
    g_was_wifi_paused = true;
    delay(10);
    return;
  }
  if (g_was_wifi_paused) {
    g_was_wifi_paused = false;
    ui::radarDisplayInvalidateSlowLayer();
    g_last_redraw_ms = 0;
    Serial.println("Radar drawing and ADS-B resumed after Wi-Fi setup");
  }

  handleTouchGestures();

  if (WiFi.status() != WL_CONNECTED) {
    if (g_radar_visible) {
      Serial.println("WiFi lost — will reconnect");
      g_radar_visible = false;
    }

    if (g_wifi_down_since == 0) {
      g_wifi_down_since = millis();
    }

    const unsigned long down_ms = millis() - g_wifi_down_since;
    if (down_ms >= config::kWifiDownGraceMs &&
        millis() - g_last_reconnect_ms >= config::kWifiReconnectIntervalMs) {
      g_last_reconnect_ms = millis();
      if (wifiReconnect()) {
        g_wifi_down_since = 0;
        showRadarIfConnected();
      }
    }
  } else {
    g_wifi_down_since = 0;
    if (!g_radar_visible) {
      showRadarIfConnected();
    } else if (g_current_view == ScreenView::kRadar && !g_wifi_reset_countdown_active) {
      if (millis() - g_last_redraw_ms >= ui::radar::redrawIntervalMs() &&
          !wifiDisplayYieldForWeb()) {
        const uint32_t interval_ms = ui::radar::redrawIntervalMs();
        const uint32_t frame_started = millis();
        ui::radarDisplayRefreshAircraft();
        ui::radarDisplayDraw();
        if (g_location_loading) {
          if (services::adsb::lastUpdateMs() != g_location_prev_adsb_ms) {
            g_location_loading = false;
            ui::radarDisplayInvalidateSlowLayer();
            ui::radarDisplayDraw();
          } else {
            const unsigned long elapsed_s = (millis() - g_location_load_start_ms) / 1000UL;
            char load_banner[32];
            snprintf(load_banner, sizeof(load_banner), "Loading %s... %lus",
                     services::location::label(), elapsed_s + 1UL);
            tft.startWrite();
            drawCenteredLine(load_banner, 188, 1, 1, TFT_CYAN, TFT_BLACK, 150);
            tft.endWrite();
          }
        }
        const uint32_t elapsed = millis() - frame_started;
        g_last_redraw_ms = elapsed >= interval_ms ? millis() : frame_started;
      }
    } else if (g_current_view == ScreenView::kPlaneDetail) {
      const unsigned long latest_adsb = services::adsb::lastUpdateMs();
      if ((latest_adsb != g_last_detail_adsb_ms ||
           g_route_updated_flag.load(std::memory_order_acquire)) &&
          !wifiDisplayYieldForWeb()) {
        g_route_updated_flag.store(false, std::memory_order_release);
        g_last_detail_adsb_ms = latest_adsb;
        if (!g_detail_qr_mode) {
          drawSelectedPlaneCard(false);
        }
      }
    }
  }

  delay(10);
}