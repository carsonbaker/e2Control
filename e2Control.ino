//#include <Zigbee.h>

#include "ZigbeeCore.h"
#include "ep/ZigbeeLight.h"
#include "ep/ZigbeeFanControl.h"
#include "ep/ZigbeeDimmableLight.h"

#include "esp_pm.h"

/*
 * XIAO ESP32C6 — Zigbee Fan w/ Speed (0–100%) + Ventilation Mode switch
 * Endpoints:
 *  - EP1:  Fan Control (identifies as Fan; modes OFF/LOW/MED/HIGH)
 *  - EP10: Dimmable (Level Control 0–100) → maps to “Fan Speed”
 *  - EP11: Ventilation Mode (true/false) (identifies as Lamp)
 *
 * Tools → Board: Seeed XIAO ESP32C6
 * Tools → Zigbee mode: Zigbee ED (End Device)
 * Tools → Partition Scheme: Zigbee 4MB with spiffs
 */

// ---- Endpoints ----
#define EP_FAN_CONTROL 1
#define EP_SPEED_CONTROL 2
#define EP_VENT_SWITCH 3

// ---- Globals/state ----
volatile uint8_t g_speed_pct = 0;     // 0–100
volatile bool g_vent_mode = false;    // ventilation toggle
volatile bool g_blow_or_suck = true;  // fan direction
volatile bool g_speed = false; // start off in slow
volatile bool g_on_or_off = true; // start off in on

const int pwmPin = D10;       // output pin
const int pwmFreq = 5000;     // 5 kHz frequency
const int pwmResolution = 8;  // 8-bit resolution (0-255)

const int button = D3;

// ---- Timing variables ----
const unsigned long interval = 55000;  // 55 seconds is the standard for Lunos e2 Short
unsigned long previousMillis = 0;

// ---- Zigbee Endpoints ----
ZigbeeLight zbFan(EP_FAN_CONTROL);      // Binary Output to Enable/Disable
ZigbeeLight zbSpeed(EP_SPEED_CONTROL);  // Binary output for fast/slow
ZigbeeLight zbVent(EP_VENT_SWITCH);     // Binary Output as “Ventilation Mode”

static void setSpeedPercent(uint8_t pct) {
  g_speed_pct = (pct > 100) ? 100 : pct;
  Serial.printf("Setting speed percent to %d\n", g_speed_pct);

  int dutyValue = g_blow_or_suck ? map(g_speed_pct, 0, 100, 128, 255) : (128 - map(g_speed_pct, 0, 100, 0, 128));
  Serial.printf("dutyValue is %d\n", dutyValue);
  ledcWrite(pwmPin, dutyValue);
}
// ---- Zigbee Callbacks ----

// Speed via Level Control (0–100)
void onSpeedChange(bool state) {
  Serial.println("onSpeedChange");
  g_speed = state;
  zbFan.setLight(true);
  setSpeedPercent(g_on_or_off ? (g_speed ? 80 : 10) : 0);
}

void onFanChange(bool state) {
  Serial.println("onFanModeChange");
  g_on_or_off = state;
  setSpeedPercent(g_on_or_off ? (g_speed ? 80 : 10) : 0);
}
  
// Ventilation mode toggle
void onVentChange(bool state) {
  Serial.println("onVentChange");
  g_vent_mode = state;
}

void setup() {

  // configure pwm channel
  ledcAttach(pwmPin, pwmFreq, pwmResolution);
  // start at 50% duty cycle (fans not running)
  ledcWrite(pwmPin, 128);

  // Init button for factory reset
  pinMode(button, INPUT_PULLUP);

  // Turn onboard LED on
  pinMode(LED_BUILTIN, OUTPUT);
  digitalWrite(LED_BUILTIN, LOW);

  Serial.begin(115200);

  // 1) Dynamic CPU scaling on, Light-sleep off (keeps PWM continuous)
  esp_pm_config_t pmcfg = {
    .max_freq_mhz = 80,    // ESP32-C6 max
    .min_freq_mhz = 10,     // reasonable idle floor
    .light_sleep_enable = true
  };
  esp_pm_configure(&pmcfg);

  // chirp the buzzer when we turn on
  for(int i = 3200; i < 5200; i+=10) {
    tone(D9, i, 5);
  }
  noTone(D9);

  // Identify & configure endpoints
  zbFan.setManufacturerAndModel("Bollweevil Inc", "e2Control");
  zbFan.onLightChange(onFanChange);

  zbSpeed.setManufacturerAndModel("Bollweevil Inc", "e2Control");
  zbSpeed.onLightChange(onSpeedChange);

  zbVent.setManufacturerAndModel("Bollweevil Inc", "e2Control");
  zbVent.onLightChange(onVentChange);

  // Register endpoints
  Zigbee.addEndpoint(&zbFan);
  Zigbee.addEndpoint(&zbSpeed);
  Zigbee.addEndpoint(&zbVent);

  // When all EPs are registered, start Zigbee in ROUTER mode
  if (!Zigbee.begin()) {
    Serial.println("Zigbee failed to start!");
    Serial.println("Rebooting...");
    ESP.restart();
  }
  Serial.println("Connecting to network");
  while (!Zigbee.connected()) {
    Serial.print(".");
    delay(100);
  }

  // turn on when connected to Network
  onFanChange(true);
  zbFan.setLight(true);

  Serial.println();
}

void loop() {
  unsigned long currentMillis = millis();

  // Checking button for factory reset
  if (digitalRead(button) == LOW) {  // Push button pressed
    // Key debounce handling
    delay(100);
    int startTime = millis();
    while (digitalRead(button) == LOW) {
      delay(50);
      if ((millis() - startTime) > 3000) {
        // If key pressed for more than 3secs, factory reset Zigbee and reboot
        Serial.println("Resetting Zigbee to factory and rebooting in 1s.");
        delay(1000);
        Zigbee.factoryReset();
      }
    }
  }

  // // Check if interval seconds have passed
  if (currentMillis - previousMillis >= interval) {
    previousMillis = currentMillis;
    if (!g_vent_mode) {
      g_blow_or_suck = !g_blow_or_suck;  // swap direction
      setSpeedPercent(g_speed_pct);
    }
  }

  delay(500);
}
