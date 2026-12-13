/*
  HexNode - one module of an interactive light wall
  Version 2 (20 Nov 2026): tested on ESP32 DevKit V1 boards with the CP2102 USB chip.
  CPU at 80 MHz + gentle radio start stop the brownout resets; touch sensitivity via 'sens' (default 60/30).
  Version 2.1 (24 Nov 2026): the touch direction (reading drops or rises) is learned from the first touch,
  so other chips/cores work without editing; 'cal' recalibrates.
  Version 2.3 (24 Nov 2026): core 4.0 bug - touchRead() returns 0 on the classic ESP32 (the core cannot
  map pins to touch channels on ESP-IDF 6.1). On core 4.x the sketch now starts the ESP-IDF touch driver
  itself. Tested on core 3.3.12 and 4.0.0. (2.2's register read is removed - it could not work there.)
  Version 3 (10 Dec 2026):
    * 7 wave patterns (ripple, split, comet, spiral, rainbow, sparkle, flash) + "cycle" and "random".
    * Wall settings (pattern, animation speed, travel speed, reach, brightness, idle look, colour step)
      are typed on ANY module's Serial Monitor (that module is the "master" for that change) and spread
      to the whole wall over ESP-NOW. Every module saves them; a module that was switched off catches up
      by itself from its neighbours' hello beacons.
    * Less radio traffic: shorter hello (10 instead of 18 bytes, every 1.5 s instead of 1 s), no forward
      at the edge of the wave's reach, and a forward copy is dropped when 3 neighbours already sent it.
    * Less CPU: rendering is integer-only with lookup tables, per-LED timing is worked out once per wave
      (not every frame), and the frame rate drops to 30 fps when nothing but the idle glow is showing.
    * Less flash: mDNS ("hexwall.local") is off by default (USE_MDNS) - the gateway prints its IP anyway.
  ---------------------------------------------------
  Hardware : ESP32 DevKit (classic), WS2812B ring x16, bare wire on a touch pin
  Core     : Arduino-ESP32 3.x or 4.x   (Boards Manager -> "esp32 by Espressif")
  Library  : Adafruit NeoPixel   (Library Manager)
  Board    : Tools -> Partition Scheme MUST have OTA (two app slots). With a ~1 MB sketch choose
             "Minimal SPIFFS (1.9MB APP with OTA/190KB SPIFFS)". "Default 4MB" has only 1.28 MB per slot.

  HOW IT WORKS
  * Every module broadcasts a small "hello" beacon about every 1.5 s (ESP-NOW, no router).
    From the beacons each module builds a neighbour table (id, position, signal strength).
  * A module is a LINKED neighbour if
        - both modules know their hex-grid position and are within MAX_LINK_HEX_DIST cells, or
        - (no positions set) the smoothed signal strength is stronger than NEIGHBOR_RSSI_MIN.
  * Touch (or hand-wave) -> the module creates a WAVE packet carrying the pattern to play. Every module
    that receives a wave from a linked neighbour plays it, adds the hex distance travelled, and forwards
    it once. Duplicates are dropped via (origin, sequence). A module at distance d starts its ripple
    d * hop ms after the touch, so the ripple expands across the wall like a real wave.
  * With grid positions the light enters the ring from the side facing the touched module.

  WALL SETTINGS (type on any module, they spread to all of them and are saved)
      pat                 list the patterns and show the current one
      pat comet           play this pattern on every touch (ripple split comet spiral rainbow sparkle flash)
      pat cycle | random  next pattern on every touch / a random one (holding the wire steps through them)
      speed 150           animation speed in %  (10-400; 200 = twice as fast, 50 = half speed)
      hop 80              travel speed: ms for the wave to move one cell (0-2000; lower = faster)
      reach 6             how many cells a wave travels (1-30)
      bright 40           LED brightness (0-255)
      idle glow           idle look: off | glow | rainbow
      huestep 7           colour change per cell (0-255)
      cfg                 show the settings;  "cfg push" resend them;  "cfg reset" back to defaults
      test [pattern]      fire a wave from this module (optionally with a given pattern)
  If two modules are changed at the same time, the later change (higher number) wins everywhere.

  OTA (firmware update) - how it works
  * Pick ONE module as the gateway and plug it into the PC. Open the Serial Monitor (115200):
        wifi MyRouter MyPassword    save the router login on THIS module only (flash)
        gw                          start a gateway session (see below)
        gw ap                       same, but with its own access point "HexWall-OTA" (no router needed)
        gw off                      end the session (restart)
        push [id|all] [force]       start an update from the serial monitor
  * "gw" scans for the router, finds its Wi-Fi channel, tells the other modules over ESP-NOW to move to
    that channel, then joins the router and serves a small web page. The serial monitor prints the
    address, user "hex" and a random 8-digit PIN for the session. If the router is not found or the
    connection fails, it falls back to its own access point (password = the PIN, page at 192.168.4.1).
  * The other modules NEVER scan for or join Wi-Fi and never receive the password. They only listen
    for the gateway's beacon, answer with a tiny status packet (version, progress) and, if offered a
    new firmware, pull it from the gateway in 192-byte chunks over ESP-NOW.
    If the gateway disappears for 20 s they return to the normal channel by themselves.
  * Workflow: (1) page -> upload the new "<sketch>.ino.bin" to the gateway (it flashes itself, restarts and
    resumes the session by itself). (2) page -> "Update all" (or "Update" on one row). The gateway
    serves the chunks straight from its own running flash slot, so nothing is stored in RAM or a second
    place, and a module that overhears a chunk meant for another one uses it too (lock-step sharing).
  * The session closes by itself after 15 minutes without activity.
  * Bump FW_VERSION for every build: "Update all" skips modules that already report the same version.

  SETTING THE GRID POSITION (same sketch on every module)
  Axial hex coordinates (q = column, r = row), pointy-top layout:

            row 0:      (0,0)  (1,0)  (2,0)  (3,0)
            row 1:   (-1,1)  (0,1)  (1,1)  (2,1)  (3,1)
            row 2:      (-1,2) (0,2)  (1,2)  (2,2)

  Odd rows are shifted half a module to the right. Open the Serial Monitor (115200) and type:
      pos 2 1     set position q=2 r=1 (saved to flash)
      pos auto    forget position, use signal strength to find neighbours
      dbg         toggle live touch readings (use this to choose a sensitivity)
      sens 30     touch threshold: % change that counts as a touch (higher = less sensitive);
                  release at half of it. "sens 30 12" sets both. "sens" alone shows them (saved to flash)
      cal         recalibrate the touch baseline (hands off) and re-learn the touch direction
      info        print core version, flash/OTA slot use, touch settings, id, position, radio counters
                  and the neighbour table
*/

#include <Arduino.h>
#include <esp32-hal-touch-ng.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Update.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <Preferences.h>
#include <Adafruit_NeoPixel.h>
#include <math.h>
#include <esp_idf_version.h>
#include <string.h>
#include <ctype.h>
#include "soc/soc.h"
#include "soc/rtc_cntl_reg.h"
#if defined(CONFIG_IDF_TARGET_ESP32) && ESP_ARDUINO_VERSION_MAJOR >= 4
#include "driver/touch_sens.h"              // core 4.x workaround, see TOUCH_DIRECT below
#include "hal/touch_sensor_periph.h"
#endif

// ============================ USER SETTINGS ============================
#define FW_VERSION "3.0.0"      // max 11 characters. Change it for every build you want to roll out.

// mDNS lets you open http://hexwall.local during a gateway session. It costs flash; the gateway prints
// its IP address anyway. 1 = on.
#ifndef USE_MDNS
#define USE_MDNS 0
#endif
#if USE_MDNS
#include <ESPmDNS.h>
#endif

// Brownout detector: 0 = on (normal). 1 = off, only for boards whose 3.3 V supply dips when the
// radio starts and reset in a loop with "Brownout detector was triggered" (seen on some CP2102
// DevKit V1 boards). A real power failure is then not caught; fix the supply where you can.
#ifndef DISABLE_BROWNOUT
#define DISABLE_BROWNOUT 0
#endif
// Gentle radio start: LEDs off and short pauses while the radio powers up, and an optional lower
// CPU clock (80 MHz instead of 240) to cut the total current. Helps boards with a weak 3.3 V supply.
#ifndef GENTLE_RADIO_START
#define GENTLE_RADIO_START 1
#endif
#ifndef CPU_MHZ
#define CPU_MHZ 80                    // 80 keeps weak boards from browning out when the radio starts
                                      // (fixed the CP2102 DevKit V1); 240 = ESP32 default. LEDs use the RMT.
#endif
#define LED_PIN          15     // D13: data to ring DIN (through 330 ohm), next to GND and VIN on the header
#define NUM_LEDS         16
#define TOUCH_PIN        13      // T0 on classic ESP32

constexpr int8_t  POS_UNKNOWN        = 127;
constexpr int8_t  DEFAULT_Q          = POS_UNKNOWN;  // used until you type "pos q r"
constexpr int8_t  DEFAULT_R          = POS_UNKNOWN;
constexpr int     MAX_LINK_HEX_DIST  = 2;     // 1 = strict neighbours; 2 = can hop over a missing module
constexpr int     NEIGHBOR_RSSI_MIN  = -85;   // dBm, only used when positions are unknown (was -55; -85 so the nodes find each other)
constexpr int8_t  TX_POWER_QDBM      = 20;    // 20 = 5 dBm (units of 0.25 dBm); lower = better RSSI separation

constexpr uint8_t ESPNOW_CHANNEL     = 1;     // normal channel of the wall
constexpr uint32_t HELLO_MS          = 1500;  // + up to 300 ms random jitter
constexpr uint32_t NEIGHBOR_TIMEOUT  = 6000;  // a neighbour is forgotten after ~4 missed hellos

constexpr float   TOUCH_ON_PCT       = 60.0f; // default % change from baseline that counts as touch / hand nearby
constexpr float   TOUCH_OFF_PCT      = 30.0f; // default release level ("sens" command overrides both, saved to flash)
constexpr uint32_t TOUCH_COOLDOWN_MS = 250;   // min time between two waves from one module
constexpr uint32_t HOLD_REPEAT_MS    = 900;   // while held, fire again this often

// Wall settings: these are only the defaults. Change them at run time with the serial commands
// (pat, speed, hop, reach, bright, idle, huestep); the wall shares and saves them.
constexpr uint8_t  DEF_PATTERN       = 0;     // 0 = ripple (see PAT_NAMES), 254 = cycle, 255 = random
constexpr uint16_t DEF_SPEED_PCT     = 100;   // animation speed
constexpr uint16_t DEF_HOP_MS        = 150;   // time for the wave to cross one cell
constexpr uint8_t  DEF_REACH         = 12;    // how far (in hex cells) a wave travels
constexpr uint8_t  DEF_BRIGHTNESS    = 30;    // 0-255, keeps a USB power bank happy
constexpr uint8_t  DEF_IDLE          = 1;     // 0 off, 1 glow, 2 rainbow
constexpr uint8_t  DEF_HUE_STEP      = 7;     // colour drift per cell

constexpr uint16_t SWEEP_MS          = 100;   // time for a ripple to cross one ring at 100 % speed
constexpr uint16_t PULSE_MS          = 650;   // lifetime of a light pulse on one LED at 100 % speed
constexpr float    ATTACK_FRAC       = 35.0f / 650.0f;   // rise time as part of the pulse
constexpr float   RING_ROTATION_DEG  = 0.0f;  // angle of LED 0 clockwise from "up"
constexpr bool    RING_CLOCKWISE     = true;  // direction of increasing LED index seen from the front
constexpr uint8_t DUP_SUPPRESS       = 3;     // skip our forward if this many neighbours already sent it

// ---- OTA settings ----
constexpr uint8_t  WALL_ID           = 1;     // change if two walls are within radio range of each other
constexpr uint8_t  OTA_CHUNK         = 192;   // payload bytes per ESP-NOW chunk (header 19 + 192 <= 250)
constexpr uint32_t OTA_REQ_TIMEOUT_MS= 90;    // re-request a chunk after this long
constexpr uint16_t OTA_MAX_RETRIES   = 120;   // consecutive timeouts before giving up (~11 s)
constexpr uint32_t GW_BEACON_MS      = 2000;  // gateway "I am here" beacon
constexpr uint32_t GW_LOST_MS        = 20000; // modules go back to the normal channel after this silence
constexpr uint32_t GW_IDLE_MS        = 15UL * 60UL * 1000UL;  // gateway session closes after this idle time
constexpr int8_t   GW_TX_POWER_QDBM  = 52;    // 13 dBm for the gateway during a session (needs to reach the router)
// =======================================================================

constexpr uint8_t MAGIC = 0xA7;
// Types 1 and 2 were the 2.4.0 hello/wave. They are no longer used, so mixed 2.4/2.5 walls (during an
// update) don't misread each other. 3-7 are the OTA packets and must stay as they are.
enum : uint8_t { PKT_GW = 3, PKT_STATUS = 4, PKT_OFFER = 5, PKT_REQ = 6, PKT_CHUNK = 7,
                 PKT_HELLO = 8, PKT_WAVE = 9, PKT_CFG = 10 };
enum : uint8_t { ST_IDLE = 0, ST_UPDATING = 1, ST_DONE = 2, ST_FAILED = 3 };

enum : uint8_t { PAT_RIPPLE, PAT_SPLIT, PAT_COMET, PAT_SPIRAL, PAT_RAINBOW, PAT_SPARKLE, PAT_FLASH, NUM_PATS };
constexpr uint8_t PAT_CYCLE = 254, PAT_RANDOM = 255;
static const char *const PAT_NAMES[NUM_PATS] = {"ripple", "split", "comet", "spiral", "rainbow", "sparkle", "flash"};
static const char *const PAT_INFO[NUM_PATS] = {
  "light sweeps across the ring in the travel direction",
  "starts on the side facing the touch, runs both ways round, meets opposite",
  "one bright dot with a tail runs once round the ring",
  "the ring fills round; neighbouring rings turn opposite ways like gears",
  "a rainbow sweeps across the ring",
  "random LEDs twinkle in the wave colour",
  "the whole ring flashes at once (sharp, fast)"};
static const char *const IDLE_NAMES[3] = {"off", "glow", "rainbow"};

#define UL(x) ((unsigned long)(x))

// ---- light-wall packets (all broadcast) ----
struct __attribute__((packed)) Hdr {          // 8 bytes, common to hello / wave / cfg
  uint8_t  magic, type;
  uint32_t sender;
  int8_t   q, r;              // sender position
};
struct __attribute__((packed)) HelloPkt { Hdr h; uint16_t cfgSeq; };             // 10 bytes
struct __attribute__((packed)) WavePkt {                                          // 19 bytes
  Hdr      h;
  uint32_t origin;            // module that was touched
  int8_t   oq, orr;           // its position
  uint16_t seq;
  uint8_t  dist;              // accumulated hex distance from origin
  uint8_t  hue;               // base hue chosen by the origin
  uint8_t  pat;               // pattern chosen by the origin
};
struct __attribute__((packed)) Cfg {          // wall settings, 11 bytes
  uint16_t seq;               // version number of the settings; higher wins
  uint16_t hopMs, speed;
  uint8_t  pat, reach, bright, idle, hueStep;
};
struct __attribute__((packed)) CfgPkt { Hdr h; uint32_t from; Cfg c; };           // 23 bytes
struct __attribute__((packed)) CfgStore { Cfg c; uint32_t from; };                // what goes to flash

// OTA packets: header (19 bytes) + up to OTA_CHUNK bytes of data
struct __attribute__((packed)) OtaHdr {
  uint8_t  magic, type, wall;
  uint32_t sender, target;    // target 0 = everybody
  uint32_t a, b;              // meaning depends on type (see below)
};
struct __attribute__((packed)) OtaMsg { OtaHdr h; uint8_t data[OTA_CHUNK]; };
// PKT_GW     gateway -> all   : a = radio channel
// PKT_STATUS node -> gateway  : data = StatusData
// PKT_OFFER  gateway -> all   : a = image size, b = image CRC32, data = ver[12] + force flag
// PKT_REQ    node -> gateway  : target = gateway, a = chunk index
// PKT_CHUNK  gateway -> all   : a = chunk index, data = bytes (any module waiting for that index uses it)
struct __attribute__((packed)) StatusData {
  int8_t   q, r;
  uint8_t  state, prog, err;  // err: last failed update (0 = none)
  uint32_t upSec;
  char     ver[12];
};

struct RxItem { uint8_t len; int8_t rssi; uint8_t buf[sizeof(OtaMsg)]; };

struct Neighbor {
  uint32_t id, lastSeen;
  int16_t  rssi16;            // smoothed RSSI x16 (integer)
  int8_t   q, r;
  bool     used;
};

struct Wave {
  uint32_t start;             // ms when the pulse starts at this module
  uint32_t inv;               // (ENV_N << 16) / pulse: turns time into a table index without dividing
  uint16_t pulse, sweep, life;// ms, fixed when the wave is created (a settings change mid-wave is ignored)
  uint8_t  hue, gain, flags;
  uint8_t  r, g, b;
  bool     active;
  uint8_t  d[NUM_LEDS];       // start delay of each LED as a part of 'sweep' (0-255), worked out once
};
enum : uint8_t { WF_SELF = 1, WF_WHITE = 2, WF_RAINBOW = 4 };

struct TxSlot {               // delayed broadcast; key (kind, origin, seq) lets duplicates cancel it
  uint32_t at, origin;
  uint16_t seq;
  uint8_t  kind, len, dups;
  bool     used;
  uint8_t  buf[sizeof(CfgPkt)];
};
struct Seen   { uint32_t origin; uint16_t seq; };

struct Fleet {                // gateway's view of the other modules
  bool     used;
  uint32_t id, last;
  int8_t   q, r, rssi;
  uint8_t  state, prog, err;
  uint32_t upSec;
  char     ver[12];
};

constexpr int MAX_NEIGHBORS = 16;
constexpr int MAX_WAVES     = 10;
constexpr int TX_SLOTS      = 16;
constexpr int SEEN_SLOTS    = 32;
constexpr int MAX_FLEET     = 24;
constexpr int ENV_N         = 128;            // pulse shape table size

Adafruit_NeoPixel ring(NUM_LEDS, LED_PIN, NEO_GRB + NEO_KHZ800);
Preferences prefs;
QueueHandle_t rxQueue;

Neighbor nbrs[MAX_NEIGHBORS];
Wave     waves[MAX_WAVES];
TxSlot   txq[TX_SLOTS];
Seen     seen[SEEN_SLOTS];
uint8_t  seenHead = 0;

uint32_t myId;
int8_t   myQ = POS_UNKNOWN, myR = POS_UNKNOWN;
bool     myPosKnown = false;
uint16_t mySeq;
uint8_t  patCycle = 0;

float   ledX[NUM_LEDS], ledY[NUM_LEDS];      // LED directions, only used when a wave is created
uint8_t envLut[ENV_N];                       // pulse shape: fast rise, squared fall (0-255)
int8_t  sinLut[256];                         // one sine period, -127..127

// wall settings
Cfg      cfg;
uint32_t cfgFrom = 0;                        // module that made the current settings
uint32_t cfgSaveAt = 0, cfgPushAt = 0, lastCfgPush = 0;

// radio counters (shown by "info")
uint32_t txSent = 0, txSkipped = 0;

// touch
float    baseline = 0, smoothed = 0;
bool     touched = false, dbg = false;
uint8_t  onCount = 0;
float    touchOnPct = TOUCH_ON_PCT, touchOffPct = TOUCH_OFF_PCT;   // set with "sens", kept in flash
uint32_t lastFire = 0, lastTouchSample = 0, lastDbg = 0;
// Which way the reading moves on a touch depends on the chip (classic ESP32 drops, S2/S3 rise).
// So the direction is learned at run time: the change is measured both ways and
// the first clear touch (>= touchOnPct in one direction) locks the direction in.
// touchDir: -1 = drops when touched, +1 = rises, 0 = not known yet (both directions count).
int8_t   touchDir = 0;
uint32_t lastCal = 0;

// OTA state (module side)
uint8_t  curChannel = ESPNOW_CHANNEL;
uint32_t lastGw = 0, gwId = 0, statusDue = 0, lastStatusTx = 0;
uint8_t  updState = ST_IDLE, updErr = 0;
uint32_t updSize = 0, updCrcWant = 0, updCrc = 0xFFFFFFFF, updNext = 0, updGw = 0, updLastReq = 0, updFailAt = 0;
uint16_t updRetries = 0;

// OTA state (gateway side)
bool       gwActive = false;
WebServer *web = nullptr;
char       gwPin[12];
uint32_t   lastHttp = 0, lastBeacon = 0, lastOffer = 0, pushUntil = 0, pushTarget = 0;
bool       pushForce = false;
uint32_t   imgSize = 0, imgCrc = 0, lastServed = 0xFFFFFFFF, lastServedAt = 0;
const esp_partition_t *runPart = nullptr, *nextPart = nullptr;
Fleet      fleet[MAX_FLEET];

// Core 4.0 bug (classic ESP32): ESP-IDF 6.1 dropped SOC_TOUCH_SENSOR_NUM, and the core's
// digitalPinToTouchChannel() (esp32-hal-gpio.c) was not updated, so it says "Touch sensor not available
// on this chip" and touchRead() returns 0 for every pin without starting the sensor.
// Workaround: on core 4.x the sketch starts the ESP-IDF touch driver itself and reads the raw count.
// Core 3.x keeps using touchRead().
#if defined(CONFIG_IDF_TARGET_ESP32) && ESP_ARDUINO_VERSION_MAJOR >= 4
#define TOUCH_DIRECT 1
#else
#define TOUCH_DIRECT 0
#endif

#if TOUCH_DIRECT
static touch_sensor_handle_t  touchSens = NULL;
static touch_channel_handle_t touchChan = NULL;
static bool touchDirectFailed = false;

static bool touchDirectStart() {
  int ch = -1;
  for (int i = 0; i < 10; i++) if (touch_sensor_channel_io_map[i] == TOUCH_PIN) ch = i;
  if (ch < 0) { Serial.printf("Touch: GPIO%d is not a touch pin\n", TOUCH_PIN); return false; }
  touch_sensor_sample_config_t sc[1] = {TOUCH_SENSOR_V1_DEFAULT_SAMPLE_CONFIG(5.0f, TOUCH_VOLT_LIM_L_0V5, TOUCH_VOLT_LIM_H_1V7)};
  touch_sensor_config_t cfgT = TOUCH_SENSOR_DEFAULT_BASIC_CONFIG(1, sc);
  cfgT.meas_interval_us = 32.0f;                      // same timing the Arduino core uses
  touch_channel_config_t cc = {};
  cc.abs_active_thresh[0] = 1000;                     // unused here (no interrupts), must be set
  cc.charge_speed = TOUCH_CHARGE_SPEED_7;
  cc.init_charge_volt = TOUCH_INIT_CHARGE_VOLT_DEFAULT;
  cc.group = TOUCH_CHAN_TRIG_GROUP_BOTH;
  esp_err_t e = touch_sensor_new_controller(&cfgT, &touchSens);
  if (e == ESP_OK) e = touch_sensor_new_channel(touchSens, ch, &cc, &touchChan);
  if (e == ESP_OK) e = touch_sensor_enable(touchSens);
  if (e == ESP_OK) e = touch_sensor_start_continuous_scanning(touchSens);
  if (e != ESP_OK) { Serial.printf("Touch: ESP-IDF touch driver failed to start (%s)\n", esp_err_to_name(e)); return false; }
  Serial.printf("Touch: core 4.x - ESP-IDF touch driver started directly on GPIO%d (channel T%d)\n", TOUCH_PIN, ch);
  delay(20);                                          // let the first measurements land
  return true;
}
#endif

static uint32_t readTouch() {
#if TOUCH_DIRECT
  if (!touchChan) {
    if (touchDirectFailed) return 0;
    if (!touchDirectStart()) { touchDirectFailed = true; return 0; }
  }
  uint32_t v = 0;
  touch_channel_read_data(touchChan, TOUCH_CHAN_DATA_TYPE_RAW, &v);
  return v;
#else
  return touchRead(TOUCH_PIN);
#endif
}

uint32_t lastFrame = 0, lastStatus = 0, statusUntil = 0;
int      lastLinked = -1, statusCount = 0;
char     cmdBuf[128];
uint8_t  cmdLen = 0;

const uint8_t BCAST[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

static bool render(uint32_t now);   // defined below, the OTA code uses it to show progress
static void cfgFlush();             // saves pending settings before a restart

// ------------------------------ helpers ------------------------------
static inline uint32_t rnd(uint32_t n) { return esp_random() % n; }

static int hexDist(int q1, int r1, int q2, int r2) {
  int dq = q1 - q2, dr = r1 - r2;
  return (abs(dq) + abs(dr) + abs(dq + dr)) / 2;
}

static void setPos(int q, int r) {
  myQ = (int8_t)q; myR = (int8_t)r;
  myPosKnown = (myQ != POS_UNKNOWN && myR != POS_UNKNOWN);
}

static void fillBase(Hdr &h, uint8_t type) {
  h.magic = MAGIC; h.type = type; h.sender = myId; h.q = myQ; h.r = myR;
}

static void sendNow(const void *p, uint8_t len) {
  esp_now_send(BCAST, (const uint8_t *)p, len);
  txSent++;
}

static void queueTx(const void *p, uint8_t len, uint32_t delayMs, uint8_t kind, uint32_t origin, uint16_t seq) {
  for (int i = 0; i < TX_SLOTS; i++) {
    TxSlot &s = txq[i];
    if (s.used) continue;
    s.used = true; s.at = millis() + delayMs;
    s.kind = kind; s.origin = origin; s.seq = seq; s.dups = 0; s.len = len;
    memcpy(s.buf, p, len);
    return;
  }
}

// a neighbour sent the same wave/settings we are about to send: count it; enough copies -> ours is not needed
static void noteDup(uint8_t kind, uint32_t origin, uint16_t seq) {
  for (int i = 0; i < TX_SLOTS; i++) {
    TxSlot &s = txq[i];
    if (s.used && s.kind == kind && s.origin == origin && s.seq == seq && s.dups < 255) s.dups++;
  }
}

static void pumpTx(uint32_t now) {
  for (int i = 0; i < TX_SLOTS; i++) {
    TxSlot &s = txq[i];
    if (!s.used || (int32_t)(now - s.at) < 0) continue;
    s.used = false;
    if (s.dups >= DUP_SUPPRESS) { txSkipped++; continue; }
    sendNow(s.buf, s.len);
  }
}

static bool seenBefore(uint32_t origin, uint16_t seq) {
  for (int i = 0; i < SEEN_SLOTS; i++)
    if (seen[i].origin == origin && seen[i].seq == seq) return true;
  return false;
}

static void markSeen(uint32_t origin, uint16_t seq) {
  seen[seenHead].origin = origin;
  seen[seenHead].seq = seq;
  seenHead = (seenHead + 1) % SEEN_SLOTS;
}

// --------------------------- neighbour table ---------------------------
static Neighbor *touchNeighbor(const Hdr &h, int8_t rssi, uint32_t now) {
  Neighbor *slot = nullptr;
  for (int i = 0; i < MAX_NEIGHBORS; i++) {
    if (nbrs[i].used && nbrs[i].id == h.sender) {
      slot = &nbrs[i];
      slot->rssi16 += (int16_t)((rssi * 16 - slot->rssi16) / 4);   // smoothing, like 0.75 old + 0.25 new
      break;
    }
  }
  if (!slot) {
    uint32_t oldest = 0xFFFFFFFF;
    for (int i = 0; i < MAX_NEIGHBORS; i++) {
      if (!nbrs[i].used) { slot = &nbrs[i]; break; }
      if (nbrs[i].lastSeen < oldest) { oldest = nbrs[i].lastSeen; slot = &nbrs[i]; }
    }
    slot->used = true;
    slot->id = h.sender;
    slot->rssi16 = rssi * 16;
  }
  slot->q = h.q; slot->r = h.r;
  slot->lastSeen = now;
  return slot;
}

static bool isLinked(const Neighbor &n) {
  if (myPosKnown && n.q != POS_UNKNOWN && n.r != POS_UNKNOWN)
    return hexDist(myQ, myR, n.q, n.r) <= MAX_LINK_HEX_DIST;
  return n.rssi16 >= NEIGHBOR_RSSI_MIN * 16;
}

static uint8_t stepCost(const Neighbor &n) {
  if (myPosKnown && n.q != POS_UNKNOWN && n.r != POS_UNKNOWN) {
    int d = hexDist(myQ, myR, n.q, n.r);
    return d < 1 ? 1 : d;
  }
  return 1;
}

static int countLinked(uint32_t now) {
  int c = 0;
  for (int i = 0; i < MAX_NEIGHBORS; i++) {
    if (!nbrs[i].used) continue;
    if (now - nbrs[i].lastSeen > NEIGHBOR_TIMEOUT) { nbrs[i].used = false; continue; }
    if (isLinked(nbrs[i])) c++;
  }
  return c;
}

// --------------------------- wall settings ---------------------------
static void cfgDefaults(Cfg &c) {
  c.seq = 0; c.hopMs = DEF_HOP_MS; c.speed = DEF_SPEED_PCT; c.pat = DEF_PATTERN; c.reach = DEF_REACH;
  c.bright = DEF_BRIGHTNESS; c.idle = DEF_IDLE; c.hueStep = DEF_HUE_STEP;
}

static void cfgClamp(Cfg &c) {             // a damaged or foreign packet can never put odd values in use
  if (c.speed < 10) c.speed = 10;
  if (c.speed > 400) c.speed = 400;
  if (c.hopMs > 2000) c.hopMs = 2000;
  if (c.reach < 1) c.reach = 1;
  if (c.reach > 30) c.reach = 30;
  if (c.idle > 2) c.idle = 1;
  if (c.pat >= NUM_PATS && c.pat != PAT_CYCLE && c.pat != PAT_RANDOM) c.pat = PAT_RIPPLE;
}

static const char *patName(uint8_t p) {
  return p < NUM_PATS ? PAT_NAMES[p] : p == PAT_CYCLE ? "cycle" : "random";
}

static void cfgPrint() {
  Serial.printf("Wall settings #%u (from %08lX): pattern %s | speed %u%% | hop %u ms | reach %u | bright %u | idle %s | huestep %u\n",
                cfg.seq, UL(cfgFrom), patName(cfg.pat), cfg.speed, cfg.hopMs, cfg.reach, cfg.bright,
                IDLE_NAMES[cfg.idle], cfg.hueStep);
}

static void cfgApply() {
  ring.setBrightness(cfg.bright);
  cfgSaveAt = millis() + 3000;              // save a few seconds later: typing several commands = one flash write
  if (!cfgSaveAt) cfgSaveAt = 1;
}

static void cfgFlush() {
  if (!cfgSaveAt) return;
  CfgStore s; s.c = cfg; s.from = cfgFrom;
  prefs.putBytes("cfg", &s, sizeof(s));
  cfgSaveAt = 0;
}

static void cfgLoad() {
  CfgStore s;
  if (prefs.getBytesLength("cfg") == sizeof(s) && prefs.getBytes("cfg", &s, sizeof(s)) == sizeof(s)) {
    cfg = s.c; cfgFrom = s.from;
  } else {
    cfgDefaults(cfg); cfgFrom = 0;
  }
  cfgClamp(cfg);
}

static void cfgBroadcast(uint32_t delayMs) {
  CfgPkt p;
  fillBase(p.h, PKT_CFG);
  p.from = cfgFrom; p.c = cfg;
  queueTx(&p, sizeof(p), delayMs, PKT_CFG, cfgFrom, cfg.seq);
}

// a setting was typed on THIS module: it becomes the master for this change and tells the wall
static void cfgLocalChange() {
  cfg.seq++;
  cfgFrom = myId;
  cfgClamp(cfg);
  cfgApply();
  cfgPushAt = 0;
  cfgBroadcast(0);
  cfgBroadcast(40 + rnd(40));               // second copy: broadcasts have no ACK (skipped if neighbours relay it)
  cfgPrint();
  Serial.println("  -> sent to the wall");
}

static void cfgScheduleReply(uint32_t now) {   // a neighbour has older settings: send ours (random delay, once)
  if (!cfgPushAt && now - lastCfgPush > 2000) { cfgPushAt = now + 30 + rnd(300); if (!cfgPushAt) cfgPushAt = 1; }
}

static void onCfg(const CfgPkt &p, uint32_t now) {
  int16_t diff = (int16_t)(p.c.seq - cfg.seq);          // wrap-safe "newer than"
  bool newer = diff > 0 || (diff == 0 && p.from > cfgFrom);   // same number from two masters: higher id wins
  if (newer) {
    Cfg c = p.c; cfgClamp(c);
    bool same = memcmp(&c, &cfg, sizeof(c)) == 0 && p.from == cfgFrom;
    cfg = c; cfgFrom = p.from;
    cfgPushAt = 0;
    if (!same) { cfgApply(); Serial.print("New "); cfgPrint(); }
    cfgBroadcast(5 + rnd(30));              // pass it on once (flood); skipped if 3 neighbours already did
  } else if (diff == 0 && p.from == cfgFrom) {
    noteDup(PKT_CFG, p.from, p.c.seq);      // somebody already sent what we were going to send
    cfgPushAt = 0;
  } else {
    cfgScheduleReply(now);                  // the sender is behind
  }
}

// ------------------------------- waves -------------------------------
static uint8_t choosePattern(int forced) {
  if (forced >= 0 && forced < NUM_PATS) return (uint8_t)forced;
  if (cfg.pat < NUM_PATS) return cfg.pat;
  if (cfg.pat == PAT_CYCLE) { uint8_t p = patCycle; patCycle = (patCycle + 1) % NUM_PATS; return p; }
  return (uint8_t)rnd(NUM_PATS);
}

static void spawnWave(int8_t oq, int8_t orow, uint8_t dist, uint8_t hue, uint8_t pat, bool self) {
  Wave *w = nullptr;
  for (int i = 0; i < MAX_WAVES; i++) if (!waves[i].active) { w = &waves[i]; break; }
  if (!w) {
    w = &waves[0];
    for (int i = 1; i < MAX_WAVES; i++) if ((int32_t)(waves[i].start - w->start) < 0) w = &waves[i];
  }
  // direction from this module towards the origin (pointy-top axial layout, y points down)
  float dx = 0, dy = 0;
  bool dir = false;
  if (!self && myPosKnown && oq != POS_UNKNOWN && orow != POS_UNKNOWN) {
    dx = 1.7320508f * ((oq - myQ) + (orow - myR) * 0.5f);
    dy = 1.5f * (orow - myR);
    float len = sqrtf(dx * dx + dy * dy);
    if (len > 0.01f) { dx /= len; dy /= len; dir = true; }
  }
  // the LED facing the origin is where ring patterns start; without positions it follows the colour
  int first = (hue * NUM_LEDS) >> 8;
  if (dir) {
    float best = -2.0f;
    for (int i = 0; i < NUM_LEDS; i++) {
      float dot = ledX[i] * dx + ledY[i] * dy;
      if (dot > best) { best = dot; first = i; }
    }
  }
  uint32_t P = (uint32_t)PULSE_MS * 100 / cfg.speed, S = (uint32_t)SWEEP_MS * 100 / cfg.speed;
  uint8_t flags = self ? WF_SELF : 0;
  bool backwards = (pat == PAT_SPIRAL) && (dist & 1);   // odd rings turn the other way
  switch (pat) {
    case PAT_SPLIT:   S *= 3; break;
    case PAT_COMET:   S *= 4; P /= 4; break;
    case PAT_SPIRAL:  S *= 3; break;
    case PAT_RAINBOW: P = P * 3 / 2; flags |= WF_RAINBOW; break;
    case PAT_SPARKLE: S *= 5; P /= 3; break;
    case PAT_FLASH:   P /= 2; flags |= WF_WHITE; break;
  }
  if (P < 40) P = 40;
  for (int i = 0; i < NUM_LEDS; i++) {
    int k = backwards ? first - i : i - first;          // position round the ring from the first LED
    k = ((k % NUM_LEDS) + NUM_LEDS) % NUM_LEDS;
    int d = 0;
    switch (pat) {
      case PAT_RIPPLE: case PAT_RAINBOW:
        if (dir) d = (int)((1.0f - (ledX[i] * dx + ledY[i] * dy)) * 127.5f);
        break;
      case PAT_SPLIT:   { int m = k < NUM_LEDS - k ? k : NUM_LEDS - k; d = m * 255 / (NUM_LEDS / 2); } break;
      case PAT_COMET: case PAT_SPIRAL: d = k * 255 / NUM_LEDS; break;
      case PAT_SPARKLE: d = esp_random() & 0xFF; break;
      default: break;                                   // flash: all at once
    }
    w->d[i] = (uint8_t)(d > 255 ? 255 : d);
  }
  int g = 255 - dist * 15;
  w->gain  = (uint8_t)(g < 64 ? 64 : g);
  w->hue   = hue;
  w->flags = flags;
  w->pulse = (uint16_t)P;
  w->sweep = (uint16_t)S;
  w->life  = (uint16_t)(S + P);
  w->inv   = ((uint32_t)ENV_N << 16) / P;
  uint32_t c = Adafruit_NeoPixel::ColorHSV((uint16_t)hue << 8, 255, 255);
  w->r = c >> 16; w->g = c >> 8; w->b = c;
  w->start = millis() + (uint32_t)dist * cfg.hopMs;
  w->active = true;
}

static void handleWave(const WavePkt &p, const Neighbor &from) {
  markSeen(p.origin, p.seq);
  uint16_t d = (uint16_t)p.dist + stepCost(from);
  if (d > cfg.reach) return;

  spawnWave(p.oq, p.orr, (uint8_t)d, (uint8_t)(p.hue + d * cfg.hueStep), p.pat < NUM_PATS ? p.pat : (uint8_t)PAT_RIPPLE, false);
  if (d >= cfg.reach) return;                // edge of the reach: nobody further would play it, so don't send

  WavePkt f = p;
  fillBase(f.h, PKT_WAVE);
  f.dist = (uint8_t)d;
  queueTx(&f, sizeof(f), 3 + rnd(9), PKT_WAVE, p.origin, p.seq);    // small random delay avoids collisions
  queueTx(&f, sizeof(f), 18 + rnd(12), PKT_WAVE, p.origin, p.seq);  // second copy: broadcasts have no ACK
}

static void triggerLocal(int forcedPat = -1) {
  WavePkt p;
  fillBase(p.h, PKT_WAVE);
  p.origin = myId;
  p.oq = myQ; p.orr = myR;
  p.seq = ++mySeq;
  p.dist = 0;
  p.hue = (uint8_t)(millis() >> 5);        // hue drifts over time, so a sweep of waves looks like a gradient
  p.pat = choosePattern(forcedPat);
  markSeen(p.origin, p.seq);
  spawnWave(myQ, myR, 0, p.hue, p.pat, true);
  sendNow(&p, sizeof(p));
  queueTx(&p, sizeof(p), 15 + rnd(10), PKT_WAVE, p.origin, p.seq);
}

// =============================== OTA ===============================
// (packet layout and behaviour unchanged from 2.4.0)
// ---- shared helpers ----
static uint32_t crc32Update(uint32_t crc, const uint8_t *d, size_t n) {   // plain CRC-32, start 0xFFFFFFFF, finish with ~
  static const uint32_t T[16] = {
    0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4, 0x4db26158, 0x5005713c,
    0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c, 0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c};
  while (n--) {
    crc ^= *d++;
    crc = T[crc & 0x0F] ^ (crc >> 4);
    crc = T[crc & 0x0F] ^ (crc >> 4);
  }
  return crc;
}

static void fillHdr(OtaHdr &h, uint8_t type, uint32_t target, uint32_t a, uint32_t b) {
  h.magic = MAGIC; h.type = type; h.wall = WALL_ID;
  h.sender = myId; h.target = target; h.a = a; h.b = b;
}

static void sendOta(OtaMsg &m, size_t dataLen) {
  esp_now_send(BCAST, (const uint8_t *)&m, sizeof(OtaHdr) + dataLen);
}

static void setChannel(uint8_t ch) {
  esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
  curChannel = ch;
  Serial.printf("Radio channel -> %u\n", ch);
}

// Size of the image in the running slot, found by walking the ESP image header (segments + checksum + SHA-256).
// 0 = could not work it out. If this were ever wrong the receiving module's CRC / image check fails safely.
static uint32_t runningImageSize() {
  const esp_partition_t *p = esp_ota_get_running_partition();
  uint8_t h[24];
  if (!p || esp_partition_read(p, 0, h, sizeof(h)) != ESP_OK || h[0] != 0xE9) return 0;
  uint8_t segs = h[1];
  bool hashAppended = h[23] != 0;
  uint32_t off = 24;
  for (uint8_t i = 0; i < segs; i++) {
    uint8_t sh[8];
    if (esp_partition_read(p, off, sh, 8) != ESP_OK) return 0;
    uint32_t len; memcpy(&len, sh + 4, 4);
    if (len > p->size) return 0;
    off += 8 + len;
  }
  off = (off + 16) & ~15u;                  // checksum byte sits at the end of the next 16-byte block
  if (hashAppended) off += 32;
  return off <= p->size ? off : 0;
}

static uint32_t imageCrc(uint32_t size) {
  uint8_t buf[256];
  uint32_t crc = 0xFFFFFFFF;
  for (uint32_t off = 0; off < size; off += sizeof(buf)) {
    uint32_t n = size - off; if (n > sizeof(buf)) n = sizeof(buf);
    if (esp_partition_read(runPart, off, buf, n) != ESP_OK) return 0;
    crc = crc32Update(crc, buf, n);
    if ((off & 0xFFFF) == 0) delay(0);
  }
  return ~crc;
}

// ---- module side: receive a firmware ----
static uint8_t updProgress() {
  if (!updSize) return 0;
  uint32_t done = updNext * (uint32_t)OTA_CHUNK;
  if (done > updSize) done = updSize;
  return (uint8_t)((uint64_t)done * 100 / updSize);
}

static void sendStatus() {
  OtaMsg m;
  fillHdr(m.h, PKT_STATUS, gwId, 0, 0);
  StatusData sd;
  memset(&sd, 0, sizeof(sd));
  sd.q = myQ; sd.r = myR;
  sd.state = updState; sd.prog = updProgress(); sd.err = updErr;
  sd.upSec = millis() / 1000;
  strncpy(sd.ver, FW_VERSION, sizeof(sd.ver) - 1);
  memcpy(m.data, &sd, sizeof(sd));
  sendOta(m, sizeof(sd));
  lastStatusTx = millis();
}

static void sendReq() {
  OtaMsg m;
  fillHdr(m.h, PKT_REQ, updGw, updNext, 0);
  sendOta(m, 0);
  updLastReq = millis();
}

static void updFail(uint8_t e) {          // 1 no slot/too big, 2 timeout, 3 CRC, 4 image rejected, 5 flash write, 6 bad offer
  Update.abort();
  updState = ST_FAILED; updErr = e; updFailAt = millis();
  sendStatus();
  Serial.printf("OTA failed (error %u)\n", e);
}

static void updBegin(uint32_t gw, uint32_t size, uint32_t crc) {
  updGw = gw; updSize = size; updCrcWant = crc; updCrc = 0xFFFFFFFF;
  updNext = 0; updRetries = 0; updErr = 0;
  updState = ST_UPDATING;                  // LEDs switch to the progress ring
  Serial.printf("OTA: %lu bytes from gateway %08lX\n", UL(size), UL(gw));
  render(millis());
  if (size < 4096 || size > 0x300000) { updFail(6); return; }
  if (!Update.begin(size)) { updFail(1); return; }   // erases the slot: takes a second or two
  sendReq();
}

static void updOnChunk(const OtaMsg &m, int dataLen) {
  if (updState != ST_UPDATING || m.h.sender != updGw || m.h.a != updNext) return;
  uint32_t off = updNext * (uint32_t)OTA_CHUNK;
  uint32_t want = updSize - off; if (want > OTA_CHUNK) want = OTA_CHUNK;
  if ((uint32_t)dataLen != want) return;
  if (Update.write((uint8_t *)m.data, want) != want) { updFail(5); return; }
  updCrc = crc32Update(updCrc, m.data, want);
  updNext++; updRetries = 0;
  if (off + want >= updSize) {
    if (~updCrc != updCrcWant) { updFail(3); return; }
    if (!Update.end(true)) { updFail(4); return; }
    updState = ST_DONE; updErr = 0;
    if (curChannel != ESPNOW_CHANNEL) prefs.putUChar("ch", curChannel);   // come back up on the gateway's channel
    cfgFlush();
    for (int i = 0; i < 3; i++) { sendStatus(); delay(120); }
    Serial.println("OTA done - rebooting");
    delay(50);
    ESP.restart();
  } else {
    sendReq();
  }
}

static void onOffer(const OtaMsg &m) {
  if (gwActive || updState != ST_IDLE) return;
  if (m.h.target != 0 && m.h.target != myId) return;
  bool force = m.data[12] != 0;
  if (m.h.target == 0 && !force && strncmp((const char *)m.data, FW_VERSION, 11) == 0) return;   // already current
  updBegin(m.h.sender, m.h.a, m.h.b);
}

static void onGwBeacon(const OtaHdr &h, uint32_t now) {
  lastGw = now; gwId = h.sender;
  uint8_t ch = (uint8_t)h.a;
  if (ch >= 1 && ch <= 13 && ch != curChannel) setChannel(ch);
  if (!statusDue && now - lastStatusTx > 3000) statusDue = now + 20 + rnd(800);   // jitter: no pile-up
}

// ---- gateway side ----
static void gwBeacon(uint8_t ch) {
  OtaMsg m;
  fillHdr(m.h, PKT_GW, 0, ch, 0);
  sendOta(m, 0);
}

static void sendOffer() {
  OtaMsg m;
  fillHdr(m.h, PKT_OFFER, pushTarget, imgSize, imgCrc);
  memset(m.data, 0, 13);
  strncpy((char *)m.data, FW_VERSION, 11);
  m.data[12] = pushForce ? 1 : 0;
  sendOta(m, 13);
}

static bool gwPush(uint32_t target, bool force) {
  if (!gwActive || !imgSize) return false;
  pushTarget = target; pushForce = force;
  pushUntil = millis() + 12000;            // the offer is repeated for 12 s so nobody misses it
  lastOffer = 0;
  return true;
}

static void gwServe(const OtaHdr &h, uint32_t now) {
  if (!gwActive || h.target != myId || !imgSize) return;
  uint32_t idx = h.a, off = idx * (uint32_t)OTA_CHUNK;
  if (off >= imgSize) return;
  if (idx == lastServed && now - lastServedAt < 25) return;   // the broadcast was just sent; everybody overheard it
  uint32_t n = imgSize - off; if (n > OTA_CHUNK) n = OTA_CHUNK;
  OtaMsg m;
  fillHdr(m.h, PKT_CHUNK, 0, idx, 0);
  if (esp_partition_read(runPart, off, m.data, n) != ESP_OK) return;
  sendOta(m, n);
  lastServed = idx; lastServedAt = now;
}

static void gwOnStatus(const OtaMsg &m, int8_t rssi, uint32_t now) {
  StatusData sd;
  memcpy(&sd, m.data, sizeof(sd));
  Fleet *f = nullptr, *freeSlot = nullptr, *oldest = &fleet[0];
  for (int i = 0; i < MAX_FLEET; i++) {
    if (fleet[i].used && fleet[i].id == m.h.sender) { f = &fleet[i]; break; }
    if (!fleet[i].used && !freeSlot) freeSlot = &fleet[i];
    if (fleet[i].last < oldest->last) oldest = &fleet[i];
  }
  if (!f) f = freeSlot ? freeSlot : oldest;
  f->used = true; f->id = m.h.sender; f->last = now;
  f->q = sd.q; f->r = sd.r; f->rssi = rssi;
  f->state = sd.state; f->prog = sd.prog; f->err = sd.err; f->upSec = sd.upSec;
  memcpy(f->ver, sd.ver, sizeof(f->ver)); f->ver[11] = 0;
}

static void handleOta(const RxItem &it) {
  if (it.len < sizeof(OtaHdr)) return;
  const OtaMsg &m = *(const OtaMsg *)it.buf;
  if (m.h.wall != WALL_ID || m.h.sender == myId) return;
  uint32_t now = millis();
  int dl = (int)it.len - (int)sizeof(OtaHdr);
  switch (m.h.type) {
    case PKT_GW:     if (!gwActive) onGwBeacon(m.h, now); break;
    case PKT_OFFER:  if (dl >= 13) onOffer(m); break;
    case PKT_CHUNK:  updOnChunk(m, dl); break;
    case PKT_REQ:    gwServe(m.h, now); break;
    case PKT_STATUS: if (gwActive && dl >= (int)sizeof(StatusData)) gwOnStatus(m, it.rssi, now); break;
  }
}

// ---- gateway web page ----
static const char PAGE[] PROGMEM = R"HTML(<!doctype html><meta name=viewport content="width=device-width,initial-scale=1"><title>HexWall</title>
<style>body{font:14px system-ui;margin:12px;max-width:780px}table{width:100%;border-collapse:collapse}td,th{padding:5px 6px;border-bottom:1px solid #8884;text-align:left}.off{opacity:.45}progress{width:80px}button{padding:3px 9px}</style>
<h3>HexWall <small id=g></small></h3>
<table><thead><tr><th>ID<th>Pos<th>Firmware<th>State<th>RSSI<th>Seen<th></thead><tbody id=t></tbody></table>
<p><button onclick="push('all',0)">Update all (different version)</button> <button onclick="push('all',1)">Force all</button> <span id=m></span></p>
<h4>1. Upload new firmware to this gateway</h4>
<p>Use the <b>.ino.bin</b> file (Sketch &rarr; Export Compiled Binary), not the bootloader/merged one. The gateway flashes itself, restarts and keeps the session.</p>
<input type=file id=fi accept=.bin> <button onclick=up()>Upload</button> <progress id=p value=0 max=100 hidden></progress> <span id=u></span>
<script>
const $=i=>document.getElementById(i),
E=['','no OTA slot / image too big','timeout','CRC mismatch','image rejected','flash write failed','bad offer'],
S=['idle','updating','done','failed'];
async function load(){try{const d=await(await fetch('/api/nodes')).json();
$('g').textContent='gateway '+d.self+' | running '+d.ver+' | image '+(d.img>>10)+' KB';
$('t').innerHTML=d.nodes.map(n=>{const off=n.age>10000&&!n.gw,
st=n.gw?'gateway':off?'offline':n.st==1?'<progress max=100 value='+n.p+'></progress> '+n.p+'%':S[n.st]+(n.e?' (last update failed: '+E[n.e]+')':'');
return '<tr class="'+(off?'off':'')+'"><td>'+n.id+'<td>'+(n.q==127?'-':n.q+','+n.r)+'<td>'+n.v+'<td>'+st+'<td>'+(n.gw?'':n.rssi)+'<td>'+(n.gw?'':(n.age/1000|0)+'s')+'<td>'+(n.gw?'':'<button onclick="push(\''+n.id+'\',1)">Update</button>')}).join('')}catch(e){}}
function push(id,f){fetch('/api/push?id='+id+'&force='+f,{method:'POST'}).then(r=>r.json()).then(j=>$('m').textContent=j.msg)}
function up(){const f=$('fi').files[0];if(!f)return;const x=new XMLHttpRequest(),fd=new FormData();$('p').hidden=0;
x.upload.onprogress=e=>$('p').value=e.loaded/e.total*100;
x.onload=()=>$('u').textContent=x.responseText;
x.onerror=()=>$('u').textContent='connection lost - normal after a good upload (gateway restarts)';
x.open('POST','/api/upload');fd.append('fw',f);x.send(fd)}
setInterval(load,2000);load()
</script>)HTML";

static bool authOk() {
  if (web->authenticate("hex", gwPin)) return true;
  web->requestAuthentication();
  return false;
}

static void jsonNode(String &j, uint32_t id, int q, int r, int st, int p, int e, int rssi, uint32_t up,
                     const char *v, uint32_t age, bool gw) {
  char b[200];
  snprintf(b, sizeof(b),
           "%s{\"id\":\"%08lX\",\"q\":%d,\"r\":%d,\"st\":%d,\"p\":%d,\"e\":%d,\"rssi\":%d,\"up\":%lu,\"v\":\"%s\",\"age\":%lu,\"gw\":%d}",
           j.endsWith("[") ? "" : ",", UL(id), q, r, st, p, e, rssi, UL(up), v, UL(age), gw ? 1 : 0);
  j += b;
}

static void httpRoot() {
  if (!authOk()) return;
  lastHttp = millis();
  web->send_P(200, "text/html", PAGE);
}

static void httpNodes() {
  if (!authOk()) return;
  uint32_t now = millis();
  lastHttp = now;
  char b[100];
  snprintf(b, sizeof(b), "{\"self\":\"%08lX\",\"ver\":\"%s\",\"img\":%lu,\"nodes\":[", UL(myId), FW_VERSION, UL(imgSize));
  String j(b);
  j.reserve(2400);
  jsonNode(j, myId, myQ, myR, updState, 0, 0, 0, now / 1000, FW_VERSION, 0, true);
  for (int i = 0; i < MAX_FLEET; i++) {
    if (!fleet[i].used) continue;
    const Fleet &f = fleet[i];
    jsonNode(j, f.id, f.q, f.r, f.state, f.prog, f.err, f.rssi, f.upSec, f.ver, now - f.last, false);
  }
  j += "]}";
  web->send(200, "application/json", j);
}

static void httpPush() {
  if (!authOk()) return;
  lastHttp = millis();
  String id = web->arg("id");
  bool force = web->arg("force") == "1";
  uint32_t t = (id == "all") ? 0 : (uint32_t)strtoul(id.c_str(), nullptr, 16);
  const char *msg;
  if (id != "all" && t == 0)               msg = "bad id";
  else if (!imgSize)                       msg = "gateway cannot read its own image";
  else if (nextPart && imgSize > nextPart->size) msg = "image is bigger than the OTA slot";
  else { gwPush(t, force);                 msg = "offer sent - watch the progress column"; }
  web->send(200, "application/json", String("{\"msg\":\"") + msg + "\"}");
}

static bool upBusy = false, upOk = false;
static String upMsg;

static void httpUploadData() {             // streams straight into the flash slot, nothing is kept in RAM
  HTTPUpload &u = web->upload();
  if (u.status == UPLOAD_FILE_START) {
    upOk = false; upBusy = false; upMsg = "";
    if (!web->authenticate("hex", gwPin)) { upMsg = "not authorised"; return; }
    if (!Update.begin(UPDATE_SIZE_UNKNOWN)) { upMsg = "cannot start (no OTA slot?)"; return; }
    upBusy = true;
  } else if (u.status == UPLOAD_FILE_WRITE) {
    if (upBusy && Update.write(u.buf, u.currentSize) != u.currentSize) {
      upBusy = false; upMsg = "flash write failed (file larger than the slot?)"; Update.abort();
    }
  } else if (u.status == UPLOAD_FILE_END) {
    if (upBusy) {
      if (Update.end(true)) upOk = true; else upMsg = "image rejected - use the .ino.bin file";
      upBusy = false;
    }
  } else if (u.status == UPLOAD_FILE_ABORTED) {
    if (upBusy) Update.abort();
    upBusy = false;
  }
}

static void httpUploadDone() {
  if (!authOk()) return;
  web->send(upOk ? 200 : 400, "text/plain", upOk ? "Flashed OK - gateway restarting, reload this page in ~20 s" : (upMsg.length() ? upMsg : String("upload failed")));
  if (upOk) {
    prefs.putBool("gwres", true);          // come back up as gateway
    if (curChannel != ESPNOW_CHANNEL) prefs.putUChar("ch", curChannel);
    cfgFlush();
    delay(400);
    ESP.restart();
  }
}

static void gwStart(bool forceAP) {
  if (gwActive) { Serial.println("Gateway already running"); return; }
  runPart  = esp_ota_get_running_partition();
  nextPart = esp_ota_get_next_update_partition(NULL);
  if (!nextPart) { Serial.println("No OTA slot: choose a partition scheme with OTA (e.g. Minimal SPIFFS) and flash once by USB"); return; }
  imgSize = runningImageSize();
  imgCrc  = imgSize ? imageCrc(imgSize) : 0;
  Serial.printf("Gateway: running image %lu KB, OTA slot %lu KB\n", UL(imgSize / 1024), UL(nextPart->size / 1024));
  snprintf(gwPin, sizeof(gwPin), "%08lu", UL(esp_random() % 100000000UL));

  String ssid = prefs.getString("ssid", ""), pass = prefs.getString("pass", "");
  bool useSta = !forceAP && ssid.length() > 0;
  uint8_t ch = curChannel;
  if (useSta) {
    Serial.printf("Scanning for \"%s\" ...\n", ssid.c_str());
    int n = WiFi.scanNetworks();
    int best = -1000;
    bool found = false;
    for (int i = 0; i < n; i++)
      if (WiFi.SSID(i) == ssid && WiFi.RSSI(i) > best) { best = WiFi.RSSI(i); ch = WiFi.channel(i); found = true; }
    WiFi.scanDelete();
    esp_wifi_set_channel(curChannel, WIFI_SECOND_CHAN_NONE);        // the scan hops channels; return to the wall's channel
    if (!found) { Serial.println("SSID not found - using the gateway's own access point"); useSta = false; ch = curChannel; }
  }

  esp_wifi_set_max_tx_power(GW_TX_POWER_QDBM);
  gwActive = true;
  if (ch != curChannel) {                  // tell the wall to move to the router's channel first
    for (int i = 0; i < 6; i++) { gwBeacon(ch); delay(200); }
    setChannel(ch);
  }

  bool ok = false;
  if (useSta) {
    WiFi.begin(ssid.c_str(), pass.c_str(), ch);
    uint32_t t0 = millis(), lb = 0;
    while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) {
      delay(100);
      if (millis() - lb > 1500) { lb = millis(); gwBeacon(ch); }     // keep the wall on this channel meanwhile
    }
    ok = WiFi.status() == WL_CONNECTED;
    if (!ok) { Serial.println("Wi-Fi connect failed - using the gateway's own access point"); WiFi.disconnect(); }
  }
  char addr[48];
  if (ok) {
    WiFi.setSleep(false);                  // keep the receiver on, otherwise ESP-NOW packets get lost
#if USE_MDNS
    if (MDNS.begin("hexwall")) MDNS.addService("http", "tcp", 80);
    snprintf(addr, sizeof(addr), "%s  (or hexwall.local)", WiFi.localIP().toString().c_str());
#else
    snprintf(addr, sizeof(addr), "%s", WiFi.localIP().toString().c_str());
#endif
  } else {
    WiFi.mode(WIFI_AP_STA);
    WiFi.softAP("HexWall-OTA", gwPin, ch);
    esp_wifi_set_max_tx_power(GW_TX_POWER_QDBM);
    snprintf(addr, sizeof(addr), "%s  (join Wi-Fi HexWall-OTA first)", WiFi.softAPIP().toString().c_str());
  }

  web = new WebServer(80);
  const char *hdr[] = {"Authorization"};
  web->collectHeaders(hdr, 1);
  web->on("/", HTTP_GET, httpRoot);
  web->on("/api/nodes", HTTP_GET, httpNodes);
  web->on("/api/push", HTTP_POST, httpPush);
  web->on("/api/upload", HTTP_POST, httpUploadDone, httpUploadData);
  web->begin();
  lastHttp = lastBeacon = millis();
  gwBeacon(curChannel);
  Serial.printf("\n=== OTA gateway ready (channel %u) ===\n  open  http://%s\n  user  hex\n  pass  %s\n", curChannel, addr, gwPin);
  Serial.println("  (the session closes after 15 min without activity)\n");
}

static void gwTick(uint32_t now) {
  web->handleClient();
  if (now - lastBeacon >= GW_BEACON_MS) { lastBeacon = now; gwBeacon(curChannel); }
  if (pushUntil && (int32_t)(now - pushUntil) >= 0) pushUntil = 0;
  if (pushUntil && now - lastOffer >= 1000) { lastOffer = now; sendOffer(); }
  bool busy = pushUntil != 0;
  for (int i = 0; i < MAX_FLEET; i++) {
    if (!fleet[i].used) continue;
    if (now - fleet[i].last > 120000) { fleet[i].used = false; continue; }
    if (fleet[i].state == ST_UPDATING && now - fleet[i].last < 4000) busy = true;
  }
  if (busy) lastHttp = now;
  if (now - lastHttp > GW_IDLE_MS) {
    Serial.println("Gateway idle - closing the session (restart)");
    cfgFlush();
    delay(100);
    ESP.restart();
  }
}

// ---- called from loop() ----
static void otaTick(uint32_t now) {
  if (gwActive) { gwTick(now); return; }
  if (curChannel != ESPNOW_CHANNEL && updState != ST_UPDATING && now - lastGw > GW_LOST_MS)
    setChannel(ESPNOW_CHANNEL);            // gateway gone: back to the normal channel
  if (updState == ST_UPDATING) {
    if (now - updLastReq > OTA_REQ_TIMEOUT_MS) {
      if (++updRetries > OTA_MAX_RETRIES) updFail(2); else sendReq();
    }
    if (updState == ST_UPDATING && now - lastStatusTx > 1000) sendStatus();
  } else if (updState == ST_FAILED && now - updFailAt > 8000) {
    updState = ST_IDLE;                    // red ring is over; updErr stays visible in the status
  }
  if (statusDue && (int32_t)(now - statusDue) >= 0) {
    statusDue = 0;
    if (now - lastGw < 6000) sendStatus();
  }
}

static void otaOverlay(uint32_t now) {
  if (updState == ST_UPDATING || updState == ST_DONE) {
    int lit = (updState == ST_DONE) ? NUM_LEDS : (updProgress() * NUM_LEDS) / 100;
    for (int i = 0; i < NUM_LEDS; i++) {
      if (i < lit) ring.setPixelColor(i, ring.Color(0, 0, 120));
      else if (i == lit) ring.setPixelColor(i, ((now / 150) & 1) ? ring.Color(0, 0, 50) : 0);
      else ring.setPixelColor(i, 0);
    }
  } else if (updState == ST_FAILED) {
    uint32_t c = ((now / 300) & 1) ? ring.Color(120, 0, 0) : 0;
    for (int i = 0; i < NUM_LEDS; i++) ring.setPixelColor(i, c);
  }
}

// ----------------------------- packet entry -----------------------------
static void handlePacket(const RxItem &it) {
  uint8_t type = it.buf[1];
  if (type >= PKT_GW && type <= PKT_CHUNK) { handleOta(it); return; }
  if (it.len < sizeof(Hdr)) return;
  Hdr h;
  memcpy(&h, it.buf, sizeof(h));
  if (h.sender == myId) return;
  uint32_t now = millis();
  switch (type) {
    case PKT_HELLO: {
      if (it.len != sizeof(HelloPkt)) return;
      HelloPkt p; memcpy(&p, it.buf, sizeof(p));
      touchNeighbor(h, it.rssi, now);
      if ((int16_t)(p.cfgSeq - cfg.seq) < 0) cfgScheduleReply(now);   // neighbour has older settings
      break;
    }
    case PKT_WAVE: {
      if (it.len != sizeof(WavePkt)) return;
      WavePkt p; memcpy(&p, it.buf, sizeof(p));
      Neighbor *n = touchNeighbor(h, it.rssi, now);
      if (seenBefore(p.origin, p.seq)) { noteDup(PKT_WAVE, p.origin, p.seq); return; }
      if (!isLinked(*n) || updState == ST_UPDATING) return;
      handleWave(p, *n);
      break;
    }
    case PKT_CFG: {
      if (it.len != sizeof(CfgPkt)) return;
      CfgPkt p; memcpy(&p, it.buf, sizeof(p));
      touchNeighbor(h, it.rssi, now);
      onCfg(p, now);
      break;
    }
  }
}

// ------------------------------ ESP-NOW ------------------------------
void onRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
  if (len < 2 || len > (int)sizeof(RxItem::buf)) return;
  if (data[0] != MAGIC) return;
  RxItem it;
  it.len = (uint8_t)len;
  it.rssi = info->rx_ctrl->rssi;
  memcpy(it.buf, data, len);
  xQueueSend(rxQueue, &it, 0);
}

static void radioStep(const char *s) {
  Serial.printf("radio: %s\n", s);
  Serial.flush();
  delay(GENTLE_RADIO_START ? 60 : 0);     // let the 3.3 V rail recover between steps
}

static void startRadio() {
  if (GENTLE_RADIO_START) {
    ring.clear(); ring.show();            // LEDs off while the radio powers up
    delay(50);
  }
  radioStep("wifi on");
  WiFi.mode(WIFI_STA);
  radioStep("tx power");
  esp_wifi_set_max_tx_power(TX_POWER_QDBM);   // as early as possible: lower TX bursts from here on
  WiFi.disconnect();
  esp_wifi_set_channel(curChannel, WIFI_SECOND_CHAN_NONE);
  radioStep("esp-now");
  if (esp_now_init() != ESP_OK) {
    Serial.println("ESP-NOW init failed");
    return;
  }
  esp_now_register_recv_cb(onRecv);
  esp_now_peer_info_t peer;
  memset(&peer, 0, sizeof(peer));
  memcpy(peer.peer_addr, BCAST, 6);
  peer.channel = 0;                       // 0 = whatever channel the radio is on (it moves during a gateway session)
  peer.encrypt = false;
  esp_now_add_peer(&peer);
  radioStep("ready");
}

static void sendHello(uint32_t now) {
  static uint32_t nextHello = 0;
  if ((int32_t)(now - nextHello) < 0) return;
  nextHello = now + HELLO_MS + rnd(300);
  HelloPkt p;
  fillBase(p.h, PKT_HELLO);
  p.cfgSeq = cfg.seq;                     // lets neighbours notice if one of us missed a settings change
  sendNow(&p, sizeof(p));
}

// ---------------- wall settings: periodic jobs (save, answer a neighbour) ----------------
static void cfgTick(uint32_t now) {
  if (cfgSaveAt && (int32_t)(now - cfgSaveAt) >= 0) cfgFlush();
  if (cfgPushAt && (int32_t)(now - cfgPushAt) >= 0) {
    cfgPushAt = 0; lastCfgPush = now;
    cfgBroadcast(0);
  }
}

// -------------------------------- touch --------------------------------
static void calibrateTouch() {
  float sum = 0;
  const int N = 40;
  for (int i = 0; i < N; i++) {
    sum += readTouch();
    ring.clear();
    ring.setPixelColor(i % NUM_LEDS, ring.Color(60, 60, 60));
    ring.show();
    delay(25);
  }
  baseline = smoothed = sum / N;
  touched = false; onCount = 0;
  lastCal = millis();
  Serial.printf("Touch baseline: %.0f\n", baseline);
  if (baseline < 5) Serial.println("WARNING: touch reading near zero - check the wire is on the touch pin (will retry)");
}

static void pollTouch(uint32_t now) {
  if (now - lastTouchSample < 15) return;
  lastTouchSample = now;
  if (updState == ST_UPDATING) return;      // no touch handling (or calibration pauses) while receiving firmware
  if (baseline < 5) {                       // no usable reading yet (driver still starting, or no wire)
    if (now - lastCal > 3000) calibrateTouch();
    return;
  }
  float raw = (float)readTouch();
  smoothed = smoothed * 0.5f + raw * 0.5f;
  float pct;                                 // % change in the "touched" direction
  if (touchDir < 0)      pct = 100.0f * (baseline - smoothed) / baseline;
  else if (touchDir > 0) pct = 100.0f * (smoothed - baseline) / baseline;
  else                   pct = 100.0f * fabsf(smoothed - baseline) / baseline;

  if (dbg && now - lastDbg > 150) {
    lastDbg = now;
    Serial.printf("raw=%.0f smooth=%.0f base=%.0f change=%.1f%% dir=%s %s\n", raw, smoothed, baseline, pct,
                  touchDir < 0 ? "drop" : touchDir > 0 ? "rise" : "?", touched ? "TOUCH" : "");
  }

  if (!touched) {
    if (pct >= touchOnPct) {
      if (++onCount >= 2 && now - lastFire >= TOUCH_COOLDOWN_MS) {
        touched = true; onCount = 0; lastFire = now;
        if (touchDir == 0) {
          touchDir = (smoothed < baseline) ? -1 : 1;
          Serial.printf("Touch direction learned: reading %s when touched\n", touchDir < 0 ? "drops" : "rises");
        }
        triggerLocal();
      }
    } else {
      onCount = 0;
      if (pct < touchOnPct * 0.5f) baseline += (smoothed - baseline) * 0.003f;  // slow drift tracking
    }
  } else {
    if (pct <= touchOffPct) touched = false;
    else if (now - lastFire >= HOLD_REPEAT_MS) { lastFire = now; triggerLocal(); }
  }
}

// ------------------------------ rendering ------------------------------
// Integer only: colours are 0-255, levels are 0-255, and x*level>>8 replaces float multiplies.
static void buildTables() {
  for (int k = 0; k < ENV_N; k++) {
    float x = (k + 0.5f) / ENV_N, v;
    if (x < ATTACK_FRAC) v = x / ATTACK_FRAC;
    else { v = 1.0f - (x - ATTACK_FRAC) / (1.0f - ATTACK_FRAC); v *= v; }
    envLut[k] = (uint8_t)(v * 255.0f + 0.5f);
  }
  for (int k = 0; k < 256; k++) sinLut[k] = (int8_t)lrintf(127.0f * sinf(k * 6.2831853f / 256.0f));
  for (int i = 0; i < NUM_LEDS; i++) {
    float a = (RING_ROTATION_DEG + 360.0f * i / NUM_LEDS * (RING_CLOCKWISE ? 1.0f : -1.0f)) * DEG_TO_RAD;
    ledX[i] = sinf(a);
    ledY[i] = -cosf(a);       // y points down the wall, LED 0 at the top
  }
}

// returns true while something is moving faster than the idle glow (the loop then draws at 60 fps, else 30)
static bool render(uint32_t now) {
  static uint32_t lastR = 0, idlePh = 0, idleHue = 0;
  uint16_t ar[NUM_LEDS], ag[NUM_LEDS], ab[NUM_LEDS];
  memset(ar, 0, sizeof(ar)); memset(ag, 0, sizeof(ag)); memset(ab, 0, sizeof(ab));
  bool busy = false;

  // idle glow: slow, dim colour that depends on position; follows the speed setting
  uint32_t dt = now - lastR; lastR = now;
  if (dt > 100) dt = 100;
  idlePh  += dt * (2937u * cfg.speed / 100);       // 0.0011 rad/ms in 16.16 table steps
  idleHue += dt * (1638u * cfg.speed / 100);       // 1 hue step per 40 ms
  if (cfg.idle) {
    uint8_t hue0 = (uint8_t)((idleHue >> 16) + (myPosKnown ? myQ * 18 + myR * 11 : 0));
    uint32_t c = Adafruit_NeoPixel::ColorHSV((uint16_t)hue0 << 8, 255, 255);
    uint8_t ph = (uint8_t)(idlePh >> 16);
    for (int i = 0; i < NUM_LEDS; i++) {
      if (cfg.idle == 2) c = Adafruit_NeoPixel::ColorHSV((uint16_t)(uint8_t)(hue0 + i * (256 / NUM_LEDS)) << 8, 255, 255);
      uint16_t lvl = 13 + sinLut[(uint8_t)(ph + i * 16)] * 9 / 127;    // 4..22 of 255, like the old 0.05 +- 0.035
      ar[i] += ((c >> 16) & 0xFF) * lvl >> 8;
      ag[i] += ((c >> 8) & 0xFF) * lvl >> 8;
      ab[i] += (c & 0xFF) * lvl >> 8;
    }
  }

  // waves
  for (int k = 0; k < MAX_WAVES; k++) {
    Wave &w = waves[k];
    if (!w.active) continue;
    int32_t tw = (int32_t)(now - w.start);
    if (tw < 0) { busy = true; continue; }
    if (tw > w.life) { w.active = false; continue; }
    busy = true;
    uint16_t white = (w.flags & WF_WHITE) ? 160 : (w.flags & WF_SELF) ? 90 : 0;
    for (int i = 0; i < NUM_LEDS; i++) {
      int32_t t = tw - (int32_t)(((uint32_t)w.d[i] * w.sweep) >> 8);
      if (t < 0 || t >= w.pulse) continue;
      uint16_t v = (uint16_t)envLut[((uint32_t)t * w.inv) >> 16] * w.gain >> 8;
      uint8_t r = w.r, g = w.g, b = w.b;
      if (w.flags & WF_RAINBOW) {
        uint32_t c = Adafruit_NeoPixel::ColorHSV((uint16_t)(((uint16_t)w.hue << 8) + i * (65536 / NUM_LEDS)), 255, 255);
        r = c >> 16; g = c >> 8; b = c;
      }
      ar[i] += r * v >> 8; ag[i] += g * v >> 8; ab[i] += b * v >> 8;
      if (white) { uint16_t wv = white * v >> 8; ar[i] += wv; ag[i] += wv; ab[i] += wv; }
    }
  }

  // status overlay: after neighbour count changes, show that many green LEDs for 1.5 s
  bool status = (int32_t)(now - statusUntil) < 0;
  if (status) busy = true;

  for (int i = 0; i < NUM_LEDS; i++) {
    if (status && i < statusCount) { ring.setPixelColor(i, 0, 90, 0); continue; }
    ring.setPixelColor(i, ar[i] > 255 ? 255 : ar[i], ag[i] > 255 ? 255 : ag[i], ab[i] > 255 ? 255 : ab[i]);
  }

  // OTA overlays: blue progress ring while receiving firmware, red blink on failure,
  // LED 0 steady purple on the module that is running the gateway session
  if (updState != ST_IDLE) { otaOverlay(now); busy = true; }
  else if (gwActive) ring.setPixelColor(0, ring.Color(70, 0, 70));
  ring.show();
  return busy;
}

static void updateStatus(uint32_t now) {
  if (now - lastStatus < 1000) return;
  lastStatus = now;
  int c = countLinked(now);
  if (c != lastLinked) {
    lastLinked = c;
    statusCount = c > NUM_LEDS ? NUM_LEDS : c;
    statusUntil = now + 1500;
    Serial.printf("Linked neighbours: %d\n", c);
  }
}

// ------------------------------- serial -------------------------------
static const char *HELP =
  "Wall (spreads to all modules): pat [name|cycle|random] | speed <10-400%> | hop <0-2000 ms> | reach <1-30>\n"
  "                               bright <0-255> | idle off|glow|rainbow | huestep <0-255> | cfg [push|reset]\n"
  "This module: pos <q> <r> | pos auto | sens <on%> [off%] | cal | test [pattern] | dbg | info\n"
  "OTA:         wifi <ssid> <password> | wifi clear | gw | gw ap | gw off | push [id|all] [force]";

static void printInfo() {
  uint32_t now = millis();
  Serial.printf("firmware %s  built %s %s\n", FW_VERSION, __DATE__, __TIME__);
  Serial.printf("core: Arduino-ESP32 %d.%d.%d, ESP-IDF %s\n", ESP_ARDUINO_VERSION_MAJOR, ESP_ARDUINO_VERSION_MINOR,
                ESP_ARDUINO_VERSION_PATCH, esp_get_idf_version());
  const esp_partition_t *rp = esp_ota_get_running_partition(), *np = esp_ota_get_next_update_partition(NULL);
  uint32_t isz = runningImageSize();
  Serial.printf("flash: running slot '%s', image %lu KB", rp ? rp->label : "?", UL(isz / 1024));
  if (np) Serial.printf(" | next OTA slot '%s' %lu KB (image uses %lu%%)\n", np->label, UL(np->size / 1024), UL(np->size ? (uint64_t)isz * 100 / np->size : 0));
  else Serial.println(" | NO OTA SLOT - choose a partition scheme with OTA");
  Serial.printf("wifi (gateway use only): %s | channel %u | gateway session %s\n",
                prefs.getString("ssid", "(not set)").c_str(), curChannel, gwActive ? "ACTIVE" : "off");
  Serial.printf("touch: on %.1f%%  off %.1f%%  baseline %.0f  direction %s\n", touchOnPct, touchOffPct, baseline,
                touchDir < 0 ? "drops" : touchDir > 0 ? "rises" : "not learned yet");
  Serial.printf("touch source: %s\n", TOUCH_DIRECT ? "ESP-IDF touch driver (core 4.x workaround)" : "touchRead()");
  cfgPrint();
  Serial.printf("radio: %lu packets sent, %lu forwards skipped (neighbours already sent them), free heap %lu\n",
                UL(txSent), UL(txSkipped), UL(ESP.getFreeHeap()));
  Serial.printf("id=%08X  pos=", (unsigned)myId);
  if (myPosKnown) Serial.printf("(%d,%d)\n", myQ, myR); else Serial.println("unknown (RSSI mode)");
  for (int i = 0; i < MAX_NEIGHBORS; i++) {
    if (!nbrs[i].used) continue;
    Serial.printf("  %08X pos=(%d,%d) rssi=%d age=%lums %s\n", (unsigned)nbrs[i].id, nbrs[i].q, nbrs[i].r,
                  nbrs[i].rssi16 / 16, (unsigned long)(now - nbrs[i].lastSeen), isLinked(nbrs[i]) ? "LINKED" : "");
  }
}

static bool cmdIs(const char *s, const char *w) {      // whole first word matches
  size_t n = strlen(w);
  return strncmp(s, w, n) == 0 && (s[n] == 0 || s[n] == ' ');
}

static const char *argOf(const char *s) {              // text after the first word
  while (*s && *s != ' ') s++;
  while (*s == ' ') s++;
  return s;
}

static int parsePattern(const char *a) {               // number or (start of a) name; -1 = unknown
  if (!*a) return -1;
  if (isdigit((unsigned char)*a)) { int n = atoi(a); return n < NUM_PATS ? n : -1; }
  size_t n = strlen(a);
  for (int i = 0; i < NUM_PATS; i++) if (strncmp(PAT_NAMES[i], a, n) == 0 && n >= 2) return i;
  if (strncmp("cycle", a, n) == 0 && n >= 2) return PAT_CYCLE;
  if (strncmp("random", a, n) == 0 && n >= 2) return PAT_RANDOM;
  return -1;
}

// "speed 150" etc.: reads a number in [lo, hi]; prints the usage on a bad value
static bool numArg(const char *s, long lo, long hi, long &out, const char *what) {
  const char *a = argOf(s);
  char *end;
  long v = strtol(a, &end, 10);
  if (!*a || *end || v < lo || v > hi) { Serial.printf("%s: use %ld-%ld\n", what, lo, hi); return false; }
  out = v;
  return true;
}

static void runCommand(char *s) {
  int q, r;
  long v;
  if (cmdIs(s, "pos")) {
    if (strcmp(argOf(s), "auto") == 0) {
      setPos(POS_UNKNOWN, POS_UNKNOWN);
      prefs.putChar("q", POS_UNKNOWN); prefs.putChar("r", POS_UNKNOWN);
      Serial.println("Position cleared - using signal strength");
    } else if (sscanf(s, "pos %d %d", &q, &r) == 2) {
      setPos(q, r);
      prefs.putChar("q", myQ); prefs.putChar("r", myR);
      Serial.printf("Position set to (%d,%d)\n", myQ, myR);
    } else Serial.println("usage: pos <q> <r>  or  pos auto");

  // ---- wall settings: changed here, sent to every module ----
  } else if (cmdIs(s, "pat")) {
    const char *a = argOf(s);
    if (!*a) {
      for (int i = 0; i < NUM_PATS; i++) Serial.printf("  %d %-8s %s\n", i, PAT_NAMES[i], PAT_INFO[i]);
      Serial.println("    cycle    next pattern on every touch\n    random   a random pattern on every touch");
      Serial.printf("Current: %s\n", patName(cfg.pat));
      return;
    }
    int p = parsePattern(a);
    if (p < 0) { Serial.println("unknown pattern - type 'pat' for the list"); return; }
    cfg.pat = (uint8_t)p; cfgLocalChange();
  } else if (cmdIs(s, "speed")) {
    if (numArg(s, 10, 400, v, "speed (animation %, 100 = normal)")) { cfg.speed = v; cfgLocalChange(); }
  } else if (cmdIs(s, "hop")) {
    if (numArg(s, 0, 2000, v, "hop (ms per cell, lower = faster travel)")) { cfg.hopMs = v; cfgLocalChange(); }
  } else if (cmdIs(s, "reach")) {
    if (numArg(s, 1, 30, v, "reach (cells)")) { cfg.reach = v; cfgLocalChange(); }
  } else if (cmdIs(s, "bright")) {
    if (numArg(s, 0, 255, v, "bright")) { cfg.bright = v; cfgLocalChange(); }
  } else if (cmdIs(s, "huestep")) {
    if (numArg(s, 0, 255, v, "huestep")) { cfg.hueStep = v; cfgLocalChange(); }
  } else if (cmdIs(s, "idle")) {
    const char *a = argOf(s);
    int m = -1;
    for (int i = 0; i < 3; i++) if (strcmp(a, IDLE_NAMES[i]) == 0 || (a[0] == '0' + i && !a[1])) m = i;
    if (m < 0) { Serial.println("idle: off | glow | rainbow"); return; }
    cfg.idle = (uint8_t)m; cfgLocalChange();
  } else if (cmdIs(s, "cfg")) {
    const char *a = argOf(s);
    if (strcmp(a, "push") == 0) { cfgBroadcast(0); Serial.println("Settings sent to the wall"); }
    else if (strcmp(a, "reset") == 0) { uint16_t sq = cfg.seq; cfgDefaults(cfg); cfg.seq = sq; cfgLocalChange(); }
    else cfgPrint();

  // ---- this module ----
  } else if (cmdIs(s, "sens")) {
    float on, off;
    int n = sscanf(s, "sens %f %f", &on, &off);
    if (n >= 1) {
      if (n < 2) off = on * 0.5f;
      if (on < 1.0f || on > 95.0f || off <= 0.0f || off >= on) {
        Serial.println("sens: use 1-95 for the touch level, release lower than touch (e.g. sens 30 or sens 30 12)");
        return;
      }
      touchOnPct = on; touchOffPct = off;
      prefs.putFloat("son", on); prefs.putFloat("soff", off);
      touched = false; onCount = 0;
    }
    Serial.printf("Touch: on at %.1f%% change, release at %.1f%% (higher = less sensitive)\n", touchOnPct, touchOffPct);
  } else if (cmdIs(s, "cal")) {
    Serial.println("Recalibrating - hands off the touch wire");
    touchDir = 0;
    calibrateTouch();
  } else if (cmdIs(s, "dbg")) {
    dbg = !dbg;
  } else if (cmdIs(s, "test")) {
    const char *a = argOf(s);
    int p = *a ? parsePattern(a) : -1;
    if (*a && (p < 0 || p >= NUM_PATS)) { Serial.println("unknown pattern - type 'pat' for the list"); return; }
    triggerLocal(p);
  } else if (cmdIs(s, "info")) {
    printInfo();

  // ---- OTA ----
  } else if (cmdIs(s, "wifi")) {
    char *p = s + 4;
    while (*p == ' ') p++;
    if (!*p) {
      Serial.printf("Saved router: %s\n", prefs.getString("ssid", "(not set)").c_str());
    } else if (strcmp(p, "clear") == 0) {
      prefs.remove("ssid"); prefs.remove("pass");
      Serial.println("Router login cleared - 'gw' will use its own access point");
    } else {
      char *sp = strchr(p, ' ');             // ssid = first word, password = the rest (SSID without spaces)
      if (!sp) { Serial.println("usage: wifi <ssid> <password>   (wifi clear to forget)"); return; }
      *sp = 0;
      const char *pw = sp + 1;
      while (*pw == ' ') pw++;
      prefs.putString("ssid", p); prefs.putString("pass", pw);
      Serial.printf("Router \"%s\" saved on this module only. Type 'gw' to start a gateway session.\n", p);
    }
  } else if (cmdIs(s, "gw")) {
    const char *a = argOf(s);
    if (strcmp(a, "off") == 0) { Serial.println("Restarting"); cfgFlush(); delay(100); ESP.restart(); }
    else gwStart(strcmp(a, "ap") == 0);
  } else if (cmdIs(s, "push")) {
    char a[16] = "all", b[16] = "";
    sscanf(s, "push %15s %15s", a, b);
    bool force = strcmp(a, "force") == 0 || strcmp(b, "force") == 0;
    if (strcmp(a, "force") == 0) strcpy(a, "all");
    uint32_t t = strcmp(a, "all") == 0 ? 0 : (uint32_t)strtoul(a, nullptr, 16);
    if (!gwActive) Serial.println("Start the gateway first: gw");
    else if (strcmp(a, "all") != 0 && t == 0) Serial.println("bad id");
    else if (gwPush(t, force)) Serial.println("Offer sent");
    else Serial.println("Gateway cannot read its own image");
  } else {
    Serial.println(HELP);
  }
}

static void readSerial() {
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\n' || c == '\r') {
      if (cmdLen) { cmdBuf[cmdLen] = 0; runCommand(cmdBuf); cmdLen = 0; }
    } else if (cmdLen < sizeof(cmdBuf) - 1) {
      cmdBuf[cmdLen++] = c;
    }
  }
}

// -------------------------------- setup --------------------------------
void setup() {
#if DISABLE_BROWNOUT
  WRITE_PERI_REG(RTC_CNTL_BROWN_OUT_REG, 0);   // must run before the radio starts
#endif
  Serial.begin(115200);
  delay(200);
  if (CPU_MHZ != 240) setCpuFrequencyMhz(CPU_MHZ);
  if (DISABLE_BROWNOUT) Serial.println("\nNOTE: brownout detector disabled (DISABLE_BROWNOUT = 1)");
  Serial.printf("CPU %lu MHz, gentle radio start %s\n", (unsigned long)getCpuFrequencyMhz(), GENTLE_RADIO_START ? "on" : "off");

  uint64_t mac = ESP.getEfuseMac();
  myId = (uint32_t)(mac >> 16) ^ (uint32_t)(mac << 16);
  mySeq = (uint16_t)(esp_random() & 0xFFFF);
  for (int i = 0; i < SEEN_SLOTS; i++) seen[i].origin = 0xFFFFFFFF;

  prefs.begin("hexnode", false);
  setPos(prefs.getChar("q", DEFAULT_Q), prefs.getChar("r", DEFAULT_R));
  touchOnPct = prefs.getFloat("son", TOUCH_ON_PCT);
  touchOffPct = prefs.getFloat("soff", TOUCH_OFF_PCT);
  cfgLoad();

  // after an OTA the module restarts on the gateway's channel; it drops back to the normal one
  // by itself if no gateway beacon is heard within GW_LOST_MS
  curChannel = prefs.getUChar("ch", ESPNOW_CHANNEL);
  if (curChannel < 1 || curChannel > 13) curChannel = ESPNOW_CHANNEL;
  if (curChannel != ESPNOW_CHANNEL) { prefs.putUChar("ch", ESPNOW_CHANNEL); lastGw = millis(); }

  buildTables();

  ring.begin();
  ring.setBrightness(cfg.bright);
  ring.clear();
  ring.show();

  Serial.printf("\nHexNode %s starting - keep hands off the touch wire for calibration\n", FW_VERSION);
  calibrateTouch();

  rxQueue = xQueueCreate(32, sizeof(RxItem));
  startRadio();
  printInfo();
  Serial.println(HELP);

  if (prefs.getBool("gwres", false)) {      // this module just flashed itself from the web page: resume the session
    prefs.putBool("gwres", false);
    gwStart(false);
  }
}

void loop() {
  uint32_t now = millis();

  RxItem it;
  while (xQueueReceive(rxQueue, &it, 0) == pdTRUE) handlePacket(it);

  pollTouch(now);
  if (updState != ST_UPDATING) sendHello(now);
  pumpTx(now);
  updateStatus(now);
  cfgTick(now);
  otaTick(now);
  readSerial();

  static bool busy = true;
  if (now - lastFrame >= (busy ? 16u : 33u)) {   // 60 fps while waves run, 30 fps for the idle glow
    lastFrame = now;
    busy = render(now);
  }
  delay(1);
}
