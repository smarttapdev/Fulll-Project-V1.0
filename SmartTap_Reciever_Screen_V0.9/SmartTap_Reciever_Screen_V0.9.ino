#include <WiFi.h>
#include <Preferences.h>
#include <esp_pm.h>
#include <esp_wifi.h>
#include <esp_mac.h>
#include <esp_now.h>
#include <BLEDevice.h>
#include <BLEUtils.h>
#include <BLEClient.h>
#include <BLEScan.h>
#include "Display_ST7789.h"
#include "LVGL_Driver.h"
#include "ui.h"

// ============================================================================
// BLE UUIDs (must match flow meter)
// ============================================================================
#define WIFI_SERVICE_UUID   "4fafc201-1fb5-459e-8fcc-c5c9c331914b"
#define PAIR_INFO_UUID      "beb5483e-36e1-4688-b7f5-ea07361b26ab"
#define PAIR_DISPLAY_UUID   "beb5483e-36e1-4688-b7f5-ea07361b26ac"
#define PAIR_STATUS_UUID    "beb5483e-36e1-4688-b7f5-ea07361b26ad"

// ============================================================================
// PACKET TYPE CONSTANTS (must match flow meter)
// ============================================================================
#define ESPNOW_PACKET_PING           0x01
#define ESPNOW_PACKET_PONG           0x02
#define ESPNOW_PACKET_POUR_DATA      0x10
#define ESPNOW_PACKET_INITIAL_SYNC   0x20
#define ESPNOW_PACKET_KEG_CONFIG     0x21
#define ESPNOW_PACKET_POUR_COMPLETE  0x23
#define ESPNOW_PACKET_SYNC_REQUEST  0x24
#define ESPNOW_PACKET_UNPAIR        0x25

// ============================================================================
// PACKET STRUCTURES (must match flow meter exactly)
// ============================================================================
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

struct FlowMeterPairInfo {
  uint8_t wifi_mac[6];
  uint8_t wifi_channel;
  uint16_t firmware_version;
  char device_id[16];
  uint8_t reserved[3];
} __attribute__((packed));

struct DisplayPairInfo {
  uint8_t wifi_mac[6];
  char device_name[16];
  uint8_t reserved[6];
} __attribute__((packed));

// ============================================================================
// THEME CONSTANTS
// ============================================================================
#define THEME_RED           0
#define THEME_GREEN         1
#define THEME_BLUE          2
#define THEME_PURPLE        3
#define THEME_PINK          4
#define THEME_ORANGE        5
#define THEME_BLACK         6
#define THEME_WHITE         7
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

// ============================================================================
// DISPLAY DATA VARIABLES (populated via ESP-NOW from flow meter)
// ============================================================================
char beerName[32] = "Beer Name";
float kegVolume = 19.0;
float totalFlowVolume = 0.0;
float currentPourVolume = 0.0;
float lastPourVolume = 0.0;
float flowRate = 0.0;
unsigned int pourTotal = 0;
bool kegActive = false;

// ============================================================================
// ESP-NOW VARIABLES
// ============================================================================
uint8_t flowMeterMac[6] = {0};
uint8_t flowMeterChannel = 1;
uint8_t myMac[6] = {0};
bool paired = false;
bool pairing = false;

BLEClient* pClient = nullptr;
BLERemoteCharacteristic* pRemoteCharPairInfo = nullptr;
BLERemoteCharacteristic* pRemoteCharPairDisplay = nullptr;

BLEScan* pBLEScan = nullptr;
bool deviceFound = false;
BLEAdvertisedDevice* foundDevice = nullptr;

// ESP-NOW verification variables
volatile bool pongReceived = false;
volatile bool initialSyncReceived = false;
volatile uint16_t lastPongSequence = 0;

// Cached initial sync data from flow meter
char cachedBeerName[32] = "";
char tapName[32] = "";
float cachedKegVolume = 0;
float cachedRemainingVolume = 0;
uint32_t cachedPourCount = 0;
float cachedLastPour = 0;
uint8_t cachedThemeColor = THEME_BLUE;
bool cachedKegActive = true;
bool useMetric = true;  // false = imperial (US gal/fl oz)

// ESP-NOW state flags (set in callbacks, processed in loop)
volatile bool pourActive = false;
volatile bool kegConfigReceived = false;
volatile bool pourCompleteReceived = false;
volatile unsigned long lastPourDataTime = 0;
volatile unsigned long lastHeardMillis = 0;

// ============================================================================
// DISPLAY AND UI VARIABLES
// ============================================================================
uint8_t currentTheme = THEME_BLUE;

bool pendingScreenChange = false;
lv_obj_t* nextScreen = NULL;
unsigned long screenChangeTime = 0;

bool pourInProgress = false;

unsigned long lastTouchTime = 0;
bool screenDimmed = false;
bool screenOff = false;
const unsigned long DIM_TIMEOUT = 30000;
const unsigned long SLEEP_TIMEOUT = 60000;
const int DIM_BRIGHTNESS = 20;
const int NORMAL_BRIGHTNESS = 100;
bool alwaysOnDisplay = false;

unsigned long lastActivityTime = 0;
bool systemActive = false;

// ============================================================================
// NVS STORAGE KEYS
// ============================================================================
Preferences preferences;
const char* BEER_NAME_KEY = "beerName";
const char* THEME_KEY = "theme";
const char* ALWAYS_ON_KEY = "alwaysOn";
const char* KEG_VOLUME_KEY = "kegVol";
const char* TOTAL_FLOW_KEY = "totalFlow";
const char* POUR_COUNT_KEY = "pourCount";
const char* LAST_POUR_KEY = "lastPour";
const char* KEG_ACTIVE_KEY = "kegActive";

// ============================================================================
// THEME COLOR DEFINITIONS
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
  { 0xFFC107, 0xFF8F00, 0xFFC107, 0x000000, "Amber" },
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
void setupPowerManagement();
void updateActivity();
void loadBeerNameFromNVS();
void saveBeerNameToNVS();
void loadAlwaysOnFromNVS();
void saveAlwaysOnToNVS();
void saveKegDataToNVS();
void loadKegDataFromNVS();
void checkScreenTimeout();
void dimScreen();
void turnOffScreen();
void wakeUpScreen();
bool touchAvailable();
void global_event_handler(lv_event_t* e);
void applyTheme(uint8_t themeId);
const char* getThemeName(uint8_t themeId);
void updateDisplays();
void requestSafeScreenChange(lv_obj_t* screen);
void processSafeScreenChange();
void setupCustomEventHandlers();
void showLoadingScreen(const char* statusText);
void updateLoadingStatus(const char* statusText);
void delayWithLVGL(unsigned long ms);
void printBootInfo();
void printMacAddress(uint8_t* mac);
uint8_t calculateChecksum(uint8_t* data, size_t len);
void onESPNowDataReceived(const esp_now_recv_info_t *recv_info, const uint8_t *data, int len);
void onESPNowDataSent(const uint8_t *mac, esp_now_send_status_t status);
bool connectToFlowMeter(BLEAdvertisedDevice* device);
bool performPairing();
void startPairing();
void applySyncDataToUI();
void setupESPNow();
void unpairFlowMeter();
void onSyncWithFlowMeterClicked(lv_event_t* e);
void onUnpairButtonClicked(lv_event_t* e);
bool requestSyncFromFlowMeter();
lv_obj_t* getDefaultScreen();

// ============================================================================
// UTILITY FUNCTIONS
// ============================================================================
void printMacAddress(uint8_t* mac) {
  for (int i = 0; i < 6; i++) {
    if (mac[i] < 0x10) Serial.print("0");
    Serial.print(mac[i], HEX);
    if (i < 5) Serial.print(":");
  }
  Serial.println();
}

uint8_t calculateChecksum(uint8_t* data, size_t len) {
  uint8_t checksum = 0;
  for (size_t i = 0; i < len - 1; i++) {
    checksum ^= data[i];
  }
  return checksum;
}

// ============================================================================
// HELPER FUNCTIONS
// ============================================================================
void showLoadingScreen(const char* statusText) {
  Serial.print("Showing loading screen: ");
  Serial.println(statusText);

  lv_refr_now(NULL);
  delay(20);
  lv_scr_load(ui_LoadingScreen);
  lv_refr_now(NULL);
  delay(20);

  if (ui_LoadingStatus != NULL) {
    lv_label_set_text(ui_LoadingStatus, statusText);
  }

  for (int i = 0; i < 3; i++) {
    Lvgl_Loop();
    delay(30);
  }
}

void updateLoadingStatus(const char* statusText) {
  Serial.print("Updating loading status: ");
  Serial.println(statusText);

  if (ui_LoadingStatus != NULL) {
    lv_label_set_text(ui_LoadingStatus, statusText);
  }

  for (int i = 0; i < 2; i++) {
    Lvgl_Loop();
    delay(30);
  }
}

void delayWithLVGL(unsigned long ms) {
  unsigned long start = millis();
  while (millis() - start < ms) {
    Lvgl_Loop();
    delay(5);
  }
}

// ============================================================================
// ESP-NOW CALLBACKS
// ============================================================================
void onESPNowDataReceived(const esp_now_recv_info_t *recv_info, const uint8_t *data, int len) {
  if (len < 1) return;

  uint8_t packetType = data[0];

  // Only log non-pour packets (pour data comes at 10Hz and causes garbled output)
  if (packetType != ESPNOW_PACKET_POUR_DATA) {
    Serial.print("\n[ESP-NOW] Received packet type 0x");
    Serial.print(packetType, HEX);
    Serial.print(" (");
    Serial.print(len);
    Serial.println(" bytes)");
  }

  switch (packetType) {
    case ESPNOW_PACKET_PING:
      {
        if (len >= (int)sizeof(ESPNowPingPacket)) {
          ESPNowPingPacket* ping = (ESPNowPingPacket*)data;

          Serial.print("  PING sequence: ");
          Serial.println(ping->sequence);

          ESPNowPongPacket pong;
          pong.packet_type = ESPNOW_PACKET_PONG;
          pong.timestamp = ping->timestamp;
          pong.sequence = ping->sequence;

          uint8_t* bytes = (uint8_t*)&pong;
          pong.checksum = calculateChecksum(bytes, sizeof(pong));

          esp_err_t result = esp_now_send(flowMeterMac, bytes, sizeof(pong));
          Serial.print("  PONG sent, result: ");
          Serial.println(result == ESP_OK ? "OK" : "FAILED");
        }
      }
      break;

    case ESPNOW_PACKET_PONG:
      {
        if (len >= (int)sizeof(ESPNowPongPacket)) {
          ESPNowPongPacket* pong = (ESPNowPongPacket*)data;

          Serial.print("  PONG received! Sequence: ");
          Serial.print(pong->sequence);
          Serial.print(", RTT: ");
          Serial.print(millis() - pong->timestamp);
          Serial.println(" ms");

          lastPongSequence = pong->sequence;
          pongReceived = true;
        }
      }
      break;

    case ESPNOW_PACKET_POUR_DATA:
      {
        if (len >= (int)sizeof(ESPNowPourDataPacket)) {
          ESPNowPourDataPacket* pourData = (ESPNowPourDataPacket*)data;

          uint8_t calcChecksum = calculateChecksum((uint8_t*)data, len);
          if (calcChecksum == pourData->checksum) {
            currentPourVolume = pourData->current_pour_ml;
            flowRate = pourData->flow_rate_ml_s;
            totalFlowVolume = pourData->total_volume_ml;
            lastPourDataTime = millis();
            lastHeardMillis = lastPourDataTime;
            pourActive = true;
            // Minimal logging to avoid garbled output (callback runs in WiFi task)
          } else {
            Serial.println("[ESP-NOW] Pour data checksum error");
          }
        }
      }
      break;

    case ESPNOW_PACKET_POUR_COMPLETE:
      {
        if (len >= (int)sizeof(ESPNowPourCompletePacket)) {
          ESPNowPourCompletePacket* pkt = (ESPNowPourCompletePacket*)data;

          uint8_t calcChecksum = calculateChecksum((uint8_t*)data, len);
          if (calcChecksum == pkt->checksum) {
            cachedRemainingVolume = pkt->remaining_volume_ml;
            cachedLastPour = pkt->last_pour_ml;
            cachedPourCount = pkt->pour_count;
            lastHeardMillis = millis();
            pourActive = false;
            pourCompleteReceived = true;

            Serial.println("\n========== POUR COMPLETE ==========");
            Serial.print("  Remaining: ");
            Serial.print(pkt->remaining_volume_ml);
            Serial.println(" ml");
            Serial.print("  Last Pour: ");
            Serial.print(pkt->last_pour_ml);
            Serial.println(" ml");
            Serial.print("  Pour Count: ");
            Serial.println(pkt->pour_count);
            Serial.println("====================================");
          } else {
            Serial.println("  [ERROR] Checksum mismatch!");
          }
        }
      }
      break;

    case ESPNOW_PACKET_INITIAL_SYNC:
      {
        if (len >= (int)sizeof(ESPNowInitialSyncPacket)) {
          ESPNowInitialSyncPacket* sync = (ESPNowInitialSyncPacket*)data;

          uint8_t calcChecksum = calculateChecksum((uint8_t*)data, len);
          if (calcChecksum == sync->checksum) {
            strncpy(cachedBeerName, sync->beer_name, 31);
            cachedBeerName[31] = '\0';
            strncpy(tapName, sync->tap_name, 31);
            tapName[31] = '\0';
            cachedKegVolume = sync->keg_volume_liters;
            cachedRemainingVolume = sync->remaining_volume_ml;
            cachedPourCount = sync->pour_count;
            cachedThemeColor = sync->theme_color;
            cachedKegActive = (sync->keg_active != 0);
            useMetric = (sync->units_pref == 0);
            lastHeardMillis = millis();

            initialSyncReceived = true;

            Serial.println("\n========== INITIAL SYNC RECEIVED ==========");
            Serial.print("  Beer: ");
            Serial.println(sync->beer_name);
            Serial.print("  Tap: ");
            Serial.println(sync->tap_name);
            Serial.print("  Keg Size: ");
            Serial.print(sync->keg_volume_liters);
            Serial.println(" L");
            Serial.print("  Remaining: ");
            Serial.print(sync->remaining_volume_ml);
            Serial.println(" ml");
            Serial.print("  Pour Count: ");
            Serial.println(sync->pour_count);
            Serial.print("  Theme: ");
            Serial.println(sync->theme_color);
            Serial.print("  Keg Active: ");
            Serial.println(sync->keg_active ? "Yes" : "No");
            Serial.print("  Units: ");
            Serial.println(useMetric ? "metric" : "imperial");
            Serial.println("============================================");
          } else {
            Serial.println("  [ERROR] Checksum mismatch!");
          }
        }
      }
      break;

    case ESPNOW_PACKET_KEG_CONFIG:
      {
        if (len >= (int)sizeof(ESPNowKegConfigPacket)) {
          ESPNowKegConfigPacket* config = (ESPNowKegConfigPacket*)data;

          uint8_t calcChecksum = calculateChecksum((uint8_t*)data, len);
          if (calcChecksum == config->checksum) {
            strncpy(cachedBeerName, config->beer_name, 31);
            cachedBeerName[31] = '\0';
            strncpy(tapName, config->tap_name, 31);
            tapName[31] = '\0';
            cachedKegVolume = config->keg_volume_liters;
            cachedRemainingVolume = config->remaining_volume_ml;
            cachedPourCount = config->pour_count;
            cachedThemeColor = config->theme_color;
            cachedKegActive = (config->keg_active != 0);
            useMetric = (config->units_pref == 0);
            lastHeardMillis = millis();

            kegConfigReceived = true;

            Serial.println("\n========== KEG CONFIG UPDATE ==========");
            Serial.print("  Beer: ");
            Serial.println(config->beer_name);
            Serial.print("  Tap: ");
            Serial.println(config->tap_name);
            Serial.print("  Keg Size: ");
            Serial.print(config->keg_volume_liters);
            Serial.println(" L");
            Serial.print("  Remaining: ");
            Serial.print(config->remaining_volume_ml);
            Serial.println(" ml");
            Serial.print("  Pour Count: ");
            Serial.println(config->pour_count);
            Serial.print("  Theme: ");
            Serial.println(config->theme_color);
            Serial.print("  Keg Active: ");
            Serial.println(config->keg_active ? "Yes" : "No");
            Serial.print("  Units: ");
            Serial.println(useMetric ? "metric" : "imperial");
            Serial.println("========================================");
          } else {
            Serial.println("  [ERROR] Checksum mismatch!");
          }
        }
      }
      break;

    default:
      Serial.print("  [WARNING] Unknown packet type: 0x");
      Serial.println(packetType, HEX);
      break;
  }
}

void onESPNowDataSent(const uint8_t *mac, esp_now_send_status_t status) {
  // Optional: uncomment to see send status
  // Serial.print("[ESP-NOW] Send Status: ");
  // Serial.println(status == ESP_NOW_SEND_SUCCESS ? "Success" : "Fail");
}

// ============================================================================
// APPLY SYNC DATA TO UI (called from loop context, safe for LVGL)
// ============================================================================
void applySyncDataToUI() {
  // Update display variables from cached data
  strncpy(beerName, cachedBeerName, sizeof(beerName) - 1);
  beerName[sizeof(beerName) - 1] = '\0';
  kegVolume = cachedKegVolume;
  totalFlowVolume = (cachedKegVolume * 1000.0) - cachedRemainingVolume;
  if (totalFlowVolume < 0) totalFlowVolume = 0;
  pourTotal = cachedPourCount;
  kegActive = cachedKegActive;

  // Update beer name label
  if (ui_BeerName != NULL) {
    lv_label_set_text(ui_BeerName, beerName);
  }

  // Update sync status with tap name
  if (ui_syncStatus != NULL) {
    char statusBuf[64];
    snprintf(statusBuf, sizeof(statusBuf), tapName);
    lv_label_set_text(ui_syncStatus, statusBuf);
  }

  // Update button label to "Unpair"
  if (ui_Label16 != NULL) {
    lv_label_set_text(ui_Label16, "Unpair");
  }

  // Apply theme if different
  if (cachedThemeColor != currentTheme && cachedThemeColor < 23) {
    applyTheme(cachedThemeColor);
    preferences.putUChar(THEME_KEY, currentTheme);
  }

  // Save beer name, tap name, and keg data to NVS
  saveBeerNameToNVS();
  preferences.putString("tapName", tapName);
  saveKegDataToNVS();

  // Update all displays
  updateDisplays();

  // Navigate to appropriate screen based on kegActive state
  lv_obj_t* targetScreen = getDefaultScreen();
  lv_obj_t* currentScreen = lv_scr_act();
  // Only auto-navigate if we're on HomeScreen or NoKegScreen (not during pour/settings)
  if (currentScreen == ui_HomeScreen || currentScreen == ui_NoKegScreen || currentScreen == ui_LoadingScreen) {
    if (currentScreen != targetScreen) {
      Serial.printf("kegActive changed - navigating to %s\n", kegActive ? "HomeScreen" : "NoKegScreen");
      requestSafeScreenChange(targetScreen);
    }
  }

  Serial.println("Sync data applied to UI");
}

// ============================================================================
// UNPAIR FLOW METER
// ============================================================================
void unpairFlowMeter() {
  Serial.println("Unpairing from flow meter...");

  // Send unpair notification to flow meter before removing peer
  if (paired) {
    ESPNowSyncRequestPacket unpairPkt;
    unpairPkt.packet_type = ESPNOW_PACKET_UNPAIR;
    unpairPkt.timestamp = millis();

    uint8_t* bytes = (uint8_t*)&unpairPkt;
    unpairPkt.checksum = calculateChecksum(bytes, sizeof(unpairPkt));

    esp_err_t result = esp_now_send(flowMeterMac, bytes, sizeof(unpairPkt));
    if (result == ESP_OK) {
      Serial.println("Unpair notification sent to flow meter");
      delay(100);  // Allow transmission to complete
    } else {
      Serial.println("Warning: Failed to send unpair notification to flow meter");
    }
  }

  esp_now_del_peer(flowMeterMac);
  memset(flowMeterMac, 0, 6);
  paired = false;
  memset(tapName, 0, sizeof(tapName));
  lastHeardMillis = 0;

  // Clear NVS pairing data
  Preferences prefs;
  prefs.begin("pairing", false);
  prefs.clear();
  prefs.end();

  // Update UI
  if (ui_syncStatus != NULL) lv_label_set_text(ui_syncStatus, "Not connected");
  if (ui_Label16 != NULL) lv_label_set_text(ui_Label16, "Sync");
  if (ui_LastHeard != NULL) lv_label_set_text(ui_LastHeard, "N/A");

  // Navigate to SyncScreen
  requestSafeScreenChange(ui_SyncScreen);

  Serial.println("Unpaired successfully");
}

// ============================================================================
// REQUEST SYNC FROM FLOW METER (boot sync)
// ============================================================================
bool requestSyncFromFlowMeter() {
  if (!paired) return false;

  Serial.println("[BOOT SYNC] Requesting sync from flow meter...");

  // Reset the initialSyncReceived flag so we can detect fresh data
  initialSyncReceived = false;

  // Send sync request packet
  ESPNowSyncRequestPacket req;
  req.packet_type = ESPNOW_PACKET_SYNC_REQUEST;
  req.timestamp = millis();

  uint8_t* bytes = (uint8_t*)&req;
  req.checksum = calculateChecksum(bytes, sizeof(req));

  esp_err_t result = esp_now_send(flowMeterMac, bytes, sizeof(req));
  if (result != ESP_OK) {
    Serial.println("[BOOT SYNC] Failed to send sync request");
    return false;
  }

  Serial.println("[BOOT SYNC] Sync request sent, waiting for response...");

  // Wait for initial sync response (up to 5 seconds, keep UI responsive)
  const unsigned long SYNC_TIMEOUT = 5000;
  unsigned long syncStart = millis();

  while (!initialSyncReceived && (millis() - syncStart < SYNC_TIMEOUT)) {
    Lvgl_Loop();
    delay(10);
  }

  if (initialSyncReceived) {
    Serial.println("[BOOT SYNC] Sync data received from flow meter!");
    applySyncDataToUI();
    return true;
  }

  Serial.println("[BOOT SYNC] Sync timeout - flow meter may be offline");
  return false;
}

// ============================================================================
// BLE FUNCTIONS FOR PAIRING
// ============================================================================
class MyClientCallback : public BLEClientCallbacks {
  void onConnect(BLEClient* pclient) {
    Serial.println("[BLE] Connected to flow meter");
  }

  void onDisconnect(BLEClient* pclient) {
    Serial.println("[BLE] Disconnected from flow meter");
    pairing = false;
  }
};

bool connectToFlowMeter(BLEAdvertisedDevice* device) {
  Serial.println("\n[BLE] Connecting to flow meter...");
  updateLoadingStatus("Connecting to flow meter...");
  delayWithLVGL(100);

  pClient = BLEDevice::createClient();
  pClient->setClientCallbacks(new MyClientCallback());

  if (!pClient->connect(device)) {
    Serial.println("[BLE] Connection failed");
    return false;
  }

  Serial.println("[BLE] Connected!");

  // Get service
  BLERemoteService* pRemoteService = pClient->getService(WIFI_SERVICE_UUID);
  if (pRemoteService == nullptr) {
    Serial.println("[BLE] Service not found");
    pClient->disconnect();
    return false;
  }

  // Get characteristics
  pRemoteCharPairInfo = pRemoteService->getCharacteristic(PAIR_INFO_UUID);
  pRemoteCharPairDisplay = pRemoteService->getCharacteristic(PAIR_DISPLAY_UUID);

  if (pRemoteCharPairInfo == nullptr || pRemoteCharPairDisplay == nullptr) {
    Serial.println("[BLE] Characteristics not found");
    pClient->disconnect();
    return false;
  }

  Serial.println("[BLE] Service and characteristics found");
  return true;
}

bool performPairing() {
  Serial.println("\n========================================");
  Serial.println("   STARTING PAIRING PROCESS");
  Serial.println("========================================");

  // Read flow meter info
  updateLoadingStatus("Reading flow meter info...");
  delayWithLVGL(100);

  Serial.println("\n[PAIRING] Reading flow meter info...");
  String valueStr = pRemoteCharPairInfo->readValue();

  if (valueStr.length() < sizeof(FlowMeterPairInfo)) {
    Serial.println("[PAIRING] Invalid flow meter info");
    Serial.print("  Expected: ");
    Serial.print(sizeof(FlowMeterPairInfo));
    Serial.print(" bytes, Got: ");
    Serial.println(valueStr.length());
    return false;
  }

  FlowMeterPairInfo fmInfoData;
  memcpy(&fmInfoData, valueStr.c_str(), sizeof(FlowMeterPairInfo));
  FlowMeterPairInfo* fmInfo = &fmInfoData;

  Serial.println("\n--- Flow Meter Info ---");
  Serial.print("  MAC: ");
  memcpy(flowMeterMac, fmInfo->wifi_mac, 6);
  printMacAddress(flowMeterMac);
  Serial.print("  Channel: ");
  flowMeterChannel = fmInfo->wifi_channel;
  Serial.println(flowMeterChannel);
  Serial.print("  Device ID: ");
  Serial.println(fmInfo->device_id);
  Serial.print("  Firmware: ");
  Serial.println(fmInfo->firmware_version);

  // Send display info
  updateLoadingStatus("Exchanging pairing info...");
  delayWithLVGL(100);

  Serial.println("\n[PAIRING] Sending display info...");

  DisplayPairInfo dispInfo = {};
  memcpy(dispInfo.wifi_mac, myMac, 6);
  strcpy(dispInfo.device_name, "SmartTap-Disp");

  pRemoteCharPairDisplay->writeValue((uint8_t*)&dispInfo, sizeof(dispInfo), true);
  Serial.println("[PAIRING] Write completed!");

  // Disconnect BLE
  delay(500);
  pClient->disconnect();

  // Re-initialize ESP-NOW after BLE
  updateLoadingStatus("Initializing connection...");
  delayWithLVGL(100);

  Serial.println("\n[ESP-NOW] Re-initializing ESP-NOW after BLE...");

  esp_now_deinit();
  delay(100);

  Serial.print("[WIFI] Setting channel to ");
  Serial.println(flowMeterChannel);
  WiFi.mode(WIFI_STA);
  esp_wifi_set_channel(flowMeterChannel, WIFI_SECOND_CHAN_NONE);

  if (esp_now_init() != ESP_OK) {
    Serial.println("[ESP-NOW] ERROR: Re-init failed!");
    return false;
  }

  esp_now_register_recv_cb(onESPNowDataReceived);
  esp_now_register_send_cb(onESPNowDataSent);
  Serial.println("[ESP-NOW] Re-initialized and callbacks registered");

  // Add flow meter as ESP-NOW peer
  Serial.println("[ESP-NOW] Adding flow meter as peer...");

  esp_now_peer_info_t peerInfo = {};
  memcpy(peerInfo.peer_addr, flowMeterMac, 6);
  peerInfo.channel = flowMeterChannel;
  peerInfo.encrypt = false;
  peerInfo.ifidx = WIFI_IF_STA;

  esp_err_t result = esp_now_add_peer(&peerInfo);

  if (result != ESP_OK) {
    Serial.print("[ESP-NOW] Failed to add peer: ");
    Serial.println(result);
    return false;
  }

  Serial.println("[ESP-NOW] Peer added successfully!");

  // Verify connection with PING/PONG
  updateLoadingStatus("Verifying connection...");
  delayWithLVGL(100);

  Serial.println("\n[VERIFY] Sending PING to flow meter...");

  const int MAX_PING_RETRIES = 5;
  const unsigned long PING_TIMEOUT = 2000;

  pongReceived = false;
  initialSyncReceived = false;

  bool connectionVerified = false;

  for (int attempt = 1; attempt <= MAX_PING_RETRIES && !connectionVerified; attempt++) {
    Serial.print("[VERIFY] PING attempt ");
    Serial.print(attempt);
    Serial.print("/");
    Serial.println(MAX_PING_RETRIES);

    char statusBuf[32];
    snprintf(statusBuf, sizeof(statusBuf), "Verifying... (%d/%d)", attempt, MAX_PING_RETRIES);
    updateLoadingStatus(statusBuf);

    ESPNowPingPacket ping;
    ping.packet_type = ESPNOW_PACKET_PING;
    ping.timestamp = millis();
    ping.sequence = attempt;

    uint8_t* bytes = (uint8_t*)&ping;
    ping.checksum = calculateChecksum(bytes, sizeof(ping));

    pongReceived = false;
    esp_err_t sendResult = esp_now_send(flowMeterMac, bytes, sizeof(ping));

    if (sendResult != ESP_OK) {
      Serial.println("[VERIFY] PING send failed");
      delayWithLVGL(500);
      continue;
    }

    // Wait for PONG response (keep UI responsive)
    unsigned long pingStart = millis();
    while (!pongReceived && (millis() - pingStart < PING_TIMEOUT)) {
      Lvgl_Loop();
      delay(10);
    }

    if (pongReceived) {
      Serial.println("[VERIFY] PONG received - connection verified!");
      connectionVerified = true;
    } else {
      Serial.println("[VERIFY] PING timeout");
    }
  }

  if (!connectionVerified) {
    Serial.println("\n========================================");
    Serial.println("   PAIRING FAILED");
    Serial.println("========================================");
    Serial.println("Could not verify ESP-NOW connection");

    esp_now_del_peer(flowMeterMac);
    return false;
  }

  // Wait for initial sync data
  updateLoadingStatus("Waiting for sync data...");
  delayWithLVGL(100);

  Serial.println("\n[VERIFY] Waiting for initial sync data...");

  const unsigned long SYNC_TIMEOUT = 5000;
  unsigned long syncStart = millis();

  while (!initialSyncReceived && (millis() - syncStart < SYNC_TIMEOUT)) {
    Lvgl_Loop();
    delay(10);
  }

  if (!initialSyncReceived) {
    Serial.println("[VERIFY] WARNING: Initial sync not received (timeout)");
    Serial.println("         Connection verified but no keg data received");
    Serial.println("         Data will sync when available");
  } else {
    Serial.println("[VERIFY] Initial sync data received!");
  }

  // Save pairing to NVS
  Preferences prefs;
  prefs.begin("pairing", false);
  prefs.putBool("paired", true);
  prefs.putBytes("fm_mac", flowMeterMac, 6);
  prefs.putUChar("fm_channel", flowMeterChannel);
  prefs.end();

  paired = true;

  Serial.println("\n========================================");
  Serial.println("   PAIRING SUCCESSFUL!");
  Serial.println("========================================");

  if (initialSyncReceived) {
    Serial.println("Flow meter data:");
    Serial.print("  Beer: ");
    Serial.println(cachedBeerName);
    Serial.print("  Tap: ");
    Serial.println(tapName);
    Serial.print("  Keg Volume: ");
    Serial.print(cachedKegVolume);
    Serial.println(" L");
    Serial.print("  Remaining: ");
    Serial.print(cachedRemainingVolume);
    Serial.println(" ml");
    Serial.print("  Pour Count: ");
    Serial.println(cachedPourCount);
  }

  Serial.println("\nWaiting for pour data from flow meter...\n");

  return true;
}

class MyScanCallback : public BLEAdvertisedDeviceCallbacks {
  void onResult(BLEAdvertisedDevice advertisedDevice) {
    Serial.print("[BLE] Found: '");
    Serial.print(advertisedDevice.getName().c_str());
    Serial.print("' Addr: ");
    Serial.print(advertisedDevice.getAddress().toString().c_str());

    if (advertisedDevice.haveServiceUUID()) {
      Serial.print(" UUID: ");
      Serial.print(advertisedDevice.getServiceUUID().toString().c_str());
    }
    Serial.println();

    String deviceName = advertisedDevice.getName().c_str();
    if (deviceName.startsWith("SmartTap_")) {
      Serial.println("\n[BLE] *** SmartTap Flow Meter Found! ***");
      Serial.print("       Name: ");
      Serial.println(deviceName);
      Serial.print("       Address: ");
      Serial.println(advertisedDevice.getAddress().toString().c_str());
      BLEDevice::getScan()->stop();
      deviceFound = true;
      foundDevice = new BLEAdvertisedDevice(advertisedDevice);
      return;
    }
  }
};

void startPairing() {
  if (pairing) {
    Serial.println("Already pairing...");
    return;
  }

  Serial.println("\n========================================");
  Serial.println("   SCANNING FOR FLOW METER");
  Serial.println("========================================");

  showLoadingScreen("Scanning for flow meter...");
  delayWithLVGL(300);

  pairing = true;
  deviceFound = false;

  pBLEScan = BLEDevice::getScan();
  pBLEScan->setAdvertisedDeviceCallbacks(new MyScanCallback());
  pBLEScan->setActiveScan(true);
  pBLEScan->setInterval(100);
  pBLEScan->setWindow(99);

  // Start scan - blocking for 30 seconds
  BLEScanResults* results = pBLEScan->start(30, false);

  // If scan completed without finding device
  if (!deviceFound) {
    Serial.println("\n[BLE] Scan complete - flow meter not found");
    updateLoadingStatus("Flow meter not found");
    delayWithLVGL(2000);
    requestSafeScreenChange(getDefaultScreen());
    pairing = false;
  }
  // If deviceFound == true, processing happens in loop()
}

// ============================================================================
// ESP-NOW SETUP (init + restore pairing)
// ============================================================================
void setupESPNow() {
  // Get MAC address
  WiFi.mode(WIFI_STA);
  esp_read_mac(myMac, ESP_MAC_WIFI_STA);
  Serial.print("My MAC Address: ");
  printMacAddress(myMac);

  // Initialize BLE
  Serial.println("Initializing BLE...");
  BLEDevice::init("DISPLAY_DEVICE");

  // Initialize ESP-NOW
  Serial.println("Initializing ESP-NOW...");
  if (esp_now_init() != ESP_OK) {
    Serial.println("ERROR: ESP-NOW init failed");
    return;
  }

  esp_now_register_recv_cb(onESPNowDataReceived);
  esp_now_register_send_cb(onESPNowDataSent);

  // Load pairing from NVS
  Preferences prefs;
  prefs.begin("pairing", true);
  paired = prefs.getBool("paired", false);

  if (paired) {
    size_t len = prefs.getBytes("fm_mac", flowMeterMac, 6);
    flowMeterChannel = prefs.getUChar("fm_channel", 1);
    prefs.end();

    if (len == 6) {
      Serial.println("\n--- Pairing Found in NVS ---");
      Serial.print("Flow Meter MAC: ");
      printMacAddress(flowMeterMac);
      Serial.print("Channel: ");
      Serial.println(flowMeterChannel);

      // Restore WiFi channel
      esp_wifi_set_channel(flowMeterChannel, WIFI_SECOND_CHAN_NONE);

      // Restore ESP-NOW peer
      esp_now_peer_info_t peerInfo = {};
      memcpy(peerInfo.peer_addr, flowMeterMac, 6);
      peerInfo.channel = flowMeterChannel;
      peerInfo.encrypt = false;
      peerInfo.ifidx = WIFI_IF_STA;

      if (esp_now_add_peer(&peerInfo) == ESP_OK) {
        Serial.println("Peer restored successfully");
        Serial.println("Waiting for data from flow meter...");
      } else {
        Serial.println("Failed to restore peer");
        paired = false;
      }
    } else {
      paired = false;
    }
  } else {
    prefs.end();
    Serial.println("Not paired - use Sync button to pair with flow meter");
  }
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

void loadAlwaysOnFromNVS() {
  if (preferences.isKey(ALWAYS_ON_KEY)) {
    alwaysOnDisplay = preferences.getBool(ALWAYS_ON_KEY, false);
    Serial.print("Loaded Always On Display from NVS: ");
    Serial.println(alwaysOnDisplay ? "ON" : "OFF");
  } else {
    alwaysOnDisplay = false;
    Serial.println("No saved Always On Display setting, using default: OFF");
  }
}

void saveAlwaysOnToNVS() {
  preferences.putBool(ALWAYS_ON_KEY, alwaysOnDisplay);
  Serial.print("Always On Display saved to NVS: ");
  Serial.println(alwaysOnDisplay ? "ON" : "OFF");
}

void saveKegDataToNVS() {
  preferences.putFloat(KEG_VOLUME_KEY, kegVolume);
  preferences.putFloat(TOTAL_FLOW_KEY, totalFlowVolume);
  preferences.putUInt(POUR_COUNT_KEY, pourTotal);
  preferences.putFloat(LAST_POUR_KEY, lastPourVolume);
  preferences.putBool(KEG_ACTIVE_KEY, kegActive);
  Serial.println("Keg data saved to NVS");
}

void loadKegDataFromNVS() {
  if (preferences.isKey(KEG_VOLUME_KEY)) {
    kegVolume = preferences.getFloat(KEG_VOLUME_KEY, 19.0);
    totalFlowVolume = preferences.getFloat(TOTAL_FLOW_KEY, 0.0);
    pourTotal = preferences.getUInt(POUR_COUNT_KEY, 0);
    lastPourVolume = preferences.getFloat(LAST_POUR_KEY, 0.0);
    kegActive = preferences.getBool(KEG_ACTIVE_KEY, false);
    Serial.println("Keg data loaded from NVS:");
    Serial.printf("  Keg: %.1fL, Dispensed: %.0fml, Pours: %u, Last: %.0fml, Active: %s\n",
                  kegVolume, totalFlowVolume, pourTotal, lastPourVolume,
                  kegActive ? "Yes" : "No");
  } else {
    Serial.println("No saved keg data in NVS, using defaults");
  }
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

  Serial.print("Applying theme: ");
  Serial.println(themeDefinitions[themeId].name);

  ui_theme_set(themeId);
  currentTheme = themeId;
}

// ============================================================================
// DISPLAY FUNCTIONS
// ============================================================================
void updateDisplays() {
  char buffer[32];

  if (ui_FlowRate != NULL) {
    if (useMetric) {
      sprintf(buffer, "%.2f ml/s", flowRate);
    } else {
      sprintf(buffer, "%.2f fl oz/s", flowRate * 0.033814f);
    }
    lv_label_set_text(ui_FlowRate, buffer);
  }

  if (ui_TotalPoured != NULL) {
    if (useMetric) {
      sprintf(buffer, "%.2f L", totalFlowVolume / 1000.0f);
    } else {
      sprintf(buffer, "%.2f gal", (totalFlowVolume / 1000.0f) * 0.264172f);
    }
    lv_label_set_text(ui_TotalPoured, buffer);
  }

  if (ui_HomeScreenTotalPoured != NULL) {
    if (useMetric) {
      sprintf(buffer, "%.2f L", totalFlowVolume / 1000.0f);
    } else {
      sprintf(buffer, "%.2f gal", (totalFlowVolume / 1000.0f) * 0.264172f);
    }
    lv_label_set_text(ui_HomeScreenTotalPoured, buffer);
  }

  if (ui_FlowVolume != NULL) {
    if (useMetric) {
      sprintf(buffer, "%.0f ml", currentPourVolume);
    } else {
      sprintf(buffer, "%.1f fl oz", currentPourVolume * 0.033814f);
    }
    lv_label_set_text(ui_FlowVolume, buffer);
  }


  if (ui_TotalPours != NULL) {
    sprintf(buffer, "%u", pourTotal);
    lv_label_set_text(ui_TotalPours, buffer);
  }

  if (ui_TotalPours2 != NULL) {
    sprintf(buffer, "%u", pourTotal);
    lv_label_set_text(ui_TotalPours2, buffer);
  }

  float remainingVolume = kegVolume - (totalFlowVolume / 1000.0f);
  if (remainingVolume < 0) remainingVolume = 0;

  if (ui_HomeKegVolume != NULL) {
    if (useMetric) {
      sprintf(buffer, "%.1f L", remainingVolume);
    } else {
      sprintf(buffer, "%.2f gal", remainingVolume * 0.264172f);
    }
    lv_label_set_text(ui_HomeKegVolume, buffer);
  }

  int percentRemaining = (int)((remainingVolume / kegVolume) * 100);
  if (percentRemaining < 0) percentRemaining = 0;
  if (percentRemaining > 100) percentRemaining = 100;

  if (ui_Percentage != NULL) {
    sprintf(buffer, "%d %%", percentRemaining);
    lv_label_set_text(ui_Percentage, buffer);
  }

  if (ui_volumeBar != NULL) {
    lv_bar_set_value(ui_volumeBar, percentRemaining, LV_ANIM_OFF);
  }
}

void requestSafeScreenChange(lv_obj_t* screen) {
  if (screen != NULL) {
    nextScreen = screen;
    pendingScreenChange = true;
    screenChangeTime = millis();
    Serial.println("Screen change requested");
  }
}

void processSafeScreenChange() {
  if (pendingScreenChange && nextScreen != NULL) {
    if (millis() - screenChangeTime > 100) {
      Serial.println("Executing safe screen change");

      lv_refr_now(NULL);
      delay(20);
      lv_scr_load(nextScreen);
      lv_refr_now(NULL);
      delay(20);
      updateDisplays();

      pendingScreenChange = false;
      nextScreen = NULL;
    }
  }
}

// ============================================================================
// ENERGY MANAGEMENT FUNCTIONS
// ============================================================================
void updateActivity() {
  lastActivityTime = millis();
  systemActive = true;
  if (screenDimmed || screenOff) {
    wakeUpScreen();
  }
}

void checkScreenTimeout() {
  if (alwaysOnDisplay) {
    return;
  }

  unsigned long currentTime = millis();
  unsigned long timeSinceActivity = currentTime - lastActivityTime;

  if (!screenDimmed && !screenOff && timeSinceActivity > DIM_TIMEOUT) {
    dimScreen();
  }

  if (!screenOff && timeSinceActivity > SLEEP_TIMEOUT) {
    turnOffScreen();
  }
}

void dimScreen() {
  if (!screenDimmed && !screenOff) {
    Serial.println("Dimming screen for energy saving");
    Backlight_SetInstant(DIM_BRIGHTNESS);
    screenDimmed = true;
  }
}

void turnOffScreen() {
  if (!screenOff) {
    Serial.println("Turning off screen for energy saving");
    Backlight_SetInstant(0);
    screenOff = true;
    screenDimmed = false;
  }
}

void wakeUpScreen() {
  if (screenDimmed || screenOff) {
    Serial.println("Waking up screen");
    Backlight_FadeIn(NORMAL_BRIGHTNESS, 500);
    screenDimmed = false;
    screenOff = false;
    lastActivityTime = millis();
  }
}

bool touchAvailable() {
  lv_indev_t* indev = lv_indev_get_next(NULL);
  if (indev != NULL) {
    lv_indev_data_t data;
    _lv_indev_read(indev, &data);
    return (data.state == LV_INDEV_STATE_PRESSED);
  }
  return false;
}

// ============================================================================
// POWER MANAGEMENT
// ============================================================================
void setupPowerManagement() {
  esp_pm_config_esp32s3_t pm_config = {
    .max_freq_mhz = 240,
    .min_freq_mhz = 80,
    .light_sleep_enable = false
  };
  esp_pm_configure(&pm_config);
  Serial.println("Power management configured - CPU: 240MHz max");
}

// ============================================================================
// EVENT HANDLERS
// ============================================================================
void global_event_handler(lv_event_t* e) {
  lv_event_code_t code = lv_event_get_code(e);

  if (code == LV_EVENT_PRESSED || code == LV_EVENT_RELEASED ||
      code == LV_EVENT_CLICKED || code == LV_EVENT_GESTURE ||
      code == LV_EVENT_SCROLL || code == LV_EVENT_VALUE_CHANGED) {
    if (!screenOff && !screenDimmed) {
      updateActivity();
    }
  }
}

void onAlwaysOnDisplayChanged(lv_event_t* e) {
  lv_event_code_t event_code = lv_event_get_code(e);

  if (event_code == LV_EVENT_VALUE_CHANGED) {
    updateActivity();

    lv_obj_t* obj = lv_event_get_target(e);
    bool switchState = lv_obj_has_state(obj, LV_STATE_CHECKED);

    alwaysOnDisplay = switchState;
    saveAlwaysOnToNVS();

    if (alwaysOnDisplay) {
      Serial.println("Always On Display ENABLED - screen will stay on");
      if (screenDimmed || screenOff) {
        wakeUpScreen();
      }
    } else {
      Serial.println("Always On Display DISABLED - normal timeout will apply");
      lastActivityTime = millis();
    }
  }
}

// Sync with Flow Meter button handler (used for both buttons)
lv_obj_t* getDefaultScreen() {
  if (!paired) return ui_SyncScreen;
  if (!kegActive) return ui_NoKegScreen;
  return ui_HomeScreen;
}

void onSyncWithFlowMeterClicked(lv_event_t* e) {
  lv_event_code_t event_code = lv_event_get_code(e);

  if (event_code == LV_EVENT_CLICKED) {
    updateActivity();
    if (paired) {
      Serial.println("Unpair button pressed");
      unpairFlowMeter();
    } else {
      Serial.println("Sync with Flow Meter button pressed");
      startPairing();
    }
  }
}

void onUnpairButtonClicked(lv_event_t* e) {
  lv_event_code_t event_code = lv_event_get_code(e);

  if (event_code == LV_EVENT_CLICKED) {
    updateActivity();
    Serial.println("Unpair button pressed (NoKegScreen)");
    unpairFlowMeter();
  }
}

void setupCustomEventHandlers() {
  lv_obj_add_event_cb(ui_HomeScreen, global_event_handler, LV_EVENT_ALL, NULL);
  lv_obj_add_event_cb(ui_DetailsScreen, global_event_handler, LV_EVENT_ALL, NULL);
  lv_obj_add_event_cb(ui_SettingsSelectionScreen, global_event_handler, LV_EVENT_ALL, NULL);
  lv_obj_add_event_cb(ui_TapSettingsScreen, global_event_handler, LV_EVENT_ALL, NULL);
  lv_obj_add_event_cb(ui_SyncScreen, global_event_handler, LV_EVENT_ALL, NULL);
  lv_obj_add_event_cb(ui_NoKegScreen, global_event_handler, LV_EVENT_ALL, NULL);

  // Register unpair button handler on NoKegScreen
  if (ui_UnpairButton != NULL) {
    lv_obj_add_event_cb(ui_UnpairButton, onUnpairButtonClicked, LV_EVENT_CLICKED, NULL);
  }

  // Register sync button handlers (the auto-generated handlers are empty stubs)
  if (ui_SyncWithFlowMeter != NULL) {
    lv_obj_add_event_cb(ui_SyncWithFlowMeter, onSyncWithFlowMeterClicked, LV_EVENT_CLICKED, NULL);
  }
  if (ui_SyncWithFlowMeter2 != NULL) {
    lv_obj_add_event_cb(ui_SyncWithFlowMeter2, onSyncWithFlowMeterClicked, LV_EVENT_CLICKED, NULL);
  }

  // Register always-on display toggle handler
  if (ui_AlwaysOnDisplaySelector != NULL) {
    lv_obj_add_event_cb(ui_AlwaysOnDisplaySelector, onAlwaysOnDisplayChanged, LV_EVENT_VALUE_CHANGED, NULL);
  }

  Serial.println("Custom event handlers registered");
}

void printBootInfo() {
  Serial.println("SMARTTAP RECEIVER SCREEN BOOT COMPLETE");
  Serial.println("==========================================");
  Serial.println("Device: ESP32S3 Receiver Screen");
  Serial.print("MAC: ");
  printMacAddress(myMac);
  Serial.print("Beer: ");
  Serial.println(beerName);
  Serial.print("Theme: ");
  Serial.println(getThemeName(currentTheme));
  Serial.print("Always On Display: ");
  Serial.println(alwaysOnDisplay ? "ON" : "OFF");
  Serial.print("Paired: ");
  Serial.println(paired ? "YES" : "NO");
  if (paired) {
    Serial.print("Flow Meter MAC: ");
    printMacAddress(flowMeterMac);
    Serial.print("WiFi Channel: ");
    Serial.println(flowMeterChannel);
  }
  Serial.println("==========================================");
  Serial.println("");
}

// ============================================================================
// SETUP
// ============================================================================
void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("\n\n=====================================");
  Serial.println("SmartTap Receiver Screen V0.9");
  Serial.println("=====================================\n");

  setupPowerManagement();

  preferences.begin("smarttap", false);
  Serial.println("NVS storage initialised");

  loadBeerNameFromNVS();

  if (preferences.isKey(THEME_KEY)) {
    currentTheme = preferences.getUChar(THEME_KEY, THEME_BLUE);
    Serial.print("Loaded theme: ");
    Serial.print(currentTheme);
    Serial.print(" (");
    Serial.print(getThemeName(currentTheme));
    Serial.println(")");
  }

  loadAlwaysOnFromNVS();
  loadKegDataFromNVS();

  // Initialize ESP-NOW and BLE (before display so WiFi mode is set)
  setupESPNow();

  Backlight_Init_Off();
  LCD_Init();
  Lvgl_Init();
  ui_init();

  applyTheme(currentTheme);

  setupCustomEventHandlers();

  if (ui_AlwaysOnDisplaySelector != NULL) {
    if (alwaysOnDisplay) {
      lv_obj_add_state(ui_AlwaysOnDisplaySelector, LV_STATE_CHECKED);
    } else {
      lv_obj_clear_state(ui_AlwaysOnDisplaySelector, LV_STATE_CHECKED);
    }
    Serial.print("Always On Display switch initialised to: ");
    Serial.println(alwaysOnDisplay ? "ON" : "OFF");
  }

  if (ui_BeerName != NULL) {
    lv_label_set_text(ui_BeerName, beerName);
  }
  updateDisplays();

  // Restore paired state UI from NVS
  if (paired) {
    String savedTapName = preferences.getString("tapName", "");
    if (savedTapName.length() > 0) {
      savedTapName.toCharArray(tapName, sizeof(tapName));
    }
    if (ui_syncStatus != NULL) {
      char statusBuf[64];
      snprintf(statusBuf, sizeof(statusBuf),tapName);
      lv_label_set_text(ui_syncStatus, statusBuf);
    }
    if (ui_Label16 != NULL) {
      lv_label_set_text(ui_Label16, "Unpair");
    }
    Serial.print("Restored paired state - Tap: ");
    Serial.println(tapName);
  }

  Serial.print("UI initialised with theme: ");
  Serial.println(getThemeName(currentTheme));

  lastActivityTime = millis();
  systemActive = true;

  // If not paired, navigate to SyncScreen so user can pair
  if (!paired) {
    Serial.println("No flow meter paired - showing SyncScreen");
    lv_scr_load(ui_SyncScreen);
  } else {
    // Paired - show loading screen and request fresh data from flow meter
    showLoadingScreen("Syncing with flow meter...");
  }

  for (int i = 0; i < 10; i++) {
    Lvgl_Loop();
    delay(50);
  }

  Serial.println("All systems ready, fading in backlight...");
  Backlight_FadeIn(100, 1000);

  // If paired, request sync from flow meter now that display is visible
  if (paired) {
    bool syncSuccess = requestSyncFromFlowMeter();
    if (syncSuccess) {
      updateLoadingStatus("Sync complete!");
      delayWithLVGL(500);
    } else {
      updateLoadingStatus("Flow meter offline\nUsing saved data");
      delayWithLVGL(1500);
      updateDisplays();
    }
    lv_scr_load(getDefaultScreen());
  }

  printBootInfo();
}

// ============================================================================
// MAIN LOOP
// ============================================================================
void loop() {
  unsigned long currentMillis = millis();

  processSafeScreenChange();

  // Handle BLE scan completion and pairing
  if (deviceFound && foundDevice != nullptr) {
    Serial.println("\n[BLE] Processing found device...");
    updateLoadingStatus("Flow meter found!");
    delayWithLVGL(500);

    if (connectToFlowMeter(foundDevice)) {
      if (performPairing()) {
        // Pairing successful - apply sync data if received
        if (initialSyncReceived) {
          applySyncDataToUI();
          initialSyncReceived = false;
        }
        updateLoadingStatus("Connected!");
        delayWithLVGL(1000);
        requestSafeScreenChange(getDefaultScreen());
      } else {
        updateLoadingStatus("Pairing failed");
        delayWithLVGL(2000);
        requestSafeScreenChange(getDefaultScreen());
      }
    } else {
      updateLoadingStatus("Connection failed");
      delayWithLVGL(2000);
      requestSafeScreenChange(getDefaultScreen());
    }
    delete foundDevice;
    foundDevice = nullptr;
    deviceFound = false;
    pairing = false;
  }

  // Handle pour data - auto-navigate to DetailsScreen
  if (pourActive && !pourInProgress) {
    pourInProgress = true;
    updateActivity();
    requestSafeScreenChange(ui_DetailsScreen);
    Serial.println("Pour detected - switching to DetailsScreen");
  }

  // Update display during active pour and log periodically
  if (pourInProgress && pourActive) {
    updateDisplays();

    // Log pour data from main loop (not callback) to avoid garbled serial
    static unsigned long lastPourLog = 0;
    if (currentMillis - lastPourLog > 500) {
      Serial.print("[POUR] Vol: ");
      Serial.print(currentPourVolume, 1);
      Serial.print(" ml | Rate: ");
      Serial.print(flowRate, 1);
      Serial.print(" ml/s | Total: ");
      Serial.print(totalFlowVolume, 1);
      Serial.println(" ml");
      lastPourLog = currentMillis;
    }
  }

  // Handle initial sync data received outside of pairing (e.g. on reconnect)
  if (initialSyncReceived && !pairing) {
    applySyncDataToUI();
    initialSyncReceived = false;
  }

  // Handle keg config updates from flow meter (heartbeat sync)
  if (kegConfigReceived) {
    applySyncDataToUI();
    kegConfigReceived = false;
    Serial.println("Keg config update applied to UI");
  }

  // Handle pour complete from flow meter (primary pour end mechanism)
  if (pourCompleteReceived) {
    Serial.println("Pour complete received - returning to HomeScreen");
    lastPourVolume = cachedLastPour;
    pourTotal = cachedPourCount;
    totalFlowVolume = (kegVolume * 1000.0) - cachedRemainingVolume;
    if (totalFlowVolume < 0) totalFlowVolume = 0;
    currentPourVolume = 0.0;
    flowRate = 0.0;
    pourInProgress = false;
    pourActive = false;
    updateDisplays();
    saveKegDataToNVS();
    requestSafeScreenChange(getDefaultScreen());
    pourCompleteReceived = false;
  }

  // Fallback: detect pour end if POUR_COMPLETE packet is lost (no data for >30 seconds)
  // Uses millis() directly (not currentMillis) to avoid race condition with callback
  {
    unsigned long lastPour = lastPourDataTime;  // snapshot volatile
    unsigned long now = millis();
    if (pourInProgress && !pourCompleteReceived && lastPour > 0 && now > lastPour && (now - lastPour > 30000)) {
      Serial.println("Pour timeout fallback (30s) - returning to default screen");
      currentPourVolume = 0.0;
      flowRate = 0.0;
      pourInProgress = false;
      pourActive = false;
      lastPourDataTime = 0;
      updateDisplays();
      requestSafeScreenChange(getDefaultScreen());
    }
  }

  checkScreenTimeout();

  if ((screenOff || screenDimmed) && touchAvailable()) {
    Serial.println("Touch detected - waking up screen");
    Touch_interrupts = false;
    wakeUpScreen();
  }

  if (!screenOff) {
    Lvgl_Loop();

    static unsigned long lastDisplayUpdateTime = 0;
    if (currentMillis - lastDisplayUpdateTime > 1000) {
      updateDisplays();

      // Update LastHeard display
      if (ui_LastHeard != NULL && lastHeardMillis > 0 && paired) {
        unsigned long ago = (currentMillis - lastHeardMillis) / 1000;
        char buf[32];
        if (ago < 60) snprintf(buf, sizeof(buf), "%lus ago", ago);
        else if (ago < 3600) snprintf(buf, sizeof(buf), "%lum ago", ago / 60);
        else snprintf(buf, sizeof(buf), "%luh ago", ago / 3600);
        lv_label_set_text(ui_LastHeard, buf);
      }

      lastDisplayUpdateTime = currentMillis;
    }
  }

  delay(pourInProgress ? 10 : 20);
}
