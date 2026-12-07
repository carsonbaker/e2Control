/*
 * e2Control: Zigbee controller for a pair of Lunos e2 fans.
 *
 * Board:  Seeed XIAO ESP32C6, Arduino core "esp32" by Espressif 3.x
 * Tools → Board:            XIAO_ESP32C6
 * Tools → Zigbee mode:      Zigbee ED (end device)
 * Tools → Partition Scheme: Zigbee 4MB with spiffs
 *
 * Zigbee endpoints (all plain On/Off lights, so any coordinator can drive them):
 *   EP1 Fan          on = running, off = stopped
 *   EP2 Speed        on = fast, off = slow (turning this on or off also turns the fan on)
 *   EP3 Ventilation  on = stop reversing direction, off = reverse every 55 s (heat recovery)
 *
 * The fans run as soon as the board powers up, using the last saved settings.
 * Zigbee joins in the background; the board works on its own without a network.
 *
 * Button on D3 (to GND):
 *   short press   toggle fast/slow (turns the fan on if it was off)
 *   hold 3 s      Zigbee factory reset, then reboot
 *
 * Status LED: blinking = not connected to a Zigbee network, steady = connected.
 */

#ifndef ZIGBEE_MODE_ED
#error "Select Tools → Zigbee mode → Zigbee ED (end device)"
#endif

#include <Preferences.h>

#include "ZigbeeCore.h"
#include "ep/ZigbeeLight.h"

// ---- Pins ----
constexpr uint8_t PIN_FAN_PWM = D10;
constexpr uint8_t PIN_BUZZER = D9;
constexpr uint8_t PIN_BUTTON = D3;
constexpr uint8_t LED_ON = LOW;  // the XIAO's user LED is active-low
constexpr uint8_t LED_OFF = HIGH;

// ---- Fan control signal ----
// The PWM on D10 is level-shifted to 12 V on terminal pins 1 and 2, one the
// inverse of the other, so the two fans always move air in opposite directions.
// 50 % duty means stopped. Further above 50 % is faster in one direction,
// further below is faster in the other.
constexpr uint32_t PWM_FREQ_HZ = 5000;
constexpr uint8_t PWM_RESOLUTION_BITS = 8;  // duty 0–255
constexpr uint8_t DUTY_STOP = 128;          // 50 %: fans stopped
constexpr uint8_t DUTY_FULL_FORWARD = 255;
constexpr uint8_t DUTY_FULL_REVERSE = 0;

constexpr uint8_t SPEED_FAST_PCT = 80;
constexpr uint8_t SPEED_SLOW_PCT = 10;

// 55 seconds is the standard reversing interval for the Lunos e2 Short.
constexpr uint32_t DIRECTION_INTERVAL_MS = 55000;

// ---- Timing ----
constexpr uint32_t DEBOUNCE_MS = 50;
constexpr uint32_t FACTORY_RESET_HOLD_MS = 3000;
constexpr uint32_t LED_BLINK_MS = 500;
constexpr uint32_t SAVE_DELAY_MS = 5000;  // wait for settings to settle before writing flash

// ---- Zigbee ----
constexpr uint8_t EP_FAN = 1;
constexpr uint8_t EP_SPEED = 2;
constexpr uint8_t EP_VENT = 3;
const char *const MANUFACTURER = "Bollweevil Inc";
const char *const MODEL = "e2Control";

ZigbeeLight zbFan(EP_FAN);
ZigbeeLight zbSpeed(EP_SPEED);
ZigbeeLight zbVent(EP_VENT);

// ---- State ----
struct FanState {
  bool on;
  bool fast;
  bool ventMode;

  bool operator==(const FanState &o) const {
    return on == o.on && fast == o.fast && ventMode == o.ventMode;
  }
  bool operator!=(const FanState &o) const {
    return !(*this == o);
  }
};

constexpr FanState DEFAULT_STATE = { true, false, false };  // on, slow, heat recovery

// `requested` is written by the Zigbee callbacks (Zigbee task) and by the button
// (loop task), so it is only touched inside stateMux. Everything else belongs to loop().
static portMUX_TYPE stateMux = portMUX_INITIALIZER_UNLOCKED;
static FanState requested = DEFAULT_STATE;

static FanState applied = DEFAULT_STATE;  // what the fan output is set to
static bool forward = true;               // current airflow direction
static uint32_t lastDirectionChange = 0;

static Preferences prefs;
static FanState saved = DEFAULT_STATE;  // what is in flash
static bool savePending = false;
static uint32_t saveDueAt = 0;

static bool zigbeeStarted = false;
static TaskHandle_t volatile reportingTask = nullptr;  // set while reportState() runs
static bool wasConnected = false;

// ---- State helpers ----

static FanState getRequested() {
  taskENTER_CRITICAL(&stateMux);
  FanState s = requested;
  taskEXIT_CRITICAL(&stateMux);
  return s;
}

// ---- Zigbee callbacks ----
// These run in the Zigbee task. They only record the request; loop() applies it.
// setLight() also calls them, from loop(), when we report state; those calls are
// echoes of our own state and are ignored.

static bool isOwnReport() {
  return reportingTask != nullptr && xTaskGetCurrentTaskHandle() == reportingTask;
}

static void onFanChange(bool on) {
  if (isOwnReport()) return;
  taskENTER_CRITICAL(&stateMux);
  requested.on = on;
  taskEXIT_CRITICAL(&stateMux);
}

static void onSpeedChange(bool fast) {
  if (isOwnReport()) return;
  taskENTER_CRITICAL(&stateMux);
  requested.fast = fast;
  requested.on = true;  // picking a speed turns the fan on
  taskEXIT_CRITICAL(&stateMux);
}

static void onVentChange(bool ventMode) {
  if (isOwnReport()) return;
  taskENTER_CRITICAL(&stateMux);
  requested.ventMode = ventMode;
  taskEXIT_CRITICAL(&stateMux);
}

// ---- Fan output ----

static uint8_t dutyFor(uint8_t speedPct, bool fwd) {
  if (speedPct > 100) speedPct = 100;
  return map(speedPct, 0, 100, DUTY_STOP, fwd ? DUTY_FULL_FORWARD : DUTY_FULL_REVERSE);
}

static void writeFanOutput() {
  uint8_t speedPct = applied.on ? (applied.fast ? SPEED_FAST_PCT : SPEED_SLOW_PCT) : 0;
  uint8_t duty = dutyFor(speedPct, forward);
  ledcWrite(PIN_FAN_PWM, duty);
  Serial.printf("Fan %s, %s, %s mode, direction %s: speed %u%%, duty %u\n", applied.on ? "on" : "off", applied.fast ? "fast" : "slow",
                applied.ventMode ? "ventilation" : "heat recovery", forward ? "A" : "B", speedPct, duty);
}

// ---- Persistence ----

static void loadState() {
  prefs.begin("e2control", true);
  saved.on = prefs.getBool("on", DEFAULT_STATE.on);
  saved.fast = prefs.getBool("fast", DEFAULT_STATE.fast);
  saved.ventMode = prefs.getBool("vent", DEFAULT_STATE.ventMode);
  prefs.end();
}

static void saveState(const FanState &s) {
  prefs.begin("e2control", false);
  if (s.on != saved.on) prefs.putBool("on", s.on);
  if (s.fast != saved.fast) prefs.putBool("fast", s.fast);
  if (s.ventMode != saved.ventMode) prefs.putBool("vent", s.ventMode);
  prefs.end();
  saved = s;
  Serial.println("Settings saved");
}

// ---- Zigbee ----

static void startZigbee() {
  zbFan.setManufacturerAndModel(MANUFACTURER, MODEL);
  zbFan.onLightChange(onFanChange);
  zbSpeed.setManufacturerAndModel(MANUFACTURER, MODEL);
  zbSpeed.onLightChange(onSpeedChange);
  zbVent.setManufacturerAndModel(MANUFACTURER, MODEL);
  zbVent.onLightChange(onVentChange);

  Zigbee.addEndpoint(&zbFan);
  Zigbee.addEndpoint(&zbSpeed);
  Zigbee.addEndpoint(&zbVent);

  // Starts the stack; joining the network carries on in the background.
  zigbeeStarted = Zigbee.begin();
  if (zigbeeStarted) {
    Serial.println("Zigbee started, joining network in the background");
  } else {
    Serial.println("Zigbee failed to start; running without it");
  }
}

// Report the fan's actual state to the coordinator: only endpoints that differ,
// or all of them if `force` (right after joining).
static void reportState(bool force) {
  reportingTask = xTaskGetCurrentTaskHandle();
  if (force || zbFan.getLightState() != applied.on) zbFan.setLight(applied.on);
  if (force || zbSpeed.getLightState() != applied.fast) zbSpeed.setLight(applied.fast);
  if (force || zbVent.getLightState() != applied.ventMode) zbVent.setLight(applied.ventMode);
  reportingTask = nullptr;
}

// ---- Buzzer ----

static void startupChirp() {
  // tone() queues each note, so this plays as a rising sweep of about 1 s.
  for (int freq = 3200; freq < 5200; freq += 10) {
    tone(PIN_BUZZER, freq, 5);
  }
  noTone(PIN_BUZZER);
}

static void beep(unsigned int freq, unsigned long ms) {
  tone(PIN_BUZZER, freq, ms);
  noTone(PIN_BUZZER);
}

// ---- Button ----

static void onShortPress() {
  taskENTER_CRITICAL(&stateMux);
  if (requested.on) {
    requested.fast = !requested.fast;
  } else {
    requested.on = true;
  }
  bool fast = requested.fast;
  taskEXIT_CRITICAL(&stateMux);

  Serial.println("Button: speed toggled");
  beep(fast ? 4400 : 3300, 60);
}

static void factoryReset() {
  Serial.println("Button held: Zigbee factory reset and reboot");
  beep(2000, 400);
  delay(450);  // let the beep finish before the reboot cuts it off
  if (zigbeeStarted) {
    Zigbee.factoryReset();  // reboots
  }
  ESP.restart();
}

static void handleButton(uint32_t now) {
  static int lastReading = HIGH;
  static int stableLevel = HIGH;
  static uint32_t lastChange = 0;
  static uint32_t pressedAt = 0;

  int reading = digitalRead(PIN_BUTTON);
  if (reading != lastReading) {
    lastReading = reading;
    lastChange = now;
  }

  if (now - lastChange >= DEBOUNCE_MS && reading != stableLevel) {
    stableLevel = reading;
    if (stableLevel == LOW) {
      pressedAt = now;
    } else if (now - pressedAt < FACTORY_RESET_HOLD_MS) {
      onShortPress();
    }
  }

  if (stableLevel == LOW && now - pressedAt >= FACTORY_RESET_HOLD_MS) {
    factoryReset();
  }
}

// ---- Status LED ----

static void updateLed(uint32_t now, bool connected) {
  if (connected) {
    digitalWrite(LED_BUILTIN, LED_ON);
  } else {
    digitalWrite(LED_BUILTIN, ((now / LED_BLINK_MS) % 2) ? LED_ON : LED_OFF);
  }
}

// ---- Arduino ----

void setup() {
  Serial.begin(115200);

  pinMode(PIN_BUTTON, INPUT_PULLUP);
  pinMode(LED_BUILTIN, OUTPUT);
  digitalWrite(LED_BUILTIN, LED_OFF);

  ledcAttach(PIN_FAN_PWM, PWM_FREQ_HZ, PWM_RESOLUTION_BITS);
  ledcWrite(PIN_FAN_PWM, DUTY_STOP);

  // Start the fans straight away with the saved settings.
  loadState();
  requested = saved;
  applied = saved;
  lastDirectionChange = millis();
  writeFanOutput();

  startupChirp();
  startZigbee();
}

void loop() {
  uint32_t now = millis();

  handleButton(now);

  bool connected = zigbeeStarted && Zigbee.connected();

  // Apply new settings from Zigbee or the button, and report any the
  // coordinator doesn't know about yet (button presses, or the fan turning on
  // because the speed was set).
  FanState wanted = getRequested();
  if (wanted != applied) {
    applied = wanted;
    writeFanOutput();
    savePending = true;
    saveDueAt = now + SAVE_DELAY_MS;
    if (connected && wasConnected) {
      reportState(false);
    }
  }

  // Reverse direction every interval, except in ventilation mode.
  if (now - lastDirectionChange >= DIRECTION_INTERVAL_MS) {
    lastDirectionChange = now;
    if (!applied.ventMode) {
      forward = !forward;
      writeFanOutput();
    }
  }

  // Save settings once they've stopped changing, to spare the flash.
  if (savePending && (int32_t)(now - saveDueAt) >= 0) {
    savePending = false;
    if (applied != saved) {
      saveState(applied);
    }
  }

  // After joining or rejoining, tell the coordinator the fan's current state.
  if (connected && !wasConnected) {
    Serial.println("Connected to Zigbee network");
    reportState(true);
  } else if (!connected && wasConnected) {
    Serial.println("Disconnected from Zigbee network");
  }
  wasConnected = connected;

  updateLed(now, connected);

  delay(10);
}
