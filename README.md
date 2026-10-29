# ESP32 Food, Liquid & Oil Quality Analyser

ESP32 lab rig that scores food, liquids and frying oil using cheap sensors. The ESP32 runs its own Wi-Fi access point and serves a web page for running tests, calibrating and reading reports. A 20x4 LCD shows status on the device.

> Scores are heuristics from low-cost sensors, not a certified assay. Tune the constants in `scoreFood()` / `scoreOil()` against samples you know are good or bad.

## Hardware

| Part | Purpose | ESP32 pin |
|------|---------|-----------|
| MQ-4 | Methane / fermentation gases | GPIO 34 |
| MQ-135 | Ammonia, amines, aldehydes | GPIO 33 |
| pH probe module | Acidity | GPIO 32 |
| TDS probe | Dissolved solids | GPIO 35 (power GPIO 16) |
| DS18B20 | Liquid temperature | GPIO 18 |
| DHT11 | Air temperature / humidity | GPIO 4 |
| TCS34725 | Colour / darkness (LED on GPIO 27) | I2C |
| 20x4 I2C LCD (0x27 or 0x3F) | Status display | I2C |
| Fan relay | Chamber purge | GPIO 19 |
| I2C bus | | SDA 21, SCL 22 |

Board: ESP32 DevKit V1 (30 pin). pH and TDS outputs go through a 4.7k/10k divider; gas modules through a 10k/20k divider.

## Build and flash

Requires [PlatformIO](https://platformio.org/). Libraries install automatically from `platformio.ini`.

```sh
pio run -t upload      # firmware
pio run -t uploadfs    # web page (data/index.html) to LittleFS
pio device monitor     # serial, 115200 baud
```

Change `upload_port` / `monitor_port` in `platformio.ini` to match your COM port.

## Usage

1. Power on and wait 3-5 minutes for the MQ sensors to warm up.
2. Connect to Wi-Fi **FoodLab** (password `foodlab123`) and open http://192.168.4.1.
3. Run **Blank** with the chamber empty and a clean cuvette under the colour sensor.
4. Load the sample:
   - **Solid:** blend 10 g with 100 ml distilled water, probes in the slurry.
   - **Liquid:** probes straight in the liquid.
   - **Oil:** oil in the cuvette, TDS + DS18B20 in the oil, pH probe out (oil fouls the glass). Wash the TDS probe with soap afterwards.
5. Pick the test type and run it (~25 s). The report shows per-category scores (0-10) and a verdict.

### Scores

- **Food / liquid:** Sour, Salty, Spicy (solids only), Spoil odour, Fermentation, Freshness. Verdict: PASS / CHECK / FAIL / UNSAFE (extreme pH).
- **Oil:** Darkness, Browning, Rancid odour, Contamination, Usability. Verdict: GOOD / LIMIT / DISCARD.

## Calibration

From the web page (saved in flash):

- **pH:** place probe in pH 7 buffer, then pH 4 buffer, saving each point.
- **TDS:** place probe in a known standard solution and enter its ppm.
- **Reset:** restores defaults.

If the pH probe gives no signal, firmware falls back to a rough pH estimate from TDS (flagged on serial).

## HTTP API

| Endpoint | Action |
|----------|--------|
| `/data` | JSON: live readings, calibration, hardware status, last report |
| `/blank` | Purge chamber and store gas/colour baseline |
| `/test?type=solid\|liquid\|oil` | Run a sample test |
| `/cal?p=7\|4` | Save pH calibration point |
| `/caltds?ppm=N` | Calibrate TDS against known standard |
| `/reset` | Reset calibration |
| `/fan?on=0\|1`, `/led?on=0\|1` | Manual fan / colour LED |
| `/lcd?t=text` | Write text to LCD row 4 |
| `/i2c` | Rescan I2C bus |

Serial commands: `d` prints raw ADC values, `j` prints the `/data` JSON.

## Project layout

```
src/main.cpp       firmware
data/index.html    web UI (LittleFS)
platformio.ini     board, libraries, ports
```
