# Third-Party Notices & Open-Source Licenses

This repository build produces the **Aura Cloud-Shared Edition (`aura_doudou` for Waveshare ESP32-S3-RLCD-4.2)** prebuilt firmware binary, which is distributed for free hosted cloud access on an **original closed-source / proprietary** basis and is **not** intended for self-hosted local deployment.

The open-source **self-hosted local deployment edition** is published separately under the **MIT License** at <https://github.com/norsizu/aura-lily>.

All third-party open-source libraries, ESP-IDF components, embedded fonts, and permissive hardware reference implementations linked or bundled in this prebuilt binary are listed below and distributed in compliance with their respective licenses (MIT, BSD-3-Clause, Apache-2.0, Espressif Modified MIT, FatFs Permissive, and SIL OFL 1.1).

---

## 1. Embedded CJK UI Font

| Asset | Source | License | Notes |
|---|---|---|---|
| `assets/font_cn16.bin` | [Noto Sans Mono CJK SC Regular 2.004](https://github.com/notofonts/noto-cjk/blob/main/Sans/Mono/NotoSansMonoCJKsc-Regular.otf) (rasterized 16px CNFONT, 8,293 CJK + ASCII glyphs) | **SIL Open Font License 1.1 (OFL-1.1)** | Copyright © 2014–2021 Adobe. Full license text in `licenses/font_cn16.LICENSE.txt`; build metadata in `licenses/font_cn16.md`. |

---

## 2. ESP-IDF Managed Components (`main/idf_component.yml` & `dependencies.lock`)

| Component | Locked Version | License | Notes |
|---|---|---|---|
| `78/esp-opus-encoder` | `2.4.1` | MIT License | Opus encoder C++ wrapper for ESP-IDF |
| `78/esp-opus` (upstream Xiph `libopus`) | `1.0.5` | Wrapper: MIT; upstream `libopus`: **BSD-3-Clause** | Copyright © Xiph.Org Foundation and contributors |
| `espressif/esp-sr` | `1.4.2` | **Espressif MIT License** | Licensed for use with Espressif Systems chips (ESP32-S3) |
| `espressif/esp-dsp` | `1.8.2` | Apache-2.0 | |
| `espressif/esp_codec_dev` | `1.5.7` | Apache-2.0 | |
| `espressif/esp_websocket_client` | `1.7.0` | Apache-2.0 | |
| `espressif/mdns` | `1.11.3` | Apache-2.0 | |
| `espressif/esp_audio_simple_player` | `0.9.6~1` | **Espressif Modified MIT License** | Licensed for use on Espressif chips |
| `espressif/esp_audio_codec` | `2.5.0` | **Espressif Modified MIT License** | Transitive via `gmf_audio` |
| `espressif/esp_audio_effects` | `1.3.0~1` | **Espressif Modified MIT License** | Transitive via `gmf_audio` |
| `espressif/gmf_audio` | `0.8.3` | **Espressif Modified MIT License** | Transitive via `esp_audio_simple_player` |
| `espressif/gmf_core` | `0.8.4` | **Espressif Modified MIT License** | Transitive via GMF |
| `espressif/gmf_fft` | `1.0.0` | **Espressif Modified MIT License** | Transitive via `esp_audio_effects` |
| `espressif/gmf_io` | `0.8.1` | **Espressif Modified MIT License** | Transitive via `esp_audio_simple_player` |

---

## 3. ESP-IDF Core Framework & Built-In Libraries (`v5.3.2`)

| Library | License | Notes |
|---|---|---|
| Espressif ESP-IDF (`v5.3.2`) | Apache-2.0 | Core RTOS HAL, Wi-Fi, HTTP server/client, NVS, OTA, SPIFFS, SDMMC, PSRAM |
| FreeRTOS / cJSON / SPIFFS | MIT License | Bundled in ESP-IDF v5.3.2 |
| mbedTLS | Apache-2.0 (dual-licensed `Apache-2.0 OR GPL-2.0-or-later`; distributed under Apache-2.0) | TLS / WSS transport |
| lwIP | BSD-3-Clause | TCP/IP stack |
| FatFs (R0.15, ChaN) | FatFs Permissive License (BSD-style) | SD card FAT filesystem |

---

## 4. In-Tree Hardware Reference Drivers & Artwork

- **ST7305 RLCD 1-bit Driver & Dithering** (`main/display/rlcd_driver.c`, `main/display/dither.c`): MIT-licensed implementations referencing `markbirss/ESPHome-ST7305-RLCD` and Waveshare ESP32-S3-RLCD-4.2 SDK initialization sequences.
- **Codec & Sensor Drivers** (`main/audio/es8311.c`, `main/audio/es7210.c`, `main/sensors/shtc3.c`, `main/sensors/pcf85063.c`): MIT-licensed register drivers referencing Waveshare ESP32-S3-RLCD-4.2 board support examples and `espressif/esp_codec_dev`.
- **Original Visual & Audio Assets** (`assets/scenes/*.bin`, `assets/outfits/*.bin`, `assets/sfx/*`): Original project assets created for Aura Companion on Waveshare ESP32-S3-RLCD-4.2.
