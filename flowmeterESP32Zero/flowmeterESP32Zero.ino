// ============================================================================
// SMARTTAP FLOW METER - ESP32-S3 Zero (No LCD Version)
// Based on SmartTap_Reciever_Screen_V0.9
// All UI code removed - BLE provisioning via console command
// ============================================================================

#include <WiFi.h>
#include <Preferences.h>
#include <esp_wifi.h>
#include <esp_mac.h>
#include <esp_now.h>
#include <esp_pm.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>
#include <ArduinoJson.h>
#include <Adafruit_NeoPixel.h>
#include "FirebaseIntegration.h"

// ============================================================================
// PIN DEFINITIONS
// ============================================================================
const int FLOW_SENSOR_PIN = 4;
const int BUTTON_PIN = 9;  // Button for pairing mode - ***current prototype using GPIO 9***

// ============================================================================
// RGB LED CONFIGURATION
// ============================================================================
#define RGB_LED_PIN 12      // External RGB LED strip data pin on GPIO 12
#define RGB_BRIGHTNESS 25   // LED brightness (max 255)
#define NUM_LEDS 8          // Number of LEDs in your strip -- change this to match your strip

Adafruit_NeoPixel strip(NUM_LEDS, RGB_LED_PIN, NEO_GRB + NEO_KHZ800);

// LED state constants
#define LED_STATE_OFF           0
#define LED_STATE_BLE_DISCOVERY 1  // Slow fade blue (1s in, 1s out)
#define LED_STATE_BLE_CONNECTED 2  // Solid blue
#define LED_STATE_WIFI_CONNECTING 3  // Fast fade purple (300ms in, 300ms out)
#define LED_STATE_WIFI_CONNECTED  4  // Theme color (solid)
#define LED_STATE_POURING       5  // Fast pulse theme color
#define LED_STATE_PAIR_READY    6  // Slow pulse blue
#define LED_STATE_PAIRING       7  // Fast blink blue
#define LED_STATE_PAIR_VERIFY   8  // Rapid blink cyan
#define LED_STATE_PAIR_SUCCESS  9  // 3x flash green
#define LED_STATE_PAIR_FAILED   10 // 3x flash red
#define LED_STATE_FACTORY_RESET 11 // Fast alternating red/white
#define LED_STATE_FILL_IDLE     12 // Solid turquoise (fill mode, no flow)
#define LED_STATE_FILL_FLOWING  13 // Slow pulse turquoise (fill mode, flow detected)
#define LED_STATE_WIFI_SCANNING 14 // Cascade: one LED at a time in sequence (wifi scan)

uint8_t currentLedState = LED_STATE_OFF;
unsigned long lastLedToggle = 0;
bool ledOn = false;
unsigned long fadeStartTime = 0;  // For smooth LED fading

// Theme colors in RGB order (R, G, B)
const uint8_t themeColors[23][3] = {
  {RGB_BRIGHTNESS, 0, 0},                              // THEME_RED
  {0, RGB_BRIGHTNESS, 0},                              // THEME_GREEN
  {0, RGB_BRIGHTNESS/6, RGB_BRIGHTNESS},                // THEME_BLUE
  {RGB_BRIGHTNESS/2, 0, RGB_BRIGHTNESS},               // THEME_PURPLE
  {RGB_BRIGHTNESS, 0, RGB_BRIGHTNESS/2},               // THEME_PINK
  {RGB_BRIGHTNESS, RGB_BRIGHTNESS/3, 0},               // THEME_ORANGE
  {RGB_BRIGHTNESS, RGB_BRIGHTNESS, RGB_BRIGHTNESS},    // THEME_BLACK (white LED)
  {RGB_BRIGHTNESS, RGB_BRIGHTNESS, RGB_BRIGHTNESS},    // THEME_WHITE
  {0, RGB_BRIGHTNESS*3/4, RGB_BRIGHTNESS},             // THEME_AQUA
  {0, RGB_BRIGHTNESS*3/5, RGB_BRIGHTNESS/2},           // THEME_TEAL
  {RGB_BRIGHTNESS/2, RGB_BRIGHTNESS, RGB_BRIGHTNESS/4},// THEME_LIME
  {RGB_BRIGHTNESS, RGB_BRIGHTNESS*3/4, 0},             // THEME_AMBER
  {RGB_BRIGHTNESS, RGB_BRIGHTNESS/4, RGB_BRIGHTNESS/8},// THEME_CORAL
  {RGB_BRIGHTNESS/3, RGB_BRIGHTNESS/5, RGB_BRIGHTNESS},// THEME_INDIGO
  {RGB_BRIGHTNESS, RGB_BRIGHTNESS, 0},                 // THEME_YELLOW
  {RGB_BRIGHTNESS, RGB_BRIGHTNESS/8, RGB_BRIGHTNESS/8},// THEME_CRIMSON
  {0, RGB_BRIGHTNESS*2/3, RGB_BRIGHTNESS*3/5},         // THEME_MINT
  {RGB_BRIGHTNESS*3/4, RGB_BRIGHTNESS/2, RGB_BRIGHTNESS},// THEME_LAVENDER
  {0, RGB_BRIGHTNESS/2, RGB_BRIGHTNESS},               // THEME_ELECTRIC_BLUE
  {RGB_BRIGHTNESS, 0, RGB_BRIGHTNESS},                 // THEME_MAGENTA
  {RGB_BRIGHTNESS/4, RGB_BRIGHTNESS/3, RGB_BRIGHTNESS/3},// THEME_SLATE
  {RGB_BRIGHTNESS, RGB_BRIGHTNESS*2/3, 0},             // THEME_GOLD
  {0, RGB_BRIGHTNESS/2, 0}                             // THEME_FOREST
};

// ============================================================================
// BLE SERVICE AND CHARACTERISTIC UUIDs - FILL SERVICE
// ============================================================================
#define FILL_SERVICE_UUID        "7a8b9c0d-1e2f-3a4b-5c6d-7e8f9a0b1c2d"
#define FILL_VOLUME_CHAR_UUID    "7a8b9c0d-1e2f-3a4b-5c6d-7e8f9a0b1c2e"  // Notify - volume stream
#define FILL_RESET_CHAR_UUID     "7a8b9c0d-1e2f-3a4b-5c6d-7e8f9a0b1c2f"  // Write - reset counter
#define FILL_COMPLETE_CHAR_UUID  "7a8b9c0d-1e2f-3a4b-5c6d-7e8f9a0b1c30"  // Write - complete fill

// ============================================================================
// BLE SERVICE AND CHARACTERISTIC UUIDs - TAP CONFIGURATION
// ============================================================================
#define TAP_SERVICE_UUID    "2e7d5764-f6e6-4fb8-b99d-7b563cbacfb6"
#define BEER_NAME_UUID      "a7d8cbf5-0de0-41b5-9cda-af5a1ee8d1ec"
#define KEG_VOLUME_UUID     "e44d3c23-8c61-4c2e-ac32-28e8e2692e19"
#define K_FACTOR_UUID       "f27e50d6-3c24-4a37-b0a2-7d48c0d5e7c1"
#define DEVICE_INFO_UUID    "6f9e42e7-64a3-4aea-8917-5db533e28d5a"
#define COMMAND_UUID        "3b7b5c21-1e81-4cbf-9dfc-dd7b1a1d84dd"
#define STATUS_UUID         "4c8a5e2f-1b3d-4a6c-9e7f-2d5b8c9e1a3f"
#define THEME_UUID          "8e9a3c4d-2b7f-4e8a-9c5d-1f6b8a3e7c2d"

// ============================================================================
// BLE SERVICE AND CHARACTERISTIC UUIDs - WIFI PROVISIONING (SEPARATE SERVICE!)
// ============================================================================
#define WIFI_SERVICE_UUID   "4fafc201-1fb5-459e-8fcc-c5c9c331914b"
#define WIFI_SCAN_UUID      "beb5483e-36e1-4688-b7f5-ea07361b26a8"
#define WIFI_CONNECT_UUID   "beb5483e-36e1-4688-b7f5-ea07361b26a9"
#define WIFI_STATUS_UUID    "beb5483e-36e1-4688-b7f5-ea07361b26aa"

// ============================================================================
// BLE PAIRING CHARACTERISTIC UUIDs (added to WiFi service)
// ============================================================================
#define PAIR_INFO_UUID      "beb5483e-36e1-4688-b7f5-ea07361b26ab"
#define PAIR_DISPLAY_UUID   "beb5483e-36e1-4688-b7f5-ea07361b26ac"
#define PAIR_STATUS_UUID    "beb5483e-36e1-4688-b7f5-ea07361b26ad"

// ============================================================================
// WIFI CONFIGURATION
// ============================================================================
#define WIFI_TIMEOUT 10000
#define WIFI_MAX_RETRIES 3

bool wifiProvisioning = false;
bool wifiConnected = false;
bool onlineMode = false;
String savedSSID = "";
String savedPassword = "";

// ============================================================================
// FLOW METER CONFIGURATION
// ============================================================================
float K_FACTOR = 1420.0;
float kegVolume = 19.0;
char beerName[32] = "Beer Name";
char tapName[32] = "SmartTap";
bool kegActive = false;

// ============================================================================
// FLOW SENSOR VARIABLES
// ============================================================================
volatile uint32_t pulseCount = 0;
volatile uint32_t pourPulseCount = 0;
volatile bool firstPulseDetected = false;
volatile unsigned long lastPulseTime = 0;
const unsigned long POUR_TIMEOUT = 2000;

String inputString = "";
bool stringComplete = false;

uint32_t lastPulseCount = 0;
float flowRate = 0.0;
float totalFlowVolume = 0.0;
float lastTotalVolume = 0.0;

// ============================================================================
// DEVICE OPERATING MODE (Dispense vs Fill)
// ============================================================================
enum DeviceMode {
  MODE_DISPENSE,   // Normal operation (current behavior) - pour tracking
  MODE_FILL,       // Filling a keg - measure volume going in
  MODE_FREE_FLOW   // Free flow mode - live flow reading, no data saved
};

DeviceMode currentMode = MODE_DISPENSE;

// Fill mode variables
volatile unsigned long fillPulseCount = 0;
float fillVolume = 0.0;           // Current fill volume in ml
float fillFlowRate = 0.0;         // Current flow rate in ml/s
unsigned long lastFillUpdateTime = 0;
unsigned long lastFlowRateCalcTime = 0;
unsigned long lastFlowPulseCount = 0;
bool fillSessionActive = false;   // True when app is connected and streaming
uint32_t fillModeBasePulseCount = 0;  // Pulse count at start of fill mode (for delta calculation)
bool pendingFillComplete = false;     // True when fill completed, waiting for BLE disconnect to send Firebase update
float pendingFilledVolume = 0.0;      // Volume to report to Firebase after BLE disconnects

// ============================================================================
// UNIFIED POUR STATE MACHINE
// ============================================================================
// Timing constants
const unsigned long FLOW_ACTIVE_TIMEOUT = 2000;      // 2 sec without pulse = flow stopped
const unsigned long POUR_COMPLETION_DELAY = 4000;    // 4 sec after flow stops = pour complete
const unsigned long DEBOUNCE_WINDOW = 300;           // 300ms debounce for state changes

// Unified state machine
enum PourState {
  POUR_IDLE,         // No flow detected
  FLOW_ACTIVE,       // Flow currently happening
  FLOW_STOPPED,      // Flow stopped, waiting for completion timer
  POUR_COMPLETE      // Ready to finalize pour
};

PourState currentPourState = POUR_IDLE;
unsigned long flowStopTime = 0;        // When flow actually stopped
unsigned long lastStateTransition = 0; // For debouncing

// Pour volume tracking (still needed)
float currentPourVolume = 0.0;
float lastPourVolume = 0.0;

unsigned long readingId = 0;

// ============================================================================
// BLE VARIABLES - TAP CONFIGURATION
// ============================================================================
BLEServer* pServer = NULL;
BLECharacteristic* pBeerNameCharacteristic = NULL;
BLECharacteristic* pKegVolumeCharacteristic = NULL;
BLECharacteristic* pKFactorCharacteristic = NULL;
BLECharacteristic* pDeviceInfoCharacteristic = NULL;
BLECharacteristic* pCommandCharacteristic = NULL;
BLECharacteristic* pStatusCharacteristic = NULL;
BLECharacteristic* pThemeCharacteristic = NULL;

// ============================================================================
// BLE VARIABLES - WIFI PROVISIONING
// ============================================================================
BLECharacteristic* pWifiScanCharacteristic = NULL;
BLECharacteristic* pWifiConnectCharacteristic = NULL;
BLECharacteristic* pWifiStatusCharacteristic = NULL;

// ============================================================================
// BLE VARIABLES - FILL SERVICE
// ============================================================================
BLECharacteristic* pFillVolumeCharacteristic = NULL;
BLECharacteristic* pFillResetCharacteristic = NULL;
BLECharacteristic* pFillCompleteCharacteristic = NULL;

bool deviceConnected = false;
bool oldDeviceConnected = false;
bool bleConfigActive = false;
bool bleAdvertising = false;

bool beerNameUpdated = false;
bool kegVolumeUpdated = false;
bool kFactorUpdated = false;
bool themeUpdated = false;
String pendingBeerName = "";
float pendingKegVolume = 0.0;
float pendingKFactor = 0.0;
uint8_t pendingTheme = 0;

bool saveConfigRequested = false;
bool resetRequested = false;

// WiFi provisioning state variables
bool pendingWiFiConnection = false;
String pendingSSID = "";
String pendingPassword = "";

// ============================================================================
// THEME DEFINITIONS (kept for BLE compatibility, no display effect)
// ============================================================================
#define THEME_RED     0
#define THEME_GREEN   1
#define THEME_BLUE    2
#define THEME_PURPLE  3
#define THEME_PINK    4
#define THEME_ORANGE  5
#define THEME_BLACK   6
#define THEME_WHITE   7
#define THEME_AQUA          8
#define THEME_TEAL          9
#define THEME_LIME          10
#define THEME_AMBER         11
#define THEME_CORAL         12
#define THEME_INDIGO        13
#define THEME_YELLOW        14
#define THEME_CRIMSON       15
#define THEME_MINT          16
#define THEME_LAVENDER      17
#define THEME_ELECTRIC_BLUE 18
#define THEME_MAGENTA       19
#define THEME_SLATE         20
#define THEME_GOLD          21
#define THEME_FOREST        22

uint8_t currentTheme = THEME_BLUE;
uint8_t unitsPref = 0;  // 0 = metric (L/ml), 1 = imperial (US gal/fl oz)

unsigned int pourTotal = 0;
bool pourInProgress = false;

// ============================================================================
// NVS STORAGE KEYS
// ============================================================================
Preferences preferences;
const char* K_FACTOR_KEY = "kfactor";
const char* KEG_VOLUME_KEY = "kegVolume";
const char* BEER_NAME_KEY = "beerName";
const char* PULSE_COUNT_KEY = "pulseCount";
const char* LAST_POUR_KEY = "lastPour";
const char* READING_ID_KEY = "readingId";
const char* POUR_TOTAL_KEY = "pourTotal";
const char* TOTAL_FLOW_VOLUME_KEY = "totalFlow";
const char* THEME_KEY = "theme";
const char* UNITS_KEY = "units_pref";
const char* WIFI_SSID_KEY = "wifiSSID";
const char* WIFI_PASSWORD_KEY = "wifiPass";
const char* KEG_ACTIVE_KEY = "kegActive";

// ============================================================================
// FIREBASE UPDATE HANDLING
// ============================================================================
bool firebaseUpdateRequested = false;
bool processingFirebaseUpdate = false;
bool fillCommandRequested = false;  // Set when fill_start is detected

// ============================================================================
// BUTTON FOR PAIRING MODE
// ============================================================================
const unsigned long LONG_PRESS_TIME = 3000;  // 3 seconds for long press
const unsigned long FACTORY_RESET_TIME = 10000;  // 10 seconds for factory reset
unsigned long buttonPressStartTime = 0;
bool buttonPressed = false;
bool longPressTriggered = false;
bool factoryResetTriggered = false;

// ============================================================================
// ESP-NOW PAIRING VARIABLES
// ============================================================================

// Pairing state
bool pairingMode = false;
unsigned long pairingStartTime = 0;
const unsigned long PAIRING_TIMEOUT = 60000;  // 60 seconds

// Paired device info
uint8_t displayMacAddress[6] = {0};
bool devicePaired = false;
uint8_t currentWiFiChannel = 1;

// Flag for deferred pairing completion (set in ESP-NOW callback, processed in main loop)
volatile bool pairingVerifiedPending = false;
volatile bool syncRequestPending = false;
volatile bool unpairRequestPending = false;

// Pairing status
enum PairingStatus {
  PAIR_IDLE = 0,
  PAIR_WAITING = 1,
  PAIR_CONNECTED = 2,
  PAIR_EXCHANGING = 3,
  PAIR_VERIFYING = 4,
  PAIR_SUCCESS = 5,
  PAIR_FAILED = 6,
  PAIR_TIMEOUT = 7
};
PairingStatus currentPairingStatus = PAIR_IDLE;

// ESP-NOW verification
volatile bool pongReceived = false;
uint16_t pingSequence = 0;
const int ESPNOW_MAX_RETRIES = 5;
const unsigned long ESPNOW_PING_TIMEOUT = 1000;  // 1 second per ping

// Data sync tracking
unsigned long lastInitialSyncSend = 0;
bool initialSyncSent = false;

// BLE pairing characteristic pointers
BLECharacteristic* pPairInfoCharacteristic = NULL;
BLECharacteristic* pPairDisplayCharacteristic = NULL;
BLECharacteristic* pPairStatusCharacteristic = NULL;

// ============================================================================
// ESP-NOW PACKET STRUCTURES
// ============================================================================
#define ESPNOW_PACKET_PING           0x01
#define ESPNOW_PACKET_PONG           0x02
#define ESPNOW_PACKET_POUR_DATA      0x10
#define ESPNOW_PACKET_INITIAL_SYNC   0x20
#define ESPNOW_PACKET_KEG_CONFIG     0x21
#define ESPNOW_PACKET_POUR_COMPLETE  0x23
#define ESPNOW_PACKET_SYNC_REQUEST  0x24
#define ESPNOW_PACKET_UNPAIR        0x25

struct ESPNowPingPacket {
  uint8_t packet_type;
  uint32_t timestamp;
  uint16_t sequence;
  uint8_t checksum;
} __attribute__((packed));

struct ESPNowPongPacket {
  uint8_t packet_type;
  uint32_t timestamp;
  uint16_t sequence;
  uint8_t checksum;
} __attribute__((packed));

struct ESPNowPourDataPacket {
  uint8_t packet_type;
  float total_volume_ml;
  float current_pour_ml;
  float flow_rate_ml_s;
  uint32_t timestamp;
  uint8_t checksum;
} __attribute__((packed));

struct ESPNowInitialSyncPacket {
  uint8_t packet_type;
  char beer_name[32];
  char tap_name[32];
  float keg_volume_liters;
  float remaining_volume_ml;
  uint32_t pour_count;
  uint8_t theme_color;
  uint8_t keg_active;
  uint8_t units_pref;  // 0 = metric, 1 = imperial
  uint32_t timestamp;
  uint8_t checksum;
} __attribute__((packed));

struct ESPNowKegConfigPacket {
  uint8_t packet_type;
  char beer_name[32];
  char tap_name[32];
  float keg_volume_liters;
  float remaining_volume_ml;
  uint32_t pour_count;
  uint8_t theme_color;
  uint8_t keg_active;
  uint8_t units_pref;  // 0 = metric, 1 = imperial
  uint32_t timestamp;
  uint8_t checksum;
} __attribute__((packed));

struct ESPNowPourCompletePacket {
  uint8_t packet_type;
  float remaining_volume_ml;
  float last_pour_ml;
  uint32_t pour_count;
  uint32_t timestamp;
  uint8_t checksum;
} __attribute__((packed));

struct ESPNowSyncRequestPacket {
  uint8_t packet_type;
  uint32_t timestamp;
  uint8_t checksum;
} __attribute__((packed));

// Flow meter pairing info structure for BLE
struct FlowMeterPairInfo {
  uint8_t wifi_mac[6];
  uint8_t wifi_channel;
  uint16_t firmware_version;
  char device_id[16];
  uint8_t reserved[3];
} __attribute__((packed));

// Display pairing info structure for BLE
struct DisplayPairInfo {
  uint8_t wifi_mac[6];
  char device_name[16];
  uint8_t reserved[6];
} __attribute__((packed));

// ============================================================================
// THEME COLOR DEFINITIONS (kept for Firebase sync compatibility)
// ============================================================================
typedef struct {
  uint32_t background1;
  uint32_t background2;
  uint32_t buttonColor;
  uint32_t textColor;
  const char* name;
} ThemeColors;

const ThemeColors themeDefinitions[23] = {
  { 0xFF6B6B, 0xB71C1C, 0xF44336, 0xFFFFFF, "Red" },
  { 0x81C784, 0x2E7D32, 0x4CAF50, 0xFFFFFF, "Green" },
  { 0x236F88, 0x0C3942, 0x236F88, 0xFFFFFF, "Blue" },
  { 0xBA68C8, 0x4A148C, 0x9C27B0, 0xFFFFFF, "Purple" },
  { 0xF48FB1, 0xAD1457, 0xE91E63, 0xFFFFFF, "Pink" },
  { 0xFFB74D, 0xE65100, 0xFF9800, 0xFFFFFF, "Orange" },
  { 0x424242, 0x212121, 0x757575, 0xFFFFFF, "Black" },
  { 0xF5F5F5, 0xE0E0E0, 0x616161, 0x000000, "White" },
  { 0x00BCD4, 0x0097A7, 0x00BCD4, 0xFFFFFF, "Aqua" },
  { 0x009688, 0x004D40, 0x009688, 0xFFFFFF, "Teal" },
  { 0x8BC34A, 0x33691E, 0x8BC34A, 0xFFFFFF, "Lime" },
  { 0xFFC107, 0xFF8F00, 0xFFC107, 0xFFFFFF, "Amber" },
  { 0xFF5722, 0xBF360C, 0xFF5722, 0xFFFFFF, "Coral" },
  { 0x5C6BC0, 0x1A237E, 0x3F51B5, 0xFFFFFF, "Indigo" },
  { 0xFFF176, 0xF9A825, 0xFFEB3B, 0x000000, "Yellow" },
  { 0xEF5350, 0xB71C1C, 0xC62828, 0xFFFFFF, "Crimson" },
  { 0x4DB6AC, 0x00695C, 0x26A69A, 0xFFFFFF, "Mint" },
  { 0xE1BEE7, 0x7B1FA2, 0xCE93D8, 0x000000, "Lavender" },
  { 0x29B6F6, 0x01579B, 0x0288D1, 0xFFFFFF, "Electric Blue" },
  { 0xEA80FC, 0xAA00FF, 0xE040FB, 0xFFFFFF, "Magenta" },
  { 0x78909C, 0x263238, 0x546E7A, 0xFFFFFF, "Slate" },
  { 0xFFD54F, 0xF57F17, 0xF9A825, 0x000000, "Gold" },
  { 0x4CAF50, 0x1B5E20, 0x2E7D32, 0xFFFFFF, "Forest" }
};

// ============================================================================
// FORWARD DECLARATIONS
// ============================================================================
void updateVolumeMetrics();
void IRAM_ATTR pulseCounter();
void saveDataToNVS();
void loadDataFromNVS();
void resetFlowVariables();
void resetAllData();
void factoryReset();
void performFactoryReset();
void setupPowerManagement();
void handlePourStateMachine(unsigned long currentMillis);
void updateFlowMetricsOptimized(unsigned long currentMillis);
void finalizePour();
void updatePourVolume();
void processConsoleCommand();
void serialEvent();
void setKFactor(float newFactor);
void loadKFactorFromNVS();
void saveKFactorToNVS();
void printHelp();
void loadKegVolumeFromNVS();
void saveKegVolumeToNVS();
void loadBeerNameFromNVS();
void saveBeerNameToNVS();
void printBootInfo();
void setKegVolume(float newVolume);
void setBeerName(const char* newName);
void setupBLE();
void startBLEAdvertising();
void stopBLEAdvertising();
void updateBLEValues();
void resetToDefaults();
void saveConfiguration();
void performReset();
void sendStatusNotification(const char* status);
const char* getThemeName(uint8_t themeId);
void applyTheme(uint8_t themeId);
void resetConfigFlags();
void processSaveConfiguration();
void processResetDevice();
bool loadWiFiCredentials();
void saveWiFiCredentials(String ssid, String password);
void clearWiFiCredentials();
bool connectToWiFi(String ssid, String password);
String scanWiFiNetworks();
void sendWiFiStatus(const char* status);
void processFirebaseUpdate();
void onFirebaseUpdateReceived();
void setLedState(uint8_t state);
void updateLed();

// Fill / free flow mode functions
void handleFillMode();
void sendFillVolumeNotification();
void startFillMode();
void startFreeFlowMode();
void completeFillMode(bool saveVolume);
void resetFillCounter();

// Button handling
void checkPairingButton();

// ESP-NOW pairing functions
void printMacAddress(uint8_t* mac);
uint8_t calculateESPNowChecksum(uint8_t* data, size_t len);
void enterPairingMode();
void exitPairingMode(bool success);
void cancelBLEDiscovery();
void checkPairingTimeout();
void initESPNOW();
bool addDisplayPeer(uint8_t* macAddr, uint8_t channel);
void onESPNowDataReceived(const esp_now_recv_info_t *recv_info, const uint8_t *data, int len);
void onESPNowDataSent(const uint8_t *mac, esp_now_send_status_t status);
bool sendPing(uint16_t sequence);
bool verifyESPNowConnection();
void savePairingToNVS();
bool loadPairingFromNVS();
void clearPairingFromNVS();
void sendInitialSyncToDisplay();
void sendKegConfigUpdate();
void sendPourDataViaESPNow();
void sendPourCompleteViaESPNow();
void uploadPairingToFirebase(bool paired);

// ============================================================================
// ESP-NOW PAIRING UTILITY FUNCTIONS
// ============================================================================

void printMacAddress(uint8_t* mac) {
  for (int i = 0; i < 6; i++) {
    if (mac[i] < 0x10) Serial.print("0");
    Serial.print(mac[i], HEX);
    if (i < 5) Serial.print(":");
  }
  Serial.println();
}

uint8_t calculateESPNowChecksum(uint8_t* data, size_t len) {
  uint8_t checksum = 0;
  for (size_t i = 0; i < len - 1; i++) {
    checksum ^= data[i];
  }
  return checksum;
}

// ============================================================================
// BUTTON HANDLING FOR PAIRING MODE
// ============================================================================

void checkPairingButton() {
  bool currentState = !digitalRead(BUTTON_PIN);  // Inverted because of INPUT_PULLUP

  // Button just pressed
  if (currentState && !buttonPressed) {
    buttonPressed = true;
    buttonPressStartTime = millis();
    longPressTriggered = false;
    factoryResetTriggered = false;
  }

  // Button is being held
  if (currentState && buttonPressed) {
    unsigned long pressDuration = millis() - buttonPressStartTime;

    // Check for factory reset (10 seconds) - must check before long press
    if (pressDuration >= FACTORY_RESET_TIME && !factoryResetTriggered) {
      Serial.println("\n[BUTTON] Factory reset press detected (10s) - performing factory reset...");
      factoryResetTriggered = true;
      performFactoryReset();
      return;
    }

    // Check for long press (3 seconds) - enters or cancels BLE discovery
    if (pressDuration >= LONG_PRESS_TIME && !longPressTriggered) {
      longPressTriggered = true;
      if (bleAdvertising || pairingMode) {
        Serial.println("\n[BUTTON] Long press detected - cancelling BLE discovery...");
        cancelBLEDiscovery();
      } else {
        Serial.println("\n[BUTTON] Long press detected - entering pairing mode...");
        enterPairingMode();
      }
    }
  }

  // Button released
  if (!currentState && buttonPressed) {
    buttonPressed = false;
  }
}

// ============================================================================
// FACTORY RESET VIA BUTTON (10 SECOND HOLD)
// ============================================================================
void performFactoryReset() {
  // Show factory reset LED pattern - fast alternating red/white
  setLedState(LED_STATE_FACTORY_RESET);

  Serial.println("\n========================================");
  Serial.println("   FACTORY RESET IN PROGRESS");
  Serial.println("========================================");

  // Flash the LED for 2 seconds so user gets visual confirmation
  unsigned long resetStart = millis();
  while (millis() - resetStart < 2000) {
    updateLed();
    delay(10);
  }

  // Remove tap from user account if Firebase is available
  if (isFirebaseReady()) {
    Serial.println("Removing tap from user account...");
    removeTapFromUserAccount();
  }

  // Clear all NVS namespaces
  Serial.println("Clearing all NVS data...");

  // Clear main smarttap namespace
  preferences.clear();
  preferences.end();

  // Clear WiFi credentials namespace
  Preferences wifiPrefs;
  wifiPrefs.begin("wifi", false);
  wifiPrefs.clear();
  wifiPrefs.end();

  // Clear pairing namespace
  Preferences pairPrefs;
  pairPrefs.begin("pairing", false);
  pairPrefs.clear();
  pairPrefs.end();

  Serial.println("All NVS data cleared!");

  // Solid red for 500ms before reboot
  strip.fill(strip.Color(RGB_BRIGHTNESS, 0, 0));
  strip.show();
  delay(500);

  // Turn off LED
  strip.fill(strip.Color(0, 0, 0));
  strip.show();

  Serial.println("Rebooting...");
  Serial.println("========================================\n");
  Serial.flush();
  delay(100);

  ESP.restart();
}

// ============================================================================
// PAIRING MODE MANAGEMENT
// ============================================================================

void enterPairingMode() {
  if (pairingMode) {
    Serial.println("Already in pairing mode");
    return;
  }

  Serial.println("\n========================================");
  Serial.println("   ENTERING PAIRING MODE");
  Serial.println("========================================");
  Serial.println("Waiting for display device to connect...");
  Serial.println("Timeout: 60 seconds");

  pairingMode = true;
  pairingStartTime = millis();
  currentPairingStatus = PAIR_WAITING;
  currentLedState = LED_STATE_PAIR_READY;

  if (!bleAdvertising) {
    startBLEAdvertising();
  }

  if (pPairStatusCharacteristic != NULL) {
    uint8_t status = PAIR_WAITING;
    pPairStatusCharacteristic->setValue(&status, 1);
    pPairStatusCharacteristic->notify();
  }
}

void exitPairingMode(bool success) {
  if (!pairingMode) return;

  pairingMode = false;

  if (success) {
    Serial.println("\n========================================");
    Serial.println("   PAIRING SUCCESSFUL");
    Serial.println("========================================");
    currentPairingStatus = PAIR_SUCCESS;
    currentLedState = LED_STATE_PAIR_SUCCESS;

    // Save pairing to NVS
    savePairingToNVS();

    // Note: Initial sync is sent in the PING handler before this function is called
    // to ensure display receives data immediately after verification
    // Firebase sync is NOT done here - it only happens during initial provisioning (first WiFi connection)

  } else {
    Serial.println("\n========================================");
    Serial.println("   PAIRING FAILED");
    Serial.println("========================================");
    currentPairingStatus = PAIR_FAILED;
    currentLedState = LED_STATE_PAIR_FAILED;

    // Clear devicePaired flag on failure
    devicePaired = false;
  }

  if (pPairStatusCharacteristic != NULL) {
    uint8_t status = currentPairingStatus;
    pPairStatusCharacteristic->setValue(&status, 1);
    pPairStatusCharacteristic->notify();
  }
}

void checkPairingTimeout() {
  if (!pairingMode) return;

  if (millis() - pairingStartTime > PAIRING_TIMEOUT) {
    Serial.println("Pairing timeout - returning to normal operation");
    exitPairingMode(false);
    currentPairingStatus = PAIR_TIMEOUT;
  }
}

void cancelBLEDiscovery() {
  Serial.println("\n========================================");
  Serial.println("   BLE DISCOVERY CANCELLED BY USER");
  Serial.println("========================================");

  if (pairingMode) {
    pairingMode = false;
    currentPairingStatus = PAIR_IDLE;
  }

  if (bleAdvertising) {
    stopBLEAdvertising();
  }

  Serial.println("Returning to normal operation");
}

// ============================================================================
// ESP-NOW FUNCTIONS
// ============================================================================

void initESPNOW() {
  if (esp_now_init() != ESP_OK) {
    Serial.println("ERROR: ESP-NOW init failed");
    return;
  }
  Serial.println("ESP-NOW initialized");

  esp_now_register_recv_cb(onESPNowDataReceived);
  esp_now_register_send_cb(onESPNowDataSent);
}

bool addDisplayPeer(uint8_t* macAddr, uint8_t channel) {
  if (esp_now_is_peer_exist(macAddr)) {
    esp_now_del_peer(macAddr);
  }

  esp_now_peer_info_t peerInfo = {};
  memcpy(peerInfo.peer_addr, macAddr, 6);
  peerInfo.channel = channel;
  peerInfo.encrypt = false;
  peerInfo.ifidx = WIFI_IF_STA;

  esp_err_t result = esp_now_add_peer(&peerInfo);

  if (result == ESP_OK) {
    Serial.print("Display peer added: ");
    printMacAddress(macAddr);
    Serial.print(" on channel ");
    Serial.println(channel);
    return true;
  } else {
    Serial.print("ERROR: Failed to add peer - ");
    Serial.println(result);
    return false;
  }
}

void onESPNowDataReceived(const esp_now_recv_info_t *recv_info, const uint8_t *data, int len) {
  if (len < 1) return;

  uint8_t packetType = data[0];

  if (packetType == ESPNOW_PACKET_PONG && len >= sizeof(ESPNowPongPacket)) {
    ESPNowPongPacket* pong = (ESPNowPongPacket*)data;

    uint8_t calcChecksum = calculateESPNowChecksum((uint8_t*)data, len);
    if (calcChecksum == pong->checksum && pong->sequence == pingSequence) {
      pongReceived = true;
      Serial.print("PONG received (seq: ");
      Serial.print(pong->sequence);
      Serial.print(", RTT: ");
      Serial.print(millis() - pong->timestamp);
      Serial.println("ms)");
    }
  }
  else if (packetType == ESPNOW_PACKET_PING && len >= sizeof(ESPNowPingPacket)) {
    // Display device is requesting connection verification
    ESPNowPingPacket* ping = (ESPNowPingPacket*)data;

    Serial.println("\n[ESP-NOW] PING received from display device");
    Serial.print("  Sequence: ");
    Serial.println(ping->sequence);

    // Send PONG response
    ESPNowPongPacket pong;
    pong.packet_type = ESPNOW_PACKET_PONG;
    pong.timestamp = ping->timestamp;
    pong.sequence = ping->sequence;

    uint8_t* bytes = (uint8_t*)&pong;
    pong.checksum = calculateESPNowChecksum(bytes, sizeof(pong));

    esp_err_t result = esp_now_send(displayMacAddress, bytes, sizeof(pong));
    if (result == ESP_OK) {
      Serial.println("[ESP-NOW] PONG sent to display");

      // If we're in pairing mode and received a PING, set flag for main loop to complete pairing
      // Don't do heavy work (delays, multiple sends) inside ESP-NOW callback
      if (pairingMode) {
        Serial.println("[ESP-NOW] Display verified - flagging for pairing completion");
        pairingVerifiedPending = true;
      }
    } else {
      Serial.println("[ESP-NOW] ERROR: Failed to send PONG");
    }
  }
  else if (packetType == ESPNOW_PACKET_SYNC_REQUEST && len >= (int)sizeof(ESPNowSyncRequestPacket)) {
    Serial.println("\n[ESP-NOW] SYNC REQUEST received from display device");
    syncRequestPending = true;
  }
  else if (packetType == ESPNOW_PACKET_UNPAIR) {
    // Verify it came from our paired display
    if (devicePaired && memcmp(recv_info->src_addr, displayMacAddress, 6) == 0) {
      Serial.println("\n[ESP-NOW] UNPAIR request received from display device");
      unpairRequestPending = true;
    }
  }
}

void onESPNowDataSent(const uint8_t *mac, esp_now_send_status_t status) {
  // Optional: track send success/failure
}

bool sendPing(uint16_t sequence) {
  ESPNowPingPacket ping;
  ping.packet_type = ESPNOW_PACKET_PING;
  ping.timestamp = millis();
  ping.sequence = sequence;

  uint8_t* bytes = (uint8_t*)&ping;
  ping.checksum = calculateESPNowChecksum(bytes, sizeof(ping));

  esp_err_t result = esp_now_send(displayMacAddress, bytes, sizeof(ping));
  return (result == ESP_OK);
}

bool verifyESPNowConnection() {
  Serial.println("\n--- ESP-NOW Verification Test ---");

  int successCount = 0;

  for (int i = 0; i < ESPNOW_MAX_RETRIES; i++) {
    pingSequence = i + 1;
    pongReceived = false;

    Serial.print("Ping ");
    Serial.print(i + 1);
    Serial.print("/");
    Serial.print(ESPNOW_MAX_RETRIES);
    Serial.print("... ");

    if (!sendPing(pingSequence)) {
      Serial.println("SEND FAILED");
      continue;
    }

    unsigned long startWait = millis();
    while (!pongReceived && (millis() - startWait < ESPNOW_PING_TIMEOUT)) {
      delay(10);
    }

    if (pongReceived) {
      Serial.println("SUCCESS");
      successCount++;
    } else {
      Serial.println("TIMEOUT");
    }

    delay(100);
  }

  Serial.print("Verification result: ");
  Serial.print(successCount);
  Serial.print("/");
  Serial.print(ESPNOW_MAX_RETRIES);
  Serial.println(" successful");

  return (successCount >= 3);
}

// ============================================================================
// NVS MANAGEMENT
// ============================================================================

void savePairingToNVS() {
  Preferences prefs;
  prefs.begin("pairing", false);

  prefs.putBool("paired", true);
  prefs.putBytes("disp_mac", displayMacAddress, 6);
  prefs.putUChar("fm_channel", currentWiFiChannel);
  prefs.putULong("pair_time", millis() / 1000);

  prefs.end();
  Serial.println("Pairing saved to NVS");
}

bool loadPairingFromNVS() {
  Preferences prefs;
  prefs.begin("pairing", true);

  devicePaired = prefs.getBool("paired", false);

  if (devicePaired) {
    size_t len = prefs.getBytes("disp_mac", displayMacAddress, 6);
    currentWiFiChannel = prefs.getUChar("fm_channel", 1);

    prefs.end();

    if (len == 6) {
      Serial.println("\n--- Paired Device Found ---");
      Serial.print("Display MAC: ");
      printMacAddress(displayMacAddress);
      Serial.print("WiFi Channel: ");
      Serial.println(currentWiFiChannel);

      initialSyncSent = false;
      return true;
    }
  }

  prefs.end();
  return false;
}

void clearPairingFromNVS() {
  Preferences prefs;
  prefs.begin("pairing", false);
  prefs.clear();
  prefs.end();

  devicePaired = false;
  memset(displayMacAddress, 0, 6);

  Serial.println("Pairing cleared from NVS");
}

// ============================================================================
// DATA TRANSMISSION FUNCTIONS
// ============================================================================

void sendInitialSyncToDisplay() {
  if (!devicePaired) return;

  Serial.println("Sending initial sync to display...");

  ESPNowInitialSyncPacket sync;
  sync.packet_type = ESPNOW_PACKET_INITIAL_SYNC;

  strncpy(sync.beer_name, beerName, 31);
  sync.beer_name[31] = '\0';
  strncpy(sync.tap_name, tapName, 31);
  sync.tap_name[31] = '\0';

  sync.keg_volume_liters = kegVolume;
  sync.remaining_volume_ml = (kegVolume * 1000.0) - totalFlowVolume;
  if (sync.remaining_volume_ml < 0) sync.remaining_volume_ml = 0;

  sync.pour_count = pourTotal;
  sync.theme_color = currentTheme;
  sync.keg_active = kegActive ? 1 : 0;
  sync.units_pref = unitsPref;
  sync.timestamp = millis();

  uint8_t* bytes = (uint8_t*)&sync;
  sync.checksum = calculateESPNowChecksum(bytes, sizeof(sync));

  esp_err_t result = esp_now_send(displayMacAddress, bytes, sizeof(sync));

  if (result == ESP_OK) {
    Serial.println("Initial sync sent successfully");
    Serial.print("  Beer: ");
    Serial.println(sync.beer_name);
    Serial.print("  Tap: ");
    Serial.println(sync.tap_name);
    Serial.print("  Keg Size: ");
    Serial.print(sync.keg_volume_liters);
    Serial.println("L");
    Serial.print("  Keg Active: ");
    Serial.println(kegActive ? "Yes" : "No");
  } else {
    Serial.println("ERROR: Initial sync send failed");
  }

  lastInitialSyncSend = millis();
}

void sendKegConfigUpdate() {
  if (!devicePaired) return;

  Serial.println("Sending keg config update to display...");

  ESPNowKegConfigPacket config;
  config.packet_type = ESPNOW_PACKET_KEG_CONFIG;

  strncpy(config.beer_name, beerName, 31);
  config.beer_name[31] = '\0';
  strncpy(config.tap_name, tapName, 31);
  config.tap_name[31] = '\0';

  config.keg_volume_liters = kegVolume;
  config.remaining_volume_ml = (kegVolume * 1000.0) - totalFlowVolume;
  if (config.remaining_volume_ml < 0) config.remaining_volume_ml = 0;
  config.pour_count = pourTotal;
  config.theme_color = currentTheme;
  config.keg_active = kegActive ? 1 : 0;
  config.units_pref = unitsPref;
  config.timestamp = millis();

  uint8_t* bytes = (uint8_t*)&config;
  config.checksum = calculateESPNowChecksum(bytes, sizeof(config));

  esp_err_t result = esp_now_send(displayMacAddress, bytes, sizeof(config));

  if (result == ESP_OK) {
    Serial.println("Keg config update sent");
  } else {
    Serial.println("ERROR: Keg config send failed");
  }
}

void sendPourCompleteViaESPNow() {
  if (!devicePaired) return;

  Serial.println("Sending pour complete to display...");

  ESPNowPourCompletePacket pkt;
  pkt.packet_type = ESPNOW_PACKET_POUR_COMPLETE;
  pkt.remaining_volume_ml = (kegVolume * 1000.0) - totalFlowVolume;
  if (pkt.remaining_volume_ml < 0) pkt.remaining_volume_ml = 0;
  pkt.last_pour_ml = lastPourVolume;
  pkt.pour_count = pourTotal;
  pkt.timestamp = millis();

  uint8_t* bytes = (uint8_t*)&pkt;
  pkt.checksum = calculateESPNowChecksum(bytes, sizeof(pkt));

  esp_err_t result = esp_now_send(displayMacAddress, bytes, sizeof(pkt));

  if (result == ESP_OK) {
    Serial.println("Pour complete sent");
    Serial.print("  Remaining: ");
    Serial.print(pkt.remaining_volume_ml);
    Serial.println(" ml");
    Serial.print("  Last Pour: ");
    Serial.print(pkt.last_pour_ml);
    Serial.println(" ml");
    Serial.print("  Pour Count: ");
    Serial.println(pkt.pour_count);
  } else {
    Serial.println("ERROR: Pour complete send failed");
  }
}

void sendPourDataViaESPNow() {
  if (!devicePaired) return;

  ESPNowPourDataPacket data;
  data.packet_type = ESPNOW_PACKET_POUR_DATA;
  data.total_volume_ml = totalFlowVolume;
  data.current_pour_ml = currentPourVolume;
  data.flow_rate_ml_s = flowRate;
  data.timestamp = millis();

  uint8_t* bytes = (uint8_t*)&data;
  data.checksum = calculateESPNowChecksum(bytes, sizeof(data));

  esp_err_t result = esp_now_send(displayMacAddress, bytes, sizeof(data));

  if (result != ESP_OK) {
    static unsigned long lastError = 0;
    if (millis() - lastError > 5000) {
      Serial.println("WARNING: ESP-NOW pour data send failed");
      lastError = millis();
    }
  }
}

// ============================================================================
// FIREBASE PAIRING FUNCTIONS
// ============================================================================

void uploadPairingToFirebase(bool paired) {
  if (!isFirebaseReady()) {
    Serial.println("Firebase not ready - skipping pairing upload");
    return;
  }

  Serial.println("\nPAIRING STATUS CHANGE");

  char macStr[18];
  snprintf(macStr, 18, "%02X:%02X:%02X:%02X:%02X:%02X",
    displayMacAddress[0], displayMacAddress[1], displayMacAddress[2],
    displayMacAddress[3], displayMacAddress[4], displayMacAddress[5]);

  char deviceIdStr[16];
  snprintf(deviceIdStr, 16, "DISP-%02X%02X%02X",
    displayMacAddress[3], displayMacAddress[4], displayMacAddress[5]);

  if (paired) {
    Serial.print("  Paired: YES, Display: ");
    Serial.print(deviceIdStr);
    Serial.print(" (");
    Serial.print(macStr);
    Serial.print(") Channel: ");
    Serial.println(currentWiFiChannel);

    // Sync current state to Firebase to indicate device is active
    float remainingVol = (kegVolume * 1000.0) - totalFlowVolume;
    if (remainingVol < 0) remainingVol = 0;

    sendInitialSyncToFirebase(beerName, kegVolume, K_FACTOR,
                               totalFlowVolume / 1000.0, remainingVol,
                               pourTotal, lastPourVolume, currentTheme,
                               kegActive);

    Serial.println("  Device state synced to Firebase");
  } else {
    Serial.println("  Paired: NO (display unpaired)");
  }

  // Note: To store pairing details (displayMac, channel, etc.) in Firebase,
  // add a dedicated function to FirebaseIntegration.h/cpp if needed.
}

// ============================================================================
// BLE CALLBACK FOR PAIRING
// ============================================================================

class PairDisplayCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic *pCharacteristic) {
    Serial.println("\n[BLE] PairDisplay write callback triggered!");

    uint8_t* data = pCharacteristic->getData();
    size_t len = pCharacteristic->getLength();

    Serial.print("[BLE] Received ");
    Serial.print(len);
    Serial.print(" bytes, expected ");
    Serial.println(sizeof(DisplayPairInfo));

    if (len >= sizeof(DisplayPairInfo)) {
      DisplayPairInfo* displayInfo = (DisplayPairInfo*)data;

      Serial.println("\n--- Display Info Received ---");
      Serial.print("Display MAC: ");
      memcpy(displayMacAddress, displayInfo->wifi_mac, 6);
      printMacAddress(displayMacAddress);
      Serial.print("Display Name: ");
      Serial.println(displayInfo->device_name);

      currentPairingStatus = PAIR_EXCHANGING;
      currentLedState = LED_STATE_PAIRING;

      if (pPairStatusCharacteristic != NULL) {
        uint8_t status = PAIR_EXCHANGING;
        pPairStatusCharacteristic->setValue(&status, 1);
        pPairStatusCharacteristic->notify();
      }

      wifi_second_chan_t second;
      esp_wifi_get_channel(&currentWiFiChannel, &second);

      Serial.print("Current WiFi Channel: ");
      Serial.println(currentWiFiChannel);

      if (addDisplayPeer(displayMacAddress, currentWiFiChannel)) {
        // Don't mark pairing as successful yet - wait for display to verify connection
        // Display will send PING after setting up ESP-NOW, and we'll respond with PONG + initial sync
        Serial.println("Display peer added - waiting for ESP-NOW verification from display");
        Serial.println("Pairing will complete when display confirms connection");

        currentPairingStatus = PAIR_VERIFYING;
        currentLedState = LED_STATE_PAIR_VERIFY;

        if (pPairStatusCharacteristic != NULL) {
          uint8_t status = PAIR_VERIFYING;
          pPairStatusCharacteristic->setValue(&status, 1);
          pPairStatusCharacteristic->notify();
        }

        // Don't exit pairing mode yet - wait for PING from display
        // exitPairingMode will be called when PING is received

      } else {
        Serial.println("ERROR: Failed to add display peer");
        exitPairingMode(false);
      }
    }
  }
};

// ============================================================================
// WIFI FUNCTIONS
// ============================================================================
bool loadWiFiCredentials() {
  Serial.println("Loading WiFi credentials from NVS...");
  preferences.end();
  preferences.begin("wifi", true);
  savedSSID = preferences.getString(WIFI_SSID_KEY, "");
  savedPassword = preferences.getString(WIFI_PASSWORD_KEY, "");
  preferences.end();

  // Reopen smarttap namespace
  preferences.begin("smarttap", false);

  Serial.println("  SSID length: " + String(savedSSID.length()));
  Serial.println("  Password length: " + String(savedPassword.length()));

  if (savedSSID.length() > 0) {
    Serial.println("Found saved WiFi credentials");
    Serial.println("  SSID: " + savedSSID);
    return true;
  }

  Serial.println("No saved WiFi credentials found");
  return false;
}

void saveWiFiCredentials(String ssid, String password) {
  Serial.println("Saving WiFi credentials to NVS...");
  Serial.println("  SSID: " + ssid);
  Serial.println("  Password length: " + String(password.length()));

  preferences.end();
  preferences.begin("wifi", false);

  size_t ssidWritten = preferences.putString(WIFI_SSID_KEY, ssid);
  size_t passWritten = preferences.putString(WIFI_PASSWORD_KEY, password);

  preferences.end();
  // Reopen smarttap namespace
  preferences.begin("smarttap", false);

  Serial.println("  SSID bytes written: " + String(ssidWritten));
  Serial.println("  Password bytes written: " + String(passWritten));

  savedSSID = ssid;
  savedPassword = password;

  Serial.println("WiFi credentials saved to NVS");
  preferences.end();
  // Verify by reading back immediately
  preferences.begin("wifi", true);
  String verifySSID = preferences.getString(WIFI_SSID_KEY, "");
  String verifyPass = preferences.getString(WIFI_PASSWORD_KEY, "");
  preferences.end();
  preferences.begin("smarttap", false);

  if (verifySSID == ssid && verifyPass == password) {
    Serial.println("Verification successful - credentials stored correctly");
  } else {
    Serial.println("WARNING: Verification failed!");
    Serial.println("  Expected SSID: " + ssid + ", Read: " + verifySSID);
    Serial.println("  Password match: " + String(verifyPass == password ? "YES" : "NO"));
  }
}

void clearWiFiCredentials() {
  preferences.end();
  preferences.begin("wifi", false);
  preferences.remove(WIFI_SSID_KEY);
  preferences.remove(WIFI_PASSWORD_KEY);
  preferences.end();

  savedSSID = "";
  savedPassword = "";
  // Reopen smarttap namespace
  preferences.begin("smarttap", false);

  Serial.println("WiFi credentials cleared");
}

bool connectToWiFi(String ssid, String password) {
  Serial.println("Connecting to WiFi: " + ssid);

  // Set LED to fast yellow flash while connecting
  setLedState(LED_STATE_WIFI_CONNECTING);

  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid.c_str(), password.c_str());

  unsigned long startTime = millis();
  int attempts = 0;

  while (WiFi.status() != WL_CONNECTED && millis() - startTime < WIFI_TIMEOUT) {
    delay(100);
    updateLed();  // Update LED animation while waiting
    delay(100);
    updateLed();
    delay(100);
    updateLed();
    delay(100);
    updateLed();
    delay(100);
    updateLed();
    Serial.print(".");
    attempts++;
  }
  Serial.println();

  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("WiFi Connected!");
    Serial.println("IP: " + WiFi.localIP().toString());

    wifiConnected = true;
    onlineMode = true;

    // Set LED to theme color
    setLedState(LED_STATE_WIFI_CONNECTED);

    return true;
  } else {
    Serial.println("WiFi Connection Failed");

    WiFi.disconnect(true);  // Clear credentials from WiFi stack so next attempt starts clean
    wifiConnected = false;
    onlineMode = false;

    if (bleAdvertising) {
      setLedState(LED_STATE_BLE_DISCOVERY);
    } else {
      setLedState(LED_STATE_OFF);
    }

    return false;
  }
}

String scanWiFiNetworks() {
  Serial.println("Scanning WiFi networks...");

  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  delay(100);

  int n = WiFi.scanNetworks();
  Serial.printf("Found %d network(s)\n", n);

  DynamicJsonDocument doc(2048);
  JsonArray networks = doc.createNestedArray("networks");

  int maxNetworks = min(n, 4);

  for (int i = 0; i < maxNetworks; i++) {
    JsonObject network = networks.createNestedObject();
    network["ssid"] = WiFi.SSID(i);
    network["rssi"] = WiFi.RSSI(i);
    network["secure"] = (WiFi.encryptionType(i) != WIFI_AUTH_OPEN);

    Serial.printf("  %d. %s (%d dBm) %s\n",
                  i+1,
                  WiFi.SSID(i).c_str(),
                  WiFi.RSSI(i),
                  (WiFi.encryptionType(i) != WIFI_AUTH_OPEN) ? "Secured" : "Open");
  }

  String output;
  serializeJson(doc, output);

  Serial.printf("JSON: %d bytes\n", output.length());
  Serial.println("Scan complete");

  return output;
}

void sendWiFiStatus(const char* status) {
  if (pWifiStatusCharacteristic != NULL) {
    String statusJson = "{\"status\":\"" + String(status) + "\"}";
    pWifiStatusCharacteristic->setValue(statusJson.c_str());
    pWifiStatusCharacteristic->notify();
    Serial.print("WiFi Status sent: ");
    Serial.println(statusJson);
  }
}

// ============================================================================
// BLE CALLBACK CLASSES
// ============================================================================
class MyServerCallbacks : public BLEServerCallbacks {
  void onConnect(BLEServer* pServer) {
    deviceConnected = true;
    bleConfigActive = true;
    Serial.println("BLE Client connected");
    if (currentMode == MODE_FILL || currentMode == MODE_FREE_FLOW) {
      setLedState(LED_STATE_FILL_IDLE);
    } else {
      setLedState(LED_STATE_BLE_CONNECTED);
    }
    updateBLEValues();

    // If we're in fill or free flow mode, activate the session
    if (currentMode == MODE_FILL || currentMode == MODE_FREE_FLOW) {
      fillSessionActive = true;
      Serial.println("Fill/free flow session activated - streaming volume data");
    }
  }

  void onDisconnect(BLEServer* pServer) {
    deviceConnected = false;
    Serial.println("BLE Client disconnected");
    bleConfigActive = false;
    resetConfigFlags();

    // If in fill or free flow mode, pause streaming but don't exit mode
    // This allows reconnection
    if (currentMode == MODE_FILL || currentMode == MODE_FREE_FLOW) {
      fillSessionActive = false;
      Serial.println("Fill/free flow session paused - waiting for reconnection");
      // Keep advertising so app can reconnect
      if (!bleAdvertising) {
        startBLEAdvertising();
      }
    } else if (wifiProvisioning) {
      // WiFi provisioning is in progress (or just failed) — stay discoverable so
      // the user can reconnect and retry with different credentials
      if (!bleAdvertising) {
        startBLEAdvertising();
      }
      Serial.println("Provisioning active - BLE advertising maintained for retry");
    } else {
      stopBLEAdvertising();
    }

    // Update LED state based on WiFi status / mode
    if (currentMode == MODE_FILL || currentMode == MODE_FREE_FLOW) {
      setLedState(LED_STATE_FILL_IDLE);
    } else if (wifiConnected) {
      setLedState(LED_STATE_WIFI_CONNECTED);
    } else if (bleAdvertising) {
      setLedState(LED_STATE_BLE_DISCOVERY);
    } else {
      setLedState(LED_STATE_OFF);
    }
  }
};

class WiFiScanCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic* pCharacteristic) {
    String value = pCharacteristic->getValue();

    if (value.length() > 0) {
      Serial.println("WiFi scan requested via BLE (WRITE)");

      // Send "scanning" status
      if (pWifiStatusCharacteristic != NULL) {
        pWifiStatusCharacteristic->setValue("{\"status\":\"scanning\"}");
        pWifiStatusCharacteristic->notify();
      }

      // Start cascade LED effect to indicate scanning
      setLedState(LED_STATE_WIFI_SCANNING);

      // Perform the WiFi scan
      String networks = scanWiFiNetworks();

      Serial.print("Total data size: ");
      Serial.print(networks.length());
      Serial.println(" bytes");

      // Send "complete" status
      if (pWifiStatusCharacteristic != NULL) {
        pWifiStatusCharacteristic->setValue("{\"status\":\"complete\"}");
        pWifiStatusCharacteristic->notify();
        delay(100);  // Give time for status to be received
      }

      // Send data in chunks
      sendChunkedData(pCharacteristic, networks);

      Serial.println("All chunks sent successfully");

      // Restore LED to BLE connected state after scan
      setLedState(LED_STATE_BLE_CONNECTED);
    }
  }

private:
  void sendChunkedData(BLECharacteristic* pChar, const String& data) {
    const int CHUNK_SIZE = 200;  // Safe size under MTU limit
    int totalLength = data.length();
    int totalChunks = (totalLength + CHUNK_SIZE - 1) / CHUNK_SIZE;

    Serial.print("Sending ");
    Serial.print(totalChunks);
    Serial.println(" chunk(s)...");

    for (int i = 0; i < totalChunks; i++) {
      int start = i * CHUNK_SIZE;
      int end = min(start + CHUNK_SIZE, totalLength);
      String chunk = data.substring(start, end);

      // Format: [INDEX]/[TOTAL]:[DATA]
      String packet = String(i) + "/" + String(totalChunks) + ":" + chunk;

      Serial.print("  Chunk ");
      Serial.print(i + 1);
      Serial.print("/");
      Serial.print(totalChunks);
      Serial.print(" (");
      Serial.print(packet.length());
      Serial.println(" bytes)");

      pChar->setValue(packet.c_str());
      pChar->notify();

      delay(50);  // Small delay between chunks for reliable transmission
    }
  }
};

class WiFiConnectCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic* pCharacteristic) {
    String value = pCharacteristic->getValue();

    if (value.length() > 0) {
      Serial.println("WiFi credentials received");

      // Parse JSON: {"ssid":"network","password":"pass"}
      DynamicJsonDocument doc(256);
      DeserializationError error = deserializeJson(doc, value);

      if (!error) {
        String ssid = doc["ssid"].as<String>();
        String password = doc["password"].as<String>();

        Serial.println("SSID: " + ssid);
        Serial.println("Password length: " + String(password.length()));

        // Save credentials and set flag - DON'T connect here!
        pendingSSID = ssid;
        pendingPassword = password;
        pendingWiFiConnection = true;

        sendWiFiStatus("connecting");

        Serial.println("WiFi credentials saved, connection will proceed in main loop");
      } else {
        Serial.println("Invalid JSON format");
        sendWiFiStatus("failed");
      }
    }
  }
};

// ============================================================================
// FILL SERVICE BLE CALLBACKS
// ============================================================================
class FillResetCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic* pCharacteristic) {
    if (currentMode == MODE_FILL || currentMode == MODE_FREE_FLOW) {
      Serial.println("Fill reset command received via BLE");
      resetFillCounter();
    }
  }
};

class FillCompleteCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic* pCharacteristic) {
    if (currentMode == MODE_FILL) {
      Serial.println("Fill complete command received via BLE - saving volume");
      completeFillMode(true);   // Save the measured volume
    } else if (currentMode == MODE_FREE_FLOW) {
      Serial.println("Free flow stop command received via BLE - discarding data");
      completeFillMode(false);  // Exit without saving anything
    }
  }
};

class BeerNameCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic* pCharacteristic) {
    uint8_t* rawValue = pCharacteristic->getData();
    size_t valueLength = pCharacteristic->getLength();

    if (valueLength > 0 && valueLength < 31) {
      char tempBeerName[32];
      memcpy(tempBeerName, rawValue, valueLength);
      tempBeerName[valueLength] = '\0';
      pendingBeerName = String(tempBeerName);
      beerNameUpdated = true;

      Serial.print("Beer name received: ");
      Serial.println(tempBeerName);

      if (beerNameUpdated && kegVolumeUpdated && kFactorUpdated && themeUpdated) {
        saveConfiguration();
      }
    }
  }
};

class KegVolumeCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic* pCharacteristic) {
    uint8_t* rawValue = pCharacteristic->getData();
    size_t valueLength = pCharacteristic->getLength();

    if (valueLength > 0) {
      char valueStr[20];
      memcpy(valueStr, rawValue, valueLength);
      valueStr[valueLength] = '\0';

      float newKegVolume = atof(valueStr);

      if (newKegVolume > 0 && newKegVolume <= 50) {
        pendingKegVolume = newKegVolume;
        kegVolumeUpdated = true;

        Serial.print("Keg volume received: ");
        Serial.print(newKegVolume, 1);
        Serial.println(" L");

        if (beerNameUpdated && kegVolumeUpdated && kFactorUpdated && themeUpdated) {
          saveConfiguration();
        }
      }
    }
  }
};

class KFactorCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic* pCharacteristic) {
    uint8_t* rawValue = pCharacteristic->getData();
    size_t valueLength = pCharacteristic->getLength();

    if (valueLength > 0) {
      char valueStr[20];
      memcpy(valueStr, rawValue, valueLength);
      valueStr[valueLength] = '\0';

      float newKFactor = atof(valueStr);

      if (newKFactor > 100.0 && newKFactor < 5000.0) {
        pendingKFactor = newKFactor;
        kFactorUpdated = true;

        Serial.print("K-factor received: ");
        Serial.println(newKFactor, 1);

        if (beerNameUpdated && kegVolumeUpdated && kFactorUpdated && themeUpdated) {
          saveConfiguration();
        }
      }
    }
  }
};

class ThemeCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic* pCharacteristic) {
    uint8_t* rawValue = pCharacteristic->getData();
    size_t valueLength = pCharacteristic->getLength();

    if (valueLength > 0) {
      uint8_t newTheme = rawValue[0];

      if (newTheme < 23) {
        pendingTheme = newTheme;
        themeUpdated = true;

        Serial.print("Theme received: ");
        Serial.print(newTheme);
        Serial.print(" (");
        Serial.print(getThemeName(newTheme));
        Serial.println(")");

        if (beerNameUpdated && kegVolumeUpdated && kFactorUpdated && themeUpdated) {
          saveConfiguration();
        }
      }
    }
  }
};

class CommandCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic* pCharacteristic) {
    uint8_t* rawValue = pCharacteristic->getData();
    size_t valueLength = pCharacteristic->getLength();

    if (valueLength > 0) {
      uint8_t command = rawValue[0];

      switch (command) {
        case 1:
          Serial.println("Reset command received via BLE");
          performReset();
          break;
        default:
          Serial.print("Unknown command received: ");
          Serial.println(command);
          break;
      }
    }
  }
};

// ============================================================================
// HELPER FUNCTIONS
// ============================================================================
void resetConfigFlags() {
  beerNameUpdated = false;
  kegVolumeUpdated = false;
  kFactorUpdated = false;
  themeUpdated = false;
}

void processSaveConfiguration() {
  Serial.println("Processing configuration save...");

  Serial.print("Saving configuration: Beer='");
  Serial.print(pendingBeerName.c_str());
  Serial.print("', Volume=");
  Serial.print(pendingKegVolume, 1);
  Serial.print(" L, K-Factor=");
  Serial.print(pendingKFactor, 1);
  Serial.print(", Theme=");
  Serial.println(getThemeName(pendingTheme));

  // Save Beer Name
  pendingBeerName.toCharArray(beerName, sizeof(beerName));
  preferences.putString(BEER_NAME_KEY, beerName);

  // Save Keg Volume
  kegVolume = pendingKegVolume;
  preferences.putFloat(KEG_VOLUME_KEY, kegVolume);

  // Save K-Factor
  K_FACTOR = pendingKFactor;
  preferences.putFloat(K_FACTOR_KEY, K_FACTOR);

  // Save Theme
  currentTheme = pendingTheme;
  preferences.putUChar(THEME_KEY, currentTheme);
  applyTheme(currentTheme);

  if (deviceConnected) {
    updateBLEValues();
  }

  Serial.println("Configuration saved successfully");
  resetConfigFlags();

  // Firebase sync after BLE config
  if (wifiConnected && isFirebaseReady()) {
    Serial.println("Syncing BLE configuration changes to Firebase...");

    // Calculate remaining volume
    float remainingVol = (kegVolume * 1000.0) - totalFlowVolume;
    if (remainingVol < 0) remainingVol = 0;

    // Sync complete state to Firebase with new theme color
    bool syncSuccess = sendInitialSyncToFirebase(
      beerName,
      kegVolume,
      K_FACTOR,
      totalFlowVolume / 1000.0,
      remainingVol,
      pourTotal,
      lastPourVolume,
      currentTheme,
      kegActive
    );

    // Give Firebase time to process
    for (int i = 0; i < 15; i++) {
      handleFirebaseLoop();
      delay(50);
    }

    if (syncSuccess) {
      Serial.println("Configuration synced to Firebase successfully");
    } else {
      Serial.println("Failed to sync configuration to Firebase");

      // Try to reconnect and retry once
      Serial.println("Attempting to reconnect and retry...");

      reconnectFirebase();

      // Wait for ready
      unsigned long startWait = millis();
      while (!isFirebaseReady() && (millis() - startWait < 5000)) {
        handleFirebaseLoop();
        delay(50);
      }

      if (isFirebaseReady()) {
        syncSuccess = sendInitialSyncToFirebase(
          beerName,
          kegVolume,
          K_FACTOR,
          totalFlowVolume / 1000.0,
          remainingVol,
          pourTotal,
          lastPourVolume,
          currentTheme,
          kegActive
        );

        // Give time to process
        for (int i = 0; i < 15; i++) {
          handleFirebaseLoop();
          delay(50);
        }

        if (syncSuccess) {
          Serial.println("Retry successful - synced to Firebase");
        } else {
          Serial.println("Retry failed - cloud sync unsuccessful");
        }
      } else {
        Serial.println("Reconnection failed - cloud sync skipped");
      }
    }
  } else if (!wifiConnected) {
    Serial.println("Skipping Firebase sync - WiFi not connected");
  } else {
    Serial.println("Skipping Firebase sync - Firebase not ready");
  }

  // Send config update to paired display
  if (devicePaired) {
    delay(100);
    sendKegConfigUpdate();
  }

  sendStatusNotification("CONFIG_SUCCESS");

  saveConfigRequested = false;
}

// ============================================================================
// PROCESS FIREBASE CONFIGURATION UPDATE
// ============================================================================
void processFirebaseUpdate() {
  if (processingFirebaseUpdate) return; // Prevent re-entry
  processingFirebaseUpdate = true;

  Serial.println("\n========================================");
  Serial.println("   PROCESSING FIREBASE UPDATE");
  Serial.println("========================================\n");

  // Check for fill command FIRST
  if (checkFillCommandReceived()) {
    // Don't enter fill mode if already in it
    if (currentMode == MODE_FILL) {
      Serial.println("Already in fill mode - ignoring");
    } else {
      Serial.println("Fill command received - entering fill mode");
      startFillMode();
    }
    processingFirebaseUpdate = false;
    firebaseUpdateRequested = false;
    return;
  }

  // Check for free flow command
  if (checkFreeFlowCommandReceived()) {
    if (currentMode == MODE_FREE_FLOW) {
      Serial.println("Already in free flow mode - ignoring");
    } else {
      Serial.println("Free flow command received - entering free flow mode");
      startFreeFlowMode();
    }
    processingFirebaseUpdate = false;
    firebaseUpdateRequested = false;
    return;
  }

  // Ignore other updates while in fill or free flow mode
  if (currentMode == MODE_FILL || currentMode == MODE_FREE_FLOW) {
    Serial.println("In fill/free flow mode - ignoring config updates");
    processingFirebaseUpdate = false;
    firebaseUpdateRequested = false;
    return;
  }

  // Check for factory reset request
  bool factoryResetRequested = checkFactoryResetFlag();

  if (factoryResetRequested) {
    Serial.println("\n!!! FACTORY RESET REQUESTED FROM APP !!!");
    Serial.println("Acknowledging and executing factory reset...\n");

    // Remove tap from user account so the device can be re-provisioned by another user
    removeTapFromUserAccount();

    // Acknowledge the factory reset flag
    acknowledgeFactoryReset();

    // Set update status to success so app knows we received the command
    setUpdateStatus("success");

    // Also acknowledge the update received flag (legacy)
    acknowledgeUpdateReceived();

    // Give Firebase time to process
    for (int i = 0; i < 10; i++) {
      handleFirebaseLoop();
      delay(50);
    }

    // Execute factory reset
    factoryReset();

    Serial.println("\nRebooting device in 2 seconds...");
    delay(2000);

    // Reboot the device
    ESP.restart();

    // Should never reach here, but just in case
    return;
  }

  // Acknowledge update FIRST to prevent infinite retry if fetch fails
  acknowledgeUpdateReceived();

  // Give Firebase time to process the acknowledgement
  for (int i = 0; i < 5; i++) {
    handleFirebaseLoop();
    delay(50);
  }

  // Fetch configuration from Firebase
  FirebaseConfigData newConfig;
  bool fetchSuccess = fetchConfigurationFromFirebase(&newConfig);

  if (!fetchSuccess) {
    Serial.println("Failed to fetch configuration from Firebase");

    // Notify app that update failed
    setUpdateStatus("failed");

    // Give Firebase time to process
    for (int i = 0; i < 5; i++) {
      handleFirebaseLoop();
      delay(50);
    }

    // Clear flags and return
    processingFirebaseUpdate = false;
    firebaseUpdateRequested = false;
    return;
  }

  Serial.println("\nApplying new configuration...");

  // Update beer name
  Serial.printf("   Beer Name: %s -> %s\n", beerName, newConfig.beerName);
  strncpy(beerName, newConfig.beerName, sizeof(beerName) - 1);
  beerName[sizeof(beerName) - 1] = '\0';
  preferences.putString(BEER_NAME_KEY, beerName);

  // Update keg volume
  Serial.printf("   Keg Volume: %.1f L -> %.1f L\n", kegVolume, newConfig.kegVolume);
  kegVolume = newConfig.kegVolume;
  preferences.putFloat(KEG_VOLUME_KEY, kegVolume);

  // Update K-Factor
  Serial.printf("   K-Factor: %.1f -> %.1f\n", K_FACTOR, newConfig.kFactor);
  K_FACTOR = newConfig.kFactor;
  preferences.putFloat(K_FACTOR_KEY, K_FACTOR);

  // Update theme
  uint8_t oldTheme = currentTheme;
  Serial.printf("   Theme: %d (%s) -> %d (%s)\n",
                oldTheme, getThemeName(oldTheme),
                newConfig.themeColor, getThemeName(newConfig.themeColor));
  currentTheme = newConfig.themeColor;
  preferences.putUChar(THEME_KEY, currentTheme);
  applyTheme(currentTheme);

  // Update units preference
  Serial.printf("   Units: %s -> %s\n",
                unitsPref == 0 ? "metric" : "imperial",
                newConfig.units == 0 ? "metric" : "imperial");
  unitsPref = newConfig.units;
  preferences.putUChar(UNITS_KEY, unitsPref);

  // Update pour tracking fields
  Serial.println("\nApplying pour tracking data:");
  Serial.printf("   Total Poured: %.2f L -> %.2f L\n", totalFlowVolume / 1000.0, newConfig.totalPoured);
  Serial.printf("   Pour Count: %u -> %u\n", pourTotal, newConfig.pourCount);
  Serial.printf("   Last Pour: %.2f ml -> %.2f ml\n", lastPourVolume, newConfig.lastPourVolume);

  // Update total poured (convert from L to ml for internal storage)
  totalFlowVolume = newConfig.totalPoured * 1000.0;
  preferences.putFloat(TOTAL_FLOW_VOLUME_KEY, totalFlowVolume);

  // Update pour count
  pourTotal = newConfig.pourCount;
  preferences.putUInt(POUR_TOTAL_KEY, pourTotal);

  // Update last pour volume
  lastPourVolume = newConfig.lastPourVolume;
  preferences.putFloat(LAST_POUR_KEY, lastPourVolume);

  // Reset pulse count based on new total volume
  pulseCount = (uint32_t)((totalFlowVolume / 1000.0) * K_FACTOR);
  preferences.putUInt(PULSE_COUNT_KEY, pulseCount);

  Serial.printf("Pour tracking updated - Pulse count reset to: %u\n", pulseCount);

  // Update keg active status
  Serial.printf("   Keg Active: %s -> %s\n",
                kegActive ? "true" : "false",
                newConfig.kegActive ? "true" : "false");
  kegActive = newConfig.kegActive;
  preferences.putBool(KEG_ACTIVE_KEY, kegActive);

  // Notify app that update was successful
  setUpdateStatus("success");

  // Also acknowledge update (legacy compatibility)
  acknowledgeUpdateReceived();

  // Give Firebase time to process
  for (int i = 0; i < 10; i++) {
    handleFirebaseLoop();
    delay(50);
  }

  Serial.println("\n========================================");
  Serial.println("   FIREBASE UPDATE COMPLETED SUCCESSFULLY");
  Serial.println("   App has been notified (updateStatus = success)");
  Serial.println("========================================\n");
  Serial.printf("   Active Beer: %s\n", beerName);
  Serial.printf("   Keg Volume: %.1f L\n", kegVolume);
  Serial.printf("   K-Factor: %.1f\n", K_FACTOR);
  Serial.printf("   Theme: %s\n", getThemeName(currentTheme));
  Serial.printf("   Total Poured: %.2f L\n", totalFlowVolume / 1000.0);
  Serial.printf("   Pour Count: %u\n", pourTotal);
  Serial.printf("   Pulse Count: %u\n\n", pulseCount);

  // Send config update to paired display
  if (devicePaired) {
    sendKegConfigUpdate();
  }

  // Clear flags
  firebaseUpdateRequested = false;
  processingFirebaseUpdate = false;
}

// ============================================================================
// FIREBASE UPDATE CALLBACK
// ============================================================================
void onFirebaseUpdateReceived() {
  Serial.println("\nFirebase update callback triggered!");
  firebaseUpdateRequested = true;
}

void processResetDevice() {
  Serial.println("Resetting Device...");

  resetToDefaults();

  Serial.println("Reset completed successfully");

  sendStatusNotification("RESET_SUCCESS");

  delay(1000);
  ESP.restart();
}

void resetFlowVariables() {
  detachInterrupt(digitalPinToInterrupt(FLOW_SENSOR_PIN));

  pulseCount = 0;
  lastPulseCount = 0;
  pourPulseCount = 0;
  flowRate = 0.0;
  totalFlowVolume = 0.0;
  lastTotalVolume = 0.0;
  currentPourVolume = 0.0;
  lastPourVolume = 0.0;
  firstPulseDetected = false;
  currentPourState = POUR_IDLE;
  readingId = 0;
  pourTotal = 0;

  attachInterrupt(digitalPinToInterrupt(FLOW_SENSOR_PIN), pulseCounter, RISING);
}

// ============================================================================
// BEER NAME FUNCTIONS
// ============================================================================
void loadBeerNameFromNVS() {
  if (preferences.isKey(BEER_NAME_KEY)) {
    String savedBeerName = preferences.getString(BEER_NAME_KEY, "Beer Name");
    savedBeerName.toCharArray(beerName, sizeof(beerName));
    Serial.print("Loaded beer name from NVS: ");
    Serial.println(beerName);
  } else {
    strcpy(beerName, "Beer Name");
    Serial.println("No saved beer name found, using default: Beer Name");
  }
}

void saveBeerNameToNVS() {
  preferences.putString(BEER_NAME_KEY, beerName);
  Serial.print("Beer name saved to NVS: ");
  Serial.println(beerName);
}

void setBeerName(const char* newName) {
  if (strlen(newName) > 0 && strlen(newName) < 32) {
    strncpy(beerName, newName, sizeof(beerName) - 1);
    beerName[sizeof(beerName) - 1] = '\0';
    saveBeerNameToNVS();

    Serial.println("Beer name updated successfully!");
    Serial.print("New beer name: ");
    Serial.println(beerName);
  } else {
    Serial.println("Error: Beer name must be between 1 and 31 characters");
  }
}

// ============================================================================
// KEG VOLUME FUNCTIONS
// ============================================================================
void loadKegVolumeFromNVS() {
  if (preferences.isKey(KEG_VOLUME_KEY)) {
    kegVolume = preferences.getFloat(KEG_VOLUME_KEY, 19.0);
    Serial.print("Loaded keg volume from NVS: ");
    Serial.print(kegVolume, 1);
    Serial.println(" L");
  } else {
    kegVolume = 19.0;
    Serial.println("No saved keg volume found, using default: 19.0 L");
  }
}

void saveKegVolumeToNVS() {
  preferences.putFloat(KEG_VOLUME_KEY, kegVolume);
  Serial.print("Keg volume saved to NVS: ");
  Serial.print(kegVolume, 1);
  Serial.println(" L");
}

void setKegVolume(float newVolume) {
  if (newVolume > 0.5 && newVolume <= 50.0) {
    kegVolume = newVolume;
    saveKegVolumeToNVS();

    Serial.println("Keg volume updated successfully!");
    Serial.print("New keg volume: ");
    Serial.print(kegVolume, 1);
    Serial.println(" L");
  } else {
    Serial.println("Error: Keg volume must be between 0.5 and 50.0 L");
  }
}

// ============================================================================
// K-FACTOR FUNCTIONS
// ============================================================================
void loadKFactorFromNVS() {
  if (preferences.isKey(K_FACTOR_KEY)) {
    K_FACTOR = preferences.getFloat(K_FACTOR_KEY, 1420.0);
    Serial.print("Loaded K factor from NVS: ");
    Serial.println(K_FACTOR, 1);
  } else {
    K_FACTOR = 1420.0;
    Serial.println("No saved K factor found, using default: 1420.0 (Titan NSF meter)");
  }
}

void saveKFactorToNVS() {
  preferences.putFloat(K_FACTOR_KEY, K_FACTOR);
  Serial.print("K factor saved to NVS: ");
  Serial.println(K_FACTOR, 1);
}

void setKFactor(float newFactor) {
  if (newFactor > 100.0 && newFactor < 5000.0) {
    float oldKFactor = K_FACTOR;
    K_FACTOR = newFactor;
    saveKFactorToNVS();

    totalFlowVolume = ((float)pulseCount / K_FACTOR) * 1000.0;
    currentPourVolume = ((float)pourPulseCount / K_FACTOR) * 1000.0;

    Serial.println("K factor updated successfully!");
    Serial.print("Previous K factor: ");
    Serial.println(oldKFactor, 1);
    Serial.print("New K factor: ");
    Serial.println(K_FACTOR, 1);
    Serial.print("Recalculated total volume: ");
    Serial.print(totalFlowVolume, 2);
    Serial.println(" ml");
  } else {
    Serial.println("Error: K factor must be between 100 and 5000");
  }
}

// CONSOLE COMMANDS
// ============================================================================
void printHelp() {
  Serial.println("");
  Serial.println("SMARTTAP FLOW METER - ESP32-S3 ZERO CONSOLE COMMANDS");
  Serial.println("====================================================");
  Serial.println("  help              - Show this help message");
  Serial.println("  kfactor <value>   - Set K factor manually (pulses per litre)");
  Serial.println("  keg <volume>      - Set keg volume in litres");
  Serial.println("  beer <name>       - Set beer name");
  Serial.println("  status            - Show current system status");
  Serial.println("  reset             - Reset flow data (preserves K factor & config)");
  Serial.println("  factory           - Factory reset (resets EVERYTHING to defaults)");
  Serial.println("");
  Serial.println("  ble               - Start BLE advertising for provisioning");
  Serial.println("  bleoff            - Stop BLE advertising");
  Serial.println("  wifi              - Start WiFi provisioning mode (BLE)");
  Serial.println("  sync              - Manual sync with Firebase server");
  Serial.println("");
  Serial.println("  pair              - Enter pairing mode (60s timeout) [or hold button 3s]");
  Serial.println("                      Hold button 10s for factory reset");
  Serial.println("  unpair            - Clear paired display device");
  Serial.println("  pairinfo          - Show paired device details");
  Serial.println("");
  Serial.print("Current K factor: ");
  Serial.print(K_FACTOR, 1);
  Serial.println(" pulses/L");
  Serial.print("Current beer: ");
  Serial.println(beerName);
  Serial.print("Current keg volume: ");
  Serial.print(kegVolume, 1);
  Serial.println(" L");
  Serial.print("Total volume: ");
  Serial.print(totalFlowVolume, 2);
  Serial.println(" ml");
  Serial.print("Total pulses: ");
  Serial.println(pulseCount);
  Serial.println("");
  Serial.println("Note: Settings are typically configured via the BLE app");
  Serial.println("'reset' preserves config, 'factory' erases everything");
  Serial.println("");
}

void processConsoleCommand() {
  if (!stringComplete) return;

  inputString.trim();
  String originalInput = inputString;  // Keep original for beer name
  inputString.toLowerCase();

  if (inputString == "help" || inputString == "h") {
    printHelp();
  } else if (inputString.startsWith("kfactor ")) {
    String factorStr = inputString.substring(8);
    float newFactor = factorStr.toFloat();
    if (newFactor == 0.0 && factorStr != "0") {
      Serial.println("Error: Invalid K factor. Use format: kfactor 1420");
    } else {
      setKFactor(newFactor);
    }
  } else if (inputString.startsWith("keg ")) {
    String volumeStr = inputString.substring(4);
    float newVolume = volumeStr.toFloat();
    if (newVolume == 0.0 && volumeStr != "0") {
      Serial.println("Error: Invalid keg volume. Use format: keg 19.0");
    } else {
      setKegVolume(newVolume);
    }
  } else if (inputString.startsWith("beer ")) {
    // Use original input to preserve case
    String newBeerName = originalInput.substring(5);
    newBeerName.trim();
    if (newBeerName.length() > 0 && newBeerName.length() < 32) {
      setBeerName(newBeerName.c_str());
    } else {
      Serial.println("Error: Invalid beer name. Use format: beer My Beer Name");
    }
  } else if (inputString == "status") {
    Serial.println("");
    Serial.println("SMARTTAP FLOW METER STATUS (ESP32-S3 Zero)");
    Serial.println("==========================================");
    Serial.print("Meter type: Titan NSF Beverage Meter\n");
    Serial.print("MAC Address: ");
    Serial.println(WiFi.macAddress());
    Serial.print("WiFi Status: ");
    Serial.println(wifiConnected ? "Connected" : "Disconnected");
    if (wifiConnected) {
      Serial.print("SSID: ");
      Serial.println(savedSSID);
      Serial.print("IP: ");
      Serial.println(WiFi.localIP().toString());
    }
    Serial.print("Firebase Status: ");
    Serial.println(isFirebaseReady() ? "Connected" : "Disconnected");
    Serial.print("BLE Advertising: ");
    Serial.println(bleAdvertising ? "Active" : "Inactive");
    Serial.print("BLE Connected: ");
    Serial.println(deviceConnected ? "Yes" : "No");
    Serial.print("K-Factor: ");
    Serial.print(K_FACTOR, 1);
    Serial.println(" pulses/L");
    Serial.print("Beer: ");
    Serial.println(beerName);
    Serial.print("Keg Volume: ");
    Serial.print(kegVolume, 1);
    Serial.println(" L");
    Serial.print("Total Volume: ");
    Serial.print(totalFlowVolume, 2);
    Serial.println(" ml");
    Serial.print("Total Pulses: ");
    Serial.println(pulseCount);
    Serial.print("Current Pour: ");
    Serial.print(currentPourVolume, 2);
    Serial.println(" ml");
    Serial.print("Flow Rate: ");
    Serial.print(flowRate, 2);
    Serial.println(" ml/s");
    Serial.print("Theme: ");
    Serial.println(getThemeName(currentTheme));
    Serial.print("Pour Count: ");
    Serial.println(pourTotal);
    float remaining = kegVolume - (totalFlowVolume / 1000.0);
    if (remaining < 0) remaining = 0;
    Serial.print("Remaining: ");
    Serial.print(remaining, 2);
    Serial.println(" L");
    Serial.print("Display Paired: ");
    if (devicePaired) {
      Serial.println("Yes");
      Serial.print("  Display MAC: ");
      printMacAddress(displayMacAddress);
      Serial.print("  WiFi Channel: ");
      Serial.println(currentWiFiChannel);
    } else {
      Serial.println("No");
    }
    Serial.println("");
  } else if (inputString == "reset") {
    Serial.println("Resetting all flow data...");
    resetAllData();
  } else if (inputString == "factory" || inputString == "factoryreset") {
    Serial.println("Performing factory reset...");
    factoryReset();
  } else if (inputString == "ble") {
    Serial.println("Starting BLE advertising...");
    startBLEAdvertising();
    Serial.println("BLE advertising started - device is now discoverable");
  } else if (inputString == "bleoff") {
    Serial.println("Stopping BLE advertising...");
    stopBLEAdvertising();
    Serial.println("BLE advertising stopped");
  } else if (inputString == "wifi") {
    Serial.println("Starting WiFi provisioning mode...");
    wifiProvisioning = true;
    startBLEAdvertising();
    Serial.println("WiFi provisioning mode active - device is discoverable for WiFi setup");
  } else if (inputString == "pair") {
    enterPairingMode();
  } else if (inputString == "unpair") {
    if (devicePaired) {
      Serial.println("Unpairing display device...");

      if (esp_now_is_peer_exist(displayMacAddress)) {
        esp_now_del_peer(displayMacAddress);
      }

      // Upload unpaired status to Firebase
      if (wifiConnected && firebaseInitialized) {
        uploadPairingToFirebase(false);
      }

      clearPairingFromNVS();
      Serial.println("Display device unpaired");
    } else {
      Serial.println("No device paired");
    }
  } else if (inputString == "pairinfo") {
    if (devicePaired) {
      Serial.println("\n--- Pairing Information ---");
      Serial.println("Paired: YES");
      Serial.print("Display MAC: ");
      printMacAddress(displayMacAddress);
      Serial.print("WiFi Channel: ");
      Serial.println(currentWiFiChannel);
    } else {
      Serial.println("No device paired");
    }
  } else if (inputString == "sync") {
    Serial.println("Manual sync with server requested...");

    // Check if WiFi is connected
    if (!wifiConnected) {
      Serial.println("Cannot sync - WiFi not connected");
    } else if (!isFirebaseReady()) {
      Serial.println("Firebase not ready, attempting to reconnect...");

      reconnectFirebase();

      unsigned long startWait = millis();
      while (!isFirebaseReady() && (millis() - startWait < 8000)) {
        handleFirebaseLoop();
        delay(50);
      }

      if (!isFirebaseReady()) {
        Serial.println("Firebase reconnection failed");
      }
    }

    if (isFirebaseReady()) {
      Serial.println("Starting Firebase sync...");

      float remainingVol = (kegVolume * 1000.0) - totalFlowVolume;
      if (remainingVol < 0) remainingVol = 0;

      bool syncSuccess = sendInitialSyncToFirebase(
        beerName,
        kegVolume,
        K_FACTOR,
        totalFlowVolume / 1000.0,
        remainingVol,
        pourTotal,
        lastPourVolume,
        currentTheme,
        kegActive
      );

      for (int i = 0; i < 20; i++) {
        handleFirebaseLoop();
        delay(50);
      }

      if (syncSuccess) {
        Serial.println("Manual sync completed successfully");
      } else {
        Serial.println("Manual sync failed");
      }
    }
  } else if (inputString.length() > 0) {
    Serial.println("Unknown command: " + inputString);
    Serial.println("Type 'help' for available commands");
  }

  inputString = "";
  stringComplete = false;
}

void serialEvent() {
  while (Serial.available()) {
    char inChar = (char)Serial.read();
    if (inChar == '\n' || inChar == '\r') {
      stringComplete = true;
    } else {
      inputString += inChar;
    }
  }
}

// ============================================================================
// POWER MANAGEMENT FUNCTIONS
// ============================================================================
void setupPowerManagement() {
  esp_pm_config_esp32s3_t pm_config = {
    .max_freq_mhz = 240,
    .min_freq_mhz = 80,
    .light_sleep_enable = false
  };
  esp_pm_configure(&pm_config);
  esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
  Serial.println("Power management configured - CPU: 240MHz max, WiFi power save enabled");
}

// ============================================================================
// FLOW SENSOR INTERRUPT AND PROCESSING
// ============================================================================
void IRAM_ATTR pulseCounter() {
  pulseCount++;

  if (!firstPulseDetected) {
    firstPulseDetected = true;
    pourPulseCount = 1;
  } else {
    pourPulseCount++;
  }

  lastPulseTime = millis();
}

void updateVolumeMetrics() {
  detachInterrupt(digitalPinToInterrupt(FLOW_SENSOR_PIN));

  uint32_t localPulseCount = pulseCount;
  uint32_t localPourPulseCount = pourPulseCount;

  attachInterrupt(digitalPinToInterrupt(FLOW_SENSOR_PIN), pulseCounter, RISING);

  totalFlowVolume = ((float)localPulseCount / K_FACTOR) * 1000.0;
  currentPourVolume = ((float)localPourPulseCount / K_FACTOR) * 1000.0;
}

void updatePourVolume() {
  currentPourVolume = ((float)pourPulseCount / K_FACTOR) * 1000.0;
}

// ============================================================================
// UNIFIED POUR STATE MACHINE
// ============================================================================
void handlePourStateMachine(unsigned long currentMillis) {
  // Check if we have recent flow (consistent timeout everywhere)
  bool flowPresent = firstPulseDetected &&
                     (currentMillis - lastPulseTime <= FLOW_ACTIVE_TIMEOUT);

  PourState newState = currentPourState;

  switch (currentPourState) {
    case POUR_IDLE:
      if (flowPresent) {
        // Debounce: require flow for DEBOUNCE_WINDOW before starting pour
        if (currentMillis - lastStateTransition >= DEBOUNCE_WINDOW) {
          newState = FLOW_ACTIVE;
          Serial.println("Pour started - flow detected");
          setLedState(LED_STATE_POURING);
          pourInProgress = true;
        }
      }
      break;

    case FLOW_ACTIVE:
      {
        // Grace period timer to prevent rapid state flipping from brief pulse gaps
        static unsigned long flowGapStart = 0;
        const unsigned long FLOW_GAP_GRACE = 500;  // 500ms grace period

        if (!flowPresent) {
          if (flowGapStart == 0) {
            flowGapStart = currentMillis;  // Start timing the gap
          } else if (currentMillis - flowGapStart >= FLOW_GAP_GRACE) {
            // Gap has persisted long enough - actually transition to FLOW_STOPPED
            newState = FLOW_STOPPED;
            flowStopTime = currentMillis;
            flowGapStart = 0;  // Reset for next time
            Serial.println("Flow stopped - starting completion timer");

            // Return LED to WiFi/BLE state
            if (wifiConnected) {
              setLedState(LED_STATE_WIFI_CONNECTED);
            } else if (bleAdvertising) {
              setLedState(LED_STATE_BLE_DISCOVERY);
            } else {
              setLedState(LED_STATE_OFF);
            }
          }
          // else: still within grace period, don't transition yet
        } else {
          // Flow is present - reset gap timer and update metrics
          flowGapStart = 0;
          updateFlowMetricsOptimized(currentMillis);
        }
      }
      break;

    case FLOW_STOPPED:
      if (flowPresent) {
        // Flow resumed - cancel completion timer
        newState = FLOW_ACTIVE;
        Serial.println("Flow resumed - cancelling completion timer");
        setLedState(LED_STATE_POURING);
      } else if (currentMillis - flowStopTime >= POUR_COMPLETION_DELAY) {
        // Completion timer expired
        newState = POUR_COMPLETE;
      }
      break;

    case POUR_COMPLETE:
      finalizePour();
      newState = POUR_IDLE;
      break;
  }

  // State transition tracking
  if (newState != currentPourState) {
    lastStateTransition = currentMillis;
    currentPourState = newState;
  }
}

// ============================================================================
// FLOW METRICS UPDATE - Only called during FLOW_ACTIVE state
// ============================================================================
void updateFlowMetricsOptimized(unsigned long currentMillis) {
  static unsigned long lastFlowUpdate = 0;
  static unsigned long lastVolumeUpdate = 0;

  const unsigned long FLOW_RATE_INTERVAL = 1000;      // 1 sec for flow rate
  const unsigned long VOLUME_UPDATE_INTERVAL = 100;   // 100ms for volume

  // Flow rate calculation (1 Hz)
  if (currentMillis - lastFlowUpdate >= FLOW_RATE_INTERVAL) {
    detachInterrupt(digitalPinToInterrupt(FLOW_SENSOR_PIN));

    uint32_t localPulseCount = pulseCount;
    uint32_t localPourPulseCount = pourPulseCount;

    uint32_t pulseDelta = localPulseCount - lastPulseCount;
    lastPulseCount = localPulseCount;

    float volumeDeltaL = (float)pulseDelta / K_FACTOR;
    flowRate = (volumeDeltaL * 1000.0) / (FLOW_RATE_INTERVAL / 1000.0);

    totalFlowVolume = ((float)localPulseCount / K_FACTOR) * 1000.0;
    currentPourVolume = ((float)localPourPulseCount / K_FACTOR) * 1000.0;

    if (flowRate > 0.01 || pulseDelta > 0) {
      Serial.print("Flow rate: ");
      Serial.print(flowRate, 2);
      Serial.print(" ml/s | Total volume: ");
      Serial.print(totalFlowVolume, 2);
      Serial.print(" ml | Pour volume: ");
      Serial.print(currentPourVolume, 2);
      Serial.println(" ml");
    }

    lastFlowUpdate = currentMillis;
    attachInterrupt(digitalPinToInterrupt(FLOW_SENSOR_PIN), pulseCounter, RISING);
  }

  // Volume update (10 Hz for responsiveness)
  if (currentMillis - lastVolumeUpdate >= VOLUME_UPDATE_INTERVAL) {
    detachInterrupt(digitalPinToInterrupt(FLOW_SENSOR_PIN));

    uint32_t localPulseCount = pulseCount;
    uint32_t localPourPulseCount = pourPulseCount;

    totalFlowVolume = ((float)localPulseCount / K_FACTOR) * 1000.0;
    currentPourVolume = ((float)localPourPulseCount / K_FACTOR) * 1000.0;

    lastVolumeUpdate = currentMillis;
    attachInterrupt(digitalPinToInterrupt(FLOW_SENSOR_PIN), pulseCounter, RISING);
  }
}

// ============================================================================
// FINALIZE POUR - Clean single function for completion
// ============================================================================
void finalizePour() {
  float pourVolume = currentPourVolume;
  const float MIN_POUR_VOLUME = 10.0;

  if (pourVolume >= MIN_POUR_VOLUME) {
    Serial.print("Pour completed! Volume: ");
    Serial.print(pourVolume, 2);
    Serial.println(" ml");

    pourTotal++;
    lastPourVolume = pourVolume;

    // Send pour complete to display via ESP-NOW
    sendPourCompleteViaESPNow();

    // Save to NVS
    preferences.putUInt(POUR_TOTAL_KEY, pourTotal);
    preferences.putFloat(TOTAL_FLOW_VOLUME_KEY, totalFlowVolume);
    preferences.putFloat(LAST_POUR_KEY, lastPourVolume);
    preferences.putULong(PULSE_COUNT_KEY, pulseCount);

    Serial.print("Pour #");
    Serial.print(pourTotal);
    Serial.print(" completed! Total volume: ");
    Serial.print(totalFlowVolume, 2);
    Serial.println(" ml");

    // Firebase pour update
    if (firebaseReady && wifiConnected) {
      bool canSync = isFirebaseReady();

      if (!canSync) {
        Serial.println("Firebase connection lost before pour update, reconnecting...");
        canSync = reconnectFirebase();

        if (!canSync) {
          Serial.println("Firebase reconnection failed, pour data saved locally only");
        }
      }

      if (canSync) {
        float remainingVol = (kegVolume * 1000.0) - totalFlowVolume;
        if (remainingVol < 0) remainingVol = 0;

        sendPourUpdateToFirebase(
          lastPourVolume,
          totalFlowVolume / 1000.0,
          remainingVol,
          pourTotal
        );
      } else {
        Serial.println("Pour data saved locally, will sync when connection restored");
      }
    }
  } else {
    Serial.print("Pour ignored (below 10ml threshold): ");
    Serial.print(pourVolume, 2);
    Serial.println(" ml");

    preferences.putFloat(TOTAL_FLOW_VOLUME_KEY, totalFlowVolume);
    preferences.putULong(PULSE_COUNT_KEY, pulseCount);
  }

  // Reset pour state
  if (pourInProgress) {
    pourInProgress = false;
  }
  firstPulseDetected = false;
  pourPulseCount = 0;
  flowRate = 0.0;
}

// ============================================================================
// FILL MODE FUNCTIONS
// ============================================================================

/// Start fill mode - called when Firebase fill command is received
/// IMPORTANT: No Firebase operations here - they conflict with BLE
void startFillMode() {
  Serial.println("\n========================================");
  Serial.println("   ENTERING FILL MODE");
  Serial.println("========================================\n");

  // Enter fill mode immediately - no Firebase operations to avoid conflicts
  currentMode = MODE_FILL;
  fillPulseCount = 0;
  fillVolume = 0.0;
  fillFlowRate = 0.0;
  lastFillUpdateTime = millis();
  lastFlowRateCalcTime = millis();
  lastFlowPulseCount = 0;
  fillSessionActive = false;  // Will become true when app connects

  // Capture current pulse count as baseline for fill mode
  // This allows fill mode to work correctly even after pours have occurred
  detachInterrupt(digitalPinToInterrupt(FLOW_SENSOR_PIN));
  fillModeBasePulseCount = pulseCount;
  attachInterrupt(digitalPinToInterrupt(FLOW_SENSOR_PIN), pulseCounter, RISING);

  Serial.print("Fill mode baseline pulse count: ");
  Serial.println(fillModeBasePulseCount);

  // Start BLE advertising so app can connect
  if (!bleAdvertising) {
    startBLEAdvertising();
  }

  // Use turquoise LED to distinguish fill mode from normal BLE discovery
  setLedState(LED_STATE_FILL_IDLE);

  Serial.println("Fill mode active - waiting for app to connect via BLE");
  Serial.println("Firebase updates will be ignored while in fill mode");
}

/// Start free flow mode - same as fill mode but no volume is saved on completion
void startFreeFlowMode() {
  Serial.println("\n========================================");
  Serial.println("   ENTERING FREE FLOW MODE");
  Serial.println("========================================\n");

  currentMode = MODE_FREE_FLOW;
  fillPulseCount = 0;
  fillVolume = 0.0;
  fillFlowRate = 0.0;
  lastFillUpdateTime = millis();

  fillSessionActive = false;  // Will become true when app connects

  // Capture current pulse count as baseline
  fillModeBasePulseCount = pulseCount;

  Serial.print("Free flow mode baseline pulse count: ");
  Serial.println(fillModeBasePulseCount);

  // Start BLE advertising so the app can connect
  startBLEAdvertising();

  // Use turquoise LED (same as fill mode)
  setLedState(LED_STATE_FILL_IDLE);

  Serial.println("Free flow mode active - waiting for app to connect via BLE");
  Serial.println("No data will be saved when session ends");
}

/// Reset the fill counter to zero
void resetFillCounter() {
  Serial.println("Resetting fill counter to zero");

  detachInterrupt(digitalPinToInterrupt(FLOW_SENSOR_PIN));
  // Reset baseline to current pulse count - this effectively zeros the fill counter
  fillModeBasePulseCount = pulseCount;
  fillPulseCount = 0;
  fillVolume = 0.0;
  fillFlowRate = 0.0;
  lastFlowPulseCount = 0;
  attachInterrupt(digitalPinToInterrupt(FLOW_SENSOR_PIN), pulseCounter, RISING);

  Serial.print("New baseline pulse count: ");
  Serial.println(fillModeBasePulseCount);

  // Send immediate update to app
  sendFillVolumeNotification();
}

/// Complete the fill session
/// If saveVolume is true, the measured volume becomes the keg's starting volume
/// IMPORTANT: No Firebase operations here - they are deferred until BLE disconnects
/// This prevents watchdog timeout from BLE+Firebase SSL conflict
void completeFillMode(bool saveVolume) {
  Serial.println("\n========================================");
  Serial.println("   COMPLETING FILL MODE");
  Serial.println("========================================\n");

  // Exit fill mode FIRST
  currentMode = MODE_DISPENSE;
  fillSessionActive = false;

  // Clear any stale fill command flag
  checkFillCommandReceived();

  if (saveVolume && fillVolume > 0) {
    // Convert ml to liters and save as keg volume
    float filledLiters = fillVolume / 1000.0;

    Serial.print("Saving filled volume as keg starting volume: ");
    Serial.print(filledLiters, 2);
    Serial.println(" L");

    // Save to NVS (local operation, safe with BLE active)
    kegVolume = filledLiters;
    preferences.putFloat(KEG_VOLUME_KEY, kegVolume);
    Serial.println("Filled volume saved to NVS");

    // Mark for deferred Firebase cleanup after BLE disconnects
    pendingFillComplete = true;
    Serial.println("Firebase cleanup deferred until BLE disconnects");
  }

  // Reset fill tracking variables
  fillPulseCount = 0;
  fillVolume = 0.0;
  fillFlowRate = 0.0;

  // Reset pour tracking variables
  detachInterrupt(digitalPinToInterrupt(FLOW_SENSOR_PIN));
  pourPulseCount = 0;
  firstPulseDetected = false;
  lastPulseCount = pulseCount;
  attachInterrupt(digitalPinToInterrupt(FLOW_SENSOR_PIN), pulseCounter, RISING);

  // Update LED state
  if (wifiConnected) {
    setLedState(LED_STATE_WIFI_CONNECTED);
  } else if (bleAdvertising) {
    setLedState(LED_STATE_BLE_DISCOVERY);
  } else {
    setLedState(LED_STATE_OFF);
  }

  Serial.println("Fill mode completed - returned to dispense mode");
}

/// Handle fill / free flow mode in main loop
/// Counts pulses, calculates volume/flow rate, streams data over BLE
void handleFillMode() {
  if (currentMode != MODE_FILL && currentMode != MODE_FREE_FLOW) return;

  unsigned long now = millis();

  // Get current pulse count atomically
  detachInterrupt(digitalPinToInterrupt(FLOW_SENSOR_PIN));
  uint32_t currentPulseCount = pulseCount;
  attachInterrupt(digitalPinToInterrupt(FLOW_SENSOR_PIN), pulseCounter, RISING);

  // Calculate fill pulses as delta from baseline (captured when fill mode started)
  // This approach works correctly even when retrying fill mode after pours
  if (currentPulseCount >= fillModeBasePulseCount) {
    fillPulseCount = currentPulseCount - fillModeBasePulseCount;
  }

  // Calculate volume from pulses
  fillVolume = ((float)fillPulseCount / K_FACTOR) * 1000.0;  // ml

  // Calculate flow rate every 500ms
  if (now - lastFlowRateCalcTime >= 500) {
    unsigned long pulseDiff = fillPulseCount - lastFlowPulseCount;
    float timeDiff = (now - lastFlowRateCalcTime) / 1000.0;  // seconds

    if (timeDiff > 0) {
      // ml/s = (pulses / K_FACTOR * 1000) / seconds
      fillFlowRate = ((float)pulseDiff / K_FACTOR * 1000.0) / timeDiff;
    }

    lastFlowPulseCount = fillPulseCount;
    lastFlowRateCalcTime = now;

    // Update fill LED based on whether liquid is flowing
    if (fillFlowRate > 1.0) {
      if (currentLedState != LED_STATE_FILL_FLOWING) {
        setLedState(LED_STATE_FILL_FLOWING);
      }
    } else {
      if (currentLedState == LED_STATE_FILL_FLOWING) {
        setLedState(LED_STATE_FILL_IDLE);
      }
    }

    // Debug output
    if (fillFlowRate > 0.1 || fillVolume > 0) {
      Serial.print("Fill: ");
      Serial.print(fillVolume, 1);
      Serial.print(" ml @ ");
      Serial.print(fillFlowRate, 1);
      Serial.println(" ml/s");
    }
  }

  // Stream volume over BLE every 150ms (target 100-200ms per spec)
  if (now - lastFillUpdateTime >= 150) {
    if (deviceConnected && fillSessionActive) {
      sendFillVolumeNotification();
    }
    lastFillUpdateTime = now;
  }

  // Note: Firebase is intentionally disabled during fill mode to prevent
  // BLE + Firebase SSL conflicts that cause watchdog timeouts.
  // Firebase operations resume after fill completes and BLE disconnects.
}

/// Send fill volume notification over BLE
/// Uses compact 8-byte binary struct for low latency
void sendFillVolumeNotification() {
  if (!deviceConnected || pFillVolumeCharacteristic == NULL) return;

  // Pack data into 8-byte struct:
  // bytes 0-3: volume in ml (uint32_t)
  // bytes 4-5: flow rate in 0.1 ml/s units (uint16_t)
  // bytes 6-7: reserved
  uint8_t data[8];

  uint32_t volMl = (uint32_t)fillVolume;
  uint16_t flowRateTenths = (uint16_t)(fillFlowRate * 10);  // 0.1 ml/s precision

  memcpy(&data[0], &volMl, 4);
  memcpy(&data[4], &flowRateTenths, 2);
  memset(&data[6], 0, 2);  // Reserved bytes

  pFillVolumeCharacteristic->setValue(data, 8);
  pFillVolumeCharacteristic->notify();
}

// ============================================================================
// DATA STORAGE FUNCTIONS
// ============================================================================
void saveDataToNVS() {
  preferences.putULong(PULSE_COUNT_KEY, pulseCount);
  preferences.putFloat(LAST_POUR_KEY, lastPourVolume);
  preferences.putULong(READING_ID_KEY, readingId);
  preferences.putFloat(TOTAL_FLOW_VOLUME_KEY, totalFlowVolume);
  preferences.putUInt(POUR_TOTAL_KEY, pourTotal);
  Serial.println("Data saved to NVS");
}

void loadDataFromNVS() {
  if (preferences.isKey(PULSE_COUNT_KEY)) {
    pulseCount = preferences.getULong(PULSE_COUNT_KEY, 0);
    Serial.print("Loaded pulse count from NVS: ");
    Serial.println(pulseCount);
  } else {
    pulseCount = 0;
  }

  if (preferences.isKey(LAST_POUR_KEY)) {
    lastPourVolume = preferences.getFloat(LAST_POUR_KEY, 0.0);
    Serial.print("Loaded last pour volume from NVS: ");
    Serial.print(lastPourVolume, 2);
    Serial.println(" ml");
  } else {
    lastPourVolume = 0.0;
  }

  if (preferences.isKey(READING_ID_KEY)) {
    readingId = preferences.getULong(READING_ID_KEY, 0);
    Serial.print("Loaded reading ID from NVS: ");
    Serial.println(readingId);
  } else {
    readingId = 0;
  }

  if (preferences.isKey(TOTAL_FLOW_VOLUME_KEY)) {
    totalFlowVolume = preferences.getFloat(TOTAL_FLOW_VOLUME_KEY, 0.0);
    Serial.print("Loaded total flow volume from NVS: ");
    Serial.print(totalFlowVolume, 2);
    Serial.println(" ml");
  } else {
    totalFlowVolume = ((float)pulseCount / K_FACTOR) * 1000.0;
  }

  if (preferences.isKey(POUR_TOTAL_KEY)) {
    pourTotal = preferences.getUInt(POUR_TOTAL_KEY, 0);
    Serial.print("Loaded pour count from NVS: ");
    Serial.println(pourTotal);
  } else {
    pourTotal = 0;
  }

  lastPulseCount = pulseCount;
  lastTotalVolume = totalFlowVolume;

  Serial.print("Calculated total volume from loaded data: ");
  Serial.print(totalFlowVolume, 2);
  Serial.println(" ml");
}

void resetAllData() {
  Serial.println("Resetting all data...");

  preferences.remove(PULSE_COUNT_KEY);
  preferences.remove(LAST_POUR_KEY);
  preferences.remove(READING_ID_KEY);
  preferences.remove(TOTAL_FLOW_VOLUME_KEY);
  preferences.remove(POUR_TOTAL_KEY);

  resetFlowVariables();

  Serial.println("All data reset to defaults (K factor, beer name, and keg volume preserved)");
}

void factoryReset() {
  Serial.println("FACTORY RESET - Resetting ALL data to defaults...");

  preferences.clear();
  clearWiFiCredentials();

  resetFlowVariables();

  K_FACTOR = 1420.0;
  strcpy(beerName, "Beer Name");
  kegVolume = 19.0;
  currentTheme = THEME_BLUE;

  saveKFactorToNVS();
  saveBeerNameToNVS();
  saveKegVolumeToNVS();
  preferences.putUChar(THEME_KEY, currentTheme);

  Serial.println("FACTORY RESET COMPLETE!");
  Serial.println("All data reset to factory defaults");
  Serial.println("WiFi credentials cleared");
}

// ============================================================================
// THEME FUNCTIONS
// ============================================================================
const char* getThemeName(uint8_t themeId) {
  if (themeId < 23) {
    return themeDefinitions[themeId].name;
  }
  return "Unknown";
}

void applyTheme(uint8_t themeId) {
  if (themeId >= 23) {
    themeId = THEME_BLUE;
  }

  Serial.print("Theme set to: ");
  Serial.println(themeDefinitions[themeId].name);

  currentTheme = themeId;

  // Update LED to show theme color if WiFi is connected
  if (wifiConnected) {
    setLedState(LED_STATE_WIFI_CONNECTED);
  }
}

// ============================================================================
// RGB LED FUNCTIONS
// ============================================================================
void setLedState(uint8_t state) {
  currentLedState = state;
  lastLedToggle = millis();
  ledOn = true;

  // Fades use millis() % period directly — no reset needed for smooth transitions

  // Immediately apply the new state
  updateLed();
}

void updateLed() {
  unsigned long currentMillis = millis();
  uint8_t r = 0, g = 0, b = 0;  // RGB values

  switch (currentLedState) {
    case LED_STATE_OFF:
      r = 0; g = 0; b = 0;
      break;

    case LED_STATE_BLE_DISCOVERY:
      // Smooth fade blue in and out — 2-second cycle (~1s transition each way)
      {
        const unsigned long BLE_FADE_CYCLE_MS = 2000;
        unsigned long cyclePos = currentMillis % BLE_FADE_CYCLE_MS;
        float phase = (float)cyclePos / (float)BLE_FADE_CYCLE_MS * 2.0 * PI;
        float brightness = (sin(phase - PI / 2.0) + 1.0) / 2.0;
        r = 0; g = (uint8_t)((RGB_BRIGHTNESS * 2 / 5) * brightness); b = (uint8_t)(RGB_BRIGHTNESS * brightness);
      }
      break;

    case LED_STATE_BLE_CONNECTED:
      // Solid light blue (slightly darker Electric Blue)
      r = 0; g = RGB_BRIGHTNESS * 2 / 5; b = RGB_BRIGHTNESS;
      break;

    case LED_STATE_WIFI_CONNECTING:
      // Smooth fade purple in and out — 600ms cycle (~300ms transition each way)
      {
        const unsigned long WIFI_FADE_CYCLE_MS = 600;
        unsigned long cyclePos = currentMillis % WIFI_FADE_CYCLE_MS;
        float phase = (float)cyclePos / (float)WIFI_FADE_CYCLE_MS * 2.0 * PI;
        float brightness = (sin(phase - PI / 2.0) + 1.0) / 2.0;
        r = (uint8_t)((RGB_BRIGHTNESS / 2) * brightness);  // Purple
        g = 0;
        b = (uint8_t)(RGB_BRIGHTNESS * brightness);
      }
      break;

    case LED_STATE_WIFI_CONNECTED:
      // Show theme color (RGB order) - solid
      if (currentTheme < 23) {
        r = themeColors[currentTheme][0];
        g = themeColors[currentTheme][1];
        b = themeColors[currentTheme][2];
      } else {
        // Default to blue if theme is invalid
        r = 0; g = 0; b = RGB_BRIGHTNESS;
      }
      break;

    case LED_STATE_POURING:
      // Smooth fade in/out with theme color (1.5 second cycle)
      {
        const unsigned long FADE_CYCLE_MS = 1500;  // Full cycle duration
        unsigned long cyclePos = currentMillis % FADE_CYCLE_MS;

        // Calculate brightness using sine wave for smooth fade (0 to 1 to 0)
        float phase = (float)cyclePos / (float)FADE_CYCLE_MS * 2.0 * PI;
        float brightness = (sin(phase - PI/2.0) + 1.0) / 2.0;  // 0.0 to 1.0

        // Apply minimum brightness so LED doesn't fully turn off
        float minBrightness = 0.15;
        brightness = minBrightness + brightness * (1.0 - minBrightness);

        if (currentTheme < 23) {
          r = (uint8_t)(themeColors[currentTheme][0] * brightness);
          g = (uint8_t)(themeColors[currentTheme][1] * brightness);
          b = (uint8_t)(themeColors[currentTheme][2] * brightness);
        } else {
          r = 0; g = 0; b = (uint8_t)(RGB_BRIGHTNESS * brightness);
        }
      }
      break;

    case LED_STATE_PAIR_READY:
      // Smooth fade blue in and out — 1-second cycle (~500ms transition each way)
      {
        const unsigned long PAIR_FADE_CYCLE_MS = 1000;
        unsigned long cyclePos = currentMillis % PAIR_FADE_CYCLE_MS;
        float phase = (float)cyclePos / (float)PAIR_FADE_CYCLE_MS * 2.0 * PI;
        float brightness = (sin(phase - PI / 2.0) + 1.0) / 2.0;
        r = 0; g = (uint8_t)((RGB_BRIGHTNESS * 2 / 5) * brightness); b = (uint8_t)(RGB_BRIGHTNESS * brightness);
      }
      break;

    case LED_STATE_PAIRING:
      // Fast blink blue (125ms period)
      if (currentMillis - lastLedToggle >= 125) {
        ledOn = !ledOn;
        lastLedToggle = currentMillis;
      }
      if (ledOn) {
        r = 0; g = RGB_BRIGHTNESS * 2 / 5; b = RGB_BRIGHTNESS;  // Light blue (slightly darker Electric Blue)
      } else {
        r = 0; g = 0; b = 0;
      }
      break;

    case LED_STATE_PAIR_VERIFY:
      // Rapid blink cyan (62ms period)
      if (currentMillis - lastLedToggle >= 62) {
        ledOn = !ledOn;
        lastLedToggle = currentMillis;
      }
      if (ledOn) {
        r = 0; g = RGB_BRIGHTNESS; b = RGB_BRIGHTNESS;  // Cyan
      } else {
        r = 0; g = 0; b = 0;
      }
      break;

    case LED_STATE_PAIR_SUCCESS:
      // 3x flash green
      {
        static int flashCount = 0;
        static unsigned long flashStart = 0;

        if (flashStart == 0) {
          flashStart = currentMillis;
          flashCount = 0;
        }

        if (flashCount < 6) {
          if (currentMillis - lastLedToggle >= 150) {
            ledOn = !ledOn;
            if (ledOn) {
              r = 0; g = RGB_BRIGHTNESS; b = 0;  // Green
            } else {
              r = 0; g = 0; b = 0;
            }
            lastLedToggle = currentMillis;
            flashCount++;
          }
        } else {
          flashStart = 0;
          flashCount = 0;
          currentLedState = wifiConnected ? LED_STATE_WIFI_CONNECTED : LED_STATE_BLE_DISCOVERY;
        }
      }
      break;

    case LED_STATE_PAIR_FAILED:
      // 3x flash red
      {
        static int failFlashCount = 0;
        static unsigned long failFlashStart = 0;

        if (failFlashStart == 0) {
          failFlashStart = currentMillis;
          failFlashCount = 0;
        }

        if (failFlashCount < 6) {
          if (currentMillis - lastLedToggle >= 150) {
            ledOn = !ledOn;
            if (ledOn) {
              r = RGB_BRIGHTNESS; g = 0; b = 0;  // Red
            } else {
              r = 0; g = 0; b = 0;
            }
            lastLedToggle = currentMillis;
            failFlashCount++;
          }
        } else {
          failFlashStart = 0;
          failFlashCount = 0;
          currentLedState = wifiConnected ? LED_STATE_WIFI_CONNECTED : LED_STATE_BLE_DISCOVERY;
        }
      }
      break;

    case LED_STATE_FACTORY_RESET:
      // Red sine wave rippling across the strip — smooth and unmistakable
      {
        const unsigned long RIPPLE_CYCLE_MS = 900;
        float phase = (float)(currentMillis % RIPPLE_CYCLE_MS) / (float)RIPPLE_CYCLE_MS * 2.0 * PI;
        for (int i = 0; i < NUM_LEDS; i++) {
          float ledPhase = phase + (float)i * (2.0 * PI / NUM_LEDS);
          float brightness = (sin(ledPhase) + 1.0) / 2.0;
          uint8_t red = (uint8_t)(RGB_BRIGHTNESS * brightness);
          strip.setPixelColor(i, strip.Color(red, 0, 0));
        }
        strip.show();
        return;
      }
      break;

    case LED_STATE_FILL_IDLE:
      // Solid turquoise (blue-green) - fill mode, no flow
      r = 0; g = RGB_BRIGHTNESS * 3 / 4; b = RGB_BRIGHTNESS;
      break;

    case LED_STATE_FILL_FLOWING:
      // Slow pulse turquoise (1.5 second cycle) - fill mode, flow active
      {
        const unsigned long FILL_FADE_CYCLE_MS = 1500;
        unsigned long cyclePos = currentMillis % FILL_FADE_CYCLE_MS;
        float phase = (float)cyclePos / (float)FILL_FADE_CYCLE_MS * 2.0 * PI;
        float brightness = (sin(phase - PI/2.0) + 1.0) / 2.0;
        float minBrightness = 0.15;
        brightness = minBrightness + brightness * (1.0 - minBrightness);
        r = 0;
        g = (uint8_t)((RGB_BRIGHTNESS * 3 / 4) * brightness);
        b = (uint8_t)(RGB_BRIGHTNESS * brightness);
      }
      break;

    case LED_STATE_WIFI_SCANNING:
      // Cascade effect: one LED lights up at a time, cycling through all LEDs
      {
        const unsigned long STEP_MS = 150;  // Each LED active for 150ms
        int activeLed = (currentMillis / STEP_MS) % NUM_LEDS;
        for (int i = 0; i < NUM_LEDS; i++) {
          if (i == activeLed) {
            strip.setPixelColor(i, strip.Color(0, RGB_BRIGHTNESS * 2 / 5, RGB_BRIGHTNESS));  // Light blue (slightly darker Electric Blue)
          } else {
            strip.setPixelColor(i, strip.Color(0, 0, 0));
          }
        }
        strip.show();
        return;  // Skip the strip.fill() call below
      }
      break;

    default:
      r = 0; g = 0; b = 0;
      break;
  }

  // Write to all LEDs in the strip
  strip.fill(strip.Color(r, g, b));
  strip.show();
}

// ============================================================================
// BLE SETUP
// ============================================================================
void setupBLE() {
  // Get MAC address from eFuse (always available, even before WiFi init)
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);

  char macSuffix[5];
  snprintf(macSuffix, sizeof(macSuffix), "%02X%02X", mac[4], mac[5]);

  String deviceName = "SmartTap_" + String(macSuffix);
  strncpy(tapName, deviceName.c_str(), sizeof(tapName) - 1);
  tapName[sizeof(tapName) - 1] = '\0';
  BLEDevice::init(deviceName.c_str());
  Serial.print("BLE device name: ");
  Serial.println(deviceName.c_str());

  pServer = BLEDevice::createServer();
  pServer->setCallbacks(new MyServerCallbacks());

  // TAP CONFIGURATION SERVICE
  BLEService* pTapService = pServer->createService(TAP_SERVICE_UUID);

  pBeerNameCharacteristic = pTapService->createCharacteristic(
    BEER_NAME_UUID,
    BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_WRITE);
  pBeerNameCharacteristic->setCallbacks(new BeerNameCallbacks());

  pKegVolumeCharacteristic = pTapService->createCharacteristic(
    KEG_VOLUME_UUID,
    BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_WRITE);
  pKegVolumeCharacteristic->setCallbacks(new KegVolumeCallbacks());

  pKFactorCharacteristic = pTapService->createCharacteristic(
    K_FACTOR_UUID,
    BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_WRITE);
  pKFactorCharacteristic->setCallbacks(new KFactorCallbacks());

  pThemeCharacteristic = pTapService->createCharacteristic(
    THEME_UUID,
    BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_WRITE);
  pThemeCharacteristic->setCallbacks(new ThemeCallbacks());

  pDeviceInfoCharacteristic = pTapService->createCharacteristic(
    DEVICE_INFO_UUID,
    BLECharacteristic::PROPERTY_READ);

  pCommandCharacteristic = pTapService->createCharacteristic(
    COMMAND_UUID,
    BLECharacteristic::PROPERTY_WRITE);
  pCommandCharacteristic->setCallbacks(new CommandCallbacks());

  pStatusCharacteristic = pTapService->createCharacteristic(
    STATUS_UUID,
    BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
  pStatusCharacteristic->addDescriptor(new BLE2902());

  pTapService->start();
  Serial.println("Tap Configuration service created");

  // WIFI PROVISIONING SERVICE
  BLEService* pWifiService = pServer->createService(WIFI_SERVICE_UUID);

  pWifiScanCharacteristic = pWifiService->createCharacteristic(
    WIFI_SCAN_UUID,
    BLECharacteristic::PROPERTY_WRITE |
    BLECharacteristic::PROPERTY_WRITE_NR |
    BLECharacteristic::PROPERTY_NOTIFY);
  pWifiScanCharacteristic->setCallbacks(new WiFiScanCallbacks());
  pWifiScanCharacteristic->addDescriptor(new BLE2902());

  pWifiConnectCharacteristic = pWifiService->createCharacteristic(
    WIFI_CONNECT_UUID,
    BLECharacteristic::PROPERTY_WRITE);
  pWifiConnectCharacteristic->setCallbacks(new WiFiConnectCallbacks());

  pWifiStatusCharacteristic = pWifiService->createCharacteristic(
    WIFI_STATUS_UUID,
    BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
  pWifiStatusCharacteristic->addDescriptor(new BLE2902());
  pWifiStatusCharacteristic->setValue("{\"status\":\"ready\"}");

  // Add pairing characteristics to WiFi service
  pPairInfoCharacteristic = pWifiService->createCharacteristic(
    PAIR_INFO_UUID,
    BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY
  );
  pPairInfoCharacteristic->addDescriptor(new BLE2902());

  pPairDisplayCharacteristic = pWifiService->createCharacteristic(
    PAIR_DISPLAY_UUID,
    BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR
  );
  pPairDisplayCharacteristic->setCallbacks(new PairDisplayCallbacks());

  pPairStatusCharacteristic = pWifiService->createCharacteristic(
    PAIR_STATUS_UUID,
    BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY
  );
  pPairStatusCharacteristic->addDescriptor(new BLE2902());

  // Set initial flow meter info for pairing
  FlowMeterPairInfo fmInfo = {};
  esp_read_mac(fmInfo.wifi_mac, ESP_MAC_WIFI_STA);
  fmInfo.wifi_channel = currentWiFiChannel;
  fmInfo.firmware_version = 100;
  snprintf(fmInfo.device_id, 16, "FM-%02X%02X%02X",
    fmInfo.wifi_mac[3], fmInfo.wifi_mac[4], fmInfo.wifi_mac[5]);

  pPairInfoCharacteristic->setValue((uint8_t*)&fmInfo, sizeof(fmInfo));
  Serial.println("Pairing characteristics added to WiFi service");

  pWifiService->start();
  Serial.println("WiFi Provisioning service created");

  // FILL SERVICE (for keg filling mode)
  BLEService* pFillService = pServer->createService(FILL_SERVICE_UUID);

  // Fill Volume Characteristic (Notify) - streams volume data to app
  pFillVolumeCharacteristic = pFillService->createCharacteristic(
    FILL_VOLUME_CHAR_UUID,
    BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
  pFillVolumeCharacteristic->addDescriptor(new BLE2902());

  // Fill Reset Characteristic (Write) - resets volume counter
  pFillResetCharacteristic = pFillService->createCharacteristic(
    FILL_RESET_CHAR_UUID,
    BLECharacteristic::PROPERTY_WRITE);
  pFillResetCharacteristic->setCallbacks(new FillResetCallbacks());

  // Fill Complete Characteristic (Write) - ends fill session
  pFillCompleteCharacteristic = pFillService->createCharacteristic(
    FILL_COMPLETE_CHAR_UUID,
    BLECharacteristic::PROPERTY_WRITE);
  pFillCompleteCharacteristic->setCallbacks(new FillCompleteCallbacks());

  pFillService->start();
  Serial.println("Fill service created");

  Serial.println("BLE services initialized with WiFi provisioning and Fill mode");
}

void startBLEAdvertising() {
  if (!bleAdvertising) {
    resetConfigFlags();

    BLEAdvertising* pAdvertising = BLEDevice::getAdvertising();
    pAdvertising->addServiceUUID(TAP_SERVICE_UUID);
    pAdvertising->addServiceUUID(WIFI_SERVICE_UUID);
    pAdvertising->addServiceUUID(FILL_SERVICE_UUID);
    pAdvertising->setScanResponse(true);
    pAdvertising->setMinPreferred(0x06);
    BLEDevice::startAdvertising();

    bleAdvertising = true;
    Serial.println("BLE advertising started");

    // Set LED to slow blue flash for BLE discovery mode (if not connected to WiFi)
    if (!wifiConnected) {
      setLedState(LED_STATE_BLE_DISCOVERY);
    }
  }
}

void stopBLEAdvertising() {
  if (bleAdvertising) {
    BLEDevice::stopAdvertising();
    bleAdvertising = false;
    Serial.println("BLE advertising stopped");

    // Update LED based on WiFi status
    if (wifiConnected) {
      setLedState(LED_STATE_WIFI_CONNECTED);
    } else {
      setLedState(LED_STATE_OFF);
    }
  }
}

void updateBLEValues() {
  if (!deviceConnected) return;

  pBeerNameCharacteristic->setValue((uint8_t*)beerName, strlen(beerName));

  char volumeStr[10];
  snprintf(volumeStr, sizeof(volumeStr), "%.1f", kegVolume);
  pKegVolumeCharacteristic->setValue((uint8_t*)volumeStr, strlen(volumeStr));

  char kFactorStr[10];
  snprintf(kFactorStr, sizeof(kFactorStr), "%.1f", K_FACTOR);
  pKFactorCharacteristic->setValue((uint8_t*)kFactorStr, strlen(kFactorStr));

  pThemeCharacteristic->setValue(&currentTheme, 1);

  char infoStr[200];
  snprintf(infoStr, sizeof(infoStr),
           "Total Volume: %.1f L, Pour Count: %u, K-Factor: %.1f, Theme: %s",
           totalFlowVolume / 1000.0,
           pourTotal, K_FACTOR, getThemeName(currentTheme));
  pDeviceInfoCharacteristic->setValue((uint8_t*)infoStr, strlen(infoStr));

  pStatusCharacteristic->setValue((uint8_t*)"READY", 5);
}

void saveConfiguration() {
  Serial.println("Configuration save requested from BLE");
  saveConfigRequested = true;
}

void performReset() {
  Serial.println("Reset requested from BLE");
  resetRequested = true;
}

void sendStatusNotification(const char* status) {
  if (pStatusCharacteristic != NULL && deviceConnected) {
    Serial.print("Sending status notification: ");
    Serial.println(status);
    pStatusCharacteristic->setValue((uint8_t*)status, strlen(status));
    pStatusCharacteristic->notify();
    delay(2000);
    Serial.print("Status notification sent: ");
    Serial.println(status);
  }
}

void resetToDefaults() {
  preferences.remove(KEG_VOLUME_KEY);
  preferences.remove(TOTAL_FLOW_VOLUME_KEY);
  preferences.remove(POUR_TOTAL_KEY);
  preferences.remove(K_FACTOR_KEY);
  preferences.remove(THEME_KEY);
  preferences.remove(PULSE_COUNT_KEY);
  preferences.remove(LAST_POUR_KEY);
  preferences.remove(READING_ID_KEY);

  kegVolume = 19.0;
  K_FACTOR = 1420.0;
  pourTotal = 0;
  currentTheme = THEME_BLUE;

  totalFlowVolume = 0.0;
  flowRate = 0.0;
  currentPourVolume = 0.0;
  lastPourVolume = 0.0;
  pulseCount = 0;
  pourPulseCount = 0;
  firstPulseDetected = false;
  currentPourState = POUR_IDLE;
  readingId = 0;

  preferences.putFloat(KEG_VOLUME_KEY, kegVolume);
  preferences.putFloat(K_FACTOR_KEY, K_FACTOR);
  preferences.putFloat(TOTAL_FLOW_VOLUME_KEY, 0.0);
  preferences.putUInt(POUR_TOTAL_KEY, 0);
  preferences.putUChar(THEME_KEY, currentTheme);

  Serial.print("Device reset: Keg=");
  Serial.print(kegVolume, 1);
  Serial.print(" L, K-Factor=");
  Serial.print(K_FACTOR, 1);
  Serial.print(", Total=0.0 ml, Pours=0, Theme=");
  Serial.print(getThemeName(currentTheme));
  Serial.print(", Beer preserved: ");
  Serial.println(beerName);

  if (deviceConnected) {
    updateBLEValues();
  }
}

void printBootInfo() {
  Serial.println("SMARTTAP FLOW METER BOOT COMPLETE (ESP32-S3 Zero)");
  Serial.println("=================================================");
  Serial.print("Device: ESP32-S3 Zero + Titan NSF Beverage Flow Meter\n");
  Serial.print("MAC Address: ");
  Serial.println(WiFi.macAddress());
  if (wifiConnected) {
    Serial.print("WiFi Status: Connected to ");
    Serial.println(savedSSID);
    Serial.print("IP Address: ");
    Serial.println(WiFi.localIP().toString());
  } else {
    Serial.println("WiFi Status: Offline");
  }
  Serial.print("K-Factor: ");
  Serial.print(K_FACTOR, 1);
  Serial.println(" pulses/L");
  Serial.print("Beer: ");
  Serial.println(beerName);
  Serial.print("Keg Volume: ");
  Serial.print(kegVolume, 1);
  Serial.println(" L");
  Serial.print("Total Volume: ");
  Serial.print(totalFlowVolume, 2);
  Serial.println(" ml");
  Serial.print("Total Pulses: ");
  Serial.println(pulseCount);
  Serial.print("Theme: ");
  Serial.println(getThemeName(currentTheme));
  Serial.print("Display Paired: ");
  if (devicePaired) {
    Serial.println("Yes");
    Serial.print("  Display MAC: ");
    printMacAddress(displayMacAddress);
  } else {
    Serial.println("No");
  }
  Serial.println("=================================================");
  Serial.println("");
}

// ============================================================================
// SETUP
// ============================================================================
void setup() {
  Serial.begin(115200);
  delay(1000);

  strip.begin();
  strip.show();  // Initialise all LEDs to off
  Serial.println("\n\n==============================================");
  Serial.println("SmartTap Flow Meter - ESP32-S3 Zero (No LCD)");
  Serial.println("Version 1.0 - Based on Receiver Screen V0.9");
  Serial.println("==============================================\n");

  setupPowerManagement();

  preferences.begin("smarttap", false);
  Serial.println("NVS storage initialised");

  loadKFactorFromNVS();
  loadBeerNameFromNVS();
  loadKegVolumeFromNVS();

  if (preferences.isKey(THEME_KEY)) {
    currentTheme = preferences.getUChar(THEME_KEY, THEME_BLUE);
    Serial.print("Loaded theme: ");
    Serial.print(currentTheme);
    Serial.print(" (");
    Serial.print(getThemeName(currentTheme));
    Serial.println(")");
  }

  unitsPref = preferences.getUChar(UNITS_KEY, 0);
  Serial.printf("Loaded units: %s\n", unitsPref == 0 ? "metric" : "imperial");

  loadDataFromNVS();

  // Load keg active status from NVS (defaults to false until app activates a keg)
  kegActive = preferences.getBool(KEG_ACTIVE_KEY, false);
  Serial.print("Keg Active: ");
  Serial.println(kegActive ? "Yes" : "No");

  inputString.reserve(100);

  pinMode(FLOW_SENSOR_PIN, INPUT);
  attachInterrupt(digitalPinToInterrupt(FLOW_SENSOR_PIN), pulseCounter, RISING);

  // Setup pairing button with internal pull-up
  pinMode(BUTTON_PIN, INPUT_PULLUP);

  WiFi.mode(WIFI_STA);
  Serial.print("Device MAC Address: ");
  Serial.println(WiFi.macAddress());

  setupBLE();

  // Initialize ESP-NOW (after WiFi is started)
  initESPNOW();

  // Load pairing info from NVS
  if (loadPairingFromNVS()) {
    // Will add peer after WiFi connection to get correct channel
    Serial.println("Pairing info loaded - will restore peer after WiFi connect");
  }

  // Pour state machine starts in POUR_IDLE - no initialization needed

  // Check for WiFi credentials and attempt connection
  if (loadWiFiCredentials()) {
    Serial.println("Attempting to connect to saved WiFi network...");
    bool connected = connectToWiFi(savedSSID, savedPassword);

    if (connected) {
      Serial.println("Connected to WiFi - ONLINE MODE");

      // Startup Firebase sync
      if (initializeFirebase()) {
        Serial.println("Firebase initialization queued");

        bool fbReady = false;
        unsigned long startWait = millis();
        while (!isFirebaseReady() && (millis() - startWait < 10000)) {
          handleFirebaseLoop();
          delay(50);
        }
        fbReady = isFirebaseReady();

        if (fbReady) {
          Serial.println("Firebase ready - starting initial sync");

          float remainingVol = (kegVolume * 1000.0) - totalFlowVolume;
          if (remainingVol < 0) remainingVol = 0;

          bool syncSuccess = sendInitialSyncToFirebase(
            beerName,
            kegVolume,
            K_FACTOR,
            totalFlowVolume / 1000.0,
            remainingVol,
            pourTotal,
            lastPourVolume,
            currentTheme,
            kegActive  // use last known value on boot
          );

          // Give Firebase time to process the write
          for (int i = 0; i < 20; i++) {
            handleFirebaseLoop();
            delay(50);
          }

          if (syncSuccess) {
            Serial.println("Initial sync completed");
          } else {
            Serial.println("Initial sync queued (async)");
          }
        } else {
          Serial.println("Firebase ready timeout - sync will occur when ready");
        }
      } else {
        Serial.println("Firebase initialization failed");
      }

      // Register Firebase update callback
      if (firebaseInitialized) {
        registerUpdateCallback(onFirebaseUpdateReceived);
        Serial.println("Firebase update callback registered");
      }

      // Get current WiFi channel and restore display peer if paired
      wifi_second_chan_t second;
      esp_wifi_get_channel(&currentWiFiChannel, &second);
      Serial.print("WiFi Channel: ");
      Serial.println(currentWiFiChannel);

      // Update pairing info characteristic with current channel
      if (pPairInfoCharacteristic != NULL) {
        FlowMeterPairInfo fmInfo = {};
        esp_read_mac(fmInfo.wifi_mac, ESP_MAC_WIFI_STA);
        fmInfo.wifi_channel = currentWiFiChannel;
        fmInfo.firmware_version = 100;
        snprintf(fmInfo.device_id, 16, "FM-%02X%02X%02X",
          fmInfo.wifi_mac[3], fmInfo.wifi_mac[4], fmInfo.wifi_mac[5]);
        pPairInfoCharacteristic->setValue((uint8_t*)&fmInfo, sizeof(fmInfo));
      }

      // Restore display peer if previously paired
      if (devicePaired) {
        if (addDisplayPeer(displayMacAddress, currentWiFiChannel)) {
          Serial.println("Display peer restored from NVS");
        }
      }

    } else {
      Serial.println("Could not connect to WiFi - AUTO-STARTING BLE PROVISIONING");
      wifiProvisioning = true;
      startBLEAdvertising();
      Serial.println("Device is now discoverable for WiFi setup");
    }
  } else {
    Serial.println("No WiFi credentials - AUTO-STARTING BLE PROVISIONING");
    wifiProvisioning = true;
    startBLEAdvertising();
    Serial.println("Device is now discoverable for WiFi setup");
  }

  printBootInfo();

  Serial.print("Flow sensor setup complete (GPIO");
  Serial.print(FLOW_SENSOR_PIN);
  Serial.println(")");
  Serial.print("Pairing button setup complete (GPIO");
  Serial.print(BUTTON_PIN);
  Serial.println(") - Hold 3s=pairing mode, 10s=factory reset");
  Serial.println("Power settings: CPU max 240MHz, WiFi power save enabled");
  Serial.println("Meter: Titan NSF-Approved Beverage Meter (K Factor: 1420 pulses/L)");
  Serial.println("BLE Configuration ready with WiFi provisioning");
  Serial.println("");

  printHelp();
}

// ============================================================================
// MAIN LOOP
// ============================================================================
void loop() {
  unsigned long currentMillis = millis();

  // Update RGB LED state (for flashing animations)
  updateLed();

  // Check pairing button (long press = enter pairing mode)
  checkPairingButton();

  // Handle deferred pairing completion (flag set in ESP-NOW callback)
  // This must be done in the main loop, not in the callback, to avoid issues
  if (pairingVerifiedPending) {
    pairingVerifiedPending = false;

    Serial.println("\n[PAIRING] Processing verified pairing in main loop...");

    // Set devicePaired BEFORE calling sendInitialSyncToDisplay
    devicePaired = true;

    // Small delay to ensure PONG packet has been transmitted
    delay(50);

    // Send initial sync data to display (multiple times for reliability)
    Serial.println("[PAIRING] Sending initial sync data to display...");
    sendInitialSyncToDisplay();

    // Send it again after a short delay for reliability
    delay(100);
    sendInitialSyncToDisplay();

    // Mark pairing as successful (saves to NVS, uploads to Firebase)
    exitPairingMode(true);

    Serial.println("[PAIRING] Pairing completion processed\n");
  }

  // Handle sync request from display device (boot sync)
  if (syncRequestPending && devicePaired) {
    syncRequestPending = false;
    Serial.println("[ESP-NOW] Processing sync request from display...");
    delay(50);
    sendInitialSyncToDisplay();
    Serial.println("[ESP-NOW] Sync response sent to display");
  }

  // Handle unpair request from display device
  if (unpairRequestPending) {
    unpairRequestPending = false;
    Serial.println("[ESP-NOW] Processing unpair request from display...");

    if (esp_now_is_peer_exist(displayMacAddress)) {
      esp_now_del_peer(displayMacAddress);
    }

    // Upload unpaired status to Firebase
    if (wifiConnected && firebaseInitialized) {
      uploadPairingToFirebase(false);
    }

    clearPairingFromNVS();
    Serial.println("[ESP-NOW] Unpaired from display device");
  }

  // Determine if a pour is actively in progress (FLOW_ACTIVE or FLOW_STOPPED)
  // When pouring, skip non-essential tasks to dedicate resources to pour tracking
  bool pourActive = (currentMode == MODE_DISPENSE && currentPourState != POUR_IDLE && currentPourState != POUR_COMPLETE);

  // Handle pending WiFi connection
  if (pendingWiFiConnection) {
    pendingWiFiConnection = false;

    Serial.println("Processing pending WiFi connection in main loop...");

    bool connected = connectToWiFi(pendingSSID, pendingPassword);

    if (connected) {
      saveWiFiCredentials(pendingSSID, pendingPassword);
      sendWiFiStatus("connected");
      wifiProvisioning = false;

      Serial.println("WiFi connected and credentials saved");

      // Initialize Firebase after BLE provisioning
      if (!firebaseInitialized) {
        if (initializeFirebase()) {
          Serial.println("Firebase initialization queued");

          bool fbReady = false;
          unsigned long startWait = millis();
          while (!isFirebaseReady() && (millis() - startWait < 10000)) {
            handleFirebaseLoop();
            delay(50);
          }
          fbReady = isFirebaseReady();

          if (fbReady) {
            Serial.println("Firebase ready - starting initial sync");

            float remainingVol = (kegVolume * 1000.0) - totalFlowVolume;
            if (remainingVol < 0) remainingVol = 0;

            bool syncSuccess = sendInitialSyncToFirebase(
              beerName,
              kegVolume,
              K_FACTOR,
              totalFlowVolume / 1000.0,
              remainingVol,
              pourTotal,
              lastPourVolume,
              currentTheme,
              false  // kegActive false on first provisioning
            );

            for (int i = 0; i < 20; i++) {
              handleFirebaseLoop();
              delay(50);
            }

            if (syncSuccess) {
              Serial.println("Initial sync completed");
            } else {
              Serial.println("Initial sync queued (async)");
            }
          } else {
            Serial.println("Firebase ready timeout");
          }
        } else {
          Serial.println("Firebase initialization failed");
        }
      }

      // Register Firebase update callback
      if (firebaseInitialized) {
        registerUpdateCallback(onFirebaseUpdateReceived);
        Serial.println("Firebase update callback registered");
      }

      // Get current WiFi channel and restore display peer if paired
      wifi_second_chan_t second;
      esp_wifi_get_channel(&currentWiFiChannel, &second);
      Serial.print("WiFi Channel: ");
      Serial.println(currentWiFiChannel);

      // Update pairing info characteristic with current channel
      if (pPairInfoCharacteristic != NULL) {
        FlowMeterPairInfo fmInfo = {};
        esp_read_mac(fmInfo.wifi_mac, ESP_MAC_WIFI_STA);
        fmInfo.wifi_channel = currentWiFiChannel;
        fmInfo.firmware_version = 100;
        snprintf(fmInfo.device_id, 16, "FM-%02X%02X%02X",
          fmInfo.wifi_mac[3], fmInfo.wifi_mac[4], fmInfo.wifi_mac[5]);
        pPairInfoCharacteristic->setValue((uint8_t*)&fmInfo, sizeof(fmInfo));
      }

      // Restore display peer if previously paired
      if (devicePaired) {
        if (addDisplayPeer(displayMacAddress, currentWiFiChannel)) {
          Serial.println("Display peer restored from NVS");
        }
      }

    } else {
      sendWiFiStatus("failed");
      Serial.println("WiFi connection failed - user can retry");

      // Ensure BLE is advertising so the user can reconnect and try again
      if (!bleAdvertising) {
        startBLEAdvertising();
        Serial.println("BLE advertising restarted for provisioning retry");
      }
    }

    // Clear credentials from memory
    pendingSSID = "";
    pendingPassword = "";
  }

  // Skip non-essential background tasks during active pour to minimise latency
  if (!pourActive) {
    handleFirebaseLoop();

    // Periodic ESP-NOW heartbeat sync to display (every 5 minutes, matching Firebase heartbeat)
    {
      static unsigned long lastESPNowHeartbeat = 0;
      if (devicePaired && (millis() - lastESPNowHeartbeat >= 300000)) {
        sendKegConfigUpdate();
        lastESPNowHeartbeat = millis();
      }
    }

    if (saveConfigRequested) {
      processSaveConfiguration();
    }

    // Handle Firebase configuration updates
    if (firebaseUpdateRequested && !processingFirebaseUpdate) {
      processFirebaseUpdate();
    }
    if (resetRequested) {
      processResetDevice();
    }

    serialEvent();
    processConsoleCommand();

    // Check pairing timeout
    if (pairingMode) {
      checkPairingTimeout();
    }

    // Send initial sync on boot (if paired but not yet sent)
    if (devicePaired && !initialSyncSent && (millis() - lastInitialSyncSend > 5000)) {
      sendInitialSyncToDisplay();
      initialSyncSent = true;
    }
  }

  // Handle fill / free flow mode or pour mode based on current device mode
  if (currentMode == MODE_FILL || currentMode == MODE_FREE_FLOW) {
    // Fill / free flow mode - count pulses and stream data over BLE
    handleFillMode();
  } else {
    // Dispense mode - unified pour state machine handles flow detection, timing, and completion
    handlePourStateMachine(currentMillis);

    // Send real-time pour data via ESP-NOW (if paired and pouring)
    if (devicePaired && currentPourState == FLOW_ACTIVE) {
      static unsigned long lastESPNowSend = 0;
      if (millis() - lastESPNowSend >= 50) {  // 200ms = 5Hz
        sendPourDataViaESPNow();
        lastESPNowSend = millis();
      }
    }
  }

  // BLE connection handling
  if (!deviceConnected && oldDeviceConnected) {
    delay(500);
    if (bleAdvertising) {
      pServer->startAdvertising();
      Serial.println("Restarting BLE advertising after disconnect");
    }
    oldDeviceConnected = deviceConnected;
  }

  if (deviceConnected && !oldDeviceConnected) {
    oldDeviceConnected = deviceConnected;
  }

  // Handle deferred Firebase operations after BLE disconnects
  // IMPORTANT: Firebase SSL operations conflict with BLE on ESP32
  // We must wait until BLE is fully stopped before doing Firebase writes
  if (pendingFillComplete && !deviceConnected && !bleAdvertising && wifiConnected) {
    Serial.println("\n========================================");
    Serial.println("   DEFERRED FIREBASE CLEANUP");
    Serial.println("========================================\n");

    // Small delay to ensure BLE stack is fully released
    delay(100);

    // Clear any stale fill command from Firebase
    if (isFirebaseReady()) {
      Serial.println("Clearing updateStatus in Firebase...");
      setUpdateStatus("null");

      // Process the write
      for (int i = 0; i < 5; i++) {
        handleFirebaseLoop();
        delay(50);
      }
      Serial.println("Firebase cleanup complete");
    }

    pendingFillComplete = false;
  }

  // Optimize loop delay based on state
  if (currentPourState == FLOW_ACTIVE) {
    delay(5);    // Fast response during active pour
  } else if (currentPourState == FLOW_STOPPED) {
    delay(10);   // Medium response waiting for completion
  } else {
    delay(20);   // Low power when idle
  }
}
