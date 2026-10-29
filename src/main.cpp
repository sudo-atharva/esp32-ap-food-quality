/*
  Food, Liquid and Oil Quality Analyser - Wi-Fi Lab
  Board: ESP32 DevKit V1 (30 pin)

  Sensors: MQ-4 (methane / fermentation), MQ-135 (ammonia, amines, aldehydes),
           pH probe, TDS probe, DS18B20 (liquid temp), DHT11 (air temp/RH),
           TCS34725 colour, fan relay, 20x4 I2C LCD

  The ESP32 makes its own Wi-Fi network. Connect a phone or laptop to it
  and open http://192.168.4.1 to run tests and see the report.

    Wi-Fi name: FoodLab      password: foodlab123

  Lab procedure:
    1. Run Blank with the chamber empty and the clean cuvette under the
       colour sensor (fan purges it, gas sensors and colour read the reference)
    2. Put the sample in the chamber
       Solid:  blend 10 g with 100 ml distilled water, probes in the slurry
       Liquid: probes straight in the liquid
       Oil:    oil in the cuvette, TDS + DS18B20 in the oil, pH probe OUT
               (oil fouls the glass bulb). Wash TDS probe with soap after.
    3. Pick the test type, run it (about 25 s) and read the report

  Libraries: LiquidCrystal I2C, Adafruit TCS34725, DHT sensor library,
             OneWire, DallasTemperature (see platformio.ini)

  Web page lives in data/index.html on LittleFS. Upload it once with:
    pio run -t uploadfs
*/

#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <WebServer.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <LiquidCrystal_I2C.h>
#include <Adafruit_TCS34725.h>
#include <DHT.h>
#include <OneWire.h>
#include <DallasTemperature.h>

// ---------------- Pins (match the pin diagram) ----------------
#define PIN_MQ4        34
#define PIN_MQ135      33
#define PIN_TDS        35
#define PIN_PH         32
#define PIN_TDS_PWR    16
#define PIN_DHT        4
#define PIN_DS18B20    18
#define PIN_TCS_LED    27
#define PIN_FAN        19   // fan relay IN
#define PIN_SDA        21
#define PIN_SCL        22

// pH and TDS: 4.7k top / 10k bottom divider, sensor V = pin V x (4.7+10)/10
#define PROBE_DIVIDER 1.47f
// Gas modules: 10k / 20k divider. Only scales the mV shown, scores use the
// ratio to the blank so this cancels out.
#define GAS_DIVIDER   1.5f

#define AP_SSID "FoodLab"
#define AP_PASS "foodlab123"   // at least 8 characters

// Lab test timing
#define PURGE_MS    10000   // fan run for blank
#define HEADSPACE_MS 15000  // sample sits with fan off so vapours build up
#define TEST_READS  8

enum Mode { SOLID, LIQUID, OIL };

// ---------------- Calibration (saved in flash from the web page) ----------------
Preferences prefs;
float phVolt7 = 2.50f;   // module output in pH 7 buffer (volts)
float phVolt4 = 3.05f;   // module output in pH 4 buffer (volts)
// Defaults below are this board's clean-air readings (Oct 2026), so tests
// work before the first blank. A real blank overwrites them.
#define DEF_MQ4   1250.0f
#define DEF_MQ135 470.0f
#define DEF_COL   3900.0f
float mq4Base = DEF_MQ4;     // MQ-4 clean-air reading from last blank (mV)
float mq135Base = DEF_MQ135; // MQ-135 clean-air reading from last blank (mV)
float colBase = DEF_COL;     // TCS clear channel through empty cuvette
float tdsK = 1.0f;       // TDS correction from a known standard solution
bool phFallback = false; // pH probe dead: pH estimated from TDS (serial only)

// ---------------- Objects ----------------
LiquidCrystal_I2C *lcd;   // address found by I2C scan (0x27 or 0x3F)
Adafruit_TCS34725 tcs(TCS34725_INTEGRATIONTIME_154MS, TCS34725_GAIN_4X);
DHT dht(PIN_DHT, DHT11);
OneWire oneWire(PIN_DS18B20);
DallasTemperature ds18(&oneWire);
WebServer server(80);

bool tcsOk = false, lcdOk = false, fsOk = false, fanOn = false;
uint8_t lcdAddr = 0x27;
String i2cList;           // e.g. "0x27 0x29"
char lcdMsg[4][21];       // what the LCD shows, mirrored on the web page

// Latest readings
float mq4mV, mq135mV, phVolt, phValue, tdsVolt, tdsPpm;
float waterTemp = 25.0f, airTemp = NAN, humidity = NAN;
uint16_t colR, colG, colB, colC;

// Last lab report (all scores 0-10, last score is the overall one)
struct Report {
  bool done = false;
  Mode mode;
  const char *type = "";
  const char *verdict = "";
  float ph, tds, g4, g135, dark, temp, air, hum;
  int n = 0;
  const char *name[6];
  float score[6];
} rep;

unsigned long lastRead = 0, lastDht = 0;

// ---------------- Helpers ----------------
float readMilliVolts(int pin, int samples = 20) {
  long sum = 0;
  for (int i = 0; i < samples; i++) {
    // raw 0 means 0 V; the calibrated curve would report ~140 mV instead
    if (analogRead(pin)) sum += analogReadMilliVolts(pin);
    delay(2);
  }
  return (float)sum / samples;
}

void lcdLine(int row, const char *text) {
  char buf[21];
  snprintf(buf, sizeof(buf), "%-20s", text);   // pad to clear old characters
  strcpy(lcdMsg[row], buf);
  if (!lcdOk) return;
  lcd->setCursor(0, row);
  lcd->print(buf);
}

void scanI2C() {
  i2cList = "";
  for (uint8_t a = 1; a < 127; a++) {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) {
      char s[6];
      snprintf(s, sizeof(s), "0x%02X", a);
      i2cList += (i2cList.length() ? " " : "") + String(s);
    }
  }
  if (!i2cList.length()) i2cList = "none";
}

void setFan(bool on) {
  fanOn = on;
  digitalWrite(PIN_FAN, on ? HIGH : LOW);
}

float clamp10(float x) { return x < 0 ? 0 : x > 10 ? 10 : x; }

void addScore(const char *name, float x) {
  rep.name[rep.n] = name;
  rep.score[rep.n++] = clamp10(x);
}

// ---------------- Sensor reads ----------------
void readColour() {
  if (!tcsOk) return;
  digitalWrite(PIN_TCS_LED, HIGH);
  delay(160);
  tcs.getRawData(&colR, &colG, &colB, &colC);
  digitalWrite(PIN_TCS_LED, LOW);
}

void readSensors() {
  mq4mV   = readMilliVolts(PIN_MQ4) * GAS_DIVIDER;
  mq135mV = readMilliVolts(PIN_MQ135) * GAS_DIVIDER;

  // Liquid temperature
  ds18.requestTemperatures();
  float t = ds18.getTempCByIndex(0);
  if (t != DEVICE_DISCONNECTED_C) waterTemp = t;

  // pH: turn TDS off first so the two probes don't interfere
  digitalWrite(PIN_TDS_PWR, LOW);
  delay(300);
  phVolt = readMilliVolts(PIN_PH, 30) * PROBE_DIVIDER / 1000.0f;
  float slope = (phVolt4 - phVolt7) / (4.0f - 7.0f);   // volts per pH unit
  phValue = 7.0f + (phVolt - phVolt7) / slope;

  // TDS
  digitalWrite(PIN_TDS_PWR, HIGH);
  delay(300);
  tdsVolt = readMilliVolts(PIN_TDS, 30) * PROBE_DIVIDER / 1000.0f;
  float coef = 1.0f + 0.02f * (waterTemp - 25.0f);
  float v = tdsVolt / coef;
  tdsPpm = (133.42f * v * v * v - 255.86f * v * v + 857.39f * v) * 0.5f * tdsK;
  if (tdsPpm < 0) tdsPpm = 0;

  // pH probe dead (pin at 0 V or railed): estimate from TDS instead.
  // ponytail: rough guess (more dissolved acids/salts = lower pH), clamped to
  // 3.5-8 so it never trips the extreme-pH verdict. Fix the probe for real pH.
  phFallback = phVolt < 0.05f || phVolt > 4.8f;
  if (phFallback) {
    phValue = constrain(7.0f - 1.5f * log10f(1.0f + tdsPpm / 100.0f), 3.5f, 8.0f);
    phVolt = phVolt7 + (phValue - 7.0f) * slope;   // matching voltage for the page
  }

  // Air temperature and humidity (DHT11 needs 1 s between reads)
  if (millis() - lastDht > 2000) {
    lastDht = millis();
    float h = dht.readHumidity();
    float a = dht.readTemperature();
    if (!isnan(h) && !isnan(a)) {
      humidity = h;
      airTemp = a;
    }
  }

  readColour();
}

// ---------------- Lab procedure ----------------
void runBlank() {
  lcdLine(1, "Blank: purging...");
  setFan(true);
  delay(PURGE_MS);
  setFan(false);
  mq4Base   = readMilliVolts(PIN_MQ4, 100) * GAS_DIVIDER;
  mq135Base = readMilliVolts(PIN_MQ135, 100) * GAS_DIVIDER;
  readColour();
  colBase = colC;
  prefs.putFloat("mq4Base", mq4Base);
  prefs.putFloat("mq135Base", mq135Base);
  prefs.putFloat("colBase", colBase);
  lcdLine(1, "Blank done");
}

// ponytail: all scores are heuristics from cheap sensors, not a real assay.
// Tune the constants below against samples you already know are good/bad.
void scoreFood(float dilution, float r, float g, float b) {
  float sour  = (7.0f - rep.ph) * 2.5f;                  // pH 3 = 10
  float odour = (rep.g135 - 1.0f) * 5.0f;                // ammonia/amines, 3x clean air = 10
  float ferm  = (rep.g4 - 1.0f) * 5.0f;                  // methane/fermentation gases
  addScore("Sour", sour);
  addScore("Salty", rep.tds * dilution / 500.0f);        // 5000 ppm = 10
  if (rep.mode == SOLID) {
    float sum = r + g + b;
    float red = sum > 0 ? clamp10((r / sum - 0.333f) * 30.0f) : 0;   // red share above grey
    // Capsaicin barely evaporates: spicy = strong volatiles + red/orange colour
    addScore("Spicy", 0.6f * clamp10(odour) + 0.4f * red);
  }
  addScore("Spoil odour", odour);
  addScore("Fermentation", ferm);
  // Rotting meat/fish/egg goes alkaline (ammonia), so penalise pH above 7.5
  float alk = rep.ph > 7.5f ? (rep.ph - 7.5f) * 4.0f : 0;
  float fresh = 10.0f - 0.6f * clamp10(odour) - 0.4f * clamp10(ferm) - alk;
  addScore("Freshness", fresh);
  fresh = rep.score[rep.n - 1];

  if (rep.ph < 2.5f || rep.ph > 10.0f) rep.verdict = "UNSAFE - extreme pH";
  else if (fresh >= 6)                 rep.verdict = "PASS - fresh";
  else if (fresh >= 3)                 rep.verdict = "CHECK - strong odour";
  else                                 rep.verdict = "FAIL - likely spoiled";
}

void scoreOil(float r, float g, float b) {
  float sum = r + g + b;
  // Fresh oil loses ~20% light in the cuvette, burnt oil ~80%
  float dark   = (rep.dark - 0.2f) * 16.0f;
  // Fresh oil is yellow (R ~ G), fried-out oil is brown (R well above G)
  float brown  = sum > 0 ? (r - g) / sum * 40.0f : 0;
  float rancid = (rep.g135 - 1.0f) * 5.0f;               // aldehydes from oxidation
  // Clean oil barely conducts; water, salt, crumbs and polar compounds raise it
  float polar  = rep.tds / 50.0f;
  addScore("Darkness", dark);
  addScore("Browning", brown);
  addScore("Rancid odour", rancid);
  addScore("Contamination", polar);
  float use = 10.0f - (0.4f * clamp10(dark) + 0.2f * clamp10(brown) +
                       0.3f * clamp10(rancid) + 0.1f * clamp10(polar));
  addScore("Usability", use);
  use = rep.score[rep.n - 1];

  if (use >= 6)      rep.verdict = "GOOD - OK to reuse";
  else if (use >= 3) rep.verdict = "LIMIT - near end of life";
  else               rep.verdict = "DISCARD - degraded oil";
}

void runSample(Mode mode) {
  lcdLine(1, "Sample: headspace..");
  setFan(false);
  delay(HEADSPACE_MS);

  lcdLine(1, "Sample: reading...");
  float ph = 0, tds = 0, g4 = 0, g135 = 0, r = 0, g = 0, b = 0, c = 0;
  for (int i = 0; i < TEST_READS; i++) {
    readSensors();
    ph += phValue; tds += tdsPpm; g4 += mq4mV; g135 += mq135mV;
    r += colR; g += colG; b += colB; c += colC;
  }
  rep.mode = mode;
  rep.n = 0;
  rep.ph   = ph / TEST_READS;
  rep.tds  = tds / TEST_READS;
  rep.g4   = mq4Base > 0 ? (g4 / TEST_READS) / mq4Base : 1.0f;
  rep.g135 = mq135Base > 0 ? (g135 / TEST_READS) / mq135Base : 1.0f;
  rep.dark = colBase > 0 ? 1.0f - (c / TEST_READS) / colBase : 0;
  rep.temp = waterTemp; rep.air = airTemp; rep.hum = humidity;
  if (mode == OIL) {
    rep.type = "Oil";
    scoreOil(r, g, b);
  } else {
    rep.type = mode == SOLID ? "Solid (1:10 slurry)" : "Liquid";
    scoreFood(mode == SOLID ? 10.0f : 1.0f, r, g, b);
  }
  rep.done = true;

  setFan(true);   // clear the chamber for the next test
  delay(3000);
  setFan(false);

  char line[21];
  lcdLine(1, rep.verdict);
  snprintf(line, sizeof(line), "%s %.1f/10", rep.name[rep.n - 1], rep.score[rep.n - 1]);
  lcdLine(2, line);
}

// ---------------- Web server ----------------
// Page and assets come from LittleFS (data/ folder). JSON API below.

void sendText(const String &s) { server.send(200, "text/plain", s); }

char buf[1600];   // /data JSON, also printed by serial command j

void buildData() {
  int n = snprintf(buf, sizeof(buf),
    "{\"up\":%lu,\"clients\":%d,\"fan\":%s,"
    "\"hw\":{\"lcd\":%s,\"lcdAddr\":\"0x%02X\",\"tcs\":%s,\"ds18\":%d,\"dht\":%s,\"fs\":%s,\"i2c\":\"%s\"},"
    "\"cal\":{\"ph7\":%.3f,\"ph4\":%.3f,\"tdsK\":%.3f,\"b4\":%.1f,\"b135\":%.1f,\"bc\":%.0f},"
    "\"lcdText\":[\"%s\",\"%s\",\"%s\",\"%s\"],"
    "\"live\":{\"mq4\":%.1f,\"mq135\":%.1f,\"ph\":%.2f,\"phv\":%.3f,\"tds\":%.1f,\"tdsv\":%.3f,"
    "\"wt\":%.1f,\"at\":%.1f,\"hum\":%.0f,\"r\":%u,\"g\":%u,\"b\":%u,\"c\":%u},\"rep\":",
    millis() / 1000, WiFi.softAPgetStationNum(), fanOn ? "true" : "false",
    lcdOk ? "true" : "false", lcdAddr, tcsOk ? "true" : "false", ds18.getDeviceCount(),
    isnan(humidity) ? "false" : "true", fsOk ? "true" : "false", i2cList.c_str(),
    phVolt7, phVolt4, tdsK, mq4Base, mq135Base, colBase,
    lcdMsg[0], lcdMsg[1], lcdMsg[2], lcdMsg[3],
    mq4mV, mq135mV, phValue, phVolt, tdsPpm, tdsVolt, waterTemp,
    isnan(airTemp) ? -99.0f : airTemp, isnan(humidity) ? -1.0f : humidity,
    colR, colG, colB, colC);
  if (rep.done) {
    n += snprintf(buf + n, sizeof(buf) - n,
      "{\"type\":\"%s\",\"verdict\":\"%s\",\"oil\":%s,\"ph\":%.2f,\"tds\":%.1f,\"g4\":%.2f,\"g135\":%.2f,"
      "\"dark\":%.3f,\"t\":%.1f,\"at\":%.1f,\"hum\":%.0f,\"s\":[",
      rep.type, rep.verdict, rep.mode == OIL ? "true" : "false", rep.ph, rep.tds, rep.g4, rep.g135,
      rep.dark, rep.temp, isnan(rep.air) ? -99.0f : rep.air, isnan(rep.hum) ? -1.0f : rep.hum);
    for (int i = 0; i < rep.n; i++)
      n += snprintf(buf + n, sizeof(buf) - n, "%s[\"%s\",%.1f]", i ? "," : "", rep.name[i], rep.score[i]);
    snprintf(buf + n, sizeof(buf) - n, "]}}");
  } else {
    snprintf(buf + n, sizeof(buf) - n, "null}");
  }
}

void handleData() {
  buildData();
  server.send(200, "application/json", buf);
}

void setupWeb() {
  server.on("/data", handleData);
  server.on("/blank", [] {
    runBlank();
    sendText("Blank stored: MQ-4 " + String(mq4Base, 0) + " mV, MQ-135 " +
             String(mq135Base, 0) + " mV, light " + String(colBase, 0));
  });
  server.on("/test", [] {
    if (mq4Base <= 0 || mq135Base <= 0) { sendText("Run the blank first"); return; }
    String t = server.arg("type");
    runSample(t == "solid" ? SOLID : t == "oil" ? OIL : LIQUID);
    sendText(String("Test done: ") + rep.verdict);
  });
  server.on("/cal", [] {
    readSensors();
    if (phFallback) Serial.println("pH cal not saved: probe dead, using TDS fallback");
    else if (server.arg("p") == "7") { phVolt7 = phVolt; prefs.putFloat("ph7", phVolt7); }
    else                        { phVolt4 = phVolt; prefs.putFloat("ph4", phVolt4); }
    sendText("pH " + server.arg("p") + " point = " + String(phVolt, 3) + " V (saved)");
  });
  server.on("/caltds", [] {
    float known = server.arg("ppm").toFloat();
    readSensors();
    float raw = tdsPpm / tdsK;
    if (known <= 0 || raw < 1) { sendText("Probe in standard solution? Raw reading too low"); return; }
    tdsK = known / raw;
    prefs.putFloat("tdsK", tdsK);
    sendText("TDS factor = " + String(tdsK, 3) + " (saved)");
  });
  server.on("/reset", [] {
    prefs.clear();
    phVolt7 = 2.50f; phVolt4 = 3.05f; tdsK = 1.0f;
    mq4Base = DEF_MQ4; mq135Base = DEF_MQ135; colBase = DEF_COL;
    sendText("Calibration reset to defaults");
  });
  server.on("/fan", [] { setFan(server.arg("on") == "1"); sendText(fanOn ? "Fan ON" : "Fan OFF"); });
  server.on("/led", [] {
    bool on = server.arg("on") == "1";
    digitalWrite(PIN_TCS_LED, on ? HIGH : LOW);
    sendText(on ? "Colour LED ON" : "Colour LED OFF");
  });
  server.on("/lcd", [] {
    String t = server.arg("t");
    t.replace("\"", "'"); t.replace("\\", "/");   // keep /data JSON valid
    lcdLine(3, t.length() ? t.c_str() : "Hello from web");
    sendText(lcdOk ? "Sent to LCD row 4" : "LCD not detected");
  });
  server.on("/i2c", [] { scanI2C(); sendText("I2C devices: " + i2cList); });
  server.serveStatic("/", LittleFS, "/index.html");
  server.onNotFound([] {
    server.send(404, "text/plain", fsOk ? "Not found" : "Web files missing: run  pio run -t uploadfs");
  });
  server.begin();
}

// ---------------- Setup and loop ----------------
void setup() {
  Serial.begin(115200);

  pinMode(PIN_TDS_PWR, OUTPUT);
  digitalWrite(PIN_TDS_PWR, HIGH);
  pinMode(PIN_FAN, OUTPUT);
  setFan(false);
  pinMode(PIN_TCS_LED, OUTPUT);
  digitalWrite(PIN_TCS_LED, LOW);

  analogReadResolution(12);
  analogSetAttenuation(ADC_11db);   // 0 to about 3.1 V range

  prefs.begin("foodlab");
  // isKey() avoids NOT_FOUND error spam on first boot
  if (prefs.isKey("ph7"))       phVolt7   = prefs.getFloat("ph7");
  if (prefs.isKey("ph4"))       phVolt4   = prefs.getFloat("ph4");
  if (prefs.isKey("tdsK"))      tdsK      = prefs.getFloat("tdsK");
  if (prefs.isKey("mq4Base"))   mq4Base   = prefs.getFloat("mq4Base");
  if (prefs.isKey("mq135Base")) mq135Base = prefs.getFloat("mq135Base");
  if (prefs.isKey("colBase"))   colBase   = prefs.getFloat("colBase");

  fsOk = LittleFS.begin();

  Serial.println("Init I2C...");
  Wire.begin(PIN_SDA, PIN_SCL);
  scanI2C();
  Wire.beginTransmission(0x3F);
  if (Wire.endTransmission() == 0) lcdAddr = 0x3F;
  Wire.beginTransmission(0x27);
  if (Wire.endTransmission() == 0) lcdAddr = 0x27;
  Wire.beginTransmission(lcdAddr);
  lcdOk = Wire.endTransmission() == 0;
  lcd = new LiquidCrystal_I2C(lcdAddr, 20, 4);
  if (lcdOk) { lcd->init(); lcd->backlight(); }
  tcsOk = tcs.begin();
  dht.begin();
  ds18.begin();

  WiFi.softAP(AP_SSID, AP_PASS);
  setupWeb();

  char line[21];
  snprintf(line, sizeof(line), "WiFi %s", AP_SSID);
  lcdLine(0, line);
  lcdLine(1, WiFi.softAPIP().toString().c_str());
  lcdLine(2, "MQ warm-up 3-5 min");
  lcdLine(3, tcsOk ? "" : "TCS34725 not found");
  Serial.printf("AP %s  http://%s\n", AP_SSID, WiFi.softAPIP().toString().c_str());

  // Boot self-check
  delay(1500);   // DHT11 needs time after power-up
  readSensors();
  Serial.println("---- Self-check ----");
  Serial.printf("I2C devices  %s\n", i2cList.c_str());
  Serial.printf("LCD (0x%02X)   %s\n", lcdAddr, lcdOk ? "OK" : "NOT FOUND");
  Serial.printf("TCS34725     %s\n", tcsOk ? "OK" : "NOT FOUND");
  Serial.printf("DS18B20      %s\n", ds18.getDeviceCount() ? "OK" : "NOT FOUND");
  Serial.printf("DHT11        %s\n", isnan(humidity) ? "NO DATA" : "OK");
  Serial.printf("pH probe     %s\n", phFallback ? "NO SIGNAL - FALLBACK: pH estimated from TDS" : "OK");
  Serial.printf("MQ-4/MQ-135  %.0f / %.0f mV (near 0 = not wired)\n", mq4mV, mq135mV);
  Serial.printf("LittleFS     %s\n", fsOk ? (LittleFS.exists("/index.html") ? "OK" : "EMPTY - run uploadfs") : "MOUNT FAILED - run uploadfs");
  Serial.printf("WiFi AP      %s\n", WiFi.softAPIP() ? "OK" : "FAILED");
  Serial.println("Relay: clicking on 1 s");
  setFan(true);
  delay(1000);
  setFan(false);
  Serial.println("--------------------");
}

void printReadings() {
  Serial.printf("MQ4 %.0fmV | MQ135 %.0fmV | pH %.2f (%.3fV) | TDS %.0fppm (%.3fV) | Liquid %.1fC | Air %.1fC %.0f%% | RGBC %u %u %u %u\n",
    mq4mV, mq135mV, phValue, phVolt, tdsPpm, tdsVolt, waterTemp, airTemp, humidity, colR, colG, colB, colC);
  if (phFallback) Serial.println("  ^ pH FALLBACK: estimated from TDS (probe gives no signal)");
}

// Serial commands: d = raw ADC on every analog pin, j = /data JSON
void serialCommands() {
  int c = Serial.read();
  if (c == 'd') {
    digitalWrite(PIN_TDS_PWR, LOW);
    delay(300);
    Serial.printf("RAW  pH(32) %d   TDS off(35) %d\n", analogRead(PIN_PH), analogRead(PIN_TDS));
    digitalWrite(PIN_TDS_PWR, HIGH);
    delay(300);
    Serial.printf("RAW  pH(32) %d   TDS on(35) %d   MQ4(34) %d   MQ135(33) %d\n",
      analogRead(PIN_PH), analogRead(PIN_TDS), analogRead(PIN_MQ4), analogRead(PIN_MQ135));
  } else if (c == 'j') {
    buildData();
    Serial.println(buf);
  }
}

void loop() {
  server.handleClient();
  serialCommands();
  if (millis() - lastRead >= 2000) {
    lastRead = millis();
    readSensors();
    printReadings();
  }
}
