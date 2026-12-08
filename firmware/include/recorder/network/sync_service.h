#pragma once

#include <Arduino.h>
#include <Preferences.h>
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "recorder/hardware/storage_service.h"
#include "recorder/network/wifi_profiles.h"

namespace cardputer_recorder {

enum class SyncState : std::uint8_t {
    kUnconfigured,
    kIdle,
    kWaiting,
    kConnecting,
    kScanning,
    kHashing,
    kUploading,
    kCompleting,
    kDeleting,
    kNexara,
    kComplete,
    kCanceled,
    kAttention,
    kError,
};

struct SyncSnapshot {
    SyncState state = SyncState::kUnconfigured;
    std::uint16_t acknowledged = 0;
    std::uint16_t total = 0;
    char sessionId[17] = {};
    char detail[96] = {};
    char connectedWifiSsid[33] = {};
    std::uint8_t wifiProfileCount = 0;
};

class SyncService {
public:
    bool begin(StorageService* storage);
    void service(bool appBusy);
    void requestSync();
    bool requestRemoteDelete(const String& sessionId);
    void cancel();
    bool waitForIdle(std::uint32_t timeoutMs);

    bool isActive() const;
    bool isConfigured() const;
    String deviceId() const;
    String wifiSsid() const;
    String connectedWifiSsid() const;
    std::uint8_t wifiProfileCount() const;
    bool wifiProfile(const String& ssid, bool secured,
                     String& password) const;
    bool isKnownWifiSsid(const String& ssid) const;
    SyncSnapshot snapshot() const;
    const char* stateText() const;

    bool setWifiCredentials(const String& ssid, const String& password);
    bool setEndpoint(const String& endpoint);
    bool setToken(const String& token);
    bool setCaPem(const String& pem);

private:
    struct Config {
        String ssid;
        String password;
        String endpoint;
        String token;
        String caPem;
    };

    static void taskEntry(void* context);
    void run();
    void finish(SyncState state, const char* detail);
    void setProgress(SyncState state, const char* session,
                     std::uint16_t acknowledged, std::uint16_t total,
                     const char* detail);
    Config copyConfig() const;
    WifiProfiles copyWifiProfiles() const;
    void setWifiSnapshot(const char* ssid, std::uint8_t profileCount);

    StorageService* storage_ = nullptr;
    Preferences preferences_;
    Config config_;
    WifiProfiles wifiProfiles_;
    String deviceId_;
    std::atomic<bool> requested_{false};
    std::atomic<bool> active_{false};
    std::atomic<bool> cancelRequested_{false};
    std::atomic<bool> refreshIndexRequested_{false};
    TaskHandle_t taskHandle_ = nullptr;
    unsigned long nextRetryMs_ = 0;
    std::uint8_t retryAttempt_ = 0;
    mutable portMUX_TYPE mutex_ = portMUX_INITIALIZER_UNLOCKED;
    SyncSnapshot snapshot_;
};

}  // namespace cardputer_recorder
