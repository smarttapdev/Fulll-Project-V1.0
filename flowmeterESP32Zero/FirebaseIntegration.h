// ============================================================================
// FIREBASE INTEGRATION FOR SMARTTAP
// Commercial-Grade IoT System - FirebaseClient Library (Async/Stream)
// Migration from deprecated Firebase-ESP-Client to modern FirebaseClient
// WITH UPDATE RECEIVED HANDLING
// ============================================================================
#ifndef FIREBASE_INTEGRATION_H
#define FIREBASE_INTEGRATION_H

#include <Arduino.h>

// ============================================================================
// FIREBASE CONFIGURATION
// ============================================================================
#define FIREBASE_HOST "smarttap-8d007-default-rtdb.europe-west1.firebasedatabase.app"
#define DATABASE_URL "https://smarttap-8d007-default-rtdb.europe-west1.firebasedatabase.app"
#define API_KEY "AIzaSyC0MML7A93WEjhDANKEinwP-GYCJCWID4Y"

// Service Account Authentication (replaces anonymous auth)
#define SERVICE_ACCOUNT_EMAIL "devices@smarttap-8d007.firebaseapp.com"
#define SERVICE_ACCOUNT_PASSWORD "QndODnlsndSWiuSdnA72427asdASD"

// Token expiry (max 3600 seconds = 1 hour for UserAuth)
#define AUTH_TOKEN_EXPIRY 3000  // 50 minutes

// ============================================================================
// DATA STRUCTURES
// ============================================================================
struct FirebaseConfigData {
  char beerName[32];
  float kegVolume;
  float kFactor;
  uint8_t themeColor;
  uint8_t units; // 0 = metric (L/ml), 1 = imperial (US gal/fl oz)
  // Pour tracking fields (needed for "Start New Keg" resets)
  float totalPoured;
  float remainingVolume;
  uint32_t pourCount;
  float lastPourVolume;
  // Keg active status (false when keg finished or not provisioned)
  bool kegActive;
};

// Callback type for update notifications
typedef void (*FirebaseUpdateCallback)();

// ============================================================================
// FIREBASE STATE VARIABLES
// ============================================================================
extern bool firebaseReady;
extern bool firebaseInitialized;
extern unsigned long lastFirebaseUpdate;
extern unsigned long lastHeartbeat;
extern String deviceUserId;
extern String tapId;

// Stream state
extern bool firebaseStreamActive;
extern bool firebaseStreamReconnecting;

// ============================================================================
// FUNCTION DECLARATIONS
// ============================================================================

// Initialization & Connection Management
bool initializeFirebase();
String generateTapId();
String checkTapAssignment();
bool isFirebaseReady();
bool waitForFirebaseReady(unsigned long timeout_ms = 10000);
bool reconnectFirebase();
String getFirebaseError();

// Core Firebase Operations (Async)
bool sendInitialSyncToFirebase(const char* beerName, float kegVolume,
                                float kFactor, float totalPoured,
                                float remainingVolume, uint32_t pourCount,
                                float lastPour, uint8_t themeColor,
                                bool kegActiveState = true);

bool sendPourUpdateToFirebase(float pourVolume, float totalPoured,
                               float remainingVolume, uint32_t pourCount);

// Pour tracking to historical list
bool addPourToHistory(float pourVolume, uint32_t pourNumber, const char* timestamp = nullptr);

bool sendHeartbeatToFirebase();

bool updateFirebaseState(const char* beerName, float kegVolume,
                         float kFactor, float totalPoured,
                         float remainingVolume, uint32_t pourCount);

// Configuration update handling
bool fetchConfigurationFromFirebase(FirebaseConfigData* configData);
bool acknowledgeUpdateReceived();
bool checkUpdateReceived();
bool checkFillCommandReceived();      // Check if fill command was received
bool checkFreeFlowCommandReceived();  // Check if free flow command was received
void registerUpdateCallback(FirebaseUpdateCallback callback);

// Update status acknowledgment (for app confirmation)
// Status values: "pending" (app waiting), "success" (device applied), "failed" (device error)
bool setUpdateStatus(const char* status);
bool clearUpdateStatus();

// Factory reset handling
bool checkFactoryResetFlag();
bool acknowledgeFactoryReset();
bool removeTapFromUserAccount();

// Main Loop Handler - CRITICAL: Must be called in loop()
void handleFirebaseLoop();

// Stream Management
bool startFirebaseStream();
void stopFirebaseStream();
bool isStreamActive();

// Presence System - uses timestamp-based heartbeat (5 minute interval)
// App detects offline status if heartbeat timestamp > 10 minutes old
bool setupPresence();

// Utility function to get ISO timestamp
String getISOTimestamp();

#endif // FIREBASE_INTEGRATION_H
