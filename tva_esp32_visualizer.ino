/*
 * =============================================================================
 * LOKI TVA TEMPORAL VISUALIZER — ESP32-S3 + 1.3" ST7789 (240x240) + Wi-Fi UI
 * =============================================================================
 * Hardware Pinout (Pre-configured for your build):
 *   1.3" ST7789 240x240 SPI (No CS pin):
 *     VCC -> 3V3, GND -> GND, SCL -> GPIO 12, SDA -> GPIO 11,
 *     RES -> GPIO 6, DC -> GPIO 7, BLK -> GPIO 8
 *   MAX98357A (I2S TX Audio Amp):
 *     VIN -> 3V3, GND -> GND, BCLK -> GPIO 15, LRC -> GPIO 16, DIN -> GPIO 17
 *   INMP441 (I2S RX MEMS Mic):
 *     VDD -> 3V3, GND -> GND, L/R -> GND, SCK -> GPIO 4, WS -> GPIO 5, SD -> GPIO 18
 *   Onboard Addressable RGB LED:
 *     GPIO 48
 *
 * Required Library (Install via Arduino Library Manager):
 *   - LovyanGFX by lovyan03
 *
 * Board Settings (Arduino IDE):
 *   - Board: ESP32S3 Dev Module
 *   - USB CDC On Boot: Enabled (recommended for Serial Monitor IP readout)
 * =============================================================================
 */

#include <Arduino.h>
#include <LovyanGFX.hpp>
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <esp_idf_version.h>
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
  #include <driver/i2s_std.h>
#else
  #include <driver/i2s.h>
#endif
#include <math.h>
#include <stdlib.h>
#include <string.h>

// =============================================================================
// 1. USER WI-FI CREDENTIALS & HARDWARE PIN DEFINITIONS
// =============================================================================

// >>> PUT YOUR HOME WI-FI NAME & PASSWORD HERE <<<
// (If left blank or unreachable, ESP32 opens hotspot "Time Variants Authority" / "timeline01" at 192.168.4.1)
static const char* DEFAULT_WIFI_SSID = "eva";
static const char* DEFAULT_WIFI_PASS = "12345678";

static const char* AP_FALLBACK_SSID  = "Time Variants Authority";
static const char* AP_FALLBACK_PASS  = "timeline01";
static const char* MDNS_HOSTNAME     = "tva-monitor";

// 1.3" ST7789 240x240 SPI Display (No CS pin)
static constexpr int PIN_TFT_SCLK    = 12;   // SCL
static constexpr int PIN_TFT_MOSI    = 11;   // SDA
static constexpr int PIN_TFT_RST     = 6;    // RES
static constexpr int PIN_TFT_DC      = 7;    // DC
static constexpr int PIN_TFT_BL      = 8;    // BLK
static constexpr int PIN_TFT_CS      = -1;   // No CS pin

// MAX98357A (I2S TX Speaker)
static constexpr int PIN_I2S_TX_BCLK = 15;
static constexpr int PIN_I2S_TX_LRC  = 16;
static constexpr int PIN_I2S_TX_DIN  = 17;

// INMP441 (I2S RX Microphone)
static constexpr int PIN_I2S_RX_SCK  = 4;
static constexpr int PIN_I2S_RX_WS   = 5;
static constexpr int PIN_I2S_RX_SD   = 18;

// ESP32-S3 Onboard Built-in RGB LED (uses board's PIN_RGB_LED macro if already defined)
#ifdef PIN_RGB_LED
static constexpr int TVA_RGB_LED_PIN = PIN_RGB_LED;
#else
static constexpr int TVA_RGB_LED_PIN = 48;
#endif

static constexpr uint32_t I2S_SAMPLE_RATE = 16000;
static constexpr int W = 240;
static constexpr int H = 240;
static constexpr float TAU = 6.28318530718f;

// =============================================================================
// 2. LOVYANGFX DISPLAY CONFIGURATION (ST7789 240x240, SPI MODE 3, NO CS)
// =============================================================================
class LGFX_ST7789_S3 : public lgfx::LGFX_Device {
  lgfx::Panel_ST7789 _panel_instance;
  lgfx::Bus_SPI      _bus_instance;
  lgfx::Light_PWM    _light_instance;

public:
  LGFX_ST7789_S3() {
    {
      auto cfg = _bus_instance.config();
      cfg.spi_host    = SPI2_HOST;
      cfg.spi_mode    = 3;          // Required for CS-less ST7789 modules
      cfg.freq_write  = 40000000;   // 40 MHz SPI clock
      cfg.freq_read   = 16000000;
      cfg.spi_3wire   = true;
      cfg.use_lock    = true;
      cfg.dma_channel = SPI_DMA_CH_AUTO;
      cfg.pin_sclk    = PIN_TFT_SCLK;
      cfg.pin_mosi    = PIN_TFT_MOSI;
      cfg.pin_miso    = -1;
      cfg.pin_dc      = PIN_TFT_DC;
      _bus_instance.config(cfg);
      _panel_instance.setBus(&_bus_instance);
    }
    {
      auto cfg = _panel_instance.config();
      cfg.pin_cs           = PIN_TFT_CS;
      cfg.pin_rst          = PIN_TFT_RST;
      cfg.pin_busy         = -1;
      cfg.panel_width      = W;
      cfg.panel_height     = H;
      cfg.offset_x         = 0;
      cfg.offset_y         = 0;
      cfg.offset_rotation  = 0;
      cfg.dummy_read_pixel = 8;
      cfg.dummy_read_bits  = 1;
      cfg.readable         = false;
      cfg.invert           = false; // Keep false so tft.invertDisplay(true) sends CMD_INVON (no XOR cancel to white)
      cfg.rgb_order        = true;  // true = RGB panel order (true Amber/Orange & Crimson, not Blue)
      cfg.dlen_16bit       = false;
      cfg.bus_shared       = false;
      _panel_instance.config(cfg);
    }
    {
      auto cfg = _light_instance.config();
      cfg.pin_bl      = PIN_TFT_BL;
      cfg.invert      = false;
      cfg.freq        = 44100;
      cfg.pwm_channel = 7;
      _light_instance.config(cfg);
      _panel_instance.setLight(&_light_instance);
    }
    setPanel(&_panel_instance);
  }
};

static LGFX_ST7789_S3 tft;
static LGFX_Sprite frameBuf(&tft);
static WebServer server(80);
static Preferences prefs;

// =============================================================================
// 3. CORE DATA TYPES (DECLARED FIRST FOR CLEAN ARDUINO C++ COMPILATION)
// =============================================================================
enum VisualMode {
  MODE_SACRED_TIMELINE = 0,
  MODE_TEMPORAL_LOOM   = 1,
  MODE_YGGDRASIL       = 2,
  MODE_TEMPAD_DOOR     = 3,
  MODE_MULTIVERSE      = 4
};

static const char* MODE_NAMES[5] = {
  "SACRED TIMELINE",
  "TEMPORAL LOOM",
  "YGGDRASIL",
  "TEMPAD DOOR",
  "MULTIVERSE"
};

struct RGB8 {
  float r;
  float g;
  float b;
};

struct Pt2 {
  float x;
  float y;
};

struct Pt3Proj {
  float x;
  float y;
  float z;
  float p;
};

struct Palette {
  const char* name;
  RGB8 bg;
  RGB8 primary;
  RGB8 hot;
  RGB8 core;
  RGB8 secondary;
  RGB8 accent2;
  RGB8 grid;
  RGB8 alert;
  RGB8 prune;
  RGB8 pruneHot;
};

struct Particle {
  bool active;
  float x, y;
  float vx, vy;
  float drag;
  float life, maxLife;
  float size;
  RGB8 col;
};

struct PulseRing {
  bool active;
  float x, y;
  float r, maxR;
  float speed;
  RGB8 col;
};

struct Branch {
  bool active;
  int uid;
  char label[16];
  int gen;
  int parentIdx;     // -1 for primary branch
  int parentUid;     // Guards against parent slot reuse
  float parentU;
  float startX;
  float startY;
  int dir;           // -1 up, +1 down
  float progress;
  float growthRate;
  float maxLen;
  float amp;
  float bend;
  float phase;
  int forkCount;
  int maxForks;
  bool crossedRedline;
  float variance;
  float age;
  bool hasCharge;
  bool pruning;
  float surviveEndU; // Burns from 1.0 -> 0.0 when Reset Charge detonates
  bool dead;
};

enum ChargePhase {
  CHG_IDLE    = 0,
  CHG_WAITING = 1,
  CHG_ARMING  = 2,
  CHG_BURNING = 3,
  CHG_SEALING = 4
};

struct ResetCharge {
  ChargePhase phase;
  int branchIdx;
  int branchUid;     // Guards against branch slot reuse
  float dropU;
  float delay;
  float timer;
  float armDuration;
  float burnSpeed;
  float sealX, sealY;
};

struct LoomRing {
  float x;
  float r;
  float thickness;
  int segs;
  float speed;
  float phase;
  bool hasCoils;
};

struct LoomStrand {
  float angle;
  float radialTier;
  float twistRate;
  float waveFreq;
  float waveAmp;
  float speed;
  float phase;
  float pulseOffset;
  bool isCore;
  bool isRogue;
};

struct YggStrand {
  uint8_t kind;      // 0 = root, 1 = trunk, 2 = canopy
  float azimuth;
  float twist;
  float spreadR;
  float targetY;
  float curlDrop;
  float startTrunkY;
  float phase;
  float swaySpeed;
  bool isGold;
  bool isCyan;
  bool hasSub;
  float subAzOffset;
  float subLift;
};

struct YggPulse {
  int rootIdx;
  int canopyIdx;
  float u;
  float speed;
  bool isGold;
};

struct Star {
  float x, y;
  float depth;
  float phase;
  float twinkle;
  bool gold;
};

struct ChaosFiber {
  float ringAz;
  float elev;
  float spiral;
  float reach;
  float waveAmp;
  float waveFreq;
  float phase;
  float speed;
  float pulseOffset;
  float forkU;
  float forkAz;
  float forkElev;
  RGB8 col;
};

struct TvaState {
  int mode;
  int paletteIdx;
  bool userPickedPalette;
  int rotation;
  int brightness;
  bool swapRB;       // Optional software R/B swap override from Web UI
  bool invertDisp;   // Optional display invert toggle from Web UI

  // Target & smoothly damped runtime controls
  float targetSpeed;
  float targetChaos;
  float targetDetail;
  float speed;
  float chaos;
  float detail;

  // Feature toggles
  bool hudEnabled;
  bool autoDirector;
  bool audioEnabled;
  bool micReactive;
  bool rgbLedEnabled;

  // Runtime clocks & events
  float time;
  float flowTime;
  bool nexusActive;
  float nexusHoldTimer;
  float variancePct;
  float displayVariance;
  float timeSlipEnergy;

  // Temporal Loom state
  float loomStress;
  float loomOverloadTimer;
  float loomSurgeU;
  bool loomSurgeActive;
  float loomTelemetryTimer;
  char loomIntakeId[16];

  // Yggdrasil surge state
  float yggSurgeU;
  bool yggSurgeActive;
  float yggReviveTimer;

  // TemPad Timedoor state
  float doorOpenTarget;
  float doorOpen;
  float doorFlash;
  int tempadYear;
  char tempadSector[8];
  char tempadTimeline[16];

  // Auto-Director & FPS
  float nextAutoBranch;
  float autoDirectorBeat;
  float fps;
  int fpsFrames;
  float fpsAccum;

  // Dynamic HUD reality label & network info
  char hudReality[20];
  float hudScanTimer;
  String wifiSsid;
  String wifiPass;
  String ipStr;
  bool isApMode;
  float bootBannerTimer;
};

static TvaState st;

// =============================================================================
// 4. MATH, COLOR & DYNAMIC RANDOMIZED MULTIVERSE HELPERS
// =============================================================================
static inline float clampf(float v, float lo, float hi) {
  return (v < lo) ? lo : (v > hi ? hi : v);
}

static inline int clampi(int v, int lo, int hi) {
  return (v < lo) ? lo : (v > hi ? hi : v);
}

static inline float lerpf(float a, float b, float t) {
  return a + (b - a) * t;
}

static inline float smoothstepf(float t) {
  float c = clampf(t, 0.0f, 1.0f);
  return c * c * (3.0f - 2.0f * c);
}

static inline float dampf(float cur, float target, float lambda, float dt) {
  return lerpf(cur, target, 1.0f - expf(-lambda * dt));
}

static inline float randf() {
  return (float)esp_random() / 4294967295.0f;
}

static inline RGB8 mixRGB(const RGB8& a, const RGB8& b, float t) {
  float k = clampf(t, 0.0f, 1.0f);
  return {
    a.r + (b.r - a.r) * k,
    a.g + (b.g - a.g) * k,
    a.b + (b.b - a.b) * k
  };
}

static inline RGB8 scaleRGB(const RGB8& c, float s) {
  return {
    clampf(c.r * s, 0.0f, 255.0f),
    clampf(c.g * s, 0.0f, 255.0f),
    clampf(c.b * s, 0.0f, 255.0f)
  };
}

static inline uint16_t to565(const RGB8& c, float gain = 1.0f) {
  uint8_t r = (uint8_t)clampf(c.r * gain, 0.0f, 255.0f);
  uint8_t g = (uint8_t)clampf(c.g * gain, 0.0f, 255.0f);
  uint8_t b = (uint8_t)clampf(c.b * gain, 0.0f, 255.0f);
  if (st.swapRB) {
    uint8_t tmp = r;
    r = b;
    b = tmp;
  }
  return lgfx::color565(r, g, b);
}

// Non-repeating randomized multiverse number generator (never fixed 616)
static uint32_t recentIds[24];
static int recentIdPos = 0;

static uint32_t randomUniverseNumber() {
  uint32_t num = 404;
  for (int attempt = 0; attempt < 12; attempt++) {
    float tier = randf();
    if (tier < 0.45f)      num = 104 + (esp_random() % 890);
    else if (tier < 0.82f) num = 1012 + (esp_random() % 8970);
    else                   num = 10200 + (esp_random() % 89500);
    if (num == 616) continue;
    bool dup = false;
    for (int i = 0; i < 24; i++) {
      if (recentIds[i] == num) { dup = true; break; }
    }
    if (!dup) break;
  }
  recentIds[recentIdPos] = num;
  recentIdPos = (recentIdPos + 1) % 24;
  return num;
}

static void generateBranchCode(char* out, size_t len) {
  static const char* PREFIXES[5] = { "BR", "TL", "TRN", "E", "NX" };
  const char* p = PREFIXES[esp_random() % 5];
  uint32_t u = randomUniverseNumber();
  uint32_t sub = 1 + (esp_random() % 98);
  snprintf(out, len, "%s-%lu.%02lu", p, (unsigned long)u, (unsigned long)sub);
}

static void generateSectorCode(char* out, size_t len) {
  static const char LETTERS[] = "ABCDFKMQVXZ";
  uint32_t n = 1 + (esp_random() % 98);
  char ch = LETTERS[esp_random() % (sizeof(LETTERS) - 1)];
  snprintf(out, len, "%02lu-%c", (unsigned long)n, ch);
}

static int generateRandomYear() {
  float r = randf();
  if (r < 0.25f) return 1540 + (int)(esp_random() % 410);
  if (r < 0.72f) return 1955 + (int)(esp_random() % 145);
  return 2100 + (int)(esp_random() % 980);
}

// =============================================================================
// 5. PALETTES & GLOBAL RUNTIME ARRAYS
// =============================================================================
static const Palette PALETTES[4] = {
  { // 0: TVA Classic Amber
    "TVA Amber",
    {  0,   0,   0},
    {255, 148,  28},
    {255, 224, 146},
    {255, 252, 236},
    {196,  76,  10},
    {255, 198,  82},
    {124,  68,  20},
    {255,  36,  44},
    {196, 100, 255},
    {236, 192, 255}
  },
  { // 1: God of Stories Emerald
    "God of Stories",
    {  0,   0,   0},
    { 16, 255, 136},
    {176, 255, 214},
    {242, 255, 248},
    {  0, 164,  88},
    {255, 214, 106},
    { 24, 108,  68},
    {255,  56,  76},
    {204, 108, 255},
    {238, 198, 255}
  },
  { // 2: He Who Remains Violet-Gold
    "HWR Violet",
    {  6,   4,  10},
    {188, 106, 255},
    {236, 204, 255},
    {252, 245, 255},
    {240, 162,  64},
    {255, 212, 114},
    { 94,  58, 128},
    {255,  46,  84},
    {255, 174,  58},
    {255, 232, 176}
  },
  { // 3: Nexus Crimson
    "Nexus Crimson",
    {  9,   3,   4},
    {255,  62,  68},
    {255, 176, 146},
    {255, 242, 236},
    {186,  24,  38},
    {255, 150,  56},
    {120,  36,  38},
    {255,  24,  36},
    {214, 104, 255},
    {242, 198, 255}
  }
};

static Palette livePal;
static bool prefsDirty = false;
static uint32_t prefsSaveAtMs = 0;

static constexpr int MAX_PARTICLES   = 96;
static constexpr int MAX_PULSE_RINGS = 8;
static constexpr int MAX_BRANCHES    = 18;
static constexpr int MAX_CHARGES     = 10;
static constexpr int NUM_LOOM_RINGS  = 6;
static constexpr int NUM_LOOM_STRAND = 26;
static constexpr int NUM_YGG_ROOTS   = 18;
static constexpr int NUM_YGG_TRUNK   = 14;
static constexpr int NUM_YGG_CANOPY  = 34;
static constexpr int NUM_YGG_STRANDS = NUM_YGG_ROOTS + NUM_YGG_TRUNK + NUM_YGG_CANOPY;
static constexpr int NUM_YGG_PULSES  = 22;
static constexpr int NUM_STARS       = 56;
static constexpr int NUM_CHAOS_FIBER = 26;

static Particle    particles[MAX_PARTICLES];
static PulseRing   pulseRings[MAX_PULSE_RINGS];
static Branch      branches[MAX_BRANCHES];
static ResetCharge charges[MAX_CHARGES];
static LoomRing    loomRings[NUM_LOOM_RINGS];
static LoomStrand  loomStrands[NUM_LOOM_STRAND];
static YggStrand   yggStrands[NUM_YGG_STRANDS];
static YggPulse    yggPulses[NUM_YGG_PULSES];
static Star        stars[NUM_STARS];
static ChaosFiber  chaosFibers[NUM_CHAOS_FIBER];
static int         branchUidCounter = 1;

// =============================================================================
// 6. I2S AUDIO (MAX98357A TX + INMP441 RX) & ONBOARD RGB LED (GPIO 48)
// =============================================================================
static bool i2sTxReady = false;
static bool i2sRxReady = false;
static float micRmsLevel = 0.0f;

#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
static i2s_chan_handle_t i2sTxChan = nullptr;
static i2s_chan_handle_t i2sRxChan = nullptr;
#endif

static void initAudioI2S() {
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
  // MAX98357A I2S TX (ESP-IDF 5.x / Arduino ESP32 3.x & 4.x)
  i2s_chan_config_t txChanCfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  txChanCfg.dma_desc_num = 4;
  txChanCfg.dma_frame_num = 128;
  txChanCfg.auto_clear = true; // Prevents static/buzzing loop after chime finishes
  if (i2s_new_channel(&txChanCfg, &i2sTxChan, nullptr) == ESP_OK) {
    i2s_std_config_t txStdCfg = {};
    txStdCfg.clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(I2S_SAMPLE_RATE);
    txStdCfg.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO);
    txStdCfg.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    txStdCfg.gpio_cfg.bclk = (gpio_num_t)PIN_I2S_TX_BCLK;
    txStdCfg.gpio_cfg.ws   = (gpio_num_t)PIN_I2S_TX_LRC;
    txStdCfg.gpio_cfg.dout = (gpio_num_t)PIN_I2S_TX_DIN;
    txStdCfg.gpio_cfg.din  = I2S_GPIO_UNUSED;
    if (i2s_channel_init_std_mode(i2sTxChan, &txStdCfg) == ESP_OK &&
        i2s_channel_enable(i2sTxChan) == ESP_OK) {
      i2sTxReady = true;
    }
  }

  // INMP441 I2S RX (32-bit slot width is optimal for INMP441 MEMS microphone)
  i2s_chan_config_t rxChanCfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
  rxChanCfg.dma_desc_num = 4;
  rxChanCfg.dma_frame_num = 128;
  if (i2s_new_channel(&rxChanCfg, nullptr, &i2sRxChan) == ESP_OK) {
    i2s_std_config_t rxStdCfg = {};
    rxStdCfg.clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(I2S_SAMPLE_RATE);
    rxStdCfg.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO);
    rxStdCfg.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT; // L/R wired to GND
    rxStdCfg.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    rxStdCfg.gpio_cfg.bclk = (gpio_num_t)PIN_I2S_RX_SCK;
    rxStdCfg.gpio_cfg.ws   = (gpio_num_t)PIN_I2S_RX_WS;
    rxStdCfg.gpio_cfg.dout = I2S_GPIO_UNUSED;
    rxStdCfg.gpio_cfg.din  = (gpio_num_t)PIN_I2S_RX_SD;
    if (i2s_channel_init_std_mode(i2sRxChan, &rxStdCfg) == ESP_OK &&
        i2s_channel_enable(i2sRxChan) == ESP_OK) {
      i2sRxReady = true;
    }
  }
#else
  // Legacy ESP-IDF 4.x driver/i2s.h fallback
  i2s_config_t txCfg = {};
  txCfg.mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX);
  txCfg.sample_rate = I2S_SAMPLE_RATE;
  txCfg.bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT;
  txCfg.channel_format = I2S_CHANNEL_FMT_ONLY_LEFT;
  txCfg.communication_format = I2S_COMM_FORMAT_STAND_I2S;
  txCfg.dma_buf_count = 4;
  txCfg.dma_buf_len = 128;

  i2s_pin_config_t txPins = {};
  txPins.bck_io_num   = PIN_I2S_TX_BCLK;
  txPins.ws_io_num    = PIN_I2S_TX_LRC;
  txPins.data_out_num = PIN_I2S_TX_DIN;
  txPins.data_in_num  = I2S_PIN_NO_CHANGE;

  if (i2s_driver_install(I2S_NUM_0, &txCfg, 0, nullptr) == ESP_OK &&
      i2s_set_pin(I2S_NUM_0, &txPins) == ESP_OK) {
    i2sTxReady = true;
  }

  i2s_config_t rxCfg = {};
  rxCfg.mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_RX);
  rxCfg.sample_rate = I2S_SAMPLE_RATE;
  rxCfg.bits_per_sample = I2S_BITS_PER_SAMPLE_32BIT;
  rxCfg.channel_format = I2S_CHANNEL_FMT_ONLY_LEFT;
  rxCfg.communication_format = I2S_COMM_FORMAT_STAND_I2S;
  rxCfg.dma_buf_count = 4;
  rxCfg.dma_buf_len = 128;

  i2s_pin_config_t rxPins = {};
  rxPins.bck_io_num   = PIN_I2S_RX_SCK;
  rxPins.ws_io_num    = PIN_I2S_RX_WS;
  rxPins.data_out_num = I2S_PIN_NO_CHANGE;
  rxPins.data_in_num  = PIN_I2S_RX_SD;

  if (i2s_driver_install(I2S_NUM_1, &rxCfg, 0, nullptr) == ESP_OK &&
      i2s_set_pin(I2S_NUM_1, &rxPins) == ESP_OK) {
    i2sRxReady = true;
  }
#endif
}

// Non-blocking brief procedural TVA SFX chime (kind: 0=branch, 1=charge, 2=nexus/slip)
static void playTvaChime(int kind) {
  if (!i2sTxReady || !st.audioEnabled) return;
  static int16_t txBuf[256];
  float f0 = (kind == 1) ? 740.0f : (kind == 2 ? 320.0f : 460.0f);
  float f1 = (kind == 1) ? 1120.0f : (kind == 2 ? 125.0f : 650.0f);

  for (int i = 0; i < 240; i++) {
    float u = (float)i / 239.0f;
    float t = (float)i / (float)I2S_SAMPLE_RATE;
    float env = sinf(u * PI);
    float freq = f0 + (f1 - f0) * u;
    float sig = sinf(TAU * freq * t) * 0.20f * env;
    txBuf[i] = (int16_t)(sig * 32767.0f);
  }
  for (int i = 240; i < 256; i++) txBuf[i] = 0; // Clean silent tail
  size_t written = 0;
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
  i2s_channel_write(i2sTxChan, txBuf, sizeof(txBuf), &written, 0);
#else
  i2s_write(I2S_NUM_0, txBuf, sizeof(txBuf), &written, 0);
#endif
}

static void sampleMicLevel(float dt) {
  if (!i2sRxReady || !st.micReactive) {
    micRmsLevel = dampf(micRmsLevel, 0.0f, 5.0f, dt);
    return;
  }
  static int32_t rxBuf[64];
  size_t bytesRead = 0;
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
  if (i2s_channel_read(i2sRxChan, rxBuf, sizeof(rxBuf), &bytesRead, 0) != ESP_OK || bytesRead == 0) {
    return;
  }
#else
  if (i2s_read(I2S_NUM_1, rxBuf, sizeof(rxBuf), &bytesRead, 0) != ESP_OK || bytesRead == 0) {
    return;
  }
#endif
  int samples = (int)(bytesRead / sizeof(int32_t));
  if (samples <= 0) return;

  // Remove INMP441 DC offset before computing RMS so silence does not falsely trigger chaos
  double mean = 0.0;
  for (int i = 0; i < samples; i++) {
    mean += (double)(rxBuf[i] >> 16) / 32768.0;
  }
  mean /= (double)samples;

  double sumSq = 0.0;
  for (int i = 0; i < samples; i++) {
    double v = ((double)(rxBuf[i] >> 16) / 32768.0) - mean;
    sumSq += v * v;
  }
  float rms = sqrtf((float)(sumSq / (double)samples));
  float norm = clampf((rms - 0.006f) * 14.0f, 0.0f, 1.0f);
  micRmsLevel = dampf(micRmsLevel, norm, 9.0f, dt);
}

static void writeRgbLed(uint8_t r, uint8_t g, uint8_t b) {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  rgbLedWrite(TVA_RGB_LED_PIN, r, g, b);
#else
  neopixelWrite(TVA_RGB_LED_PIN, r, g, b);
#endif
}

static void updateOnboardRgbLed() {
  if (!st.rgbLedEnabled) {
    writeRgbLed(0, 0, 0);
    return;
  }
  float scale = 0.14f + 0.16f * micRmsLevel;
  RGB8 c = livePal.primary;
  if (st.timeSlipEnergy > 0.15f) {
    c = livePal.prune;
    scale = 0.30f;
  } else if (st.nexusActive) {
    c = livePal.alert;
    scale = 0.14f + 0.22f * (0.5f + 0.5f * sinf(st.time * 8.0f));
  }
  writeRgbLed(
    (uint8_t)clampf(c.r * scale, 0.0f, 255.0f),
    (uint8_t)clampf(c.g * scale, 0.0f, 255.0f),
    (uint8_t)clampf(c.b * scale, 0.0f, 255.0f)
  );
}

// =============================================================================
// 7. PARTICLES, RINGS & GEOMETRY INITIALIZATION
// =============================================================================
static void spawnParticle(float x, float y, float vx, float vy, float maxLife, float size, const RGB8& col, float drag = 0.965f) {
  for (int i = 0; i < MAX_PARTICLES; i++) {
    if (!particles[i].active) {
      particles[i] = { true, x, y, vx, vy, drag, maxLife, maxLife, size, col };
      return;
    }
  }
}

static void spawnPulseRing(float x, float y, float maxR, const RGB8& col, float speedMult = 1.0f) {
  for (int i = 0; i < MAX_PULSE_RINGS; i++) {
    if (!pulseRings[i].active) {
      pulseRings[i] = { true, x, y, 3.0f, maxR, fmaxf(maxR * 1.8f, 65.0f) * speedMult, col };
      return;
    }
  }
}

static void updateAndDrawParticles(float dt) {
  for (int i = 0; i < MAX_PARTICLES; i++) {
    Particle& p = particles[i];
    if (!p.active) continue;
    p.life -= dt;
    if (p.life <= 0.0f) {
      p.active = false;
      continue;
    }
    float df = powf(p.drag, dt * 60.0f);
    p.vx *= df;
    p.vy *= df;
    p.x += p.vx * dt;
    p.y += p.vy * dt;
    if (p.x < -8 || p.x > W + 8 || p.y < -8 || p.y > H + 8) {
      p.active = false;
      continue;
    }
    float u = p.life / p.maxLife;
    uint16_t col = to565(p.col, clampf(u * 1.25f, 0.15f, 1.0f));
    int r = (int)(p.size * (0.4f + 0.6f * u));
    if (r <= 1) frameBuf.drawPixel((int)p.x, (int)p.y, col);
    else frameBuf.fillCircle((int)p.x, (int)p.y, r, col);
  }
}

static void updateAndDrawPulseRings(float dt) {
  for (int i = 0; i < MAX_PULSE_RINGS; i++) {
    PulseRing& rg = pulseRings[i];
    if (!rg.active) continue;
    rg.r += rg.speed * dt;
    float t = rg.r / rg.maxR;
    if (t >= 1.0f) {
      rg.active = false;
      continue;
    }
    float fade = 1.0f - smoothstepf(t);
    frameBuf.drawCircle((int)rg.x, (int)rg.y, (int)rg.r, to565(rg.col, fade));
    if (rg.r > 3.0f) {
      frameBuf.drawCircle((int)rg.x, (int)rg.y, (int)(rg.r - 1.5f), to565(livePal.pruneHot, fade * 0.65f));
    }
  }
}

static void initStaticGeometry() {
  // Starfield
  for (int i = 0; i < NUM_STARS; i++) {
    stars[i] = {
      randf() * W,
      randf() * H,
      0.3f + randf() * 1.1f,
      randf() * TAU,
      0.8f + randf() * 1.8f,
      randf() < 0.35f
    };
  }

  // Temporal Loom 3D tapered turbine rings
  const float rX[NUM_LOOM_RINGS]   = { -0.74f, -0.50f, -0.26f, -0.04f,  0.18f,  0.42f };
  const float rRad[NUM_LOOM_RINGS] = {  0.60f,  0.49f,  0.37f,  0.24f,  0.15f,  0.10f };
  const float rSpd[NUM_LOOM_RINGS] = {  0.25f, -0.40f,  0.58f, -0.82f,  1.05f, -0.65f };
  const int   rSeg[NUM_LOOM_RINGS] = {  10,     8,      8,      6,      6,      4     };
  for (int i = 0; i < NUM_LOOM_RINGS; i++) {
    loomRings[i] = { rX[i], rRad[i], (i < 4 ? 2.4f : 1.6f), rSeg[i], rSpd[i], i * 0.9f, i < 4 };
  }

  for (int i = 0; i < NUM_LOOM_STRAND; i++) {
    loomStrands[i] = {
      ((float)i / NUM_LOOM_STRAND) * TAU + (randf() - 0.5f) * 0.25f,
      0.22f + powf(randf(), 0.72f) * 0.85f,
      2.8f + randf() * 2.4f,
      3.0f + randf() * 3.2f,
      0.04f + randf() * 0.08f,
      0.80f + randf() * 0.75f,
      randf() * TAU,
      randf(),
      (i % 5 == 0),
      (i % 7 == 0)
    };
  }

  // Yggdrasil 3D roots + trunk + arching canopy
  const float GOLDEN_ANGLE = 2.39996323f;
  int idx = 0;
  for (int i = 0; i < NUM_YGG_ROOTS; i++, idx++) {
    yggStrands[idx] = {
      0,
      i * GOLDEN_ANGLE,
      ((i % 2 == 0) ? 1.0f : -1.0f) * (0.65f + randf() * 0.7f),
      0.44f + randf() * 0.78f,
      0.78f + randf() * 0.34f,
      0.0f, 0.22f,
      randf() * TAU, 0.28f + randf() * 0.25f,
      (i % 4 == 0), (i % 7 == 0), false, 0.0f, 0.0f
    };
  }
  for (int i = 0; i < NUM_YGG_TRUNK; i++, idx++) {
    yggStrands[idx] = {
      1,
      ((float)i / NUM_YGG_TRUNK) * TAU,
      ((i % 2 == 0) ? 1.0f : -1.0f) * (2.0f + (i % 4) * 0.3f),
      0.08f + (i % 5) * 0.024f,
      0.0f, 0.0f, 0.0f,
      randf() * TAU, 0.30f + randf() * 0.22f,
      (i % 3 == 0), (i % 6 == 0), false, 0.0f, 0.0f
    };
  }
  for (int i = 0; i < NUM_YGG_CANOPY; i++, idx++) {
    float t = (float)i / NUM_YGG_CANOPY;
    bool outer = (i % 3 != 0);
    yggStrands[idx] = {
      2,
      i * GOLDEN_ANGLE + (randf() - 0.5f) * 0.16f,
      (randf() - 0.5f) * 1.0f,
      outer ? (0.48f + powf(t, 0.65f) * 0.78f) : (0.20f + randf() * 0.44f),
      outer ? -(0.46f + (1.0f - fabsf(t - 0.5f) * 1.2f) * 0.48f) : -(0.62f + randf() * 0.34f),
      outer ? (0.14f + randf() * 0.24f) : (0.04f + randf() * 0.10f),
      -0.14f - randf() * 0.14f,
      randf() * TAU, 0.24f + randf() * 0.32f,
      (i % 4 == 0), (i % 6 == 0),
      (randf() < 0.65f),
      ((randf() < 0.5f) ? -1.0f : 1.0f) * (0.22f + randf() * 0.34f),
      -0.06f - randf() * 0.14f
    };
  }
  for (int i = 0; i < NUM_YGG_PULSES; i++) {
    yggPulses[i] = {
      (int)(esp_random() % NUM_YGG_ROOTS),
      NUM_YGG_ROOTS + NUM_YGG_TRUNK + (int)(esp_random() % NUM_YGG_CANOPY),
      randf(),
      0.08f + randf() * 0.09f,
      (randf() < 0.45f)
    };
  }

  // Multiverse Chaos fibers
  const RGB8 chaosCols[5] = {
    {255, 184,  68},
    { 16, 255, 146},
    { 66, 226, 255},
    {255,  62,  82},
    {204, 114, 255}
  };
  for (int i = 0; i < NUM_CHAOS_FIBER; i++) {
    chaosFibers[i] = {
      ((float)i / NUM_CHAOS_FIBER) * TAU + (randf() - 0.5f) * 0.15f,
      (randf() - 0.5f) * 1.2f,
      ((randf() < 0.5f) ? -1.0f : 1.0f) * (0.45f + randf() * 1.05f),
      0.55f + randf() * 0.80f,
      0.05f + randf() * 0.10f,
      2.2f + randf() * 2.5f,
      randf() * TAU,
      0.22f + randf() * 0.28f,
      randf(),
      0.38f + randf() * 0.32f,
      ((randf() < 0.5f) ? -1.0f : 1.0f) * (0.35f + randf() * 0.5f),
      (randf() - 0.5f) * 0.5f,
      chaosCols[i % 5]
    };
  }
}

// =============================================================================
// 8. SACRED TIMELINE BRANCHES & RESET CHARGE PRUNING (TIP-TO-ROOT BURN)
// =============================================================================
static constexpr float RL_CENTER = H * 0.5f;
static constexpr float RL_SPAN   = 64.0f;
static constexpr float RL_TOP    = RL_CENTER - RL_SPAN;
static constexpr float RL_BOT    = RL_CENTER + RL_SPAN;

static inline float evalSpineY(float x, float flowT) {
  return RL_CENTER
       + sinf(x * 0.022f - flowT * 0.48f) * 2.6f
       + cosf(x * 0.052f - flowT * 0.78f) * 1.1f;
}

static Pt2 evalBranchPt(int idx, float u, float flowT, int depth = 0) {
  const Branch& b = branches[idx];
  float ox = b.startX;
  float oy = b.startY;

  if (depth < 4 && b.parentIdx >= 0 && b.parentIdx < MAX_BRANCHES &&
      branches[b.parentIdx].active && !branches[b.parentIdx].dead &&
      branches[b.parentIdx].uid == b.parentUid) {
    Pt2 pp = evalBranchPt(b.parentIdx, b.parentU, flowT, depth + 1);
    ox = pp.x;
    oy = pp.y;
  } else if (b.gen == 0) {
    oy = evalSpineY(ox, flowT);
  }

  float curLen = b.maxLen * b.progress;
  float px = ox + u * curLen;
  float ease = powf(clampf(u, 0.0f, 1.0f), b.bend);
  float wave = sinf(u * 3.8f - flowT * 0.90f + b.phase) * (2.5f + 4.5f * u) * (0.45f + st.chaos * 0.55f);
  float py = oy + (float)b.dir * (ease * b.amp * b.progress) + wave * u * u;
  return { px, py };
}

static int spawnBranch(float xOverride = -1.0f, int dirOverride = 0, int gen = 0, int parentIdx = -1, float parentU = 0.0f, bool forceNexus = false) {
  int slot = -1;
  for (int i = 0; i < MAX_BRANCHES; i++) {
    if (!branches[i].active) { slot = i; break; }
  }
  if (slot < 0) return -1;

  Branch& b = branches[slot];
  b.active = true;
  b.uid = branchUidCounter++;
  generateBranchCode(b.label, sizeof(b.label));
  b.gen = gen;
  b.parentIdx = parentIdx;
  b.parentUid = (parentIdx >= 0 && parentIdx < MAX_BRANCHES) ? branches[parentIdx].uid : -1;
  b.parentU = parentU;
  b.startX = (xOverride >= 0.0f) ? clampf(xOverride, 18.0f, W - 44.0f) : (24.0f + randf() * (W * 0.56f));
  if (parentIdx >= 0 && parentIdx < MAX_BRANCHES && branches[parentIdx].active) {
    Pt2 fp = evalBranchPt(parentIdx, parentU, st.flowTime);
    b.startX = fp.x;
    b.startY = fp.y;
  } else {
    b.startY = evalSpineY(b.startX, st.flowTime);
  }
  b.dir = (dirOverride != 0) ? dirOverride : ((randf() < 0.5f) ? -1 : 1);
  b.progress = 0.03f;
  b.growthRate = (forceNexus ? 0.14f : (gen == 0 ? 0.055f + randf() * 0.045f : 0.08f + randf() * 0.05f)) + st.chaos * 0.05f;
  b.maxLen = forceNexus ? (82.0f + randf() * 44.0f) : (gen == 0 ? (60.0f + randf() * 58.0f) : (26.0f + randf() * 28.0f));
  b.amp = forceNexus ? (RL_SPAN * (1.12f + randf() * 0.22f)) : (gen == 0 ? (RL_SPAN * (0.45f + randf() * (0.55f + st.chaos * 0.35f))) : (RL_SPAN * (0.24f + randf() * 0.22f)));
  b.bend = 1.85f + randf() * 0.50f;
  b.phase = randf() * TAU;
  b.forkCount = 0;
  b.maxForks = (gen == 0) ? 2 : (gen == 1 ? 1 : 0);
  b.crossedRedline = false;
  b.variance = 0.0f;
  b.age = 0.0f;
  b.hasCharge = false;
  b.pruning = false;
  b.surviveEndU = 1.0f;
  b.dead = false;

  if (gen == 0) playTvaChime(0);
  for (int k = 0; k < 5; k++) {
    spawnParticle(b.startX, b.startY, 12.0f + randf() * 26.0f, b.dir * (6.0f + randf() * 18.0f),
                  0.6f + randf() * 0.5f, 1.3f, forceNexus ? livePal.alert : livePal.hot);
  }
  return slot;
}

static void deployResetCharge(int branchIdx, float dropU = 0.96f, float delay = 0.0f) {
  if (branchIdx < 0 || branchIdx >= MAX_BRANCHES) return;
  Branch& b = branches[branchIdx];
  if (!b.active || b.dead || b.hasCharge) return;

  for (int i = 0; i < MAX_CHARGES; i++) {
    if (charges[i].phase == CHG_IDLE) {
      b.hasCharge = true;
      charges[i] = {
        CHG_WAITING,
        branchIdx,
        b.uid,
        clampf(dropU, 0.12f, 0.98f),
        delay,
        0.0f,
        0.42f,
        0.58f + b.gen * 0.22f,
        b.startX,
        b.startY
      };
      return;
    }
  }
}

static void deployAllResetCharges() {
  st.nexusHoldTimer = 0.0f;
  st.loomOverloadTimer = 0.0f;
  st.loomStress = fmaxf(0.30f, st.loomStress * 0.45f);

  if (st.mode == MODE_SACRED_TIMELINE) {
    int cnt = 0;
    for (int i = 0; i < MAX_BRANCHES; i++) {
      if (branches[i].active && !branches[i].dead && !branches[i].hasCharge && branches[i].gen == 0) {
        deployResetCharge(i, 0.96f, cnt * 0.11f);
        cnt++;
      }
    }
    if (cnt == 0) playTvaChime(1);
  } else {
    playTvaChime(1);
    spawnPulseRing(W * 0.5f, H * 0.5f, 96.0f, livePal.prune, 0.9f);
    for (int k = 0; k < 20; k++) {
      float a = ((float)k / 20.0f) * TAU;
      float spd = 35.0f + randf() * 75.0f;
      spawnParticle(W * 0.5f, H * 0.5f, cosf(a) * spd, sinf(a) * spd, 0.8f + randf() * 0.4f, 1.8f,
                    (k % 2 == 0) ? livePal.prune : livePal.hot);
    }
  }
}

static void updateAndDrawResetCharges(float dt) {
  for (int i = 0; i < MAX_CHARGES; i++) {
    ResetCharge& ch = charges[i];
    if (ch.phase == CHG_IDLE) continue;
    Branch& b = branches[ch.branchIdx];

    if (ch.phase == CHG_WAITING) {
      if (!b.active || b.dead || b.uid != ch.branchUid) { ch.phase = CHG_IDLE; continue; }
      ch.delay -= dt;
      if (ch.delay <= 0.0f) {
        ch.phase = CHG_ARMING;
        ch.timer = 0.0f;
        playTvaChime(1);
      }
      continue;
    }

    if (ch.phase == CHG_ARMING) {
      if (!b.active || b.dead || b.uid != ch.branchUid) { ch.phase = CHG_IDLE; continue; }
      ch.timer += dt;
      float u = clampf(ch.timer / ch.armDuration, 0.0f, 1.0f);
      Pt2 pt = evalBranchPt(ch.branchIdx, ch.dropU, st.flowTime);

      int lockR = (int)lerpf(14.0f, 4.0f, smoothstepf(u));
      frameBuf.drawCircle((int)pt.x, (int)pt.y, lockR, to565(livePal.prune, 0.5f + 0.5f * u));
      frameBuf.fillRect((int)pt.x - 2, (int)pt.y - 3, 4, 6, to565(livePal.hot));
      frameBuf.fillRect((int)pt.x - 1, (int)pt.y - 1, 2, 2, to565(livePal.pruneHot));

      if (u >= 1.0f) {
        ch.phase = CHG_BURNING;
        ch.timer = 0.0f;
        b.pruning = true;
        b.surviveEndU = ch.dropU;
        playTvaChime(2);
        spawnPulseRing(pt.x, pt.y, 32.0f, livePal.prune, 1.1f);
        for (int k = 0; k < 14; k++) {
          float a = randf() * TAU;
          float spd = 18.0f + randf() * 64.0f;
          spawnParticle(pt.x, pt.y, cosf(a) * spd, sinf(a) * spd, 0.6f + randf() * 0.5f, 1.6f,
                        (k % 2 == 0) ? livePal.prune : livePal.hot);
        }
      }
      continue;
    }

    if (ch.phase == CHG_BURNING) {
      if (!b.active || b.uid != ch.branchUid) { ch.phase = CHG_IDLE; continue; }
      float rate = ch.burnSpeed * (0.75f + st.speed * 0.45f);
      b.surviveEndU = fmaxf(0.0f, b.surviveEndU - rate * dt);

      // Cascade burn to any child sub-branches once cut front crosses their root
      for (int c = 0; c < MAX_BRANCHES; c++) {
        Branch& child = branches[c];
        if (child.active && !child.dead && child.parentIdx == ch.branchIdx &&
            child.parentUid == b.uid && !child.hasCharge &&
            b.surviveEndU <= child.parentU + 0.04f) {
          deployResetCharge(c, 0.96f, 0.0f);
        }
      }

      Pt2 cutPt = evalBranchPt(ch.branchIdx, b.surviveEndU, st.flowTime);
      frameBuf.fillCircle((int)cutPt.x, (int)cutPt.y, 7, to565(livePal.prune, 0.48f));
      frameBuf.fillCircle((int)cutPt.x, (int)cutPt.y, 4, to565(livePal.pruneHot, 0.90f));
      frameBuf.fillCircle((int)cutPt.x, (int)cutPt.y, 2, to565(livePal.core));

      // Disintegration violet-gold temporal ash
      for (int k = 0; k < 2; k++) {
        spawnParticle(cutPt.x + (randf() - 0.5f) * 4.0f, cutPt.y + (randf() - 0.5f) * 4.0f,
                      12.0f + randf() * 28.0f, b.dir * (8.0f + randf() * 24.0f),
                      0.55f + randf() * 0.5f, 1.4f,
                      (randf() < 0.65f) ? livePal.prune : livePal.hot);
      }

      if (b.surviveEndU <= 0.01f) {
        Pt2 rootPt = evalBranchPt(ch.branchIdx, 0.0f, st.flowTime);
        ch.sealX = rootPt.x;
        ch.sealY = rootPt.y;
        ch.phase = CHG_SEALING;
        ch.timer = 0.0f;
        b.dead = true;
        spawnPulseRing(rootPt.x, rootPt.y, 18.0f, livePal.hot, 1.2f);
      }
      continue;
    }

    if (ch.phase == CHG_SEALING) {
      ch.timer += dt;
      float u = clampf(ch.timer / 0.36f, 0.0f, 1.0f);
      float fade = 1.0f - smoothstepf(u);
      int r = (int)(4.0f + u * 11.0f);
      frameBuf.drawCircle((int)ch.sealX, (int)ch.sealY, r, to565(livePal.hot, fade));
      frameBuf.fillCircle((int)ch.sealX, (int)ch.sealY, (int)(3.0f * fade), to565(livePal.core, fade));
      if (u >= 1.0f) ch.phase = CHG_IDLE;
    }
  }
}

// =============================================================================
// 9. PALETTE MORPHING & SHARED TVA MONITOR BACKDROP
// =============================================================================
static void updatePalette(float dt) {
  int pIdx = clampi(st.paletteIdx, 0, 3);
  const Palette& dst = PALETTES[pIdx];
  auto stepRGB = [&](RGB8& cur, const RGB8& tgt) {
    cur.r = dampf(cur.r, tgt.r, 5.0f, dt);
    cur.g = dampf(cur.g, tgt.g, 5.0f, dt);
    cur.b = dampf(cur.b, tgt.b, 5.0f, dt);
  };
  stepRGB(livePal.bg,        dst.bg);
  stepRGB(livePal.primary,   dst.primary);
  stepRGB(livePal.hot,       dst.hot);
  stepRGB(livePal.core,      dst.core);
  stepRGB(livePal.secondary, dst.secondary);
  stepRGB(livePal.accent2,   dst.accent2);
  stepRGB(livePal.grid,      dst.grid);
  stepRGB(livePal.alert,     dst.alert);
  stepRGB(livePal.prune,     dst.prune);
  stepRGB(livePal.pruneHot,  dst.pruneHot);
}

static void drawTvaGridBackdrop() {
  frameBuf.fillSprite(to565(livePal.bg));
  uint16_t gridCol = to565(livePal.grid, 0.34f);
  for (int x = 24; x < W; x += 24) frameBuf.drawFastVLine(x, 0, H, gridCol);
  for (int y = 24; y < H; y += 24) frameBuf.drawFastHLine(0, y, W, gridCol);
}

// =============================================================================
// 10. MODE 0: SACRED TIMELINE (3D BRAIDED SPINE, RED LINES & RESET CHARGES)
// =============================================================================
static void renderSacredTimeline(float dt) {
  drawTvaGridBackdrop();
  const float flowT = st.flowTime;

  // Dashed Upper & Lower Red Lines
  uint16_t redCol = to565(st.nexusActive ? livePal.alert : livePal.secondary, 0.72f);
  int dashShift = ((int)(flowT * 14.0f)) % 12;
  for (int x = -dashShift; x < W; x += 12) {
    int sx = (x < 0) ? 0 : x;
    int sw = (x < 0) ? (6 + x) : 6;
    if (sw > 0) {
      frameBuf.drawFastHLine(sx, (int)RL_TOP, sw, redCol);
      frameBuf.drawFastHLine(sx, (int)RL_BOT, sw, redCol);
    }
  }

  // 3D Helical Braided Filaments (Back half -> Glowing Core -> Front half)
  const int braidCount = 6 + (int)(st.detail * 8.0f);
  const int segs = 36;
  auto drawBraidPass = [&](bool frontOnly) {
    for (int b = 0; b < braidCount; b++) {
      float phase = ((float)b / braidCount) * TAU;
      float rad = 3.5f + (b % 4) * 2.2f + (st.chaos + micRmsLevel * 0.4f) * 2.5f;
      float freq = 0.028f + (b % 3) * 0.006f;
      float spd = 1.2f + (b % 4) * 0.22f;

      for (int s = 0; s < segs; s++) {
        float x0 = (float)s * (W / (float)segs);
        float x1 = (float)(s + 1) * (W / (float)segs);
        float xm = 0.5f * (x0 + x1);
        float am = xm * freq - flowT * spd + phase;
        float zm = sinf(am);
        if ((zm >= 0.0f) != frontOnly) continue;

        float y0 = evalSpineY(x0, flowT) + cosf(x0 * freq - flowT * spd + phase) * rad;
        float y1 = evalSpineY(x1, flowT) + cosf(x1 * freq - flowT * spd + phase) * rad;
        float depth = 0.45f + 0.55f * (0.5f + 0.5f * zm);
        RGB8 col = (b % 4 == 0) ? livePal.core : ((b % 2 == 0) ? livePal.hot : livePal.primary);
        frameBuf.drawLine((int)x0, (int)y0, (int)x1, (int)y1, to565(col, depth * 0.85f));
      }
    }
  };

  drawBraidPass(false);

  // Incandescent Sacred Timeline Spine
  uint16_t auraCol = to565(livePal.primary, 0.36f);
  uint16_t hotCol  = to565(livePal.hot, 0.88f);
  uint16_t coreCol = to565(livePal.core);
  for (int x = 0; x < W - 4; x += 4) {
    int y0 = (int)evalSpineY((float)x, flowT);
    int y1 = (int)evalSpineY((float)(x + 4), flowT);
    frameBuf.drawLine(x, y0 - 4, x + 4, y1 - 4, auraCol);
    frameBuf.drawLine(x, y0 + 4, x + 4, y1 + 4, auraCol);
    frameBuf.drawLine(x, y0 - 2, x + 4, y1 - 2, hotCol);
    frameBuf.drawLine(x, y0 + 2, x + 4, y1 + 2, hotCol);
    frameBuf.drawLine(x, y0 - 1, x + 4, y1 - 1, hotCol);
    frameBuf.drawLine(x, y0 + 1, x + 4, y1 + 1, hotCol);
    frameBuf.drawLine(x, y0,     x + 4, y1,     coreCol);
  }

  // Slow gliding energy swells along the spine
  for (int p = 0; p < 3; p++) {
    float u = fmodf(flowT * (0.08f + p * 0.03f) + p * 0.33f, 1.0f);
    float px = u * W;
    float py = evalSpineY(px, flowT);
    frameBuf.fillCircle((int)px, (int)py, 6, to565(livePal.hot, 0.45f));
    frameBuf.fillCircle((int)px, (int)py, 3, to565(livePal.core, 0.90f));
  }

  drawBraidPass(true);

  // Update & Draw Organic Branches
  bool anyNexus = (st.nexusHoldTimer > 0.0f);
  float maxVar = 0.0f;

  for (int i = 0; i < MAX_BRANCHES; i++) {
    Branch& b = branches[i];
    if (!b.active) continue;
    if (b.dead) { b.active = false; continue; }

    b.age += dt;
    if (!b.pruning) {
      b.progress = fminf(1.0f, b.progress + b.growthRate * st.speed * dt);
    }

    if (b.gen == 0 && !b.pruning) {
      b.startX += 5.5f * st.speed * dt;
      b.startY = evalSpineY(b.startX, flowT);
      if (b.startX > W + 30.0f) { b.dead = true; b.active = false; continue; }
    } else if (b.gen > 0) {
      // Clean up sub-branches if their parent expired or was pruned
      if (b.parentIdx < 0 || !branches[b.parentIdx].active ||
          branches[b.parentIdx].dead || branches[b.parentIdx].uid != b.parentUid) {
        b.dead = true;
        b.active = false;
        continue;
      }
    }

    // Organic secondary sub-branching
    if (!b.pruning && b.progress > 0.36f && b.forkCount < b.maxForks &&
        randf() < dt * (0.35f + st.chaos * 0.85f) * st.speed) {
      float fu = 0.32f + randf() * 0.44f;
      Pt2 fp = evalBranchPt(i, fu, flowT);
      spawnBranch(fp.x, (randf() < 0.72f) ? b.dir : -b.dir, b.gen + 1, i, fu, false);
      b.forkCount++;
    }

    float endU = b.pruning ? b.surviveEndU : 1.0f;
    if (endU <= 0.01f) continue;

    int steps = clampi((int)(18.0f * endU), 6, 18);
    float maxExc = 0.0f;
    Pt2 prev = evalBranchPt(i, 0.0f, flowT);

    // Pre-check tip excursion for smooth gold->crimson color transition
    Pt2 tipPreview = evalBranchPt(i, endU, flowT);
    maxExc = fabsf(tipPreview.y - RL_CENTER) / RL_SPAN;
    b.variance = maxExc * 100.0f;
    if (b.variance > maxVar) maxVar = b.variance;
    if (maxExc >= 0.96f) {
      b.crossedRedline = true;
      anyNexus = true;
    }

    float alertMix = b.crossedRedline ? 1.0f : smoothstepf((maxExc - 0.56f) / 0.42f);
    RGB8 bCol = mixRGB(livePal.primary, livePal.alert, alertMix);
    RGB8 bHot = mixRGB(livePal.hot, livePal.alert, alertMix * 0.72f);
    uint16_t glow565 = to565(bCol, b.gen == 0 ? 0.55f : 0.38f);
    uint16_t line565 = to565(bHot, b.gen == 0 ? 0.96f : 0.72f);

    for (int s = 1; s <= steps; s++) {
      float u = endU * ((float)s / (float)steps);
      Pt2 cur = evalBranchPt(i, u, flowT);
      if (b.gen == 0) {
        frameBuf.drawLine((int)prev.x, (int)prev.y - 1, (int)cur.x, (int)cur.y - 1, glow565);
        frameBuf.drawLine((int)prev.x, (int)prev.y + 1, (int)cur.x, (int)cur.y + 1, glow565);
      }
      frameBuf.drawLine((int)prev.x, (int)prev.y, (int)cur.x, (int)cur.y, line565);
      prev = cur;
    }

    // Glowing tip & dynamic randomized branch ID callout
    if (!b.pruning) {
      frameBuf.fillCircle((int)prev.x, (int)prev.y, b.gen == 0 ? 3 : 2, to565(livePal.core));
      if (st.hudEnabled && b.gen == 0 && b.progress > 0.25f) {
        frameBuf.setTextSize(1);
        frameBuf.setTextColor(to565(b.crossedRedline ? livePal.alert : livePal.hot, 0.94f));
        int lx = clampi((int)prev.x + 4, 2, W - 58);
        int ly = clampi((int)prev.y - 6, 18, H - 24);
        frameBuf.drawString(b.label, lx, ly);
      }
    }
  }

  updateAndDrawResetCharges(dt);

  st.nexusActive = anyNexus;
  st.variancePct = maxVar;
}

// =============================================================================
// 11. MODE 1: TEMPORAL LOOM (SEASON 2 3D PERSPECTIVE FUNNEL & REACTOR)
// =============================================================================
static float loomFunnelRadius(float lx, float stress, bool overloaded) {
  if (lx < -0.56f) {
    float t = clampf((-0.56f - lx) / 0.9f, 0.0f, 1.0f);
    return 0.56f + t * 0.36f + (overloaded ? sinf(t * PI) * 0.14f : 0.0f);
  }
  if (lx < 0.16f) {
    float u = (lx + 0.56f) / 0.72f;
    float base = lerpf(0.56f, 0.055f, smoothstepf(u));
    float clog = fmaxf(0.0f, stress - 0.72f) * 0.28f * expf(-powf((lx + 0.28f) / 0.25f, 2.0f));
    return base + clog;
  }
  return 0.050f + (overloaded ? clampf((lx - 0.16f) * 0.08f, 0.0f, 0.12f) : 0.0f);
}

static void renderTemporalLoom(float dt) {
  drawTvaGridBackdrop();

  const float flowT = st.flowTime;
  const bool overloaded = (st.loomOverloadTimer > 0.0f) || (st.nexusHoldTimer > 0.0f) || (st.chaos > 0.82f);
  const float targetStress = overloaded ? 1.40f : (0.36f + (st.chaos + micRmsLevel * 0.35f) * 0.62f);
  st.loomStress = dampf(st.loomStress, targetStress, 2.2f, dt);

  st.loomTelemetryTimer -= dt;
  if (st.loomTelemetryTimer <= 0.0f) {
    st.loomTelemetryTimer = overloaded ? 0.55f : 2.1f;
    snprintf(st.loomIntakeId, sizeof(st.loomIntakeId), "%lu.%lu",
             (unsigned long)randomUniverseNumber(), (unsigned long)(1 + (esp_random() % 9)));
  }

  const float cx = W * 0.50f;
  const float cy = H * 0.48f;
  const float scale = 112.0f;
  const float yaw = -0.34f + sinf(flowT * 0.28f) * 0.12f;
  const float pitch = 0.14f + cosf(flowT * 0.22f) * 0.06f;
  const float cosY = cosf(yaw), sinY = sinf(yaw);
  const float cosP = cosf(pitch), sinP = sinf(pitch);
  const float shake = overloaded ? 2.2f : 0.0f;
  const float shX = (randf() - 0.5f) * shake;
  const float shY = (randf() - 0.5f) * shake;

  auto proj3D = [&](float lx, float ly, float lz) -> Pt3Proj {
    float x1 = lx * cosY - lz * sinY;
    float z1 = lx * sinY + lz * cosY;
    float y2 = ly * cosP - z1 * sinP;
    float z2 = ly * sinP + z1 * cosP;
    float fov = 3.0f;
    float p = fov / fmaxf(0.45f, fov + z2 + 0.55f);
    return { cx + shX + x1 * scale * p, cy + shY + y2 * scale * p, z2, p };
  };

  const float spinMult = (0.52f + st.loomStress * 0.90f) * st.speed;
  Pt3Proj throatPt = proj3D(-0.08f, 0.0f, 0.0f);

  // Chamber Furnace Glow
  frameBuf.fillCircle((int)throatPt.x, (int)throatPt.y, overloaded ? 42 : 30,
                      to565(overloaded ? livePal.alert : livePal.primary, 0.24f));

  auto drawLoomRingsPass = [&](bool frontPass) {
    // 6 Gantry Rails
    for (int rail = 0; rail < 6; rail++) {
      float ba = ((float)rail / 6.0f) * TAU + 0.3f;
      Pt3Proj mc = proj3D(-0.14f, 0.0f, 0.0f);
      Pt3Proj mp = proj3D(-0.14f, cosf(ba) * 0.36f, sinf(ba) * 0.36f);
      if ((mp.z < mc.z) != frontPass) continue;

      uint16_t rCol = to565(overloaded ? livePal.alert : livePal.secondary, frontPass ? 0.65f : 0.28f);
      Pt3Proj prev = proj3D(loomRings[0].x, cosf(ba) * (loomRings[0].r + 0.05f), sinf(ba) * (loomRings[0].r + 0.05f));
      for (int r = 1; r < NUM_LOOM_RINGS; r++) {
        Pt3Proj cur = proj3D(loomRings[r].x, cosf(ba) * (loomRings[r].r + 0.05f), sinf(ba) * (loomRings[r].r + 0.05f));
        frameBuf.drawLine((int)prev.x, (int)prev.y, (int)cur.x, (int)cur.y, rCol);
        prev = cur;
      }
    }

    // Counter-Rotating 3D Turbine Rings
    for (int oi = 0; oi < NUM_LOOM_RINGS; oi++) {
      int rIdx = frontPass ? (NUM_LOOM_RINGS - 1 - oi) : oi;
      const LoomRing& rg = loomRings[rIdx];
      Pt3Proj cProj = proj3D(rg.x, 0.0f, 0.0f);
      float rot = flowT * rg.speed * spinMult + rg.phase;
      RGB8 rRGB = (overloaded && rIdx <= 3) ? mixRGB(livePal.primary, livePal.alert, 0.65f) : livePal.primary;
      const int steps = 28;
      for (int s = 0; s < steps; s++) {
        float a0 = ((float)s / steps) * TAU;
        float a1 = ((float)(s + 1) / steps) * TAU;
        float am = 0.5f * (a0 + a1);
        Pt3Proj p0 = proj3D(rg.x, cosf(a0) * rg.r, sinf(a0) * rg.r);
        Pt3Proj p1 = proj3D(rg.x, cosf(a1) * rg.r, sinf(a1) * rg.r);
        Pt3Proj pm = proj3D(rg.x, cosf(am) * rg.r, sinf(am) * rg.r);
        if ((pm.z < cProj.z) != frontPass) continue;

        float df = frontPass ? 1.0f : 0.42f;
        float rel = fmodf(fmodf(am - rot, TAU) + TAU, TAU);
        float segPh = (rel / TAU) * rg.segs;
        float frac = segPh - floorf(segPh);

        uint16_t col = (frac < 0.55f)
          ? to565((frac < 0.16f) ? livePal.core : rRGB, 0.92f * df)
          : to565(livePal.secondary, 0.36f * df);
        frameBuf.drawLine((int)p0.x, (int)p0.y, (int)p1.x, (int)p1.y, col);
        if (frontPass && frac < 0.55f) {
          frameBuf.drawLine((int)p0.x, (int)p0.y + 1, (int)p1.x, (int)p1.y + 1, to565(rRGB, 0.48f));
        }
      }
    }
  };

  // Back half of 3D Loom rings
  drawLoomRingsPass(false);

  // Raw intake timelines swirling in & braiding into the Sacred Timeline beam
  const int activeStrands = clampi(12 + (int)(st.detail * (NUM_LOOM_STRAND - 12)), 1, NUM_LOOM_STRAND);
  const int segs = 16;
  for (int i = 0; i < activeStrands; i++) {
    const LoomStrand& ls = loomStrands[i];
    RGB8 col = (overloaded && ls.isRogue) ? livePal.alert : (ls.isCore ? livePal.core : (i % 2 == 0 ? livePal.hot : livePal.primary));
    uint16_t s565 = to565(col, ls.isCore ? 0.92f : 0.62f);

    Pt3Proj prev = {0, 0, 0, 1};
    for (int s = 0; s <= segs; s++) {
      float u = (float)s / segs;
      float lx = lerpf(-1.45f, 1.45f, u);
      float fR = loomFunnelRadius(lx, st.loomStress, overloaded);
      float tighten = smoothstepf(clampf((lx + 0.52f) / 0.74f, 0.0f, 1.0f));
      float rBase = fR * lerpf(ls.radialTier, 0.24f + ls.radialTier * 0.45f, tighten);
      float twAng = ls.angle + lx * ls.twistRate * (1.0f + tighten * 2.2f) - flowT * (1.3f + tighten * 1.8f) * ls.speed;
      float rawTurb = (1.0f - tighten * 0.82f) * (0.7f + st.chaos * 1.0f);
      float wR = sinf(u * ls.waveFreq * PI - flowT * 2.4f * ls.speed + ls.phase) * ls.waveAmp * rawTurb;
      float r = fmaxf(0.01f, rBase + wR);
      Pt3Proj cur = proj3D(lx, cosf(twAng) * r, sinf(twAng) * r);
      if (s > 0) frameBuf.drawLine((int)prev.x, (int)prev.y, (int)cur.x, (int)cur.y, s565);
      prev = cur;
    }
  }

  // Blinding output beam right of throat
  Pt3Proj bStart = proj3D(-0.18f, 0.0f, 0.0f);
  Pt3Proj bEnd   = proj3D( 1.50f, 0.0f, 0.0f);
  frameBuf.drawLine((int)bStart.x, (int)bStart.y - 2, (int)bEnd.x, (int)bEnd.y - 2, to565(livePal.primary, 0.55f));
  frameBuf.drawLine((int)bStart.x, (int)bStart.y + 2, (int)bEnd.x, (int)bEnd.y + 2, to565(livePal.primary, 0.55f));
  frameBuf.drawLine((int)bStart.x, (int)bStart.y - 1, (int)bEnd.x, (int)bEnd.y - 1, to565(livePal.hot, 0.88f));
  frameBuf.drawLine((int)bStart.x, (int)bStart.y + 1, (int)bEnd.x, (int)bEnd.y + 1, to565(livePal.hot, 0.88f));
  frameBuf.drawLine((int)bStart.x, (int)bStart.y,     (int)bEnd.x, (int)bEnd.y,     to565(livePal.core));

  // Interactive Loom Surge Collar
  if (st.loomSurgeActive) {
    st.loomSurgeU += dt * 0.90f * st.speed;
    if (st.loomSurgeU >= 1.0f) st.loomSurgeActive = false;
    else {
      float wx = lerpf(-1.1f, 1.1f, st.loomSurgeU);
      float wr = loomFunnelRadius(wx, st.loomStress, overloaded) * 1.25f;
      Pt3Proj prev = proj3D(wx, wr, 0.0f);
      for (int k = 1; k <= 16; k++) {
        float ka = ((float)k / 16.0f) * TAU;
        Pt3Proj cur = proj3D(wx, cosf(ka) * wr, sinf(ka) * wr);
        frameBuf.drawLine((int)prev.x, (int)prev.y, (int)cur.x, (int)cur.y, to565(livePal.core));
        prev = cur;
      }
    }
  }

  // Blazing Furnace Throat Core
  int coreR = (int)((11.0f + 2.0f * sinf(flowT * 5.2f)) * (overloaded ? 1.35f : 1.0f));
  frameBuf.fillCircle((int)throatPt.x, (int)throatPt.y, coreR, to565(overloaded ? livePal.alert : livePal.primary, 0.55f));
  frameBuf.fillCircle((int)throatPt.x, (int)throatPt.y, coreR * 2 / 3, to565(livePal.hot, 0.90f));
  frameBuf.fillCircle((int)throatPt.x, (int)throatPt.y, coreR / 3, to565(livePal.core));

  // Front half of 3D Loom rings
  drawLoomRingsPass(true);

  // Foreground Gangway Silhouette (Iconic Season 2 Framing)
  uint16_t gwRim = to565(overloaded ? livePal.alert : livePal.hot, 0.58f);
  frameBuf.fillTriangle((int)cx - 14, H - 40, (int)cx + 14, H - 40, (int)cx - 56, H, to565(livePal.bg));
  frameBuf.fillTriangle((int)cx + 14, H - 40, (int)cx + 56, H, (int)cx - 56, H, to565(livePal.bg));
  frameBuf.drawLine((int)cx - 14, H - 40, (int)cx - 56, H, gwRim);
  frameBuf.drawLine((int)cx + 14, H - 40, (int)cx + 56, H, gwRim);

  // High-voltage plasma arcs
  int arcMax = overloaded ? 4 : 2;
  for (int a = 0; a < arcMax; a++) {
    if (randf() > (overloaded ? 0.55f : 0.22f)) continue;
    const LoomRing& rg = loomRings[esp_random() % 4];
    float ang = randf() * TAU;
    Pt3Proj p0 = proj3D(rg.x, cosf(ang) * rg.r, sinf(ang) * rg.r);
    Pt3Proj p1 = proj3D(rg.x + (randf() - 0.5f) * 0.2f, 0.0f, 0.0f);
    Pt2 mid = { 0.5f * (p0.x + p1.x) + (randf() - 0.5f) * 14.0f, 0.5f * (p0.y + p1.y) + (randf() - 0.5f) * 14.0f };
    uint16_t aCol = to565(overloaded ? livePal.alert : livePal.core, 0.90f);
    frameBuf.drawLine((int)p0.x, (int)p0.y, (int)mid.x, (int)mid.y, aCol);
    frameBuf.drawLine((int)mid.x, (int)mid.y, (int)p1.x, (int)p1.y, aCol);
  }

  // Anamorphic horizon flare
  int flareW = overloaded ? 96 : 64;
  frameBuf.drawFastHLine((int)throatPt.x - flareW, (int)throatPt.y, flareW * 2, to565(livePal.hot, 0.55f));

  if (randf() < (overloaded ? 0.85f : 0.40f)) {
    spawnParticle(throatPt.x, throatPt.y, 40.0f + randf() * 85.0f, (randf() - 0.5f) * 44.0f,
                  0.6f + randf() * 0.5f, 1.3f, overloaded ? livePal.alert : livePal.hot);
  }

  st.nexusActive = overloaded;
  st.variancePct = st.loomStress * 100.0f;
}

// =============================================================================
// 12. MODE 2: YGGDRASIL (GOD OF STORIES 3D COSMIC MULTIVERSE TREE)
// =============================================================================
static void renderYggdrasil(float dt) {
  frameBuf.fillSprite(to565(livePal.bg));

  const float flowT = st.flowTime;
  const float cx = W * 0.50f;
  const float cy = H * 0.56f;
  const float tScale = 104.0f;

  RGB8 treeMain = st.userPickedPalette ? livePal.primary : RGB8{ 16, 255, 138 };
  RGB8 treeDeep = st.userPickedPalette ? livePal.secondary : RGB8{ 0, 155, 92 };
  RGB8 treeGold = st.userPickedPalette ? livePal.accent2 : RGB8{ 255, 214, 102 };
  RGB8 treeCyan = st.userPickedPalette ? livePal.hot : RGB8{ 80, 255, 224 };

  // Periodic living emerald heartbeat ascending up Yggdrasil
  st.yggReviveTimer -= dt * st.speed;
  if (st.yggReviveTimer <= 0.0f) {
    st.yggReviveTimer = 5.0f + randf() * 4.0f;
    st.yggSurgeActive = true;
    st.yggSurgeU = 0.0f;
  }
  if (st.yggSurgeActive) {
    st.yggSurgeU += dt * 0.46f * st.speed;
    if (st.yggSurgeU > 1.25f) st.yggSurgeActive = false;
  }

  // Starfield
  for (int i = 0; i < NUM_STARS; i++) {
    const Star& sr = stars[i];
    float tw = 0.25f + 0.75f * (0.5f + 0.5f * sinf(st.time * sr.twinkle + sr.phase));
    frameBuf.drawPixel((int)sr.x, (int)sr.y, to565(sr.gold ? treeGold : livePal.core, tw * 0.80f));
  }

  const float yaw = flowT * 0.18f;
  const float pitch = 0.10f + sinf(flowT * 0.19f) * 0.05f;
  const float cosY = cosf(yaw), sinY = sinf(yaw);
  const float cosP = cosf(pitch), sinP = sinf(pitch);

  auto projYgg = [&](float lx, float ly, float lz) -> Pt3Proj {
    float x1 = lx * cosY - lz * sinY;
    float z1 = lx * sinY + lz * cosY;
    float y2 = ly * cosP - z1 * sinP;
    float z2 = ly * sinP + z1 * cosP;
    float fov = 3.2f;
    float p = fov / fmaxf(0.55f, fov + z2 + 0.55f);
    return { cx + x1 * tScale * p, cy + y2 * tScale * p, z2, p };
  };

  auto evalYgg = [&](const YggStrand& ys, float u, float& ox, float& oy, float& oz) {
    float breeze = sinf(flowT * ys.swaySpeed + ys.phase) * (0.05f + (st.chaos + micRmsLevel * 0.4f) * 0.05f);
    if (ys.kind == 0) {
      float r = lerpf(ys.spreadR, 0.075f, powf(u, 1.35f));
      float ang = ys.azimuth + ys.twist * u + breeze * (1.0f - u);
      oy = lerpf(ys.targetY, 0.20f, powf(u, 0.90f));
      ox = cosf(ang) * r;
      oz = sinf(ang) * r;
    } else if (ys.kind == 1) {
      oy = lerpf(0.32f, -0.26f, u);
      float waist = 0.48f + powf(fabsf(u - 0.46f) * 2.0f, 1.85f) * 1.45f;
      float r = ys.spreadR * waist;
      float ang = ys.azimuth + u * ys.twist - flowT * 0.24f;
      ox = cosf(ang) * r;
      oz = sinf(ang) * r;
    } else {
      float r = lerpf(0.06f, ys.spreadR, powf(u, 0.76f));
      float ang = ys.azimuth + ys.twist * u * u + breeze * u;
      float archLift = sinf(u * PI * 0.74f) * (ys.targetY - ys.startTrunkY);
      float tipCurl = powf(fmaxf(0.0f, u - 0.50f) / 0.50f, 2.0f) * ys.curlDrop;
      oy = ys.startTrunkY + archLift + tipCurl;
      ox = cosf(ang) * r;
      oz = sinf(ang) * r;
    }
  };

  // Soft cosmic canopy glow
  frameBuf.fillCircle((int)cx, (int)(cy - 44), 56, to565(treeDeep, 0.22f));

  // Depth-sort Yggdrasil strands back-to-front for crisp 3D parallax & Throne occlusion
  const int canopyLimit = clampi(
    NUM_YGG_ROOTS + NUM_YGG_TRUNK + 14 + (int)(st.detail * (NUM_YGG_CANOPY - 14)),
    1,
    NUM_YGG_STRANDS
  );
  static int   yggOrder[NUM_YGG_STRANDS];
  static float yggZ[NUM_YGG_STRANDS];
  for (int i = 0; i < canopyLimit; i++) {
    float mx3, my3, mz3;
    evalYgg(yggStrands[i], 0.55f, mx3, my3, mz3);
    Pt3Proj mp = projYgg(mx3, my3, mz3);
    yggOrder[i] = i;
    yggZ[i] = mp.z;
  }
  for (int i = 1; i < canopyLimit; i++) {
    int keyIdx = yggOrder[i];
    float keyZ = yggZ[i];
    int j = i - 1;
    while (j >= 0 && yggZ[j] < keyZ) { // Back (largest z) drawn first
      yggOrder[j + 1] = yggOrder[j];
      yggZ[j + 1] = yggZ[j];
      j--;
    }
    yggOrder[j + 1] = keyIdx;
    yggZ[j + 1] = keyZ;
  }

  Pt3Proj throne = projYgg(0.0f, 0.02f, 0.0f);
  bool throneDrawn = false;
  auto drawThrone = [&]() {
    int tr = 13 + (int)(2.0f * sinf(flowT * 2.0f));
    frameBuf.fillCircle((int)throne.x, (int)throne.y, tr, to565(treeMain, 0.34f));
    frameBuf.fillCircle((int)throne.x, (int)throne.y, tr * 2 / 3, to565(treeGold, 0.80f));
    frameBuf.fillCircle((int)throne.x, (int)throne.y, 4, to565(livePal.core));
    frameBuf.drawEllipse((int)throne.x, (int)throne.y, tr + 5, 5, to565(treeGold, 0.68f));
  };

  // Render depth-sorted roots, trunk & canopy strands with Throne Core inside the trunk
  for (int oi = 0; oi < canopyLimit; oi++) {
    if (!throneDrawn && yggZ[oi] <= throne.z) {
      drawThrone();
      throneDrawn = true;
    }
    int i = yggOrder[oi];
    const YggStrand& ys = yggStrands[i];
    float waveBoost = 0.0f;
    if (st.yggSurgeActive) {
      float tierU = (ys.kind == 0) ? 0.18f : (ys.kind == 1 ? 0.50f : 0.84f);
      float d = fabsf(st.yggSurgeU - tierU);
      if (d < 0.28f) waveBoost = 1.0f - d / 0.28f;
    }

    RGB8 col = ys.isGold ? treeGold : (ys.isCyan ? treeCyan : treeMain);
    if (waveBoost > 0.45f) col = mixRGB(col, livePal.core, waveBoost * 0.75f);

    const int segs = (ys.kind == 2) ? 9 : 7;
    float px3, py3, pz3;
    evalYgg(ys, 0.0f, px3, py3, pz3);
    Pt3Proj prev = projYgg(px3, py3, pz3);
    Pt3Proj midPt = prev;
    for (int s = 1; s <= segs; s++) {
      float u = (float)s / segs;
      evalYgg(ys, u, px3, py3, pz3);
      Pt3Proj cur = projYgg(px3, py3, pz3);
      float df = clampf(0.95f - cur.z * 0.32f, 0.34f, 1.1f);
      frameBuf.drawLine((int)prev.x, (int)prev.y, (int)cur.x, (int)cur.y,
                        to565(col, (0.62f + waveBoost * 0.38f) * df));
      if (s == segs / 2) midPt = cur;
      prev = cur;
    }

    // Sub-branch & canopy star-blossom tip
    if (ys.kind == 2) {
      if (ys.hasSub) {
        float subAz = ys.azimuth + ys.subAzOffset;
        Pt3Proj subEnd = projYgg(cosf(subAz) * ys.spreadR * 1.08f, ys.targetY + ys.subLift + ys.curlDrop, sinf(subAz) * ys.spreadR * 1.08f);
        frameBuf.drawLine((int)midPt.x, (int)midPt.y, (int)subEnd.x, (int)subEnd.y, to565(col, 0.46f));
      }
      frameBuf.fillCircle((int)prev.x, (int)prev.y, 1, to565(ys.isGold ? treeGold : livePal.core, 0.90f));
    }
  }
  if (!throneDrawn) drawThrone();

  // Rising luminous root-to-canopy pulses
  for (int i = 0; i < NUM_YGG_PULSES; i++) {
    YggPulse& yp = yggPulses[i];
    yp.u += yp.speed * st.speed * dt;
    if (yp.u >= 1.0f) {
      yp.u -= 1.0f;
      yp.rootIdx = (int)(esp_random() % NUM_YGG_ROOTS);
      yp.canopyIdx = NUM_YGG_ROOTS + NUM_YGG_TRUNK + (int)(esp_random() % NUM_YGG_CANOPY);
    }
    float x3, y3, z3;
    if (yp.u < 0.30f)      evalYgg(yggStrands[yp.rootIdx], yp.u / 0.30f, x3, y3, z3);
    else if (yp.u < 0.55f) evalYgg(yggStrands[NUM_YGG_ROOTS + (i % NUM_YGG_TRUNK)], (yp.u - 0.30f) / 0.25f, x3, y3, z3);
    else                   evalYgg(yggStrands[yp.canopyIdx], (yp.u - 0.55f) / 0.45f, x3, y3, z3);
    Pt3Proj pt = projYgg(x3, y3, z3);
    frameBuf.fillCircle((int)pt.x, (int)pt.y, 2, to565(yp.isGold ? treeGold : livePal.core));
  }

  if (randf() < 0.32f) {
    spawnParticle(cx + (randf() - 0.5f) * 160.0f, cy + (randf() - 0.5f) * 140.0f,
                  (randf() - 0.5f) * 10.0f, -(12.0f + randf() * 20.0f), 1.4f, 1.3f,
                  (randf() < 0.45f) ? treeGold : treeMain);
  }

  st.nexusActive = (st.nexusHoldTimer > 0.0f);
  st.variancePct = 0.0f;
}

// =============================================================================
// 13. MODE 3: TEMPAD TIMEDOOR (TWO-STAGE SLICE PORTAL + FLOOR REFLECTION)
// =============================================================================
static void renderTemPadDoor(float dt) {
  drawTvaGridBackdrop();

  const float flowT = st.flowTime;
  st.doorOpen = dampf(st.doorOpen, st.doorOpenTarget, 5.2f, dt);
  st.doorFlash = dampf(st.doorFlash, 0.0f, 3.8f, dt);

  const float cx = W * 0.50f;
  const float cy = H * 0.43f;
  const float yaw = sinf(flowT * 0.42f) * 0.20f;
  const float cosY = cosf(yaw), sinY = sinf(yaw);

  // Two-stage Loki Timedoor slice: vertical slit first, then widen into doorway
  const float slitH = smoothstepf(clampf(st.doorOpen / 0.32f, 0.0f, 1.0f));
  const float openW = smoothstepf(clampf((st.doorOpen - 0.18f) / 0.82f, 0.0f, 1.0f));

  const float hw = fmaxf(1.5f, 46.0f * openW);
  const float hh = 68.0f * slitH;

  auto projCorner = [&](float lx, float ly) -> Pt2 {
    float rx = lx * cosY;
    float rz = lx * sinY;
    float persp = 260.0f / (260.0f + rz);
    return { cx + rx * persp, cy + ly * persp };
  };

  Pt2 tl = projCorner(-hw, -hh);
  Pt2 tr = projCorner( hw, -hh);
  Pt2 br = projCorner( hw,  hh);
  Pt2 bl = projCorner(-hw,  hh);

  uint16_t edgeGlow = to565(st.nexusHoldTimer > 0.0f ? livePal.alert : livePal.primary, 0.65f);
  uint16_t edgeHot  = to565(livePal.hot, 0.94f);
  uint16_t edgeCore = to565(livePal.core);

  if (st.doorOpen > 0.02f) {
    // Molten Floor Reflection Pool
    int floorY = (int)fmaxf(bl.y, br.y) + 8;
    int poolW = (int)(16.0f + 56.0f * openW);
    frameBuf.fillEllipse((int)cx, floorY, poolW, 9, to565(livePal.primary, 0.28f * slitH));
    frameBuf.fillEllipse((int)cx, floorY, poolW / 2, 4, to565(livePal.hot, 0.48f * slitH));

    // Portal Interior Fill + Shimmering Plasma Curtains
    uint16_t fillCol = to565(livePal.secondary, 0.50f);
    frameBuf.fillTriangle((int)tl.x, (int)tl.y, (int)tr.x, (int)tr.y, (int)br.x, (int)br.y, fillCol);
    frameBuf.fillTriangle((int)tl.x, (int)tl.y, (int)br.x, (int)br.y, (int)bl.x, (int)bl.y, fillCol);

    int ribbons = 5 + (int)(st.detail * 7.0f);
    for (int r = 0; r < ribbons; r++) {
      float u = fmodf(((float)r / ribbons) + flowT * ((r % 2 == 0) ? 0.08f : -0.06f) + 10.0f, 1.0f);
      float topX = lerpf(tl.x, tr.x, u);
      float topY = lerpf(tl.y, tr.y, u);
      float botX = lerpf(bl.x, br.x, u);
      float botY = lerpf(bl.y, br.y, u);
      uint16_t rCol = to565((r % 3 == 0) ? livePal.hot : livePal.primary, 0.65f);
      Pt2 prev = { topX, topY };
      for (int s = 1; s <= 8; s++) {
        float v = (float)s / 8.0f;
        float rip = sinf(v * 6.0f - flowT * 2.5f + r) * 5.0f * openW;
        Pt2 cur = { lerpf(topX, botX, v) + rip, lerpf(topY, botY, v) };
        frameBuf.drawLine((int)prev.x, (int)prev.y, (int)cur.x, (int)cur.y, rCol);
        prev = cur;
      }
    }

    // Blazing Molten-Amber Doorway Frame (3 concentric layers)
    Pt2 cs[4] = { tl, tr, br, bl };
    for (int e = 0; e < 4; e++) {
      Pt2 a = cs[e];
      Pt2 b = cs[(e + 1) % 4];
      frameBuf.drawLine((int)a.x - 2, (int)a.y, (int)b.x - 2, (int)b.y, edgeGlow);
      frameBuf.drawLine((int)a.x + 2, (int)a.y, (int)b.x + 2, (int)b.y, edgeGlow);
      frameBuf.drawLine((int)a.x, (int)a.y - 1, (int)b.x, (int)b.y - 1, edgeHot);
      frameBuf.drawLine((int)a.x, (int)a.y + 1, (int)b.x, (int)b.y + 1, edgeHot);
      frameBuf.drawLine((int)a.x, (int)a.y,     (int)b.x, (int)b.y,     edgeCore);
      frameBuf.fillCircle((int)a.x, (int)a.y, 3, edgeCore);
    }

    // Sparks peeling off borders
    if (randf() < 0.55f * slitH) {
      int e = esp_random() % 4;
      float u = randf();
      float sx = lerpf(cs[e].x, cs[(e + 1) % 4].x, u);
      float sy = lerpf(cs[e].y, cs[(e + 1) % 4].y, u);
      spawnParticle(sx, sy, (sx - cx) * 0.4f + (randf() - 0.5f) * 18.0f,
                    (randf() < 0.5f ? 22.0f : -24.0f), 0.7f + randf() * 0.5f, 1.3f, livePal.hot);
    }
  }

  // Horizontal Anamorphic Slice Flash while opening/closing
  if (st.doorFlash > 0.08f) {
    int fy = (int)cy;
    frameBuf.drawFastHLine(0, fy,     W, edgeCore);
    frameBuf.drawFastHLine(0, fy - 1, W, edgeHot);
    frameBuf.drawFastHLine(0, fy + 1, W, edgeHot);
  }

  // Bottom Oscilloscope & Randomized TemPad Coordinates Card
  if (st.hudEnabled) {
    int py = H - 46;
    frameBuf.fillRect(8, py, W - 16, 32, to565(livePal.bg));
    frameBuf.drawRect(8, py, W - 16, 32, to565(livePal.primary, 0.65f));

    char coordBuf[40];
    snprintf(coordBuf, sizeof(coordBuf), "YR:%d SEC:%s TL:%s", st.tempadYear, st.tempadSector, st.tempadTimeline);
    frameBuf.setTextSize(1);
    frameBuf.setTextColor(to565(livePal.hot), to565(livePal.bg));
    frameBuf.drawString(coordBuf, 12, py + 4);

    int midY = py + 22;
    float amp = (6.0f + (st.chaos + micRmsLevel * 0.5f) * 5.0f) * (0.25f + 0.75f * st.doorOpen);
    int prevY = midY;
    for (int x = 0; x < W - 26; x += 3) {
      float nx = (float)x / (float)(W - 26);
      int wy = midY + (int)(sinf(nx * 18.0f - flowT * 4.5f) * amp * sinf(nx * PI));
      if (x > 0) frameBuf.drawLine(12 + x - 3, prevY, 12 + x, wy, to565(livePal.hot));
      prevY = wy;
    }
  }

  st.nexusActive = (st.nexusHoldTimer > 0.0f);
  st.variancePct = st.doorOpen * 12.4f + (st.nexusHoldTimer > 0.0f ? 105.0f : 0.0f);
}

// =============================================================================
// 14. MODE 4: MULTIVERSE CHAOS (CITADEL 3D ORBITAL RING & FRACTAL ERUPTION)
// =============================================================================
static void renderMultiverseChaos(float dt) {
  frameBuf.fillSprite(to565(livePal.bg));

  const float flowT = st.flowTime;
  const float cx = W * 0.50f + sinf(flowT * 0.20f) * 6.0f;
  const float cy = H * 0.50f + cosf(flowT * 0.16f) * 5.0f;
  const float mScale = 94.0f;

  // Starfield
  for (int i = 0; i < NUM_STARS; i++) {
    const Star& sr = stars[i];
    float tw = 0.25f + 0.75f * (0.5f + 0.5f * sinf(st.time * sr.twinkle + sr.phase));
    frameBuf.drawPixel((int)sr.x, (int)sr.y, to565(livePal.core, tw * 0.70f));
  }

  const float yaw = flowT * 0.16f;
  const float pitch = 0.44f + sinf(flowT * 0.18f) * 0.06f;
  const float cosY = cosf(yaw), sinY = sinf(yaw);
  const float cosP = cosf(pitch), sinP = sinf(pitch);

  auto projM = [&](float lx, float ly, float lz) -> Pt3Proj {
    float x1 = lx * cosY - lz * sinY;
    float z1 = lx * sinY + lz * cosY;
    float y2 = ly * cosP - z1 * sinP;
    float z2 = ly * sinP + z1 * cosP;
    float fov = 3.0f;
    float p = fov / fmaxf(0.45f, fov + z2 + 0.55f);
    return { cx + x1 * mScale * p, cy + y2 * mScale * p, z2, p };
  };

  const float RING_R = 0.68f;

  // 3D Orbital Sacred Ring
  for (int r = 0; r < 5; r++) {
    float rOff = (r - 2) * 0.025f;
    uint16_t rCol = to565((r == 2) ? livePal.core : ((r % 2 == 0) ? livePal.hot : livePal.primary), (r == 2) ? 0.95f : 0.55f);
    Pt3Proj prev = projM(RING_R + rOff, 0.0f, 0.0f);
    for (int s = 1; s <= 32; s++) {
      float ang = ((float)s / 32.0f) * TAU;
      float wv = sinf(ang * 4.0f - flowT * 1.4f + r) * 0.022f;
      float rad = RING_R + rOff + wv;
      Pt3Proj cur = projM(cosf(ang) * rad, wv * 0.6f, sinf(ang) * rad);
      frameBuf.drawLine((int)prev.x, (int)prev.y, (int)cur.x, (int)cur.y, rCol);
      prev = cur;
    }
  }

  // Erupting Multi-Color 3D Multiverse Branches
  const int activeF = clampi(12 + (int)(st.detail * (NUM_CHAOS_FIBER - 12)), 1, NUM_CHAOS_FIBER);
  Pt2 tips[NUM_CHAOS_FIBER];
  for (int i = 0; i < activeF; i++) {
    const ChaosFiber& f = chaosFibers[i];
    RGB8 col = st.userPickedPalette ? mixRGB(f.col, livePal.primary, 0.45f) : f.col;
    uint16_t c565 = to565(col, 0.85f);
    float baseAz = f.ringAz + flowT * 0.08f * f.speed;

    Pt3Proj prev = projM(cosf(baseAz) * RING_R, 0.0f, sinf(baseAz) * RING_R);
    Pt3Proj forkPt = prev;
    for (int s = 1; s <= 8; s++) {
      float u = (float)s / 8.0f;
      float ang = baseAz + f.spiral * powf(u, 1.3f) * (0.65f + (st.chaos + micRmsLevel * 0.4f) * 0.70f);
      float rad = RING_R + u * f.reach * (0.78f + st.chaos * 0.48f);
      float wv = sinf(u * f.waveFreq * PI - flowT * 1.5f + f.phase) * f.waveAmp * u;
      float ly = f.elev * powf(u, 1.2f) * f.reach + wv;
      Pt3Proj cur = projM(cosf(ang) * rad, ly, sinf(ang) * rad);
      frameBuf.drawLine((int)prev.x, (int)prev.y, (int)cur.x, (int)cur.y, c565);
      if (s == 4) forkPt = cur;
      prev = cur;
    }
    tips[i] = { prev.x, prev.y };

    // Secondary fractal fork
    float subA = baseAz + f.forkAz;
    Pt3Proj subEnd = projM(cosf(subA) * (RING_R + f.reach * 0.92f), f.forkElev * 0.55f, sinf(subA) * (RING_R + f.reach * 0.92f));
    frameBuf.drawLine((int)forkPt.x, (int)forkPt.y, (int)subEnd.x, (int)subEnd.y, to565(col, 0.58f));
    if (i % 3 == 0) frameBuf.fillCircle((int)prev.x, (int)prev.y, 2, to565(livePal.core));
  }

  // Incursion Lightning Arc between colliding realities
  if (activeF > 4 && randf() < 0.25f + st.chaos * 0.35f) {
    int a = esp_random() % activeF;
    int b = (a + 1 + (esp_random() % 4)) % activeF;
    float mx = 0.5f * (tips[a].x + tips[b].x) + (randf() - 0.5f) * 18.0f;
    float my = 0.5f * (tips[a].y + tips[b].y) + (randf() - 0.5f) * 18.0f;
    frameBuf.drawLine((int)tips[a].x, (int)tips[a].y, (int)mx, (int)my, to565(livePal.core));
    frameBuf.drawLine((int)mx, (int)my, (int)tips[b].x, (int)tips[b].y, to565(livePal.core));
  }

  // Citadel Singularity Core + Horizon Flare
  frameBuf.fillCircle((int)cx, (int)cy, 15, to565(livePal.primary, 0.36f));
  frameBuf.fillCircle((int)cx, (int)cy, 8,  to565(livePal.hot, 0.78f));
  frameBuf.fillCircle((int)cx, (int)cy, 3,  to565(livePal.core));
  frameBuf.drawFastHLine((int)cx - 72, (int)cy, 144, to565(livePal.hot, 0.42f));

  st.nexusActive = (st.chaos > 0.65f) || (st.nexusHoldTimer > 0.0f);
  st.variancePct = 148.0f + st.chaos * 320.0f;
}

// =============================================================================
// 15. TIME-SLIP GLITCH POST-FX & ON-SCREEN TVA HUD OVERLAY
// =============================================================================
static void applyTimeSlipGlitch() {
  if (st.timeSlipEnergy <= 0.02f) return;
  float e = st.timeSlipEnergy;
  int slices = 4 + (int)(e * 10.0f);
  for (int i = 0; i < slices; i++) {
    int y = esp_random() % (H - 8);
    int h = 2 + (esp_random() % 6);
    uint16_t tearCol = (i % 2 == 0)
      ? to565(RGB8{16.0f, 255.0f, 136.0f}, 0.75f * e)
      : to565(livePal.primary, 0.75f * e);
    frameBuf.fillRect(0, y, W, h / 2 + 1, tearCol);
  }
}

static void drawHudOverlay() {
  if (!st.hudEnabled) return;
  uint16_t barBg = to565(livePal.bg);

  // Top Telemetry Header Bar
  frameBuf.fillRect(0, 0, W, 14, barBg);
  frameBuf.drawFastHLine(0, 14, W, to565(st.nexusActive ? livePal.alert : livePal.primary, 0.60f));
  frameBuf.setTextSize(1);
  frameBuf.setTextColor(to565(livePal.hot), barBg);
  frameBuf.drawString("TVA", 4, 3);

  // Tiny INMP441 Mic Reactive Bar next to TVA mark
  if (st.micReactive && i2sRxReady) {
    int mw = (int)(micRmsLevel * 28.0f);
    frameBuf.drawRect(26, 4, 30, 6, to565(livePal.grid, 0.75f));
    if (mw > 0) frameBuf.fillRect(27, 5, mw, 4, to565(livePal.hot));
  }

  frameBuf.setTextColor(to565(st.nexusActive ? livePal.alert : livePal.primary), barBg);
  frameBuf.drawRightString(st.nexusActive ? "NEXUS ALERT!" : MODE_NAMES[st.mode], W - 4, 3);

  // Bottom Status Bar (Reality ID + Variance / IP on boot)
  frameBuf.fillRect(0, H - 12, W, 12, barBg);
  frameBuf.drawFastHLine(0, H - 13, W, to565(livePal.primary, 0.42f));
  frameBuf.setTextColor(to565(livePal.primary, 0.88f), barBg);
  if (st.bootBannerTimer > 0.0f) {
    char ipBuf[36];
    snprintf(ipBuf, sizeof(ipBuf), "%s %s", st.isApMode ? "AP:" : "IP:", st.ipStr.c_str());
    frameBuf.drawString(ipBuf, 4, H - 10);
  } else {
    frameBuf.drawString(st.hudReality, 4, H - 10);
  }

  char rightBuf[24];
  snprintf(rightBuf, sizeof(rightBuf), "V:%.0f%% %dF", st.displayVariance, (int)st.fps);
  frameBuf.setTextColor(to565(livePal.hot, 0.85f), barBg);
  frameBuf.drawRightString(rightBuf, W - 4, H - 10);

  // Pulsing red border during Nexus Event
  if (st.nexusActive && ((int)(st.time * 4.0f) % 2 == 0)) {
    frameBuf.drawRect(0, 0, W, H, to565(livePal.alert));
    frameBuf.drawRect(1, 1, W - 2, H - 2, to565(livePal.alert, 0.6f));
  }
}

// =============================================================================
// 16. ACTIONS, MODE SWITCHING & NVS PREFERENCES
// =============================================================================
static void setMode(int newMode) {
  st.mode = clampi(newMode, 0, 4);
  if (!st.userPickedPalette) {
    if (st.mode == MODE_YGGDRASIL) st.paletteIdx = 1;
    else if (st.mode == MODE_MULTIVERSE) st.paletteIdx = 2;
    else st.paletteIdx = 0;
  }
  if (st.mode == MODE_TEMPAD_DOOR) {
    st.tempadYear = generateRandomYear();
    generateSectorCode(st.tempadSector, sizeof(st.tempadSector));
    snprintf(st.tempadTimeline, sizeof(st.tempadTimeline), "%lu.%lu",
             (unsigned long)randomUniverseNumber(), (unsigned long)(1 + (esp_random() % 9)));
    st.doorOpenTarget = 1.0f;
    st.doorFlash = 0.85f;
  } else if (st.mode == MODE_SACRED_TIMELINE) {
    int activeCnt = 0;
    for (int i = 0; i < MAX_BRANCHES; i++) if (branches[i].active) activeCnt++;
    if (activeCnt == 0) {
      spawnBranch(W * 0.24f, -1);
      spawnBranch(W * 0.48f,  1);
    }
  }
}

static void triggerSpawnAction() {
  if (st.mode == MODE_SACRED_TIMELINE) {
    spawnBranch();
  } else if (st.mode == MODE_TEMPORAL_LOOM) {
    st.loomStress = fminf(1.45f, st.loomStress + 0.32f);
    st.loomSurgeActive = true;
    st.loomSurgeU = 0.0f;
    playTvaChime(0);
  } else if (st.mode == MODE_YGGDRASIL) {
    st.yggSurgeActive = true;
    st.yggSurgeU = 0.0f;
    playTvaChime(0);
  } else if (st.mode == MODE_TEMPAD_DOOR) {
    st.doorOpenTarget = (st.doorOpenTarget > 0.5f) ? 0.0f : 1.0f;
    st.doorFlash = 1.0f;
    if (st.doorOpenTarget > 0.5f) {
      st.tempadYear = generateRandomYear();
      generateSectorCode(st.tempadSector, sizeof(st.tempadSector));
      snprintf(st.tempadTimeline, sizeof(st.tempadTimeline), "%lu.%lu",
               (unsigned long)randomUniverseNumber(), (unsigned long)(1 + (esp_random() % 9)));
    }
    playTvaChime(1);
  } else {
    spawnPulseRing(W * 0.5f, H * 0.5f, 92.0f, livePal.hot, 1.0f);
    playTvaChime(0);
  }
}

static void triggerNexusAction() {
  st.nexusHoldTimer = 5.5f;
  playTvaChime(2);
  if (st.mode == MODE_SACRED_TIMELINE) {
    spawnBranch(W * 0.22f, -1, 0, -1, 0.0f, true);
    spawnBranch(W * 0.44f,  1, 0, -1, 0.0f, true);
  } else if (st.mode == MODE_TEMPORAL_LOOM) {
    st.loomOverloadTimer = 5.2f;
    st.loomStress = 1.40f;
  }
}

static void triggerTimeSlipAction() {
  st.timeSlipEnergy = 1.0f;
  playTvaChime(2);
}

static void loadPrefs() {
  prefs.begin("loki_tva", true);
  int calVer           = prefs.getInt("calv", 0);
  st.mode              = clampi(prefs.getInt("mode", MODE_SACRED_TIMELINE), 0, 4);
  st.paletteIdx        = clampi(prefs.getInt("pal", 0), 0, 3);
  st.userPickedPalette = prefs.getBool("upal", false);
  st.rotation          = clampi(prefs.getInt("rot", 0), 0, 3);
  st.brightness        = clampi(prefs.getInt("bri", 220), 15, 255);
  st.swapRB            = (calVer >= 2) ? prefs.getBool("srb", false) : false;
  st.invertDisp        = (calVer >= 2) ? prefs.getBool("inv", true)  : true;
  st.targetSpeed       = clampf(prefs.getFloat("spd", 1.0f), 0.2f, 2.5f);
  st.targetChaos       = clampf(prefs.getFloat("chs", 0.40f), 0.0f, 1.0f);
  st.targetDetail      = clampf(prefs.getFloat("det", 0.80f), 0.25f, 1.0f);
  st.hudEnabled        = prefs.getBool("hud", true);
  st.autoDirector      = prefs.getBool("dir", true);
  st.audioEnabled      = prefs.getBool("aud", true);
  st.micReactive       = prefs.getBool("mic", true);
  st.rgbLedEnabled     = prefs.getBool("led", true);
  st.wifiSsid          = prefs.getString("ssid", DEFAULT_WIFI_SSID);
  st.wifiPass          = prefs.getString("pass", DEFAULT_WIFI_PASS);
  prefs.end();

  st.speed = st.targetSpeed;
  st.chaos = st.targetChaos;
  st.detail = st.targetDetail;
  livePal = PALETTES[st.paletteIdx];
}

static void savePrefs() {
  prefs.begin("loki_tva", false);
  prefs.putInt("calv", 2);
  prefs.putInt("mode", st.mode);
  prefs.putInt("pal", st.paletteIdx);
  prefs.putBool("upal", st.userPickedPalette);
  prefs.putInt("rot", st.rotation);
  prefs.putInt("bri", st.brightness);
  prefs.putBool("srb", st.swapRB);
  prefs.putBool("inv", st.invertDisp);
  prefs.putFloat("spd", st.targetSpeed);
  prefs.putFloat("chs", st.targetChaos);
  prefs.putFloat("det", st.targetDetail);
  prefs.putBool("hud", st.hudEnabled);
  prefs.putBool("dir", st.autoDirector);
  prefs.putBool("aud", st.audioEnabled);
  prefs.putBool("mic", st.micReactive);
  prefs.putBool("led", st.rgbLedEnabled);
  prefs.putString("ssid", st.wifiSsid);
  prefs.putString("pass", st.wifiPass);
  prefs.end();
  prefsDirty = false;
}

static void scheduleSavePrefs() {
  prefsDirty = true;
  prefsSaveAtMs = millis() + 1200;
}

// =============================================================================
// 17. WI-FI CONTROL & SETTINGS WEB UI (HOSTED AT ESP32 IP ADDRESS)
// =============================================================================
static const char WEB_UI_HTML[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8"/>
<meta name="viewport" content="width=device-width,initial-scale=1"/>
<title>Time Variants Authority // Control</title>
<style>
:root{--bg:#070504;--card:#130f0b;--bd:rgba(255,162,54,.28);--acc:#ff9d2e;--hot:#ffe29b;--red:#ff3442;--prn:#c468ff;--em:#10ff88;--txt:#f4ede2;--dim:#a69682;}
*{box-sizing:border-box}
body{margin:0;padding:14px;background:var(--bg);color:var(--txt);font-family:ui-monospace,Consolas,monospace;max-width:680px;margin-inline:auto}
.hdr{display:flex;justify-content:space-between;align-items:center;gap:8px;flex-wrap:wrap;padding:12px 14px;background:var(--card);border:1px solid var(--bd);border-left:4px solid var(--acc);border-radius:10px;margin-bottom:12px}
.mark{background:var(--acc);color:#090705;font-weight:900;padding:3px 8px;border-radius:4px;letter-spacing:.14em;margin-right:8px}
.stat{font-size:12px;color:var(--hot)}
.card{background:var(--card);border:1px solid var(--bd);border-radius:10px;padding:12px;margin-bottom:12px}
.ttl{font-size:11px;letter-spacing:.12em;color:var(--dim);margin:0 0 10px;text-transform:uppercase}
.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(115px,1fr));gap:7px}
button{appearance:none;background:rgba(255,255,255,.04);color:var(--txt);border:1px solid var(--bd);border-radius:7px;padding:10px 8px;font:700 12px ui-monospace,Consolas,monospace;cursor:pointer}
button:active{transform:scale(.97)}
button.on{background:var(--acc);color:#080604;border-color:var(--hot)}
button.b-red{border-color:rgba(255,52,66,.6);color:#ff9ea5;background:rgba(255,52,66,.12)}
button.b-prn{border-color:rgba(196,104,255,.6);color:#e4bdff;background:rgba(196,104,255,.14)}
button.b-em{border-color:rgba(16,255,136,.5);color:#9effcc;background:rgba(16,255,136,.12)}
.row{margin-bottom:10px}
.row label{display:flex;justify-content:space-between;font-size:12px;color:var(--dim);margin-bottom:4px}
.row label b{color:var(--hot)}
input[type=range]{width:100%;accent-color:var(--acc)}
input[type=text],input[type=password],select{width:100%;padding:8px 10px;background:#0a0806;border:1px solid var(--bd);border-radius:6px;color:var(--txt);font:13px ui-monospace,Consolas,monospace;margin-bottom:8px}
.togs{display:flex;flex-wrap:wrap;gap:7px}
.togs button{flex:1 1 95px;padding:8px}
.log{font-size:11px;color:var(--dim);margin-top:6px}
</style>
</head>
<body>
<div class="hdr">
  <div><span class="mark">TVA</span><b>TIME VARIANTS AUTHORITY</b></div>
  <div class="stat" id="stLine">CONNECTING...</div>
</div>

<div class="card">
  <p class="ttl">Visual Modes</p>
  <div class="grid" id="modes">
    <button data-m="0">1. SACRED TIMELINE</button>
    <button data-m="1">2. TEMPORAL LOOM</button>
    <button data-m="2">3. YGGDRASIL</button>
    <button data-m="3">4. TEMPAD DOOR</button>
    <button data-m="4">5. MULTIVERSE</button>
  </div>
</div>

<div class="card">
  <p class="ttl">Live Triggers</p>
  <div class="grid">
    <button onclick="act('spawn')">+ SPAWN / DOOR</button>
    <button class="b-red" onclick="act('nexus')">! NEXUS EVENT</button>
    <button class="b-prn" onclick="act('prune')">* DEPLOY CHARGES</button>
    <button class="b-em" onclick="act('slip')">~ TIME-SLIP</button>
  </div>
</div>

<div class="card">
  <p class="ttl">Dynamic Parameters</p>
  <div class="row"><label>Flow Speed <b id="vSpd">1.00x</b></label><input id="sSpd" type="range" min="0.2" max="2.5" step="0.05" value="1.0"/></div>
  <div class="row"><label>Activity / Chaos <b id="vChs">40%</b></label><input id="sChs" type="range" min="0" max="100" step="1" value="40"/></div>
  <div class="row"><label>Strand Detail <b id="vDet">80%</b></label><input id="sDet" type="range" min="25" max="100" step="1" value="80"/></div>
  <div class="row"><label>Backlight Brightness <b id="vBri">220</b></label><input id="sBri" type="range" min="15" max="255" step="1" value="220"/></div>

  <p class="ttl" style="margin-top:12px">Palettes &amp; Hardware Toggles</p>
  <div class="togs" id="pals" style="margin-bottom:8px">
    <button data-p="0">AMBER</button>
    <button data-p="1">EMERALD</button>
    <button data-p="2">VIOLET</button>
    <button data-p="3">CRIMSON</button>
  </div>
  <div class="togs">
    <button id="tHud" onclick="tog('hud')">HUD</button>
    <button id="tDir" onclick="tog('dir')">AUTO-DIR</button>
    <button id="tAud" onclick="tog('aud')">AUDIO</button>
    <button id="tMic" onclick="tog('mic')">MIC FX</button>
    <button id="tLed" onclick="tog('led')">RGB LED</button>
  </div>
</div>

<div class="card">
  <p class="ttl">Display Calibration &amp; Wi-Fi Settings (Saved to Flash)</p>
  <div class="togs" style="margin-bottom:10px">
    <button id="tSrb" onclick="tog('srb')">SWAP R/B</button>
    <button id="tInv" onclick="tog('inv')">INVERT IPS</button>
  </div>
  <label style="font-size:11px;color:var(--dim)">Display Rotation</label>
  <select id="rotSel">
    <option value="0">0 deg (Standard)</option>
    <option value="1">90 deg</option>
    <option value="2">180 deg</option>
    <option value="3">270 deg</option>
  </select>
  <label style="font-size:11px;color:var(--dim)">Wi-Fi SSID</label>
  <input id="wSsid" type="text" placeholder="Your Wi-Fi Name"/>
  <label style="font-size:11px;color:var(--dim)">Wi-Fi Password</label>
  <input id="wPass" type="password" placeholder="Leave blank to keep current"/>
  <div class="grid">
    <button class="on" onclick="saveSettings()">SAVE SETTINGS</button>
    <button class="b-red" onclick="act('reboot')">REBOOT ESP32</button>
  </div>
  <div class="log" id="logBox">&gt; Ready</div>
</div>

<script>
let cur={hud:1,dir:1,aud:1,mic:1,led:1,srb:0,inv:1};
const $=id=>document.getElementById(id);
function log(m){$('logBox').textContent='> '+m;}
function post(url,p){
  const body=new URLSearchParams(p||{}).toString();
  return fetch(url,{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body}).then(r=>r.json());
}
let sldTimer=null,pendingSld={};
function sendSlider(k,v){
  pendingSld[k]=v;
  if(sldTimer) return;
  sldTimer=setTimeout(()=>{
    const payload=pendingSld;pendingSld={};sldTimer=null;
    post('/api/set',payload).then(applyState).catch(()=>{});
  },110);
}
function applyState(d){
  cur=d;
  $('stLine').textContent=(d.nexus?'NEXUS! ':'NOMINAL ')+'// V:'+d.var.toFixed(0)+'% // '+d.fps+'FPS';
  document.querySelectorAll('#modes button').forEach(b=>b.classList.toggle('on',+b.dataset.m===d.mode));
  document.querySelectorAll('#pals button').forEach(b=>b.classList.toggle('on',+b.dataset.p===d.pal));
  $('tHud').classList.toggle('on',!!d.hud);
  $('tDir').classList.toggle('on',!!d.dir);
  $('tAud').classList.toggle('on',!!d.aud);
  $('tMic').classList.toggle('on',!!d.mic);
  $('tLed').classList.toggle('on',!!d.led);
  $('tSrb').classList.toggle('on',!!d.srb);
  $('tInv').classList.toggle('on',!!d.inv);
  if(document.activeElement!==$('rotSel')) $('rotSel').value=String(d.rot);
  if(document.activeElement!==$('sSpd')){$('sSpd').value=d.spd;$('vSpd').textContent=(+d.spd).toFixed(2)+'x';}
  if(document.activeElement!==$('sChs')){$('sChs').value=Math.round(d.chs*100);$('vChs').textContent=Math.round(d.chs*100)+'%';}
  if(document.activeElement!==$('sDet')){$('sDet').value=Math.round(d.det*100);$('vDet').textContent=Math.round(d.det*100)+'%';}
  if(document.activeElement!==$('sBri')){$('sBri').value=d.bri;$('vBri').textContent=d.bri;}
  if(document.activeElement!==$('wSsid') && !$('wSsid').value && d.ssid) $('wSsid').value=d.ssid;
}
function sync(){fetch('/api/state').then(r=>r.json()).then(applyState).catch(()=>{});}
function act(name){post('/api/action',{act:name}).then(d=>{applyState(d);log('Triggered: '+name.toUpperCase());});}
function tog(k){const p={};p[k]=cur[k]?0:1;post('/api/set',p).then(d=>{applyState(d);log('Updated '+k.toUpperCase());});}
function saveSettings(){
  const p={rot:$('rotSel').value,ssid:$('wSsid').value,pass:$('wPass').value};
  post('/api/settings',p).then(d=>{applyState(d);$('wPass').value='';log('Saved to flash! Reboot if Wi-Fi changed.');});
}
document.querySelectorAll('#modes button').forEach(b=>b.onclick=()=>post('/api/set',{mode:b.dataset.m}).then(applyState));
document.querySelectorAll('#pals button').forEach(b=>b.onclick=()=>post('/api/set',{pal:b.dataset.p}).then(applyState));
$('sSpd').oninput=e=>{$('vSpd').textContent=(+e.target.value).toFixed(2)+'x';sendSlider('spd',e.target.value);};
$('sChs').oninput=e=>{$('vChs').textContent=e.target.value+'%';sendSlider('chs',(e.target.value/100).toFixed(2));};
$('sDet').oninput=e=>{$('vDet').textContent=e.target.value+'%';sendSlider('det',(e.target.value/100).toFixed(2));};
$('sBri').oninput=e=>{$('vBri').textContent=e.target.value;sendSlider('bri',e.target.value);};
sync();
setInterval(sync,1600);
</script>
</body>
</html>
)rawliteral";

static String jsonEscape(const String& s) {
  String out;
  out.reserve(s.length() + 4);
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') { out += '\\'; out += c; }
    else if (c >= 0x20) { out += c; }
  }
  return out;
}

static String buildStateJson() {
  String j = "{";
  j += "\"mode\":"  + String(st.mode);
  j += ",\"pal\":"  + String(st.paletteIdx);
  j += ",\"rot\":"  + String(st.rotation);
  j += ",\"bri\":"  + String(st.brightness);
  j += ",\"spd\":"  + String(st.targetSpeed, 2);
  j += ",\"chs\":"  + String(st.targetChaos, 2);
  j += ",\"det\":"  + String(st.targetDetail, 2);
  j += ",\"hud\":"  + String(st.hudEnabled ? 1 : 0);
  j += ",\"dir\":"  + String(st.autoDirector ? 1 : 0);
  j += ",\"aud\":"  + String(st.audioEnabled ? 1 : 0);
  j += ",\"mic\":"  + String(st.micReactive ? 1 : 0);
  j += ",\"led\":"  + String(st.rgbLedEnabled ? 1 : 0);
  j += ",\"srb\":"  + String(st.swapRB ? 1 : 0);
  j += ",\"inv\":"  + String(st.invertDisp ? 1 : 0);
  j += ",\"nexus\":" + String(st.nexusActive ? 1 : 0);
  j += ",\"var\":"  + String(st.displayVariance, 1);
  j += ",\"fps\":"  + String((int)st.fps);
  j += ",\"ssid\":\"" + jsonEscape(st.wifiSsid) + "\"";
  j += "}";
  return j;
}

static void setupWebServer() {
  server.on("/", HTTP_GET, []() {
    server.send_P(200, "text/html", WEB_UI_HTML);
  });

  server.on("/api/state", HTTP_GET, []() {
    server.send(200, "application/json", buildStateJson());
  });

  server.on("/api/set", HTTP_POST, []() {
    if (server.hasArg("mode")) setMode(server.arg("mode").toInt());
    if (server.hasArg("pal")) {
      st.paletteIdx = clampi(server.arg("pal").toInt(), 0, 3);
      st.userPickedPalette = true;
    }
    if (server.hasArg("spd")) st.targetSpeed  = clampf(server.arg("spd").toFloat(), 0.2f, 2.5f);
    if (server.hasArg("chs")) st.targetChaos  = clampf(server.arg("chs").toFloat(), 0.0f, 1.0f);
    if (server.hasArg("det")) st.targetDetail = clampf(server.arg("det").toFloat(), 0.25f, 1.0f);
    if (server.hasArg("bri")) {
      st.brightness = clampi(server.arg("bri").toInt(), 15, 255);
      tft.setBrightness(st.brightness);
    }
    if (server.hasArg("hud")) st.hudEnabled    = (server.arg("hud").toInt() != 0);
    if (server.hasArg("dir")) st.autoDirector  = (server.arg("dir").toInt() != 0);
    if (server.hasArg("aud")) st.audioEnabled  = (server.arg("aud").toInt() != 0);
    if (server.hasArg("mic")) st.micReactive   = (server.arg("mic").toInt() != 0);
    if (server.hasArg("led")) st.rgbLedEnabled = (server.arg("led").toInt() != 0);
    if (server.hasArg("srb")) st.swapRB        = (server.arg("srb").toInt() != 0);
    if (server.hasArg("inv")) {
      st.invertDisp = (server.arg("inv").toInt() != 0);
      tft.invertDisplay(st.invertDisp);
    }
    scheduleSavePrefs();
    server.send(200, "application/json", buildStateJson());
  });

  server.on("/api/action", HTTP_POST, []() {
    String a = server.arg("act");
    if (a == "spawn")      triggerSpawnAction();
    else if (a == "nexus") triggerNexusAction();
    else if (a == "prune") deployAllResetCharges();
    else if (a == "slip")  triggerTimeSlipAction();
    else if (a == "reboot") {
      server.send(200, "application/json", buildStateJson());
      delay(250);
      ESP.restart();
      return;
    }
    server.send(200, "application/json", buildStateJson());
  });

  server.on("/api/settings", HTTP_POST, []() {
    if (server.hasArg("rot")) {
      st.rotation = clampi(server.arg("rot").toInt(), 0, 3);
      tft.setRotation(st.rotation);
    }
    if (server.hasArg("ssid")) {
      String s = server.arg("ssid");
      s.trim();
      st.wifiSsid = s;
    }
    if (server.hasArg("pass") && server.arg("pass").length() > 0) {
      st.wifiPass = server.arg("pass");
    }
    savePrefs();
    server.send(200, "application/json", buildStateJson());
  });

  server.begin();
}

static void initWiFi() {
  WiFi.setSleep(false);
  WiFi.mode(WIFI_STA);
  bool connected = false;

  if (st.wifiSsid.length() > 0) {
    Serial.printf("[TVA] Connecting to Wi-Fi: %s\n", st.wifiSsid.c_str());
    WiFi.begin(st.wifiSsid.c_str(), st.wifiPass.c_str());
    unsigned long t0 = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t0 < 9000) {
      delay(150);
      Serial.print(".");
    }
    Serial.println();
    if (WiFi.status() == WL_CONNECTED) {
      connected = true;
      st.isApMode = false;
      st.ipStr = WiFi.localIP().toString();
      Serial.printf("[TVA] Connected! Open http://%s or http://%s.local\n", st.ipStr.c_str(), MDNS_HOSTNAME);
    }
  }

  if (!connected) {
    WiFi.mode(WIFI_AP);
    WiFi.softAP(AP_FALLBACK_SSID, AP_FALLBACK_PASS);
    st.isApMode = true;
    st.ipStr = WiFi.softAPIP().toString();
    Serial.printf("[TVA] AP Mode: SSID='%s' PASS='%s' -> http://%s\n",
                  AP_FALLBACK_SSID, AP_FALLBACK_PASS, st.ipStr.c_str());
  }

  MDNS.begin(MDNS_HOSTNAME);
  st.bootBannerTimer = 14.0f; // Show IP on display bottom bar for 14 seconds at boot
}

// =============================================================================
// 18. ARDUINO SETUP & MAIN ANIMATION LOOP
// =============================================================================
static uint32_t lastMicros = 0;

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("\n[TVA] Booting Time Variants Authority Visualizer (ESP32-S3)...");

  loadPrefs();
  initStaticGeometry();
  initAudioI2S();

  // Initialize 1.3" ST7789 240x240 display + flicker-free full-frame sprite
  tft.init();
  tft.invertDisplay(st.invertDisp);
  tft.setRotation(st.rotation);
  tft.setBrightness(st.brightness);
  tft.fillScreen(TFT_BLACK);

  frameBuf.setColorDepth(16);
  frameBuf.setPsram(false);
  if (!frameBuf.createSprite(W, H)) {
    // Fallback to PSRAM if internal RAM is fragmented
    frameBuf.setPsram(true);
    frameBuf.createSprite(W, H);
  }

  // Initial TVA boot screen while Wi-Fi negotiates
  frameBuf.fillSprite(to565(livePal.bg));
  frameBuf.setTextSize(2);
  frameBuf.setTextColor(to565(livePal.primary));
  frameBuf.drawCenterString("TIME VARIANTS", W / 2, H / 2 - 28);
  frameBuf.drawCenterString("AUTHORITY", W / 2, H / 2 - 8);
  frameBuf.setTextSize(1);
  frameBuf.setTextColor(to565(livePal.hot));
  frameBuf.drawCenterString("SYNCING TEMPORAL NETWORK...", W / 2, H / 2 + 18);
  frameBuf.pushSprite(0, 0);

  initWiFi();
  setupWebServer();

  // Seed initial randomized telemetry & two organic Sacred Timeline branches
  snprintf(st.hudReality, sizeof(st.hudReality), "TL-%lu.%lu",
           (unsigned long)randomUniverseNumber(), (unsigned long)(1 + (esp_random() % 9)));
  snprintf(st.loomIntakeId, sizeof(st.loomIntakeId), "%lu.%lu",
           (unsigned long)randomUniverseNumber(), (unsigned long)(1 + (esp_random() % 9)));
  st.tempadYear = generateRandomYear();
  generateSectorCode(st.tempadSector, sizeof(st.tempadSector));
  snprintf(st.tempadTimeline, sizeof(st.tempadTimeline), "%lu.%lu",
           (unsigned long)randomUniverseNumber(), (unsigned long)(1 + (esp_random() % 9)));
  st.doorOpen = 1.0f;
  st.doorOpenTarget = 1.0f;
  st.loomStress = 0.36f;
  st.nextAutoBranch = 2.4f;
  st.autoDirectorBeat = 13.0f;
  st.yggReviveTimer = 4.5f;
  st.hudScanTimer = 4.0f;

  spawnBranch(W * 0.24f, -1);
  spawnBranch(W * 0.48f,  1);
  playTvaChime(1);

  lastMicros = micros();
}

void loop() {
  server.handleClient();

  // Deferred NVS flash write (avoids stutter/flash wear while dragging Web UI sliders)
  if (prefsDirty && (int32_t)(millis() - prefsSaveAtMs) >= 0) {
    savePrefs();
  }

  uint32_t now = micros();
  float dt = clampf((float)(now - lastMicros) / 1000000.0f, 0.001f, 0.06f);
  lastMicros = now;

  sampleMicLevel(dt);

  st.speed  = dampf(st.speed,  st.targetSpeed + micRmsLevel * 0.35f, 5.5f, dt);
  st.chaos  = dampf(st.chaos,  clampf(st.targetChaos + micRmsLevel * 0.22f, 0.0f, 1.0f), 5.5f, dt);
  st.detail = dampf(st.detail, st.targetDetail, 5.5f, dt);

  st.time += dt;
  st.flowTime += dt * st.speed;
  if (st.nexusHoldTimer > 0.0f)    st.nexusHoldTimer    = fmaxf(0.0f, st.nexusHoldTimer - dt);
  if (st.loomOverloadTimer > 0.0f) st.loomOverloadTimer = fmaxf(0.0f, st.loomOverloadTimer - dt);
  if (st.timeSlipEnergy > 0.0f)    st.timeSlipEnergy    = fmaxf(0.0f, st.timeSlipEnergy - dt * 1.4f);
  if (st.bootBannerTimer > 0.0f)   st.bootBannerTimer   = fmaxf(0.0f, st.bootBannerTimer - dt);

  updatePalette(dt);

  // Dynamic HUD reality ID rotation
  st.hudScanTimer -= dt;
  if (st.hudScanTimer <= 0.0f) {
    st.hudScanTimer = 4.5f + randf() * 3.5f;
    snprintf(st.hudReality, sizeof(st.hudReality), "TL-%lu.%lu",
             (unsigned long)randomUniverseNumber(), (unsigned long)(1 + (esp_random() % 9)));
  }

  // Autonomous Auto-Director (realistic TVA Minutemen pruning cadence)
  if (st.autoDirector) {
    if (st.mode == MODE_SACRED_TIMELINE) {
      st.nextAutoBranch -= dt * (0.45f + st.chaos * 1.1f) * st.speed;
      if (st.nextAutoBranch <= 0.0f) {
        int prim = 0;
        for (int i = 0; i < MAX_BRANCHES; i++) {
          if (branches[i].active && !branches[i].dead && branches[i].gen == 0) prim++;
        }
        if (prim < 2 + (int)(st.chaos * 5.0f)) spawnBranch();
        st.nextAutoBranch = 2.6f + randf() * 3.0f;
      }

      for (int i = 0; i < MAX_BRANCHES; i++) {
        Branch& b = branches[i];
        if (b.active && !b.dead && b.gen == 0 && !b.hasCharge) {
          if ((b.crossedRedline && b.age > 6.8f) || b.age > 15.5f) {
            deployResetCharge(i, 0.96f, 0.20f);
            break;
          }
        }
      }
    } else if (st.mode == MODE_TEMPORAL_LOOM) {
      st.autoDirectorBeat -= dt;
      if (st.autoDirectorBeat <= 0.0f) {
        st.autoDirectorBeat = 13.0f + randf() * 6.0f;
        st.loomOverloadTimer = 3.8f;
      }
    }
  }

  // Render active visual mode into offscreen 240x240 RGB565 sprite
  switch (st.mode) {
    case MODE_SACRED_TIMELINE: renderSacredTimeline(dt);  break;
    case MODE_TEMPORAL_LOOM:   renderTemporalLoom(dt);    break;
    case MODE_YGGDRASIL:       renderYggdrasil(dt);       break;
    case MODE_TEMPAD_DOOR:     renderTemPadDoor(dt);      break;
    case MODE_MULTIVERSE:      renderMultiverseChaos(dt); break;
  }

  updateAndDrawParticles(dt);
  updateAndDrawPulseRings(dt);
  applyTimeSlipGlitch();

  // FPS & smoothed variance telemetry
  st.displayVariance = dampf(st.displayVariance, st.variancePct, 5.0f, dt);
  st.fpsFrames++;
  st.fpsAccum += dt;
  if (st.fpsAccum >= 0.40f) {
    st.fps = (float)st.fpsFrames / st.fpsAccum;
    st.fpsFrames = 0;
    st.fpsAccum = 0.0f;
  }

  drawHudOverlay();
  frameBuf.pushSprite(0, 0);
  updateOnboardRgbLed();
}