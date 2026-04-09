// ============================================================================
// FIREBASE INTEGRATION - PRODUCTION VERSION WITH UPDATE HANDLING
// Smart reconnection strategy - no unnecessary keepalives
// Handles updateReceived flag from Flutter app
//
// OPTIMIZATION: Streams only /updateReceived flag (not entire tap data)
// This prevents unnecessary transfer of kegHistory and pourList arrays
// which can be hundreds of KB. Device fetches full config only when needed.
// ============================================================================
#include "FirebaseIntegration.h"
#include <WiFi.h>
#include <time.h>

#define ENABLE_USER_AUTH
#define ENABLE_DATABASE
#define ENABLE_ESP_SSLCLIENT

#include <FirebaseClient.h>

WiFiClient basic_client1;
WiFiClient basic_client2;

ESP_SSLClient ssl_client;
ESP_SSLClient stream_ssl_client;

using AsyncClient = AsyncClientClass;
AsyncClient aClient(ssl_client);
AsyncClient streamClient(stream_ssl_client);

UserAuth user_auth(API_KEY, SERVICE_ACCOUNT_EMAIL, SERVICE_ACCOUNT_PASSWORD, AUTH_TOKEN_EXPIRY);
FirebaseApp app;
RealtimeDatabase Database;

bool firebaseReady = false;
bool firebaseInitialized = false;
unsigned long lastFirebaseUpdate = 0;
unsigned long lastWriteActivity = 0;
const unsigned long FIREBASE_UPDATE_COOLDOWN = 1000;
const unsigned long CONNECTION_TIMEOUT = 40000;  // 40 seconds - reconnect if stale

String deviceUserId = "";
String tapId = "";
bool firebaseStreamActive = false;

// Update handling
bool updateReceivedFlag = false;
bool fillCommandReceivedFlag = false;     // Set when fill_start is detected
bool freeFlowCommandReceivedFlag = false; // Set when free_flow_start is detected
FirebaseUpdateCallback updateCallback = nullptr;

void authCallback(AsyncResult &aResult) {
  if (!aResult.isResult()) return;
  if (aResult.isEvent()) {
    Serial.printf("Auth: %s\n", aResult.appEvent().message().c_str());
  }
  if (aResult.isError()) {
    Serial.printf("Auth Error: %s\n", aResult.error().message().c_str());
  }
}

void writeCallback(AsyncResult &aResult) {
  if (!aResult.isResult()) return;
  if (aResult.isError()) {
    Serial.printf("Write Error: %s\n", aResult.error().message().c_str());
  }
  if (aResult.available()) {
    Serial.printf("Write Success\n");
  }
}

void streamCallback(AsyncResult &aResult) {
  if (!aResult.isResult()) return;
  if (aResult.isError()) {
    Serial.printf("Stream Error: %s\n", aResult.error().message().c_str());
    firebaseStreamActive = false;
    return;
  }
  if (aResult.available()) {
    RealtimeDatabaseResult &dbResult = aResult.to<RealtimeDatabaseResult>();
    if (dbResult.isStream()) {
      String eventType = String(dbResult.event().c_str());
      firebaseStreamActive = true;
      if (eventType == "keep-alive") {
        Serial.println("Stream healthy");
        return;
      }

      Serial.println("\nSTREAM UPDATE FROM FIREBASE");
      Serial.printf("Event: %s\n", dbResult.event().c_str());

      String dataStr = String(dbResult.to<const char *>());
      Serial.printf("Data: %s\n", dataStr.c_str());

      // Check for fill_start command
      // This means the app wants to start a keg fill session
      if (dataStr == "\"fill_start\"" || dataStr == "fill_start") {
        Serial.println("\nFILL COMMAND RECEIVED!");
        Serial.println("   Entering fill mode...");
        fillCommandReceivedFlag = true;

        // Trigger callback to process immediately
        if (updateCallback != nullptr) {
          updateCallback();
        }
      }
      // Check for free_flow_start command
      // This means the app wants to start a free flow session (no data saved)
      else if (dataStr == "\"free_flow_start\"" || dataStr == "free_flow_start") {
        Serial.println("\nFREE FLOW COMMAND RECEIVED!");
        Serial.println("   Entering free flow mode...");
        freeFlowCommandReceivedFlag = true;

        // Trigger callback to process immediately
        if (updateCallback != nullptr) {
          updateCallback();
        }
      }
      // Check for updateStatus = "pending" (config update request)
      // This means the app is waiting for confirmation
      else if (dataStr == "\"pending\"" || dataStr.indexOf("pending") >= 0) {
        Serial.println("\nUPDATE STATUS: PENDING DETECTED!");
        Serial.println("   App is waiting for confirmation...");
        Serial.println("   Triggering configuration update from Firebase...");
        updateReceivedFlag = true;

        // Trigger callback if registered
        if (updateCallback != nullptr) {
          updateCallback();
        }
      }
      // Also check for legacy updateReceived = true (backwards compatibility)
      else if (dataStr == "true" || dataStr.indexOf("true") >= 0) {
        Serial.println("\nLEGACY UPDATE RECEIVED FLAG DETECTED!");
        Serial.println("   Triggering configuration update from Firebase...");
        updateReceivedFlag = true;

        // Trigger callback if registered
        if (updateCallback != nullptr) {
          updateCallback();
        }
      }

      Serial.println();
    }
  }
}

String generateTapId() {
  String mac = WiFi.macAddress();
  mac.replace(":", "");
  String shortMac = mac.substring(mac.length() - 4);
  shortMac.toUpperCase();
  return shortMac;
}

String getISOTimestamp() {
  struct tm timeinfo;
  if (!getLocalTime(&timeinfo)) {
    // If NTP not synced, return epoch-based timestamp
    unsigned long epoch = millis() / 1000;
    char buffer[32];
    sprintf(buffer, "epoch-%lu", epoch);
    return String(buffer);
  }

  char buffer[25];
  strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &timeinfo);
  return String(buffer);
}

void ensureWriteConnectionAlive() {
  // Smart reconnection: Reconnect if >40 seconds since last write
  unsigned long timeSinceLastWrite = millis() - lastWriteActivity;

  if (timeSinceLastWrite > CONNECTION_TIMEOUT) {
    Serial.printf("Write connection stale (%lu sec), refreshing...\n", timeSinceLastWrite / 1000);

    // Close and reopen connection
    ssl_client.stop();

    // Use yield() and shorter delays to prevent watchdog timeout during BLE operations
    for (int i = 0; i < 10; i++) {
      yield();  // Feed watchdog and allow other tasks to run
      delay(10);
    }

    // Give app.loop() a chance to process reconnection
    for (int i = 0; i < 10; i++) {
      app.loop();
      yield();  // Feed watchdog between iterations
      delay(10);
    }

    // Update activity timestamp to prevent immediate re-trigger
    lastWriteActivity = millis();

    Serial.println("Write connection refreshed");
  }
}

bool initializeFirebase() {
  Serial.println("\nINITIALIZING FIREBASE");

  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("WiFi not connected");
    return false;
  }

  Serial.printf("WiFi: %s\n", WiFi.localIP().toString().c_str());

  tapId = generateTapId();
  Serial.printf("Tap ID: %s\n", tapId.c_str());

  // Initialize NTP for timestamps
  configTime(0, 0, "pool.ntp.org", "time.nist.gov");
  Serial.println("NTP sync initiated");

  ssl_client.setClient(&basic_client1);
  stream_ssl_client.setClient(&basic_client2);

  ssl_client.setInsecure();
  ssl_client.setBufferSizes(4096, 2048);

  stream_ssl_client.setInsecure();
  stream_ssl_client.setBufferSizes(4096, 2048);

  streamClient.setSSEFilters("get,put,patch,keep-alive,cancel,auth_revoked");

  Serial.printf("Authenticating: %s\n", SERVICE_ACCOUNT_EMAIL);

  initializeApp(aClient, app, getAuth(user_auth), authCallback, "auth");

  app.getApp<RealtimeDatabase>(Database);
  Database.url(DATABASE_URL);

  firebaseInitialized = true;

  Serial.println("Firebase initialization queued\n");
  return true;
}

String checkTapAssignment() {
  if (!firebaseReady) return "";
  String userPath = "/taps/" + tapId + "/userId";
  String userId = Database.get<String>(aClient, userPath.c_str());
  if (aClient.lastError().code() == 0 && userId.length() > 0 && userId != "null") {
    Serial.printf("Assigned to user: %s\n", userId.c_str());
    deviceUserId = userId;
    return userId;
  }
  return "";
}

bool sendInitialSyncToFirebase(const char* beerName, float kegVolume,
                                float kFactor, float totalPoured,
                                float remainingVolume, uint32_t pourCount,
                                float lastPour, uint8_t themeColor,
                                bool kegActiveState) {
  if (!firebaseReady) {
    Serial.println("Firebase not ready");
    return false;
  }

  Serial.println("\nINITIAL SYNC TO FIREBASE");

  // Ensure connection is alive before writing
  ensureWriteConnectionAlive();

  String path = "/taps/" + tapId;

  // NOTE: Heartbeat is handled independently by sendHeartbeatToFirebase()
  // Do NOT include heartbeat fields here to avoid overwriting heartbeat data
  object_t json, beerObj, kegObj, kFactorObj, totalObj, remainingObj, countObj, lastObj, themeObj, kegActiveObj;

  JsonWriter writer;

  writer.create(beerObj, "beerName", string_t(beerName));
  writer.create(kegObj, "kegVolume", number_t(kegVolume, 2));
  writer.create(kFactorObj, "kFactor", number_t(kFactor, 1));
  writer.create(totalObj, "totalPoured", number_t(totalPoured, 2));
  writer.create(remainingObj, "remainingVolume", number_t(remainingVolume, 2));
  writer.create(countObj, "pourCount", (int)pourCount);
  writer.create(lastObj, "lastPourVolume", number_t(lastPour, 2));
  writer.create(themeObj, "themeColor", (int)themeColor);
  writer.create(kegActiveObj, "kegActive", kegActiveState);

  writer.join(json, 9, beerObj, kegObj, kFactorObj, totalObj, remainingObj, countObj, lastObj, themeObj, kegActiveObj);
  Serial.printf("  Keg Active: %s\n", kegActiveState ? "true" : "false");

  Database.update(aClient, path.c_str(), json, writeCallback);

  lastFirebaseUpdate = millis();
  lastWriteActivity = millis();

  // Send initial heartbeat (force immediate)
  lastHeartbeat = 0;
  sendHeartbeatToFirebase();

  Serial.println("Initial sync queued\n");
  return true;
}

bool sendPourUpdateToFirebase(float pourVolume, float totalPoured,
                               float remainingVolume, uint32_t pourCount) {
  if (!firebaseReady) {
    Serial.println("Firebase not ready");
    return false;
  }

  if (millis() - lastFirebaseUpdate < FIREBASE_UPDATE_COOLDOWN) {
    Serial.println("Update throttled");
    return false;
  }

  Serial.println("\nPOUR UPDATE TO FIREBASE");
  Serial.printf("   Volume: %.2f ml\n", pourVolume);
  Serial.printf("   Total: %.2f L\n", totalPoured);
  Serial.printf("   Remaining: %.2f ml\n", remainingVolume);
  Serial.printf("   Count: %d\n", pourCount);

  // CRITICAL: Check if connection is stale before writing
  ensureWriteConnectionAlive();

  String path = "/taps/" + tapId;

  // NOTE: Heartbeat is handled independently - do NOT include heartbeat fields here
  // as it can overwrite the complete heartbeat object
  object_t json, remainingObj, totalObj, countObj, lastObj;
  JsonWriter writer;

  writer.create(remainingObj, "remainingVolume", number_t(remainingVolume, 2));
  writer.create(totalObj, "totalPoured", number_t(totalPoured, 2));
  writer.create(countObj, "pourCount", (int)pourCount);
  writer.create(lastObj, "lastPourVolume", number_t(pourVolume, 2));

  writer.join(json, 4, remainingObj, totalObj, countObj, lastObj);

  Database.update(aClient, path.c_str(), json, writeCallback);

  lastFirebaseUpdate = millis();
  lastWriteActivity = millis();

  Serial.println("Pour update queued\n");

  // Add to pour history
  addPourToHistory(pourVolume, pourCount);

  return true;
}

bool addPourToHistory(float pourVolume, uint32_t pourNumber, const char* timestamp) {
  if (!firebaseReady) {
    Serial.println("Firebase not ready for pour history");
    return false;
  }

  // Ensure connection is alive
  ensureWriteConnectionAlive();

  // Generate timestamp if not provided
  String pourTimestamp;
  if (timestamp == nullptr) {
    pourTimestamp = getISOTimestamp();
  } else {
    pourTimestamp = String(timestamp);
  }

  Serial.println("\nADDING POUR TO HISTORY");
  Serial.printf("   Pour #%d: %.2f ml @ %s\n", pourNumber, pourVolume, pourTimestamp.c_str());

  // Path: /taps/{tapId}/pourList/{pourNumber}
  String path = "/taps/" + tapId + "/pourList/" + String(pourNumber);

  object_t json, timestampObj, pourNumObj, volumeObj;
  JsonWriter writer;

  writer.create(timestampObj, "dateTime", string_t(pourTimestamp.c_str()));
  writer.create(pourNumObj, "pourNumber", (int)pourNumber);
  writer.create(volumeObj, "pourAmount", number_t(pourVolume, 2));

  writer.join(json, 3, timestampObj, pourNumObj, volumeObj);

  Database.set(aClient, path.c_str(), json, writeCallback);

  lastWriteActivity = millis();

  Serial.println("Pour history entry queued\n");
  return true;
}

// Fetch configuration from Firebase
bool fetchConfigurationFromFirebase(FirebaseConfigData* configData) {
  if (!firebaseReady || configData == nullptr) {
    Serial.println("Firebase not ready or invalid config pointer");
    return false;
  }

  Serial.println("\nFETCHING CONFIGURATION FROM FIREBASE");

  ensureWriteConnectionAlive();

  String basePath = "/taps/" + tapId;

  // Fetch ONLY the fields we need (not entire tap with kegHistory/pourList)
  Serial.println("Fetching beerName...");
  String beerNameResult = Database.get<String>(aClient, (basePath + "/beerName").c_str());
  if (aClient.lastError().code() != 0) {
    Serial.printf("Error fetching beerName: %s\n", aClient.lastError().message().c_str());
    return false;
  }
  // Remove quotes from string result
  beerNameResult.replace("\"", "");
  strncpy(configData->beerName, beerNameResult.c_str(), sizeof(configData->beerName) - 1);
  configData->beerName[sizeof(configData->beerName) - 1] = '\0';

  Serial.println("Fetching kegVolume...");
  float kegVol = Database.get<float>(aClient, (basePath + "/kegVolume").c_str());
  if (aClient.lastError().code() != 0) {
    Serial.printf("Error fetching kegVolume: %s\n", aClient.lastError().message().c_str());
    return false;
  }
  configData->kegVolume = kegVol;

  Serial.println("Fetching kFactor...");
  float kFact = Database.get<float>(aClient, (basePath + "/kFactor").c_str());
  if (aClient.lastError().code() != 0) {
    Serial.printf("Error fetching kFactor: %s\n", aClient.lastError().message().c_str());
    return false;
  }
  configData->kFactor = kFact;

  Serial.println("Fetching themeColor...");
  int theme = Database.get<int>(aClient, (basePath + "/themeColor").c_str());
  if (aClient.lastError().code() != 0) {
    Serial.printf("Error fetching themeColor: %s\n", aClient.lastError().message().c_str());
    return false;
  }
  configData->themeColor = (uint8_t)theme;

  Serial.println("Fetching units...");
  int units = Database.get<int>(aClient, (basePath + "/units").c_str());
  if (aClient.lastError().code() != 0) {
    Serial.printf("Warning fetching units: %s (defaulting to metric)\n", aClient.lastError().message().c_str());
    configData->units = 0; // Default: metric
  } else {
    configData->units = (uint8_t)(units & 1); // Clamp to 0 or 1
  }

  // Fetch pour tracking fields (for "Start New Keg" resets)
  Serial.println("Fetching totalPoured...");
  float totalPrd = Database.get<float>(aClient, (basePath + "/totalPoured").c_str());
  if (aClient.lastError().code() != 0) {
    Serial.printf("Warning fetching totalPoured: %s (defaulting to 0)\n", aClient.lastError().message().c_str());
    configData->totalPoured = 0.0;
  } else {
    configData->totalPoured = totalPrd;
  }

  Serial.println("Fetching remainingVolume...");
  float remVol = Database.get<float>(aClient, (basePath + "/remainingVolume").c_str());
  if (aClient.lastError().code() != 0) {
    Serial.printf("Warning fetching remainingVolume: %s (defaulting to kegVolume)\n", aClient.lastError().message().c_str());
    configData->remainingVolume = kegVol * 1000.0; // Convert to ml
  } else {
    configData->remainingVolume = remVol;
  }

  Serial.println("Fetching pourCount...");
  int pCount = Database.get<int>(aClient, (basePath + "/pourCount").c_str());
  if (aClient.lastError().code() != 0) {
    Serial.printf("Warning fetching pourCount: %s (defaulting to 0)\n", aClient.lastError().message().c_str());
    configData->pourCount = 0;
  } else {
    configData->pourCount = (uint32_t)pCount;
  }

  Serial.println("Fetching lastPourVolume...");
  float lastPour = Database.get<float>(aClient, (basePath + "/lastPourVolume").c_str());
  if (aClient.lastError().code() != 0) {
    Serial.printf("Warning fetching lastPourVolume: %s (defaulting to 0)\n", aClient.lastError().message().c_str());
    configData->lastPourVolume = 0.0;
  } else {
    configData->lastPourVolume = lastPour;
  }

  Serial.println("Fetching kegActive...");
  bool kegAct = Database.get<bool>(aClient, (basePath + "/kegActive").c_str());
  if (aClient.lastError().code() != 0) {
    Serial.printf("Warning fetching kegActive: %s (defaulting to true)\n", aClient.lastError().message().c_str());
    configData->kegActive = true;
  } else {
    configData->kegActive = kegAct;
  }

  Serial.println("\nConfiguration fetched:");
  Serial.printf("   Beer Name: %s\n", configData->beerName);
  Serial.printf("   Keg Volume: %.1f L\n", configData->kegVolume);
  Serial.printf("   K-Factor: %.1f\n", configData->kFactor);
  Serial.printf("   Theme: %d\n", configData->themeColor);
  Serial.printf("   Total Poured: %.2f L\n", configData->totalPoured);
  Serial.printf("   Remaining Volume: %.2f ml\n", configData->remainingVolume);
  Serial.printf("   Pour Count: %u\n", configData->pourCount);
  Serial.printf("   Last Pour: %.2f ml\n", configData->lastPourVolume);
  Serial.printf("   Keg Active: %s\n", configData->kegActive ? "true" : "false");

  return true;
}

// Acknowledge update received (legacy - kept for backwards compatibility)
bool acknowledgeUpdateReceived() {
  if (!firebaseReady) {
    Serial.println("Firebase not ready");
    return false;
  }

  Serial.println("\nACKNOWLEDGING UPDATE");

  ensureWriteConnectionAlive();

  String path = "/taps/" + tapId + "/updateReceived";

  // Set updateReceived to false
  Database.set<bool>(aClient, path.c_str(), false, writeCallback);

  lastWriteActivity = millis();

  Serial.println("   Set updateReceived = false\n");
  return true;
}

// ============================================================================
// UPDATE STATUS CONFIRMATION SYSTEM
// Allows app to confirm device received and applied updates
// Status values: "pending", "success", "failed", or null/empty
// ============================================================================
bool setUpdateStatus(const char* status) {
  if (!firebaseReady) {
    Serial.println("Firebase not ready - cannot set update status");
    return false;
  }

  Serial.printf("\nSETTING UPDATE STATUS: %s\n", status);

  ensureWriteConnectionAlive();

  String path = "/taps/" + tapId + "/updateStatus";

  // Set the status string
  Database.set<string_t>(aClient, path.c_str(), string_t(status), writeCallback);

  lastWriteActivity = millis();

  Serial.printf("   updateStatus = \"%s\"\n\n", status);
  return true;
}

bool clearUpdateStatus() {
  if (!firebaseReady) {
    Serial.println("Firebase not ready - cannot clear update status");
    return false;
  }

  Serial.println("\nCLEARING UPDATE STATUS");

  ensureWriteConnectionAlive();

  String path = "/taps/" + tapId + "/updateStatus";

  // Remove the status field (set to null)
  Database.remove(aClient, path.c_str(), writeCallback);

  lastWriteActivity = millis();

  Serial.println("   updateStatus cleared\n");
  return true;
}

// Heartbeat timing
unsigned long lastHeartbeat = 0;
const unsigned long HEARTBEAT_INTERVAL = 300000; // 5 minutes

bool sendHeartbeatToFirebase() {
  if (!firebaseReady) {
    return false;
  }

  // Rate limit heartbeats
  if (millis() - lastHeartbeat < HEARTBEAT_INTERVAL) {
    return true; // Too soon
  }

  Serial.println("Sending heartbeat...");

  ensureWriteConnectionAlive();

  String heartbeatPath = "/taps/" + tapId + "/heartbeat";

  object_t json, statusObj, timestampObj, wifiObj, ssidObj, rssiObj, ipObj;
  JsonWriter writer;

  writer.create(statusObj, "status", string_t("online"));

  // Use server timestamp object format: {".sv": "timestamp"}
  object_t serverTimestamp;
  writer.create(serverTimestamp, ".sv", string_t("timestamp"));

  writer.create(wifiObj, "wifiConnected", WiFi.status() == WL_CONNECTED);
  writer.create(ssidObj, "wifiSSID", string_t(WiFi.SSID().c_str()));
  writer.create(rssiObj, "wifiRSSI", WiFi.RSSI());
  writer.create(ipObj, "ipAddress", string_t(WiFi.localIP().toString().c_str()));

  // Build the heartbeat object
  object_t heartbeatObj;
  writer.join(heartbeatObj, 5, statusObj, wifiObj, ssidObj, rssiObj, ipObj);

  // Set the complete heartbeat object
  Database.set(aClient, heartbeatPath.c_str(), heartbeatObj, writeCallback);

  // Also set timestamp separately using server value
  String timestampPath = heartbeatPath + "/timestamp";
  Database.set(aClient, timestampPath.c_str(), serverTimestamp, writeCallback);

  lastWriteActivity = millis();
  lastHeartbeat = millis();

  Serial.println("Heartbeat sent");

  return true;
}

bool updateFirebaseState(const char* beerName, float kegVolume,
                         float kFactor, float totalPoured,
                         float remainingVolume, uint32_t pourCount) {
  if (!firebaseReady) return false;

  Serial.println("State update");

  ensureWriteConnectionAlive();

  String path = "/taps/" + tapId;

  object_t json, beerObj, kegObj, kFactorObj, totalObj, remainingObj, countObj;
  JsonWriter writer;

  writer.create(beerObj, "beerName", string_t(beerName));
  writer.create(kegObj, "kegVolume", number_t(kegVolume, 2));
  writer.create(kFactorObj, "kFactor", number_t(kFactor, 1));
  writer.create(totalObj, "totalPoured", number_t(totalPoured, 2));
  writer.create(remainingObj, "remainingVolume", number_t(remainingVolume, 2));
  writer.create(countObj, "pourCount", (int)pourCount);

  writer.join(json, 6, beerObj, kegObj, kFactorObj, totalObj, remainingObj, countObj);

  Database.update(aClient, path.c_str(), json, writeCallback);

  lastWriteActivity = millis();

  return true;
}

bool isFirebaseReady() {
  return firebaseReady && app.ready();
}

bool waitForFirebaseReady(unsigned long timeout_ms) {
  Serial.println("Waiting for Firebase to be ready...");
  unsigned long start = millis();

  while (!firebaseReady && (millis() - start) < timeout_ms) {
    app.loop();
    delay(50);

    // Print progress every second
    if ((millis() - start) % 1000 < 100) {
      Serial.printf("   Waiting... %lu ms elapsed\n", millis() - start);
    }
  }

  if (firebaseReady) {
    Serial.println("Firebase ready!");
    return true;
  } else {
    Serial.println("Firebase ready timeout");
    return false;
  }
}

String getFirebaseError() {
  if (aClient.lastError().code() != 0) {
    return String(aClient.lastError().message().c_str());
  }
  return "No error";
}

bool startFirebaseStream() {
  if (!firebaseReady) {
    Serial.println("Cannot start stream - not ready");
    return false;
  }
  if (firebaseStreamActive) {
    return true;
  }
  Serial.println("Starting stream...");
  // OPTIMIZED: Only stream updateStatus field, not entire tap data (no kegHistory/pourList)
  // App sets updateStatus = "pending" when it wants device to fetch new config
  // Device sets updateStatus = "success" or "failed" after processing
  String path = "/taps/" + tapId + "/updateStatus";
  Database.get(streamClient, path.c_str(), streamCallback, true);
  Serial.printf("Stream initiated: %s\n", path.c_str());
  return true;
}

void stopFirebaseStream() {
  if (!firebaseStreamActive) return;
  Serial.println("Stopping stream");
  streamClient.stopAsync();
  firebaseStreamActive = false;
}

bool isStreamActive() {
  return firebaseStreamActive;
}

// Check if update was received
bool checkUpdateReceived() {
  bool flag = updateReceivedFlag;
  if (flag) {
    updateReceivedFlag = false; // Clear the flag
  }
  return flag;
}

// Check if fill command was received (and clear the flag)
bool checkFillCommandReceived() {
  bool flag = fillCommandReceivedFlag;
  if (flag) {
    fillCommandReceivedFlag = false; // Clear the flag
  }
  return flag;
}

// Check if free flow command was received (and clear the flag)
bool checkFreeFlowCommandReceived() {
  bool flag = freeFlowCommandReceivedFlag;
  if (flag) {
    freeFlowCommandReceivedFlag = false; // Clear the flag
  }
  return flag;
}

// Register callback for updates
void registerUpdateCallback(FirebaseUpdateCallback callback) {
  updateCallback = callback;
}

// Check if factory reset was requested
bool checkFactoryResetFlag() {
  if (!firebaseReady) {
    Serial.println("Firebase not ready - cannot check factory reset flag");
    return false;
  }

  Serial.println("\nCHECKING FACTORY RESET FLAG");

  ensureWriteConnectionAlive();

  String path = "/taps/" + tapId + "/factoryReset";

  bool factoryResetRequested = Database.get<bool>(aClient, path.c_str());

  if (aClient.lastError().code() != 0) {
    Serial.printf("Error checking factory reset flag: %s\n", aClient.lastError().message().c_str());
    return false;
  }

  Serial.printf("   Factory reset flag: %s\n", factoryResetRequested ? "true" : "false");

  return factoryResetRequested;
}

// Acknowledge factory reset (clear the flag)
bool acknowledgeFactoryReset() {
  if (!firebaseReady) {
    Serial.println("Firebase not ready");
    return false;
  }

  Serial.println("\nACKNOWLEDGING FACTORY RESET");

  ensureWriteConnectionAlive();

  String path = "/taps/" + tapId + "/factoryReset";

  // Set factoryReset to false
  Database.set<bool>(aClient, path.c_str(), false, writeCallback);

  lastWriteActivity = millis();

  Serial.println("   Set factoryReset = false\n");
  return true;
}

// Remove tap from user account (called during factory reset)
// Clears the userId link so the tap is no longer associated with any user
bool removeTapFromUserAccount() {
  if (!firebaseReady) {
    Serial.println("Firebase not ready - cannot remove tap from user account");
    return false;
  }

  Serial.println("\nREMOVING TAP FROM USER ACCOUNT");

  ensureWriteConnectionAlive();

  // Remove the tap entry from the user's tap list if we know the userId
  if (deviceUserId.length() > 0) {
    String userTapPath = "/users/" + deviceUserId + "/taps/" + tapId;
    Serial.printf("   Removing from user taps list: %s\n", userTapPath.c_str());
    Database.remove(aClient, userTapPath.c_str(), writeCallback);
  } else {
    Serial.println("   No userId known - skipping user tap list removal");
  }

  // Clear userId from tap record so it is no longer claimed by anyone
  String userIdPath = "/taps/" + tapId + "/userId";
  Serial.printf("   Clearing userId from tap: %s\n", userIdPath.c_str());
  Database.remove(aClient, userIdPath.c_str(), writeCallback);

  lastWriteActivity = millis();

  // Give Firebase time to process the removals
  for (int i = 0; i < 20; i++) {
    handleFirebaseLoop();
    delay(50);
  }

  Serial.println("   Tap removed from user account\n");
  return true;
}

// Set up presence system using heartbeat
// Uses timestamp-based presence instead of onDisconnect (REST API compatible)
bool setupPresence() {
  if (!firebaseReady) {
    Serial.println("Cannot setup presence - Firebase not ready");
    return false;
  }

  Serial.println("\nSETTING UP PRESENCE SYSTEM");

  // Force immediate heartbeat by resetting lastHeartbeat
  lastHeartbeat = 0;

  // Send initial heartbeat to set online status
  bool result = sendHeartbeatToFirebase();

  if (result) {
    Serial.println("   Initial presence set to online");
    Serial.println("   Heartbeat system active (5 min interval)\n");
  } else {
    Serial.println("   Failed to set initial presence\n");
  }

  return result;
}

void handleFirebaseLoop() {
  app.loop();

  static bool wasReady = false;
  bool nowReady = app.ready();

  if (!wasReady && nowReady) {
    Serial.println("\nFIREBASE READY");
    Serial.printf("   UID: %s\n", app.getUid().c_str());
    Serial.printf("   Token: %d\n\n", app.getTokenType());
    firebaseReady = true;

    // Set up presence system with heartbeat
    setupPresence();

    startFirebaseStream();
    lastWriteActivity = millis();
  }

  wasReady = nowReady;

  // Regular heartbeat updates (every 5 minutes)
  if (firebaseReady) {
    sendHeartbeatToFirebase();  // Function handles its own rate limiting
  }

  static unsigned long lastStreamActivity = millis();
  if (firebaseStreamActive) {
    lastStreamActivity = millis();
  }

  static unsigned long lastHealthCheck = 0;
  if (firebaseReady && millis() - lastHealthCheck > 120000) {
    if (!firebaseStreamActive && millis() - lastStreamActivity > 180000) {
      Serial.println("Stream dead - restarting");
      startFirebaseStream();
    }
    lastHealthCheck = millis();
  }
}

bool reconnectFirebase() {
  if (!firebaseInitialized) {
    Serial.println("Never initialized");
    return false;
  }
  Serial.println("Reconnecting...");
  if (app.ready()) {
    Serial.println("Already connected");
    firebaseReady = true;
    // Re-establish presence on reconnect with immediate heartbeat
    lastHeartbeat = 0;  // Force immediate heartbeat
    setupPresence();
    if (!firebaseStreamActive) {
      startFirebaseStream();
    }
    return true;
  }
  unsigned long start = millis();
  while (!app.ready() && (millis() - start) < 5000) {
    app.loop();
    delay(100);
  }
  if (app.ready()) {
    Serial.println("Reconnected");
    firebaseReady = true;
    // Re-establish presence on reconnect with immediate heartbeat
    lastHeartbeat = 0;  // Force immediate heartbeat
    setupPresence();
    if (!firebaseStreamActive) {
      startFirebaseStream();
    }
    return true;
  }
  Serial.println("Still reconnecting...");
  return false;
}
