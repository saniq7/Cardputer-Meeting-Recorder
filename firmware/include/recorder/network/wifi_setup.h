#pragma once

#include <Arduino.h>
#include <M5Cardputer.h>

#include <cstddef>
#include <cstdint>
#include <vector>

#include "recorder/input.h"
#include "recorder/network/sync_service.h"
#include "recorder/network/wifi_picker.h"
#include "recorder/network/wifi_setup_handoff.h"

namespace cardputer_recorder {

class WifiSetupController {
public:
    void begin(SyncService& sync);
    void update(const InputEvent& event);
    void draw(M5Canvas& display);
    bool isFinished() const;
    bool succeeded() const;
    bool isWaitingForSync() const;
    bool resumeInterruptedSync();
    void cancel();

private:
    enum class Phase : std::uint8_t {
        kWaitingForSync,
        kPreparingScan,
        kScanning,
        kChoosing,
        kManualSsid,
        kPassword,
        kConnecting,
        kClockSync,
        kError,
        kDone,
    };

    void startScan();
    void prepareScan();
    void launchScan();
    void handleScanFailure(const char* stage, int result);
    void collectScanResults(int count);
    void startManualEntry();
    void chooseSelectedNetwork();
    void startConnection();
    void serviceConnection();
    void finishSuccess();
    void fail(const String& detail, bool connectionRetry);
    void cleanupRadio();
    void appendPrintable(const InputEvent& event, String& value,
                         std::size_t maximum);
    String clipped(M5Canvas& display, const String& value,
                   int maximumWidth) const;
    void drawNetworkList(M5Canvas& display);
    void drawTextEntry(M5Canvas& display, bool password);

    SyncService* sync_ = nullptr;
    WifiSetupHandoff handoff_;
    Phase phase_ = Phase::kDone;
    std::vector<WifiNetworkCandidate> networks_;
    std::size_t selected_ = 0;
    String configuredSsid_;
    String selectedSsid_;
    String entry_;
    String password_;
    String detail_;
    unsigned long connectionStartedMs_ = 0;
    unsigned long clockStartedMs_ = 0;
    unsigned long scanPreparedMs_ = 0;
    unsigned long scanStartedMs_ = 0;
    std::uint8_t scanAttempt_ = 0;
    bool selectedSecured_ = true;
    bool manualEntry_ = false;
    bool usingSavedProfile_ = false;
    bool scanModeReady_ = false;
    bool retryConnection_ = false;
    bool finished_ = true;
    bool succeeded_ = false;
};

}  // namespace cardputer_recorder
