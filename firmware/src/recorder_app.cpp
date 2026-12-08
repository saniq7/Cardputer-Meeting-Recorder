#include "recorder/recorder_app.h"

#include <ESP.h>
#include <ctime>

#include "recorder/app/app_shared.h"

namespace cardputer_recorder {
namespace {

String jsonEscape(const char* value)
{
    String escaped;
    if (value == nullptr) return escaped;
    for (; *value != '\0'; ++value) {
        if (*value == '"' || *value == '\\') escaped += '\\';
        if (static_cast<unsigned char>(*value) >= 0x20) escaped += *value;
    }
    return escaped;
}

}  // namespace

void RecorderApp::begin()
{
    Serial.begin(115200);
    if (!board_.begin()) {
        setError("Cardputer ADV required.");
        return;
    }

    audio_.begin();
    power_.begin();
    loadSettings();
    updateBattery(true);
    auto& display = M5Cardputer.Display;
    display.setRotation(1);
    applyBrightness();
    display.fillScreen(TFT_BLACK);
    display.setTextWrap(false);
    recorderCanvas.setColorDepth(8);
    recorderCanvas.createSprite(display.width(), display.height());
    recorderCanvas.setTextWrap(false);
    resetScreenSaverTimer();
    sync_.begin(&storage_);

    if (!storage_.begin()) {
        state_ = State::kHome;
        message_ = "Нет карты памяти";
    } else {
        state_ = State::kHome;
        message_ = "Готов к записи";
        recoverSessions();
        if (deletionRecoveryBlocked_) {
            draw();
            return;
        }
        scanFiles();
        refreshMeetingCatalog();
        sync_.requestSync();
    }
    lastSyncActive_ = sync_.isActive();
    draw();
}

void RecorderApp::update()
{
    board_.update();
    storage_.update();
    audio_.update();
    power_.update();
    updateBattery();

    const InputEvent event = input_.poll();
    handleInput(event);
    serviceUsbCommands();
    serviceScreenSaver();

    if (state_ == State::kRecording) {
        serviceRecording();
    } else if (state_ == State::kSaving) {
        serviceSaving();
    } else if (state_ == State::kPlaying) {
        servicePlayback();
    }
    serviceSync();

    draw();
    delay(1);
}

void RecorderApp::handleInput(const InputEvent& event)
{
    const bool hasInput = anyInput(event);
    if (hasInput) {
        if (screenSaverState_ != ScreenSaverState::kAwake) {
            handleScreenSaverWake(event);
            resetScreenSaverTimer();
            return;
        }
        resetScreenSaverTimer();
    }

    if (state_ == State::kRecording) {
        if (event.g0) {
            enterScreenSaver(true);
            return;
        }
        if (millis() - operationStartedMs_ >=
                kRecordingStopGuardMs &&
            (event.confirm || event.back || event.record)) {
            stopRecording(true);
        }
        return;
    }
    if (state_ == State::kSaving) {
        return;
    }
    // Text-entry states own letter keys before global shortcuts. This keeps
    // SSIDs, passwords, and titles containing M/W/N/P editable.
    if (state_ == State::kWifiSetup) {
        handleWifiSetupInput(event);
        return;
    }
    if (state_ == State::kRename) {
        handleRenameInput(event);
        return;
    }
    if (state_ == State::kDeleteConfirm) {
        handleDeleteConfirm(event);
        return;
    }
    if (state_ == State::kSavedActions) {
        handleSavedActions(event);
        return;
    }
    if (event.meetings) {
        if (state_ == State::kPlaying) stopPlayback();
        returnToMeetings();
        return;
    }
    if (state_ == State::kSettings) {
        handleSettingsInput(event);
        return;
    }
    if (state_ == State::kHelp) {
        handleHelpInput(event);
        return;
    }
    if (state_ == State::kPlaying) {
        if (event.g0) {
            enterScreenSaver(true);
            return;
        }
        if (event.up) {
            adjustVolume(16);
        } else if (event.down) {
            adjustVolume(-16);
        }
        if (event.left) {
            seekPlayback(-settings_.seekStepSeconds);
        } else if (event.right) {
            seekPlayback(settings_.seekStepSeconds);
        }
        if (event.speedDown) {
            changePlaybackSpeed(-1);
        } else if (event.speedUp) {
            changePlaybackSpeed(1);
        }
        if (event.confirm) {
            togglePlaybackPause();
        } else if (event.back) {
            stopPlayback();
        }
        return;
    }
    if (state_ == State::kError) {
        if (deletionRecoveryBlocked_) {
            if (event.confirm || event.back) {
                if (!storage_.isMounted() && !storage_.remount()) {
                    message_ = "Карта памяти недоступна";
                    forceRedraw_ = true;
                    return;
                }
                recoverSessions();
                if (!deletionRecoveryBlocked_) {
                    scanFiles();
                    refreshMeetingCatalog();
                    returnHome();
                    sync_.requestSync();
                }
            }
            return;
        }
        if (event.wifi) {
            openWifiSetup();
            return;
        }
        if (event.back) {
            returnHome();
            return;
        }
        if (event.confirm) {
            if (storage_.remount()) {
                state_ = State::kHome;
                message_ = "Карта памяти готова";
                recoverSessions();
                if (deletionRecoveryBlocked_) return;
                scanFiles();
                refreshMeetingCatalog();
                sync_.requestSync();
                forceRedraw_ = true;
            }
        }
        return;
    }

    if (event.g0) {
        enterScreenSaver(true);
        return;
    }
    if (event.settings) {
        openSettings();
        return;
    }
    if (event.wifi) {
        openWifiSetup();
        return;
    }
    if (event.sync &&
        (state_ == State::kBrowsing || state_ == State::kMeetingDetail ||
         state_ == State::kMeetingActions)) {
        authorizeSelectedMeeting();
        return;
    }
    if (event.sync) {
        usbRequestSync();
        return;
    }
    if (event.help) {
        openHelp();
        return;
    }

    if (state_ == State::kHome) {
        if (event.left || event.right || event.up || event.down) {
            selectedHomeTile_ = moveHomeTile(
                selectedHomeTile_, event.left ? -1 : (event.right ? 1 : 0),
                event.up ? -1 : (event.down ? 1 : 0));
            forceRedraw_ = true;
        } else if (event.confirm) {
            activateHomeTile();
        } else if (event.record) {
            startRecording();
        }
        return;
    }

    if (state_ == State::kMeetingActions) {
        if (event.back) {
            state_ = State::kMeetingDetail;
            message_ = "Действие отменено";
            forceRedraw_ = true;
        } else if (event.up) {
            selectedMeetingAction_ = static_cast<std::uint8_t>(
                moveMenuSelection(selectedMeetingAction_, -1, 6));
            forceRedraw_ = true;
        } else if (event.down) {
            selectedMeetingAction_ = static_cast<std::uint8_t>(
                moveMenuSelection(selectedMeetingAction_, 1, 6));
            forceRedraw_ = true;
        } else if (event.confirm) {
            activateMeetingAction();
        } else if (event.playSegment) {
            startSelectedMeetingSegment();
        } else if (event.renameMeeting) {
            beginRenameSelected();
        } else if (event.record) {
            startRecording();
        }
        return;
    }

    if (state_ == State::kMeetingDetail) {
        if (event.back) {
            returnToMeetings();
        } else if (event.left) {
            selectMeetingSegment(-1);
        } else if (event.right) {
            selectMeetingSegment(1);
        } else if (event.renameMeeting) {
            beginRenameSelected();
        } else if (event.playSegment) {
            startSelectedMeetingSegment();
        } else if (event.confirm) {
            openMeetingActions();
        } else if (event.record) {
            startRecording();
        }
        return;
    }

    const auto& meetingRows = meetings_.entries();
    if (event.back) {
        returnHome();
    } else if (event.up && !meetingRows.empty()) {
        selectedMeeting_ =
            (selectedMeeting_ + static_cast<int>(meetingRows.size()) - 1) %
            static_cast<int>(meetingRows.size());
        selectedSegment_ = 0;
        forceRedraw_ = true;
    } else if (event.down && !meetingRows.empty()) {
        selectedMeeting_ =
            (selectedMeeting_ + 1) % static_cast<int>(meetingRows.size());
        selectedSegment_ = 0;
        forceRedraw_ = true;
    } else if (event.renameMeeting && !meetingRows.empty()) {
        beginRenameSelected();
    } else if (state_ == State::kBrowsing && event.deletePressed) {
        const MeetingEntry* meeting = selectedMeetingEntry();
        if (meeting != nullptr) {
            openDeleteConfirm(State::kBrowsing, meeting->remoteOnly);
        }
    } else if (event.record) {
        startRecording();
    } else if (event.confirm) {
        if (!meetingRows.empty()) {
            openMeetingDetail();
        } else if (!storage_.isMounted() && storage_.remount()) {
            message_ = "Storage ready.";
            recoverSessions();
            if (deletionRecoveryBlocked_) return;
            scanFiles();
            refreshMeetingCatalog();
            sync_.requestSync();
            forceRedraw_ = true;
        }
    }
}

void RecorderApp::serviceSync()
{
    static SyncState lastState = SyncState::kUnconfigured;
    const bool savedReviewGrace =
        state_ == State::kSavedActions &&
        millis() - savedActionsStartedMs_ < kPostSaveReviewGraceMs;
    const bool blockStart = isBusy() || state_ == State::kWifiSetup ||
                            state_ == State::kRename ||
                            savedReviewGrace ||
                            state_ == State::kDeleteConfirm ||
                            deletionRecoveryBlocked_;
    sync_.service(blockStart);
    const bool active = sync_.isActive();
    const SyncSnapshot syncStatus = sync_.snapshot();
    const SyncState current = syncStatus.state;
    if (current != lastState) {
        lastState = current;
        forceRedraw_ = true;
    }
    if (lastSyncActive_ && !active) catalogRefreshPending_ = true;
    lastSyncActive_ = active;
    if (catalogRefreshPending_ && !active && !isBusy() &&
        !deletionRecoveryBlocked_ &&
        storage_.isMounted()) {
        refreshMeetingCatalog();
    }
}

void RecorderApp::serviceUsbCommands()
{
    ProvisioningCommand command;
    if (!provisioning_.poll(Serial, command)) {
        return;
    }
    if (command.action == ProvisioningAction::kError) {
        Serial.printf("ERR %s %s\n", command.errorCode,
                      command.errorDetail);
        return;
    }
    const bool configurationCommand =
        command.action == ProvisioningAction::kSetWifiSsid ||
        command.action == ProvisioningAction::kSetWifiPassword ||
        command.action == ProvisioningAction::kSetEndpoint ||
        command.action == ProvisioningAction::kSetToken ||
        command.action == ProvisioningAction::kSetCaPem;
    if (configurationCommand && (isBusy() || sync_.isActive())) {
        Serial.println("ERR BUSY configuration requires idle recorder");
        return;
    }

    bool saved = false;
    switch (command.action) {
        case ProvisioningAction::kStatus:
            Serial.println("STATUS " + usbStatusJson());
            Serial.println("OK STATUS");
            return;
        case ProvisioningAction::kRecordStart:
            Serial.println(usbStartRecording() ? "OK REC START"
                                               : "ERR BAD_STATE cannot start recording");
            return;
        case ProvisioningAction::kRecordStop:
            if (state_ != State::kRecording) {
                Serial.println("ERR BAD_STATE recorder is not recording");
            } else {
                usbStopRecording();
                Serial.println("OK REC STOP");
            }
            return;
        case ProvisioningAction::kSync:
            if (!sync_.isConfigured() ||
                (state_ != State::kHome && state_ != State::kBrowsing &&
                 state_ != State::kMeetingDetail &&
                 state_ != State::kMeetingActions)) {
                Serial.println("ERR BAD_STATE sync requires idle configured recorder");
            } else {
                usbRequestSync();
                Serial.println("OK SYNC");
            }
            return;
        case ProvisioningAction::kSdInfo: {
            if (isBusy() || sync_.isActive()) {
                Serial.println("ERR BUSY recorder or upload owns SD");
                return;
            }
            const StorageCardInfo info = storage_.cardInfo();
            Serial.printf(
                "SD {\"mounted\":%s,\"card_type\":%u,"
                "\"capacity_bytes\":%llu,\"used_bytes\":%llu,"
                "\"sectors\":%lu,\"sector_size\":%lu}\n",
                info.mounted ? "true" : "false",
                static_cast<unsigned>(info.cardType),
                static_cast<unsigned long long>(info.capacityBytes),
                static_cast<unsigned long long>(info.usedBytes),
                static_cast<unsigned long>(info.sectors),
                static_cast<unsigned long>(info.sectorSize));
            Serial.println("OK SD INFO");
            return;
        }
        case ProvisioningAction::kSdFormat:
            sync_.cancel();
            if (isBusy() || !sync_.waitForIdle(2000)) {
                Serial.println("ERR BUSY recorder or upload is active");
            } else if (!storage_.formatIfEmpty()) {
                Serial.println("ERR SD_FORMAT format or mount failed");
            } else {
                recoverSessions();
                scanFiles();
                refreshMeetingCatalog();
                sync_.requestSync();
                state_ = State::kBrowsing;
                message_ = "SD ready.";
                forceRedraw_ = true;
                Serial.println("OK SD FORMAT");
            }
            return;
        case ProvisioningAction::kScreenshot:
            if (isBusy() || sync_.isActive()) {
                Serial.print(
                    "ERR BUSY screenshot requires idle recorder\n");
            } else {
                writeScreenshotPpm();
            }
            return;
        case ProvisioningAction::kKey: {
            const bool playbackControl =
                command.value == "LEFT" || command.value == "RIGHT" ||
                command.value == "UP" || command.value == "DOWN" ||
                command.value == "ENTER" || command.value == "ESC";
            const bool wifiShortcutRoutes =
                state_ == State::kHome || state_ == State::kBrowsing ||
                state_ == State::kMeetingDetail || state_ == State::kMeetingActions ||
                (state_ == State::kError && !deletionRecoveryBlocked_);
            const bool wifiHandoff = usbWifiHandoffAllowed(
                command.value.c_str(), wifiShortcutRoutes,
                state_ == State::kHome && selectedHomeTile_ == HomeTile::kWifi,
                state_ == State::kWifiSetup && wifiSetup_.isWaitingForSync());
            if ((sync_.isActive() && !wifiHandoff) || state_ == State::kRecording ||
                state_ == State::kSaving ||
                (state_ == State::kPlaying && !playbackControl)) {
                Serial.println("ERR BUSY key requires idle UI");
                return;
            }
            const InputEvent event = InputController::fromUsbKey(command.value);
            handleInput(event);
            draw();
            Serial.println("OK KEY " + command.value);
            return;
        }
        case ProvisioningAction::kSetWifiSsid:
            // Stage the pair so an already provisioned open-network config
            // cannot start syncing between the SSID and password commands.
            wifiSsid_ = command.value;
            saved = true;
            break;
        case ProvisioningAction::kSetWifiPassword:
            saved = sync_.setWifiCredentials(
                wifiSsid_.length() > 0 ? wifiSsid_ : sync_.wifiSsid(),
                command.value);
            if (saved) wifiSsid_ = "";
            break;
        case ProvisioningAction::kSetEndpoint:
            saved = sync_.setEndpoint(command.value);
            break;
        case ProvisioningAction::kSetToken:
            saved = sync_.setToken(command.value);
            break;
        case ProvisioningAction::kSetCaPem:
            saved = sync_.setCaPem(command.value);
            break;
        default:
            Serial.println("ERR UNKNOWN_COMMAND unsupported command");
            return;
    }
    if (saved) {
        Serial.printf("OK CONFIG %s\n", command.field);
        forceRedraw_ = true;
    } else {
        Serial.println("ERR CONFIG_WRITE value rejected or NVS write failed");
    }
}

bool RecorderApp::usbStartRecording()
{
    return (state_ == State::kHome || state_ == State::kBrowsing ||
            state_ == State::kMeetingDetail ||
            state_ == State::kMeetingActions) && startRecording();
}

void RecorderApp::usbStopRecording()
{
    if (state_ == State::kRecording) {
        stopRecording(true);
    }
}

void RecorderApp::usbRequestSync()
{
    if (deletionRecoveryBlocked_) {
        message_ = "Сначала завершите удаление встречи";
    } else if (state_ != State::kHome && state_ != State::kBrowsing &&
        state_ != State::kMeetingDetail &&
        state_ != State::kMeetingActions) {
        message_ = "Sync waits until recorder is idle.";
    } else if (sync_.isActive()) {
        message_ = "Upload already active.";
    } else if (!sync_.isConfigured()) {
        message_ = "Set Wi-Fi and provision token by USB.";
    } else {
        sync_.requestSync();
        message_ = "Upload queued.";
    }
    forceRedraw_ = true;
}

void RecorderApp::writeScreenshotPpm()
{
    forceRedraw_ = true;
    draw();
    constexpr int width = 240;
    constexpr int height = 135;
    constexpr std::size_t ppmHeaderBytes = 15;
    constexpr std::size_t pixelBytes = width * height * 3;
    Serial.printf("SCREENSHOT PPM %d %d %lu\n", width, height,
                  static_cast<unsigned long>(ppmHeaderBytes + pixelBytes));
    Serial.print("P6\n240 135\n255\n");
    lgfx::bgr888_t pixels[width];
    std::uint8_t rgb[width * 3];
    for (int y = 0; y < height; ++y) {
        recorderCanvas.readRectRGB(0, y, width, 1, pixels);
        for (int x = 0; x < width; ++x) {
            rgb[x * 3] = pixels[x].r;
            rgb[x * 3 + 1] = pixels[x].g;
            rgb[x * 3 + 2] = pixels[x].b;
        }
        Serial.write(rgb, sizeof(rgb));
    }
    Serial.print("\nOK SCREENSHOT\n");
}

String RecorderApp::usbStatusJson() const
{
    const SyncSnapshot status = sync_.snapshot();
    const bool playbackActive = playbackSequence_.active();
    const bool recordingState = state_ == State::kRecording ||
                                state_ == State::kSaving;
    StorageCardInfo sd;
    if (isBusy() || sync_.isActive()) {
        sd.mounted = storage_.isMounted();
    } else {
        sd = storage_.cardInfo();
    }
    const char* appState =
        state_ == State::kRecording ? "recording" :
        state_ == State::kSaving ? "saving" :
        state_ == State::kPlaying ? "playing" :
        state_ == State::kWifiSetup ? "wifi_setup" :
        state_ == State::kError ? "error" : "idle";
    const char* screen =
        state_ == State::kHome ? "home" :
        state_ == State::kBrowsing ? "meetings" :
        state_ == State::kMeetingDetail ? "detail" :
        state_ == State::kMeetingActions ? "actions" :
        state_ == State::kSavedActions ? "saved" :
        state_ == State::kDeleteConfirm ? "delete" :
        state_ == State::kRecording ? "recording" :
        state_ == State::kSaving ? "saving" :
        state_ == State::kPlaying ? "playing" :
        state_ == State::kSettings ? "settings" :
        state_ == State::kWifiSetup ? "wifi" :
        state_ == State::kRename ? "rename" :
        state_ == State::kHelp ? "help" : "error";
    const MeetingEntry* selectedMeeting = selectedMeetingEntry();
    const String selectedMeetingId =
        state_ == State::kDeleteConfirm
            ? deleteMeetingId_
            : (selectedMeeting == nullptr
                   ? String("")
                   : String(selectedMeeting->sessionId.c_str()));
    const unsigned menuIndex =
        state_ == State::kSavedActions ? selectedSavedAction_ :
        state_ == State::kMeetingActions ? selectedMeetingAction_ :
        state_ == State::kDeleteConfirm ? selectedDeleteChoice_ : 0;
    String result = "{\"device_id\":\"" + sync_.deviceId() +
        "\",\"configured\":" +
        String(sync_.isConfigured() ? "true" : "false") +
        ",\"app_state\":\"" + appState +
        "\",\"screen\":\"" + screen +
        "\",\"selected_meeting\":\"" +
        jsonEscape(selectedMeetingId.c_str()) +
        "\",\"saved_session\":\"" + jsonEscape(savedMeetingId_.c_str()) +
        "\",\"menu_index\":" + String(menuIndex) +
        ",\"sync_state\":\"" + sync_.stateText() +
        "\",\"sd_mounted\":" + String(sd.mounted ? "true" : "false") +
        ",\"session\":\"" + status.sessionId +
        "\",\"acknowledged\":" + String(status.acknowledged) +
        ",\"total\":" + String(status.total) +
        ",\"detail\":\"" + jsonEscape(status.detail) + "\"" +
        ",\"epoch\":" +
        String(static_cast<unsigned long>(std::time(nullptr))) +
        ",\"heap_free\":" + String(ESP.getFreeHeap()) +
        ",\"heap_max_alloc\":" + String(ESP.getMaxAllocHeap()) +
        ",\"wifi_profile_count\":" + String(sync_.wifiProfileCount()) +
        ",\"wifi_connected_ssid\":\"" +
        jsonEscape(sync_.connectedWifiSsid().c_str()) + "\"" +
        ",\"remote_index_limited\":" +
        String(remoteIndexLimited_ ? "true" : "false") +
        ",\"playback_part\":" +
        String(playbackActive ? playbackSequence_.index() + 1 : 0) +
        ",\"playback_parts\":" +
        String(playbackActive ? playbackSequence_.count() : 0) +
        ",\"recording_session\":\"" +
        (recordingState ? jsonEscape(currentPath_.c_str()) : String("")) +
        "\",\"recorded_bytes\":" +
        String(recordingState
                   ? recordingBytes_.load(std::memory_order_relaxed)
                   : 0) +
        "}";
    return result;
}

void RecorderApp::openWifiSetup()
{
    selectedHomeTile_ = HomeTile::kWifi;
    state_ = State::kWifiSetup;
    wifiSetup_.begin(sync_);
    message_ = "Scanning for Wi-Fi networks.";
    forceRedraw_ = true;
}

void RecorderApp::handleWifiSetupInput(const InputEvent& event)
{
    wifiSetup_.update(event);
    if (!wifiSetup_.isFinished()) {
        return;
    }
    state_ = State::kHome;
    if (event.record) {
        if (!startRecording()) wifiSetup_.resumeInterruptedSync();
        return;
    }
    if (wifiSetup_.succeeded() && sync_.isConfigured()) {
        if (!wifiSetup_.resumeInterruptedSync()) sync_.requestSync();
        message_ = "Wi-Fi connected. Upload queued.";
    } else if (wifiSetup_.succeeded()) {
        message_ = "Wi-Fi saved. Provision server token by USB.";
    } else {
        wifiSetup_.resumeInterruptedSync();
        message_ = "Wi-Fi setup canceled.";
    }
    forceRedraw_ = true;
}

void RecorderApp::openHelp()
{
    helpPage_ = 0;
    deleteConfirm_ = false;
    deleteConfirmName_ = "";
    state_ = State::kHelp;
    message_ = "Help";
    forceRedraw_ = true;
}

void RecorderApp::handleHelpInput(const InputEvent& event)
{
    constexpr std::uint8_t kHelpPageCount = 5;
    if (event.back || event.confirm || event.help) {
        state_ = State::kHome;
        message_ = "Help closed.";
        forceRedraw_ = true;
        return;
    }
    if (event.left || event.up) {
        helpPage_ = static_cast<std::uint8_t>(
            (helpPage_ + kHelpPageCount - 1) % kHelpPageCount);
        forceRedraw_ = true;
    } else if (event.right || event.down) {
        helpPage_ =
            static_cast<std::uint8_t>((helpPage_ + 1) % kHelpPageCount);
        forceRedraw_ = true;
    }
}

void RecorderApp::updateBattery(bool force)
{
    const unsigned long now = millis();
    if (!force && now - lastBatteryReadMs_ < 5000) {
        return;
    }
    lastBatteryReadMs_ = now;
    battery_ = power_.readBattery();
    forceRedraw_ = true;
}

bool RecorderApp::shouldAutoSaveForLowBattery() const
{
    return settings_.lowBatterySavePercent > 0 && battery_.valid &&
           battery_.levelPercent <= settings_.lowBatterySavePercent;
}

void RecorderApp::setError(const String& message)
{
    if (state_ == State::kRecording) {
        stopRecording(false);
    } else if (state_ == State::kPlaying) {
        stopPlayback();
    }
    state_ = State::kError;
    message_ = message;
    forceRedraw_ = true;
    Serial.println("[RECORDER] " + message);
}

}  // namespace cardputer_recorder
