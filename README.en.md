<p align="right">
  <a href="./README.md"><kbd>简体中文</kbd></a>
</p>

<h1 align="center">Final Dash ESP32</h1>

<p align="center">
  A desktop dashboard for ESP32 with an ST7789 touchscreen, built with LVGL—featuring time, Pomodoro, follower counts, stocks, Wi-Fi setup, and smooth animations.
</p>

<p align="center">
  <code>ESP32</code> · <code>LVGL 8.4</code> · <code>ST7789</code> · <code>XPT2046</code> · <code>PlatformIO</code>
</p>

<p align="center">
  <img src="./docs/images/device-welcome.jpg" width="49%" alt="Final Dash ESP32 welcome screen on the real device">
  <img src="./docs/images/device-web-setup.jpg" width="49%" alt="Final Dash ESP32 LAN setup address on the real device">
</p>

<p align="center">
  <img src="./docs/images/web-settings.png" width="100%" alt="Final Dash ESP32 browser settings page">
</p>

Final Dash ESP32 turns the **ESP32****-wroom-32e-n4 into a compact always-on information display. Swipe between pages, let the slideshow rotate automatically, or open a distraction-free Pomodoro timer. Configuration is available both on the touchscreen and from a browser on the same network.

The firmware is designed for a 320 × 240 landscape display and uses real LVGL widgets, transitions, touch input, DMA-backed drawing buffers, and a background network task.

The device interface is intentionally **English-only**. The previous experimental Chinese font and language switch were removed to keep rendering predictable and memory use stable. This repository still provides both English and Chinese documentation.

## Highlights

- **Swipeable dashboard** — Time, Pomodoro, Bilibili, YouTube, and Stocks share one horizontal LVGL tile view.
- **Automatic slideshow** — Rotates through enabled pages at a configurable interval and pauses while focus mode is open.
- **Time page** — Local time, optional seconds and date, UTC offset, automatic NTP synchronization, or manual time setting.
- **Pomodoro timer** — Focus, short break, and long break phases; every phase starts manually and can be adjusted before starting.
- **Follower counters** — Exact Bilibili follower count and near-real-time YouTube subscriber estimate.
- **Stock watchlist** — Supports A-share, Hong Kong, and US symbols with configurable red/green gain colors.
- **Two setup methods** — Configure directly on the touchscreen or use the responsive LAN settings page.
- **Themes** — Dark/light mode and nine accent colors.
- **Back RGB status LED** — Boot, Wi-Fi scan, and timer-complete effects using the verified active-low board mapping.
- **Built-in diagnostics** — Screen color test, touch trail test, LED effect test, and optional FPS/CPU overlay.
- **Flash-conscious Pomodoro state** — Timer state and Pomodoro preferences remain in RAM and do not add NVS writes.

## Interface gallery

The screenshots below come from the native LVGL simulator at an enlarged scale. The simulator and the board compile the same firmware UI source, so object sizes and layout match the 320 × 240 display.

### Live information pages

<table>
  <tr>
    <td width="50%" align="center"><strong>Bilibili — dark mode</strong><br><img src="./docs/images/bilibili-dark.png" alt="Bilibili follower page in dark mode"></td>
    <td width="50%" align="center"><strong>YouTube</strong><br><img src="./docs/images/youtube.png" alt="YouTube subscriber page"></td>
  </tr>
  <tr>
    <td width="50%" align="center"><strong>Stocks</strong><br><img src="./docs/images/stocks.png" alt="Stock watchlist page"></td>
    <td width="50%" align="center"><strong>Time</strong><br><img src="./docs/images/time.png" alt="Time, date, and timezone page"></td>
  </tr>
</table>

The pencil button opens settings for the currently visible page. The gear opens the complete settings menu.

### Pomodoro

<table>
  <tr>
    <td width="50%" align="center"><strong>Ready state</strong><br><img src="./docs/images/pomodoro-dashboard.png" alt="Pomodoro dashboard ready state"></td>
    <td width="50%" align="center"><strong>Full-screen focus mode</strong><br><img src="./docs/images/pomodoro-focus.png" alt="Full-screen Pomodoro focus mode"></td>
  </tr>
</table>

Opening Pomodoro never starts a timer automatically. Press Play for each focus or break phase. Before a phase begins, `−` and `+` adjust only that occurrence. During a phase, the controls become Stop, Pause/Resume, and Next. Moving past a focus phase advances the session count; Stop resets the cycle.

Defaults are **25 minutes focus / 5 minutes short break / 15 minutes long break / 4 focus sessions**. These values can be changed at runtime, but intentionally return to the defaults after reboot.

### Appearance and navigation

<table>
  <tr>
    <td width="50%" align="center"><strong>Theme controls</strong><br><img src="./docs/images/theme-settings.png" alt="Theme and accent color settings"></td>
    <td width="50%" align="center"><strong>Bilibili — light mode</strong><br><img src="./docs/images/bilibili-light.png" alt="Bilibili follower page in light mode"></td>
  </tr>
  <tr>
    <td width="50%" align="center"><strong>Settings</strong><br><img src="./docs/images/settings.png" alt="Main settings menu"></td>
    <td width="50%" align="center"><strong>About</strong><br><img src="./docs/images/about.png" alt="Final Dash ESP32 About page"></td>
  </tr>
</table>

## Supported hardware

This repository is configured for the following board:

- **Board:** ESP32-2432S0248R-PLUS
- **MCU:** ESP32-WROOM-32E N4, 4 MB Flash, no PSRAM
- **Display:** ST7789, 240 × 320 panel used in 320 × 240 landscape mode
- **Touch controller:** XPT2046 resistive touchscreen
- **Back LED:** active-low RGB LED

Other ESP32 + ST7789 boards can be ported, but their display, touch, backlight, and LED pins must be changed in `platformio.ini` and `src/main.cpp`.

### Pin mapping

| Function | GPIO | Notes |
| --- | ---: | --- |
| TFT SCLK | 14 | SPI clock |
| TFT MOSI | 13 | SPI data to display |
| TFT MISO | 12 | Display SPI input |
| TFT CS | 15 | Display chip select |
| TFT DC | 2 | Data/command |
| TFT reset | -1 | Connected to board reset |
| Backlight | 21 | `HIGH` turns the backlight on |
| Touch IRQ | 36 | Active-low interrupt |
| Touch MISO | 39 | Bit-banged touch bus |
| Touch MOSI | 32 | Bit-banged touch bus |
| Touch CS | 33 | Touch chip select |
| Touch CLK | 25 | Bit-banged touch clock |
| RGB red | 22 | Active-low |
| RGB green | 17 | Active-low |
| RGB blue | 16 | Active-low |

> The installed board revision does not match the color labels shown in some copies of the product manual. The RGB mapping above was verified on the actual hardware. Driving all three pins `HIGH` safely turns the LED off.

## Build and upload

### Requirements

- macOS, Linux, or Windows
- [PlatformIO](https://platformio.org/) Core or the PlatformIO extension for VS Code
- A data-capable USB cable
- The ESP32 board connected to a serial port

### Command line

```bash
git clone https://github.com/MrTangLuyao/Final-Dash-ESP32.git
cd Final-Dash-ESP32
pio run
```

Upload the firmware by replacing the example port with the port on your computer:

```bash
pio run -t upload --upload-port /dev/cu.usbserial-110
```

Common port names include `/dev/cu.usbserial-*` on macOS, `/dev/ttyUSB*` on Linux, and `COM3`-style names on Windows. The project intentionally uses a conservative upload speed of **115200 baud** because this board can be unreliable at higher speeds.

The build uses the `huge_app.csv` partition table, giving the application approximately 3 MB of Flash space. A typical release build uses about **46% of application Flash** and **16% of static RAM**.

## First boot

1. The back LED turns green for five seconds.
2. If no saved Wi-Fi network is available, the device opens the Wi-Fi scanner.
3. Select a network and enter its password using the touchscreen keyboard.
4. Choose one of the setup paths:
   - **Setup with other devices** — open the address shown on the display from a browser on the same network.
   - **Manual setup** — choose pages and data sources directly on the device.
5. Enable at least one dashboard page and finish the wizard.

Saved Wi-Fi credentials, dashboard choices, accounts, refresh intervals, time settings, stocks, and appearance are stored in NVS. Pomodoro configuration and runtime state are deliberately RAM-only.

## Configuration

### Manage pages and data sources

Open **Settings → Manage** to show, hide, or edit:

- Time
- Pomodoro
- Bilibili
- YouTube
- Stocks

At least one home page must remain enabled. Douyin and Rednote are not offered because they do not expose a stable public API for exact personal follower counts.

### Time and NTP

- Automatic time is enabled by default.
- Primary server: `pool.ntp.org`
- Fallback servers: Cloudflare Time and the NTP Pool
- Default timezone: UTC+8
- Timezone adjustment: 30-minute increments from UTC−12 to UTC+14
- Optional seconds and date display
- Manual date/time setting when automatic time is disabled

### Stock symbols

Enter multiple symbols separated by commas or spaces.

| Market | Examples |
| --- | --- |
| Shanghai | `sh600519`, `600519`, `sh000001` |
| Shenzhen | `sz000001`, `300750`, `sz399006` |
| Beijing | `bj830799`, `830799` |
| Hong Kong | `hk00700` |
| United States | `usAAPL`, `usTSLA` |

Six-digit mainland symbols are normalized automatically. Index symbols should include their market prefix.

### Refresh and slideshow

- Follower refresh: 30 seconds by default
- Stock refresh: 15 seconds by default
- NTP synchronization: 60 minutes by default
- Slideshow page duration: 10 seconds by default
- Slideshow pauses while the full-screen Pomodoro view is active

### LAN settings page

The responsive browser page resembles a small router administration interface. It includes page visibility, Bilibili/YouTube accounts, stock symbols, time and NTP, Pomodoro values, refresh intervals, slideshow timing, theme, accent color, and the runtime performance overlay.

## RGB LED behavior

| Event | Effect |
| --- | --- |
| Boot | Solid green for five seconds, then off |
| Wi-Fi scan | Red, green, and blue rotate every 250 ms |
| Pomodoro phase complete | All three channels flash together until the next phase starts or focus mode exits |

The same effects can be replayed from **Settings → Developer → LED Test**. Leaving the test page always turns the LED off.

## Developer diagnostics

The Developer page contains runtime-only tools that do not write to Flash:

- **Show FPS / CPU** — displays rendering performance in the bottom-right corner.
- **Screen Test** — shows red, green, blue, cyan, magenta, yellow, white, and black blocks.
- **Touch Screen Test** — displays mapped X/Y coordinates and reuses a fixed 48-point trail to reveal dead zones or offset.
- **LED Test** — previews and drives the three RGB effects.

## Implementation notes

- LVGL runs the UI, screen transitions, keyboard, lists, theme, and animations.
- TFT_eSPI is used only as the low-level ST7789 output backend.
- Two DMA-capable draw buffers allow LVGL to render the next region while SPI transfers the previous one.
- Network requests run in one persistent FreeRTOS task on Core 0; UI work remains on Core 1.
- Wi-Fi scanning waits for any active TLS fetch to finish, avoiding radio and heap contention.
- Home tiles are bounded by fixed-size arrays sized for all platforms plus Time, Pomodoro, and Stocks.
- Screen pages own their child objects, so leaving a page releases its LVGL object tree as one unit.

## Data sources and limitations

- **Bilibili:** public relation statistics endpoint; exact follower count.
- **YouTube:** SocialCounts endpoint; near-real-time estimated subscriber count.
- **Stocks:** Tencent quote endpoint; no API key required.
- **Douyin / Rednote:** omitted because stable exact public follower APIs are not available.

Public endpoints can change, rate-limit requests, or become unavailable. Increase refresh intervals if a service begins rejecting frequent requests.

## Optional serial diagnostics

Normal use does not require a serial monitor. If the device shows a blank screen, repeatedly restarts, or behaves unexpectedly, you can temporarily view its read-only diagnostic output:

```bash
pio device monitor --port /dev/cu.usbserial-110 --baud 115200
```

Replace the example port with your device port. The output includes the number of home pages, the active slideshow page, and the largest free heap block. It is sent only over USB serial and **is never written to Flash**. Press `Ctrl+C` to exit.

## Project structure

```text
Final-Dash-ESP32/
├── .github/workflows/build.yml   # GitHub Actions firmware build
├── docs/images/                  # README screenshots
├── src/main.cpp                  # Firmware, UI, network, settings, and tests
├── platformio.ini                # Board, libraries, pins, and LVGL configuration
├── README.md                     # Simplified Chinese documentation (default)
└── README.en.md                  # English documentation
```

## Credits

Final Dash ESP32 is created by **Louie** and powered by **LVGL 8.4.0**. It also uses TFT_eSPI, ArduinoJson, the ESP32 Arduino core, and PlatformIO.

Repository: [MrTangLuyao/Final-Dash-ESP32](https://github.com/MrTangLuyao/Final-Dash-ESP32)
