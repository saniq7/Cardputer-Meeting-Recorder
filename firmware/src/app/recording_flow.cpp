#include "recorder/recorder_app.h"

#include "recorder/app/app_shared.h"

namespace cardputer_recorder {

bool RecorderApp::isBusy() const
{
    return state_ == State::kRecording || state_ == State::kSaving ||
           state_ == State::kPlaying;
}

void RecorderApp::recoverSessions()
{
    if (isBusy() || sync_.isActive() || !storage_.isMounted()) return;
    if (!recoverPendingDeletions()) return;
    const SessionRecoveryResult result = RecordingSession::recover(storage_);
    if (result.recoveredSegments != 0 || result.unresolvedFiles != 0) {
        Serial.printf("[RECORDER] Recovery finalized=%lu unresolved=%lu\n",
            static_cast<unsigned long>(result.recoveredSegments),
            static_cast<unsigned long>(result.unresolvedFiles));
        message_ = result.unresolvedFiles != 0
                       ? "Partial audio retained; SD recovery needed."
                       : "Interrupted recording recovered.";
        forceRedraw_ = true;
    }
}

bool RecorderApp::startRecording()
{
    if (deletionRecoveryBlocked_) {
        message_ = "Сначала завершите удаление встречи";
        forceRedraw_ = true;
        return false;
    }
    sync_.cancel();
    if (!sync_.waitForIdle(2000)) {
        message_ = "Upload stopping; press R again.";
        forceRedraw_ = true;
        return false;
    }
    if (!storage_.isMounted()) {
        if (!storage_.remount()) {
            setError("E1: microSD mount failed.");
            return false;
        }
        recoverSessions();
        if (deletionRecoveryBlocked_) return false;
    }
    const std::uint64_t capacity = storage_.capacityBytes();
    const std::uint64_t used = storage_.usedBytes();
    if (capacity <= used || capacity - used < kMinimumFreeBytes) {
        setError("E2: Not enough SD space.");
        return false;
    }
    if (!session_.begin(storage_)) {
        setError(session_.lastError());
        return false;
    }
    audioHistogram_.reset();
    currentPath_ = session_.id();
    if (!audio_.startCapture(kAudioFormat)) {
        session_.finish(true);
        currentPath_ = "";
        setError("E5: Microphone start failed.");
        return false;
    }

    captureActiveHead_ = 0;
    captureActiveCount_ = 0;
    captureQueueActive_ = false;
    captureStarvationCount_ = 0;
    recordingLevel_.store(0, std::memory_order_relaxed);
    recordingBytes_.store(0, std::memory_order_relaxed);
    recordingNoiseFloor_ = 0.0F;
    lowBatteryAutoSave_ = false;
    recordingRecovered_ = false;
    if (!startCaptureWriter() || !primeCapture()) {
        stopCaptureWriter();
        session_.finish(true);
        audio_.stop();
        currentPath_ = "";
        setError("E6: Capture queue start failed.");
        return false;
    }

    const unsigned long captureWaitStartedMs = millis();
    while (audio_.captureQueueLevel() == 0 &&
           millis() - captureWaitStartedMs < kCaptureStartTimeoutMs) {
        delay(1);
    }
    if (audio_.captureQueueLevel() == 0) {
        stopCaptureWriter();
        session_.finish(true);
        audio_.stop();
        currentPath_ = "";
        setError("E7: Mic start timeout.");
        return false;
    }
    captureQueueActive_ = true;
    state_ = State::kRecording;
    operationStartedMs_ = millis();
    message_ = "Recording. Enter/Esc to save.";
    Serial.printf("[RECORDER] Session %s started; segment=300s\n", session_.id());
    forceRedraw_ = true;
    return true;
}

void RecorderApp::serviceRecording()
{
    if (captureWriterFailed_.load(std::memory_order_acquire)) {
        stopRecording(false);
        return;
    }
    if (shouldAutoSaveForLowBattery()) {
        lowBatteryAutoSave_ = true;
        message_ = "Low battery: saving...";
        stopRecording(true);
        return;
    }
    const std::size_t queueLevel = audio_.captureQueueLevel();
    if (!captureQueueActive_) {
        if (queueLevel > 0) captureQueueActive_ = true;
        return;
    }
    if (queueLevel == 0 && captureActiveCount_ > 0) {
        ++captureStarvationCount_;
        Serial.printf("[RECORDER] Capture queue starved count=%lu\n",
            static_cast<unsigned long>(captureStarvationCount_));
    }
    if (!serviceCompletedCapture(true)) {
        Serial.println("[RECORDER] Capture buffer overflow; retaining audio.");
        stopRecording(false);
    }
}

bool RecorderApp::drainRecording()
{
    const unsigned long startedMs = millis();
    while (captureActiveCount_ > 0 &&
           millis() - startedMs < kCaptureDrainTimeoutMs) {
        if (!serviceCompletedCapture(false)) return false;
        if (captureActiveCount_ > 0) delay(1);
    }
    return captureActiveCount_ == 0;
}

void RecorderApp::stopRecording(bool keepFile)
{
    // keepFile=false now means interrupted capture, never permission to discard
    // a meeting. Drain any available buffers while the SD task is still healthy.
    const bool drained = !captureWriterFailed_.load(std::memory_order_acquire) &&
                         drainRecording();
    stopCaptureWriter();
    recordingRecovered_ = !keepFile || !drained || captureStarvationCount_ != 0 ||
                          captureWriterFailed_.load(std::memory_order_acquire);

    // Close and sync storage before codec teardown; upstream ADV hardware can
    // otherwise leave later recordings with a zero-length FAT directory entry.
    const bool saved = session_.finish(recordingRecovered_);
    const std::uint64_t bytes = session_.dataSize();
    saveTotalBytes_ = static_cast<std::uint32_t>(bytes > UINT32_MAX ? UINT32_MAX : bytes);
    recordingBytes_.store(saveTotalBytes_, std::memory_order_relaxed);
    audio_.stop();
    captureActiveCount_ = 0;
    captureQueueActive_ = false;
    Serial.printf("[RECORDER] Session %s saved=%u recovered=%u bytes=%llu queue_peak=%u/%u\n",
        session_.id(), saved, recordingRecovered_,
        static_cast<unsigned long long>(bytes),
        static_cast<unsigned>(captureWriterQueuePeak_),
        static_cast<unsigned>(kAudioBufferCount));
    state_ = State::kSaving;
    forceRedraw_ = true;
    draw();
    if (!saved) {
        finishSaving(false, session_.lastError());
        return;
    }
    if (!beginSaving()) finishSaving(false, "No audio captured.");
}

bool RecorderApp::beginSaving()
{
    saveCopiedBytes_ = saveTotalBytes_;
    if (saveTotalBytes_ == 0) return false;
    saveAwaitingSettle_ = true;
    saveSettledAtMs_ = millis() + kSaveSettleMs;
    message_ = "Meeting saved to SD.";
    return true;
}

void RecorderApp::serviceSaving()
{
    if (saveAwaitingSettle_ &&
        static_cast<std::int32_t>(millis() - saveSettledAtMs_) >= 0) {
        saveAwaitingSettle_ = false;
        finishSaving(true, "");
    }
}

void RecorderApp::finishSaving(bool success, const String& detail)
{
    if (success) {
        savedMeetingId_ = session_.id();
        savedMeetingDurationMs_ = static_cast<std::uint32_t>(
            recordingBytes_.load(std::memory_order_relaxed) / 32U);
        savedMeetingTitle_ = "Запись сохранена";
        selectedSavedAction_ = 0;
        savedActionsStartedMs_ = millis();
        state_ = State::kSavedActions;
        sync_.requestSync();
        message_ = recordingRecovered_ ? "Запись восстановлена" :
                   lowBatteryAutoSave_ ? "Запись сохранена при низком заряде" :
                                         "Запись сохранена";
    } else {
        message_ = detail.length() > 0 ? detail : "Audio retained; recovery needed.";
        state_ = State::kError;
        Serial.printf("[RECORDER] Session retained: %s\n", message_.c_str());
    }
    saveTotalBytes_ = 0;
    saveCopiedBytes_ = 0;
    lowBatteryAutoSave_ = false;
    saveSettledAtMs_ = 0;
    saveAwaitingSettle_ = false;
    if (storage_.isMounted()) {
        scanFiles();
        refreshMeetingCatalog();
        if (success) {
            const MeetingEntry* saved = selectedMeetingEntry();
            if (saved != nullptr && saved->sessionId == savedMeetingId_.c_str()) {
                savedMeetingTitle_ = saved->title.c_str();
            }
        }
    }
    currentPath_ = "";
    forceRedraw_ = true;
}

}  // namespace cardputer_recorder
