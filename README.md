# Plane Radar — Touchscreen, Multi-Location & Multi-Wi-Fi ESP32-C3 Fork

A customized fork of [xztraz/ESP32-Plane-Radar-2424S012-Enhanced](https://github.com/xztraz/ESP32-Plane-Radar-2424S012-Enhanced) (originally based on [MatixYo/ESP32-Plane-Radar](https://github.com/MatixYo/ESP32-Plane-Radar)), extended for the **ESP32-2424S012 capacitive touch** board (ESP32-C3 + 1.28-inch 240 × 240 GC9A01 round LCD + CST816S touch controller).

This is an independently customized firmware branch, **not an official release** of either upstream project. All upstream credits and MIT license terms remain intact.

## What's Added in This Fork

- **Multi-Location Presets & Airport Quick-Picker (Up to 6 Cities):** Save up to 6 named locations (label, latitude, and longitude) in persistent NVS flash via the **General** web configuration page, with a radio selector to choose the active city on boot and a built-in **Airport preset** dropdown (grouped into **Canada**, **Europe**, and **All other airports**) that auto-fills coordinates and labels with zero extra HTTP requests.
- **Vertical Swipe Location Switching:** Swipe **up** or **down** on the round radar screen to cycle through saved locations on the fly, triggering an immediate ADS-B feed refresh without waiting for the 5-second polling interval.
- **Curved Bezel Location Label:** Displays the active city name curved along the bottom edge of the circular radar bezel.
- **Multi-Wi-Fi Storage & Smart Auto-Connect (Up to 5 Networks):** Automatically stores up to 5 Wi-Fi networks in NVS flash (`SSID` + password). On boot or reconnect, the board scans nearby networks and connects to the strongest saved network in range (home, office, or mobile hotspot), and lets you view or forget saved networks from the **Wi-Fi** web page.
- **Touchscreen Wi-Fi Reset Gesture:** Press and hold the bottom bezel area (over the city label) on the radar screen for **5 seconds** to trigger a live countdown (`Wi-Fi Reset in 5s...`), wipe stored Wi-Fi credentials (while keeping your 6 saved radar locations intact), and reboot into the `PlaneRadar-Setup` captive portal—no need to reach the physical **BOOT** button on the back.
- **Interactive Aircraft Detail Cards & Live Route Lookup:**
  - **Tap** the radar screen to open a full-screen detail card for the closest aircraft, sorted by distance.
  - **Swipe left or right** on the detail card to cycle through all tracked aircraft in range; **tap** again to return to the radar.
  - **Long-press** on the main radar area (above the bottom bezel) or tap the physical **BOOT** button to cycle radar range presets.
  - Automatically queries [api.adsbdb.com](https://www.adsbdb.com/) in the background (with an in-memory 16-slot LRU cache) to display **origin → destination** IATA/ICAO airport codes and airline names alongside registration, aircraft type, distance, bearing, altitude (ft/m), ground speed, and heading.

## Pictures

<img src="docs/images/radar-running.jpg" alt="Plane Radar running on the ESP32-2424S012 round display" width="480">

### Background colors

![Classic PPI background color previews](docs/images/classic-ppi-colors.png)

### Radar patterns

![Six radar background pattern previews](docs/images/radar-patterns.png)

### Web control interface

Configure the radar from a browser using the General, Aircraft, Wi-Fi, and Status pages.

<table>
  <tr>
    <td valign="top"><img src="docs/images/controlexample1.JPG" alt="Radar web control interface — screenshot 1"></td>
    <td valign="top"><img src="docs/images/controlexample2a.JPG" alt="Radar web control interface — screenshot 2, part A"></td>
  </tr>
  <tr>
    <td valign="top"><img src="docs/images/controlexample2b.JPG" alt="Radar web control interface — screenshot 2, part B"></td>
    <td valign="top"><img src="docs/images/controlexample2c.JPG" alt="Radar web control interface — screenshot 2, part C"></td>
  </tr>
</table>

## Features

- Live aircraft positions from [adsb.fi](https://adsb.fi/) approximately every 5 seconds via BearSSL HTTPS, plus on-demand flight route lookups from [adsbdb.com](https://www.adsbdb.com/).
- Up to 6 saved location presets with a categorized airport dropdown (**Canada**, **Europe**, and **All other airports**), on-device vertical swipe cycling, and curved bottom-bezel label rendering.
- Up to 5 saved Wi-Fi networks with RSSI-ranked auto-connect on boot, web management, and a 5-second bottom-bezel touch reset gesture.
- Tap-to-inspect aircraft detail view with horizontal swipe navigation across nearby traffic.
- Tap Aircraft Detail card to display a QR code which links to FlightAware to get more fight info
- Six pre-rendered, antialiased radar grid styles: Original, Classic PPI with bearing ticks, Minimal, Polar, Dashed and Super Minimal.
- Selectable green, red, amber, cyan, violet or white radar backgrounds. A brightness map is recolored with a small lookup table; only **one RGB332 framebuffer** is used.
- Anti-aliased aircraft symbols, helicopter rings, screen-edge bearing dots, smooth historical phosphor trails, configurable trail fade curves, and adjustable additive position dots.
- Newly appearing aircraft fade in over **2 seconds**; missing aircraft symbols fade out over **12 seconds** from the first successful feed update that omits them. Symbols add light rather than painting dark pixels over the grid. Labels appear/disappear instantly.
- Aircraft-specific watchlist with custom names in addition to normal labels, priority colors, adaptive label placement, and a global label-brightness control.
- Airport runways, multiple range presets (5, 10, 15, 25, 50, 75, 100 km on the **third of four rings**), kilometres/miles, metric/imperial altitude, diagnostics and on-device web configuration.
- CPU fixed at 160 MHz, display SPI configured at 80 MHz, Wi-Fi TX limited to **8.5 dBm** for stability, Wi-Fi sleep disabled.

## Touchscreen & Button Controls

### Main Radar Screen Controls

| Gesture / Input | Screen | Action |
| --- | --- | --- |
| **Swipe Up / Down** | Radar | Cycle forward/backward through saved locations (up to 6) |
| **Hold Center / Upper Screen (0.6s)** or **Tap BOOT** | Radar | Cycle radar range (5 – 100 km) |
| **Tap Center** | Radar | Go to Aircraft Detail Cards |
| **Tap Bottom Bezel (at the South marker)** | Radar | Show airport frequency list |
| **Hold Bottom Bezel / City Label (5s)** | Radar | Clear saved Wi-Fi networks (keeps saved cities) & open setup portal |
| **Hold BOOT Button (20s)** | Any | Full factory reset (clears Wi-Fi, saved cities, and units) |

### Aircraft Detail Card

| Gesture / Input | Screen | Action |
| --- | --- | --- |
| **Swipe Left / Right** | Aircraft Detail Card | Cycle through nearby aircraft sorted by distance |
| **Tap Center** | Aircraft Detail Card | Show QR code for FlightAware to get more details |
| **Hold Center** | Aircraft Detail Card | Return to radar view |

## Hardware

<img src="docs/images/esp32-2424s012-hardware.jpg" alt="ESP32-2424S012 hardware, front and back with BOOT and RESET buttons and antennas" width="600">

**Target:** ESP32-2424S012 module with built-in 240 × 240 GC9A01 display and CST816S capacitive touch controller (also runs on the non-touch ESP32-2424S012 variant using the BOOT button and web portal).

Current firmware pin assignment from `include/config.h`:

| Function | ESP32-C3 GPIO |
| --- | --- |
| LCD CS | 10 |
| LCD DC | 2 |
| LCD MOSI | 7 |
| LCD SCLK | 6 |
| LCD reset | -1 (not connected) |
| BOOT button | 9 |

Use a stable USB-C power supply. Wi-Fi transmit power is intentionally reduced; do not raise it blindly on this board.

## Upstream v2.0.1 Foundation

- **Web reliability:** Independent port-80 radar server; on-demand Wi-Fi manager on port 81. Cooperative `/health` HTTP checks require a real HTTP 200 response and expected body, and rebuild the HTTP server after three consecutive failures (120-second cooldown). Wi-Fi and ADS-B tasks remain running. A local health test does **not** guarantee remote LAN reachability.
- **Overnight ADS-B resilience:** Valid empty feeds are normal; malformed/missing aircraft arrays do not replace the last good feed. Empty-screen rendering wakes when new aircraft arrive. Readable serial diagnostics help distinguish empty airspace from broken HTTP/TLS requests.
- **Trail dots:** Separate anti-aliased, saturating-additive position markers at recorded fixes. Aircraft page sliders control dot spacing (every 1–8 stored samples, default 3) and diameter (2–7 px, default 4.5). Fixed-point rendering; no extra position-history buffer. `Show trail dots` toggles markers.
- **Status counters:** Uptime, health checks passed/failed, HTTP server rebuilds, verified HTTP recoveries, and time since last verified recovery. Counters use RAM only, reset on reboot.

## Install / Build

Clone or download this repository into a fresh folder. Required assets (`data/ui_font.vlw` and the six RGB332 background images) are included.

- **PlatformIO (VS Code):** Open the project folder in VS Code with the PlatformIO extension installed, then run **PlatformIO: Build** (`Ctrl+Alt+B`) and **PlatformIO: Upload** (`Ctrl+Alt+U`) using the `esp32-c3-devkitm-1` (or `supermini`) environment.
- **Windows batch scripts:** Run `BUILD.bat` to compile, or `UPLOAD.bat` to build and flash directly to a connected board.
- **Prebuilt `.bin` output:** After building, PlatformIO outputs `firmware.bin` (plus `bootloader.bin` and `partitions.bin`) inside `.pio/build/<env_name>/` for GitHub Releases or web flashers.

## Troubleshooting

### Build fails: `ModuleNotFoundError: No module named 'intelhex'`

This error comes from PlatformIO's `tool-esptoolpy` Python environment, **not from the Plane Radar firmware source**. It means the `intelhex` dependency is missing.

**Fix (Windows / VS Code):** Open a PowerShell terminal and run:

```powershell
& "$env:USERPROFILE\.platformio\penv\Scripts\python.exe" -m pip install intelhex
```