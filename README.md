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
pio run -t uploadfs    # web pages (data/) to LittleFS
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

## Teaching known samples

The analyser can learn samples you already know and name them when they are tested again. Open **http://192.168.4.1/secret** (not linked from the main page).

1. Run a test on a sample you know (main page, steps 3-5 above).
2. Open `/secret`. **Last test** shows what the sensors really read: pH, TDS, MQ-4, MQ-135, light lost and colour.
3. Fill in the form:
   - **Name**: what the sample is, e.g. `Fresh milk`.
   - **Verdict**: text the report shows. Leave blank to keep the computed one. Start it with `PASS`, `CHECK` or `FAIL` for green / yellow / red.
   - **Readings the report shows**: pH, TDS, MQ-4, MQ-135, light lost. Pre-filled with the real values; change any of them.
   - **Scores** (0-10): pre-filled with the computed scores; change any of them.
4. Press **Save as known sample**.
5. Next time a test of the same type (solid / liquid / oil) reads close to a saved sample, the report shows **Identified: name** with your verdict, readings and scores. LCD row 4 shows the name.

Tips:

- Teach the same sample 2-3 times. Readings drift between runs; more saves match more reliably.
- Always run the blank first. Gas readings depend on room air.
- `/secret` shows the **closest distance** after each test; `1.00` or lower is a match. If a known sample is not recognised, raise `MATCH_TOL` in `src/main.cpp`. If different samples get mixed up, lower it.
- Up to 24 samples, stored in flash. **Reset all calibration** keeps them. To change one, delete it and save again.
- Matching uses the real sensor readings (pH is ignored for oil), never the values you typed.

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
| `/secret` | Teach-samples page |
| `/known` | JSON list of taught samples |
| `/teach?name=&v=&p0..p4=&s0..s5=` | Save last test as a known sample (`p` = shown readings, `s` = scores) |
| `/forget?i=N` | Delete taught sample N |

Serial commands: `d` prints raw ADC values, `j` prints the `/data` JSON.

## Project layout

```
src/main.cpp       firmware
data/index.html    web UI (LittleFS)
data/secret.html   teach-samples page (LittleFS)
platformio.ini     board, libraries, ports
```
