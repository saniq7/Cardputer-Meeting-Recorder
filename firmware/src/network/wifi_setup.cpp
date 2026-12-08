#include "recorder/network/wifi_setup.h"

#include <WiFi.h>

#include <esp_wifi.h>

#include <algorithm>
#include <ctime>
#include <string>
#include <vector>

namespace cardputer_recorder {
namespace {

constexpr std::size_t kMaximumNetworks = 12;
constexpr unsigned long kScanRadioSettleMs = 150;
constexpr std::uint8_t kMaximumScanAttempts = 2;
constexpr unsigned long kConnectTimeoutMs = 15000;
constexpr unsigned long kClockSyncWaitMs = 5000;
constexpr std::time_t kKnownGoodEpoch = 1704067200;

constexpr std::uint16_t kBackground = 0x0841;
constexpr std::uint16_t kPanel = 0x10C3;
constexpr std::uint16_t kSelectedPanel = 0x1948;
constexpr std::uint16_t kMuted = 0x8410;
constexpr std::uint16_t kAccent = 0x05FF;

bool shortcut(const InputEvent& event, char lower)
{
    return event.primaryKey == lower || event.primaryKey == lower - 'a' + 'A';
}

void removeLastUtf8Character(String& value)
{
    if (value.length() == 0) return;
    std::size_t start = value.length() - 1;
    while (start > 0 &&
           (static_cast<unsigned char>(value[start]) & 0xC0) == 0x80) {
        --start;
    }
    value.remove(start);
}

int signalBars(int rssi)
{
    if (rssi >= -55) return 4;
    if (rssi >= -67) return 3;
    if (rssi >= -75) return 2;
    return 1;
}

void drawSignal(M5Canvas& display, int x, int y, int rssi,
                std::uint16_t color)
{
    const int active = signalBars(rssi);
    for (int index = 0; index < 4; ++index) {
        const int height = 3 + index * 2;
        const int barX = x + index * 4;
        const int barY = y + 10 - height;
        display.drawRect(barX, barY, 3, height, color);
        if (index < active) {
            display.fillRect(barX, barY, 3, height, color);
        }
    }
}

void drawLock(M5Canvas& display, int x, int y, std::uint16_t color)
{
    display.drawRect(x + 1, y + 5, 8, 7, color);
    display.drawLine(x + 3, y + 5, x + 3, y + 2, color);
    display.drawLine(x + 7, y + 5, x + 7, y + 2, color);
    display.drawLine(x + 3, y + 2, x + 7, y + 2, color);
}

}  // namespace

void WifiSetupController::begin(SyncService& sync)
{
    sync_ = &sync;
    configuredSsid_ = sync.wifiSsid();
    selectedSsid_ = "";
    entry_ = "";
    password_ = "";
    detail_ = "";
    selected_ = 0;
    selectedSecured_ = true;
    manualEntry_ = false;
    usingSavedProfile_ = false;
    retryConnection_ = false;
    finished_ = false;
    succeeded_ = false;
    phase_ = Phase::kWaitingForSync;
    detail_ = "Останавливаем отправку...";
    if (handoff_.begin(sync)) startScan();
}

void WifiSetupController::startScan()
{
    WiFi.persistent(false);
    scanAttempt_ = 0;
    prepareScan();
}

void WifiSetupController::prepareScan()
{
    ++scanAttempt_;
    cleanupRadio();
    WiFi.scanDelete();
    networks_.clear();
    selected_ = 0;
    retryConnection_ = false;
    manualEntry_ = false;
    usingSavedProfile_ = false;
    detail_ = scanAttempt_ == 1 ? "Starting Wi-Fi radio..."
                                : "Resetting Wi-Fi; retrying scan...";
    scanModeReady_ = WiFi.mode(WIFI_STA);
    const bool disconnectOk = scanModeReady_
                                  ? WiFi.disconnect(false, false)
                                  : false;
    scanPreparedMs_ = millis();
    phase_ = Phase::kPreparingScan;
    Serial.printf(
        "WIFI_SCAN prepare attempt=%u mode_ok=%d disconnect_ok=%d "
        "mode=%d heap=%u max_alloc=%u\n",
        scanAttempt_, scanModeReady_ ? 1 : 0, disconnectOk ? 1 : 0,
        static_cast<int>(WiFi.getMode()), ESP.getFreeHeap(),
        ESP.getMaxAllocHeap());
}

void WifiSetupController::launchScan()
{
    const int result = WiFi.scanNetworks(true, false);
    Serial.printf(
        "WIFI_SCAN start attempt=%u rc=%d mode=%d heap=%u max_alloc=%u\n",
        scanAttempt_, result, static_cast<int>(WiFi.getMode()),
        ESP.getFreeHeap(), ESP.getMaxAllocHeap());
    if (result >= 0) {
        collectScanResults(result);
    } else if (result == WIFI_SCAN_RUNNING) {
        scanStartedMs_ = millis();
        detail_ = "Searching for nearby networks...";
        phase_ = Phase::kScanning;
    } else {
        handleScanFailure("start", result);
    }
}

void WifiSetupController::handleScanFailure(const char* stage, int result)
{
    Serial.printf(
        "WIFI_SCAN error stage=%s attempt=%u rc=%d elapsed=%lu "
        "mode=%d heap=%u max_alloc=%u\n",
        stage, scanAttempt_, result,
        phase_ == Phase::kScanning ? millis() - scanStartedMs_ : 0UL,
        static_cast<int>(WiFi.getMode()), ESP.getFreeHeap(),
        ESP.getMaxAllocHeap());
    if (scanAttempt_ < kMaximumScanAttempts) {
        prepareScan();
        return;
    }
    cleanupRadio();
    char message[88];
    snprintf(message, sizeof(message),
             "Scan failed (%s %d, try %u). S retry or M manual.",
             stage, result, scanAttempt_);
    fail(message, false);
}

void WifiSetupController::collectScanResults(int count)
{
    std::vector<WifiNetworkCandidate> scanned;
    scanned.reserve(std::max(count, 0));
    for (int index = 0; index < count; ++index) {
        const String ssid = WiFi.SSID(static_cast<std::uint8_t>(index));
        scanned.push_back({std::string(ssid.c_str()), WiFi.RSSI(index),
                           WiFi.encryptionType(index) != WIFI_AUTH_OPEN});
    }
    networks_ = pickWifiNetworks(scanned, kMaximumNetworks);
    WiFi.scanDelete();

    selected_ = 0;
    for (std::size_t index = 0; index < networks_.size(); ++index) {
        if (configuredSsid_ == networks_[index].ssid.c_str()) {
            selected_ = index;
            break;
        }
    }
    detail_ = networks_.empty()
                  ? "No visible networks. S retry or M manual."
                  : "UP/DOWN choose, ENTER select";
    phase_ = Phase::kChoosing;
}

void WifiSetupController::startManualEntry()
{
    cleanupRadio();
    selectedSsid_ = "";
    entry_ = "";
    password_ = "";
    selectedSecured_ = true;
    manualEntry_ = true;
    usingSavedProfile_ = false;
    retryConnection_ = false;
    detail_ = "Type the hidden network name.";
    phase_ = Phase::kManualSsid;
}

void WifiSetupController::chooseSelectedNetwork()
{
    if (networks_.empty() || selected_ >= networks_.size()) return;
    const WifiNetworkCandidate& network = networks_[selected_];
    selectedSsid_ = network.ssid.c_str();
    selectedSecured_ = network.secured;
    manualEntry_ = false;
    password_ = "";
    WiFi.scanDelete();

    const bool knownSsid =
        sync_ != nullptr && sync_->isKnownWifiSsid(selectedSsid_);
    const bool compatibleProfile =
        sync_ != nullptr &&
        sync_->wifiProfile(selectedSsid_, selectedSecured_, password_);
    const WifiNetworkSelectionDecision decision =
        decideWifiNetworkSelection(selectedSecured_, knownSsid,
                                   compatibleProfile);
    if (decision == WifiNetworkSelectionDecision::kUseSavedProfile) {
        usingSavedProfile_ = true;
        detail_ = "Using saved Wi-Fi password.";
        startConnection();
        return;
    }
    if (decision == WifiNetworkSelectionDecision::kEditChangedSecurity) {
        // This is an explicit profile edit. A protected network seen as open
        // may only be changed after the user confirms the empty credential on
        // the password screen; an open network seen as protected requires a
        // new valid password.
        manualEntry_ = !selectedSecured_;
        detail_ = selectedSecured_
                      ? "Security changed; enter a new password."
                      : "Security changed; ENTER to save as open.";
        phase_ = Phase::kPassword;
        return;
    }
    if (decision == WifiNetworkSelectionDecision::kConnectOpen) {
        startConnection();
        return;
    }
    detail_ = "Type password (8-63 characters).";
    phase_ = Phase::kPassword;
}

void WifiSetupController::appendPrintable(const InputEvent& event,
                                          String& value,
                                          std::size_t maximum)
{
    if (event.deletePressed) removeLastUtf8Character(value);
    for (std::size_t index = 0;
         index < event.text.length() && value.length() < maximum; ++index) {
        const unsigned char character = event.text[index];
        if (character >= 0x20 && character <= 0x7e) {
            appendWifiAsciiCharacter(value, character);
        }
    }
}

void WifiSetupController::startConnection()
{
    if (selectedSsid_.length() == 0) {
        fail("Network name is required.", false);
        return;
    }
    if (sync_ != nullptr &&
        !sync_->isKnownWifiSsid(selectedSsid_) &&
        sync_->wifiProfileCount() >= WifiProfiles::kCapacity) {
        fail("Saved Wi-Fi list is full (6).", false);
        return;
    }
    WiFi.scanDelete();
    WiFi.mode(WIFI_STA);
    WiFi.setMinSecurity(selectedSecured_ || password_.length() > 0
                            ? WIFI_AUTH_WPA2_PSK
                            : WIFI_AUTH_OPEN);
    WiFi.disconnect(false, false);
    const wl_status_t initial = password_.length() == 0
                                    ? WiFi.begin(selectedSsid_.c_str())
                                    : WiFi.begin(selectedSsid_.c_str(),
                                                 password_.c_str());
    connectionStartedMs_ = millis();
    retryConnection_ = true;
    detail_ = initial == WL_CONNECT_FAILED
                  ? "Could not start Wi-Fi connection."
                  : "Connecting...";
    phase_ = Phase::kConnecting;
    if (initial == WL_CONNECT_FAILED) {
        cleanupRadio();
        fail("Connection could not start. ENTER retries.", true);
    } else if (initial == WL_CONNECTED) {
        serviceConnection();
    }
}

void WifiSetupController::serviceConnection()
{
    if (phase_ == Phase::kConnecting) {
        if (WiFi.status() == WL_CONNECTED) {
            configTime(0, 0, "pool.ntp.org", "time.cloudflare.com");
            clockStartedMs_ = millis();
            detail_ = "Connected. Setting the clock...";
            phase_ = Phase::kClockSync;
            return;
        }
        if (millis() - connectionStartedMs_ >= kConnectTimeoutMs) {
            cleanupRadio();
            fail(usingSavedProfile_
                     ? "Saved password failed. P change or ENTER retry."
                     : "Could not connect. P change or ENTER retry.",
                 true);
        }
        return;
    }

    if (phase_ == Phase::kClockSync &&
        (std::time(nullptr) >= kKnownGoodEpoch ||
         millis() - clockStartedMs_ >= kClockSyncWaitMs)) {
        if (sync_ == nullptr ||
            !sync_->setWifiCredentials(selectedSsid_, password_)) {
            cleanupRadio();
            fail("Connected, but saving credentials failed.", false);
            return;
        }
        finishSuccess();
    }
}

void WifiSetupController::finishSuccess()
{
    if (handoff_.release()) cleanupRadio();
    password_ = "";
    usingSavedProfile_ = false;
    detail_ = "Wi-Fi connected and saved.";
    phase_ = Phase::kDone;
    succeeded_ = true;
    finished_ = true;
}

void WifiSetupController::fail(const String& detail, bool connectionRetry)
{
    detail_ = detail;
    retryConnection_ = connectionRetry;
    phase_ = Phase::kError;
}

void WifiSetupController::cleanupRadio()
{
    if (WiFi.getMode() != WIFI_MODE_NULL) esp_wifi_scan_stop();
    WiFi.scanDelete();
    WiFi.disconnect(true, false);
    WiFi.mode(WIFI_OFF);
}

void WifiSetupController::cancel()
{
    if (handoff_.release()) cleanupRadio();
    password_ = "";
    usingSavedProfile_ = false;
    detail_ = "Wi-Fi setup canceled.";
    phase_ = Phase::kDone;
    succeeded_ = false;
    finished_ = true;
}

bool WifiSetupController::isFinished() const
{
    return finished_;
}

bool WifiSetupController::succeeded() const
{
    return succeeded_;
}

bool WifiSetupController::isWaitingForSync() const
{
    return !finished_ && phase_ == Phase::kWaitingForSync;
}

bool WifiSetupController::resumeInterruptedSync()
{
    return finished_ && sync_ != nullptr && sync_->isConfigured() &&
           handoff_.resume(*sync_);
}

void WifiSetupController::update(const InputEvent& event)
{
    if (finished_) return;
    if (event.back) {
        cancel();
        return;
    }
    if (event.record && phase_ != Phase::kManualSsid &&
        phase_ != Phase::kPassword) {
        cancel();
        return;
    }

    if (phase_ == Phase::kWaitingForSync) {
        if (sync_ != nullptr && handoff_.takeRadio(*sync_)) startScan();
        return;
    }

    if (phase_ == Phase::kPreparingScan) {
        if (shortcut(event, 'm')) {
            startManualEntry();
            return;
        }
        if (millis() - scanPreparedMs_ < kScanRadioSettleMs) return;
        if (!scanModeReady_) {
            handleScanFailure("mode", 0);
        } else {
            launchScan();
        }
        return;
    }

    if (phase_ == Phase::kScanning) {
        if (shortcut(event, 'm')) {
            startManualEntry();
            return;
        }
        const int result = WiFi.scanComplete();
        if (result >= 0) {
            collectScanResults(result);
        } else if (result == WIFI_SCAN_FAILED) {
            handleScanFailure("poll", result);
        }
        return;
    }

    if (phase_ == Phase::kChoosing) {
        if (shortcut(event, 's')) {
            startScan();
        } else if (shortcut(event, 'm')) {
            startManualEntry();
        } else if (event.up && !networks_.empty()) {
            selected_ = selected_ == 0 ? networks_.size() - 1
                                       : selected_ - 1;
        } else if (event.down && !networks_.empty()) {
            selected_ = (selected_ + 1) % networks_.size();
        } else if (event.confirm) {
            chooseSelectedNetwork();
        }
        return;
    }

    if (phase_ == Phase::kManualSsid) {
        appendPrintable(event, entry_, 32);
        if (!event.confirm) return;
        if (entry_.length() == 0) {
            detail_ = "Network name is required.";
            return;
        }
        selectedSsid_ = entry_;
        entry_ = "";
        selectedSecured_ = true;
        usingSavedProfile_ = false;
        if (sync_ != nullptr &&
            sync_->wifiProfile(selectedSsid_, true, password_)) {
            usingSavedProfile_ = true;
            detail_ = "Using saved Wi-Fi password.";
            startConnection();
            return;
        }
        if (sync_ != nullptr &&
            sync_->wifiProfile(selectedSsid_, false, password_)) {
            selectedSecured_ = false;
            usingSavedProfile_ = true;
            detail_ = "Using saved open network.";
            startConnection();
            return;
        }
        detail_ = "Type password, or ENTER for an open network.";
        phase_ = Phase::kPassword;
        return;
    }

    if (phase_ == Phase::kPassword) {
        appendPrintable(event, password_, 63);
        if (!event.confirm) return;
        const WifiPasswordDecision decision = decideWifiPassword(
            selectedSecured_, manualEntry_, password_.length());
        if (decision == WifiPasswordDecision::kInvalid) {
            detail_ = selectedSecured_ && !manualEntry_ &&
                              password_.length() == 0
                          ? "This network requires a password."
                          : "Password must be empty or 8-63 characters.";
            return;
        }
        selectedSecured_ = decision == WifiPasswordDecision::kSecured;
        usingSavedProfile_ = false;
        startConnection();
        return;
    }

    if (phase_ == Phase::kConnecting || phase_ == Phase::kClockSync) {
        serviceConnection();
        return;
    }

    if (phase_ == Phase::kError) {
        if (shortcut(event, 'p') && selectedSecured_ &&
            selectedSsid_.length() > 0) {
            password_ = "";
            usingSavedProfile_ = false;
            retryConnection_ = false;
            detail_ = "Type a new password (8-63 characters).";
            phase_ = Phase::kPassword;
        } else if (event.confirm && retryConnection_) {
            startConnection();
        } else if (shortcut(event, 's')) {
            startScan();
        } else if (shortcut(event, 'm')) {
            startManualEntry();
        }
    }
}

String WifiSetupController::clipped(M5Canvas& display, const String& value,
                                    int maximumWidth) const
{
    if (display.textWidth(value) <= maximumWidth) return value;
    String result = value;
    constexpr const char* suffix = "...";
    while (result.length() > 0 &&
           display.textWidth(result + suffix) > maximumWidth) {
        removeLastUtf8Character(result);
    }
    return result + suffix;
}

void WifiSetupController::drawNetworkList(M5Canvas& display)
{
    display.setTextFont(1);
    display.setTextColor(kMuted, kBackground);
    display.setCursor(8, 28);
    display.print(networks_.empty() ? "No visible networks"
                                    : "Choose network   S rescan  M manual");

    if (networks_.empty()) {
        display.setTextColor(TFT_WHITE, kBackground);
        display.setCursor(8, 55);
        display.print("Try another scan or type the SSID.");
    } else {
        constexpr int kVisibleRows = 4;
        int first = static_cast<int>(selected_) - 1;
        if (first < 0) first = 0;
        if (first + kVisibleRows > static_cast<int>(networks_.size())) {
            first = std::max(0, static_cast<int>(networks_.size()) -
                                   kVisibleRows);
        }
        for (int row = 0; row < kVisibleRows &&
                          first + row < static_cast<int>(networks_.size());
             ++row) {
            const std::size_t index = static_cast<std::size_t>(first + row);
            const WifiNetworkCandidate& network = networks_[index];
            const int y = 40 + row * 17;
            const bool selected = index == selected_;
            const std::uint16_t rowBackground = selected ? kSelectedPanel
                                                         : kBackground;
            if (selected) {
                display.fillRoundRect(5, y - 2, 230, 16, 3,
                                      kSelectedPanel);
            }
            display.setFont(&fonts::efontCN_12);
            display.setTextColor(selected ? TFT_WHITE : kMuted,
                                 rowBackground);
            display.setCursor(9, y + 1);
            display.print(clipped(display, network.ssid.c_str(), 126));
            if (sync_ != nullptr &&
                sync_->isKnownWifiSsid(network.ssid.c_str())) {
                display.setTextFont(1);
                display.setTextColor(kAccent, rowBackground);
                display.setCursor(139, y + 3);
                display.print("SAVED");
            }
            const std::uint16_t iconColor = selected ? TFT_WHITE : kMuted;
            drawSignal(display, 185, y, network.rssi, iconColor);
            if (network.secured) drawLock(display, 220, y, iconColor);
        }
    }

    display.fillRect(0, 111, 240, 24, kPanel);
    display.setTextFont(1);
    display.setTextColor(kAccent, kPanel);
    display.setCursor(8, 120);
    display.print("UP/DOWN MOVE");
    display.setTextDatum(top_right);
    display.setTextColor(kMuted, kPanel);
    display.drawString(networks_.empty() ? "S / M" : "ENTER SELECT",
                       232, 120);
    display.setTextDatum(top_left);
}

void WifiSetupController::drawTextEntry(M5Canvas& display, bool password)
{
    display.setTextFont(1);
    display.setTextColor(kMuted, kBackground);
    display.setCursor(8, 30);
    display.print(password ? "Wi-Fi password" : "Hidden network name");

    if (password) {
        display.setFont(&fonts::efontCN_12);
        display.setTextColor(TFT_WHITE, kBackground);
        display.setCursor(8, 45);
        display.print(clipped(display, selectedSsid_, 224));
    }

    display.fillRoundRect(7, password ? 62 : 48, 226, 25, 4, kPanel);
    if (password) {
        display.setTextFont(2);
    } else {
        display.setFont(&fonts::efontCN_12);
    }
    display.setTextColor(TFT_WHITE, kPanel);
    display.setCursor(12, password ? 67 : 53);
    if (password) {
        String masked;
        for (std::size_t index = 0; index < password_.length(); ++index) {
            masked += '*';
        }
        display.print(masked.length() == 0 ? "<open or type password>"
                                           : clipped(display, masked, 214));
    } else {
        display.print(entry_.length() == 0 ? "<type SSID>"
                                           : clipped(display, entry_, 214));
    }

    display.setTextFont(1);
    display.setTextColor(kMuted, kBackground);
    display.setCursor(8, 94);
    display.print(clipped(display, detail_, 224));
    display.fillRect(0, 111, 240, 24, kPanel);
    display.setTextColor(kAccent, kPanel);
    display.setCursor(8, 120);
    display.print("TYPE VALUE");
    display.setTextDatum(top_right);
    display.setTextColor(kMuted, kPanel);
    display.drawString(password ? "ENTER CONNECT" : "ENTER NEXT", 232,
                       120);
    display.setTextDatum(top_left);
}

void WifiSetupController::draw(M5Canvas& display)
{
    display.fillRect(0, 24, 240, 111, kBackground);
    display.setClipRect(0, 24, 240, 111);

    if (phase_ == Phase::kChoosing) {
        drawNetworkList(display);
    } else if (phase_ == Phase::kManualSsid) {
        drawTextEntry(display, false);
    } else if (phase_ == Phase::kPassword) {
        drawTextEntry(display, true);
    } else {
        display.setTextFont(2);
        display.setTextColor(TFT_WHITE, kBackground);
        display.setCursor(8, 34);
        if (phase_ == Phase::kWaitingForSync) {
            display.setFont(&fonts::efontCN_12);
            display.print("Открываем Wi-Fi...");
        } else if (phase_ == Phase::kPreparingScan) {
            display.print("Starting Wi-Fi...");
        } else if (phase_ == Phase::kScanning) {
            display.print("Scanning Wi-Fi...");
        } else if (phase_ == Phase::kConnecting) {
            display.print("Connecting...");
        } else if (phase_ == Phase::kClockSync) {
            display.print("Connected");
        } else if (phase_ == Phase::kError) {
            display.setTextColor(TFT_RED, kBackground);
            display.print("Wi-Fi problem");
        } else {
            display.print(succeeded_ ? "Wi-Fi saved" : "Wi-Fi setup");
        }

        if (selectedSsid_.length() > 0) {
            display.setFont(&fonts::efontCN_12);
            display.setTextColor(kAccent, kBackground);
            display.setCursor(8, 56);
            display.print(clipped(display, selectedSsid_, 224));
        } else if (configuredSsid_.length() > 0) {
            display.setTextFont(1);
            display.setTextColor(kMuted, kBackground);
            display.setCursor(8, 56);
            display.print("Saved: ");
            display.setFont(&fonts::efontCN_12);
            display.print(clipped(display, configuredSsid_, 188));
        }

        display.setTextFont(1);
        if (phase_ == Phase::kWaitingForSync) display.setFont(&fonts::efontCN_12);
        display.setTextColor(kMuted, kBackground);
        display.setCursor(8, 82);
        display.print(clipped(display, detail_, 224));
        display.fillRect(0, 111, 240, 24, kPanel);
        display.setTextFont(1);
        display.setTextColor(kAccent, kPanel);
        display.setCursor(8, 120);
        if (phase_ == Phase::kError) {
            display.print(selectedSecured_ && selectedSsid_.length() > 0
                              ? "P PASSWORD"
                              : (retryConnection_ ? "ENTER RETRY"
                                                  : "S RESCAN"));
        } else {
            display.print("ESC CANCEL");
        }
        display.setTextDatum(top_right);
        display.setTextColor(kMuted, kPanel);
        display.drawString(phase_ == Phase::kWaitingForSync
                               ? ""
                               : (phase_ == Phase::kScanning ||
                                          phase_ == Phase::kPreparingScan
                                      ? "M MANUAL"
                                      : "S SCAN  M MANUAL"),
                           232, 120);
        display.setTextDatum(top_left);
    }

    display.clearClipRect();
}

}  // namespace cardputer_recorder
