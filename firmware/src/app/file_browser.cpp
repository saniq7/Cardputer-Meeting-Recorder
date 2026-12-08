#include "recorder/recorder_app.h"

#include <algorithm>

#include "recorder/app/app_shared.h"
#include "recorder/media/file_naming.h"
#include "recorder/media/session_format.h"
#include "recorder/meetings/meeting_deletion.h"
#include "recorder/network/session_sync_policy.h"

namespace cardputer_recorder {
namespace {

constexpr const char* kLockIndexPath = "/RECORDER.LCK";

bool isManagedRecording(const String& filename)
{
    ManagedSessionFile parsed;
    return parseManagedSessionFile(filename.c_str(), parsed) &&
           parsed.kind == SessionFileKind::kWav;
}

}  // namespace

void RecorderApp::deleteSelected()
{
    if (files_.empty() || selected_ < 0 ||
        selected_ >= static_cast<int>(files_.size())) {
        return;
    }
    const String filename = files_[selected_];
    if (isManagedRecording(filename)) {
        message_ = "Hermes session recordings are retained.";
        deleteConfirm_ = false;
        forceRedraw_ = true;
        return;
    }
    if (isLocked(filename)) {
        message_ = "Locked";
        deleteConfirm_ = false;
        forceRedraw_ = true;
        return;
    }
    if (!deleteConfirm_ || deleteConfirmName_ != filename) {
        deleteConfirm_ = true;
        deleteConfirmName_ = filename;
        message_ = "ENTER confirms delete.";
        forceRedraw_ = true;
        return;
    }

    const String path = "/" + filename;
    if (!storage_.remove(path.c_str())) {
        setError("Could not delete recording.");
        return;
    }
    message_ = "Deleted " + filename;
    deleteConfirm_ = false;
    deleteConfirmName_ = "";
    scanFiles();
    forceRedraw_ = true;
}
void RecorderApp::toggleLockSelected()
{
    if (files_.empty() || selected_ < 0 ||
        selected_ >= static_cast<int>(files_.size())) {
        return;
    }

    const String filename = files_[selected_];
    auto found = std::find(lockedFiles_.begin(), lockedFiles_.end(),
                           filename);
    if (found == lockedFiles_.end()) {
        lockedFiles_.push_back(filename);
        message_ = "Locked " + filename;
    } else {
        lockedFiles_.erase(found);
        message_ = "Unlocked " + filename;
    }
    deleteConfirm_ = false;
    if (!saveLocks()) {
        setError("Could not save locks.");
        return;
    }
    forceRedraw_ = true;
}
bool RecorderApp::isLocked(const String& filename) const
{
    return std::find(lockedFiles_.begin(), lockedFiles_.end(), filename) !=
           lockedFiles_.end();
}
void RecorderApp::loadLocks()
{
    lockedFiles_.clear();
    File file = storage_.open(kLockIndexPath, FILE_READ);
    if (!file) {
        return;
    }
    while (file.available()) {
        String name = file.readStringUntil('\n');
        name.trim();
        name.toUpperCase();
        if (name.endsWith(".WAV") &&
            std::find(lockedFiles_.begin(), lockedFiles_.end(), name) ==
                lockedFiles_.end()) {
            lockedFiles_.push_back(name);
        }
    }
    file.close();
}
bool RecorderApp::saveLocks()
{
    if (storage_.exists(kLockIndexPath)) {
        storage_.remove(kLockIndexPath);
    }
    if (lockedFiles_.empty()) {
        return true;
    }

    File file = storage_.open(kLockIndexPath, FILE_WRITE);
    if (!file) {
        return false;
    }
    for (const String& name : lockedFiles_) {
        file.println(name);
    }
    file.close();
    return true;
}
void RecorderApp::scanFiles()
{
    // MeetingCatalog owns the bounded SD index. Keep this legacy vector as a
    // one-file playback handoff only; never duplicate every WAV name in RAM.
    files_.clear();
    selected_ = 0;
    loadLocks();
    deleteConfirm_ = false;
    deleteConfirmName_ = "";
}

bool RecorderApp::refreshMeetingCatalog()
{
    if (deletionRecoveryBlocked_ || !storage_.isMounted() || isBusy() ||
        sync_.isActive()) {
        catalogRefreshPending_ = storage_.isMounted();
        return false;
    }

    std::string selectedId;
    if (isSessionId(currentPath_.c_str())) {
        selectedId = currentPath_.c_str();
    } else if (const MeetingEntry* selected = selectedMeetingEntry()) {
        selectedId = selected->sessionId;
    }
    if (!meetings_.refresh(storage_)) {
        message_ = String("Meeting list: ") + meetings_.lastError();
        catalogRefreshPending_ = true;
        forceRedraw_ = true;
        return false;
    }
    // Cache the durable disclosure fact while this method already owns an
    // idle SD window. A malformed marker is treated conservatively as limited.
    remoteIndexLimited_ = storage_.exists(kRemoteIndexLimitMarkerPath);
    catalogRefreshPending_ = false;
    const auto& rows = meetings_.entries();
    if (rows.empty()) {
        selectedMeeting_ = 0;
        selectedSegment_ = 0;
        return true;
    }
    bool restored = false;
    for (std::size_t index = 0; index < rows.size(); ++index) {
        if (rows[index].sessionId == selectedId) {
            selectedMeeting_ = static_cast<int>(index);
            restored = true;
            break;
        }
    }
    if (!restored && selectedMeeting_ >= static_cast<int>(rows.size())) {
        selectedMeeting_ = static_cast<int>(rows.size()) - 1;
    }
    const MeetingEntry* selected = selectedMeetingEntry();
    if (selected == nullptr || selected->filenames.empty()) {
        selectedSegment_ = 0;
    } else if (selectedSegment_ >=
               static_cast<int>(selected->filenames.size())) {
        selectedSegment_ = static_cast<int>(selected->filenames.size()) - 1;
    }
    forceRedraw_ = true;
    return true;
}

const MeetingEntry* RecorderApp::selectedMeetingEntry() const
{
    const auto& rows = meetings_.entries();
    if (rows.empty() || selectedMeeting_ < 0 ||
        selectedMeeting_ >= static_cast<int>(rows.size())) {
        return nullptr;
    }
    return &rows[static_cast<std::size_t>(selectedMeeting_)];
}

bool RecorderApp::selectMeetingById(const String& sessionId)
{
    const auto& rows = meetings_.entries();
    const std::size_t index = findExactMeetingIndex(
        rows, std::string(sessionId.c_str()));
    if (index >= rows.size()) return false;
    selectedMeeting_ = static_cast<int>(index);
    return true;
}

void RecorderApp::returnHome()
{
    state_ = State::kHome;
    savedMeetingId_ = "";
    savedMeetingTitle_ = "";
    savedMeetingDurationMs_ = 0;
    savedActionsStartedMs_ = 0;
    deleteMeetingId_ = "";
    deleteMeetingTitle_ = "";
    deleteMeetingDate_ = "";
    deleteFromHermes_ = false;
    selectedDeleteChoice_ = 0;
    selectedMeetingAction_ = 0;
    renameOriginalName_ = "";
    renameText_ = "";
    message_ = storage_.isMounted() ? "Готов к записи"
                                    : "Нет карты памяти";
    forceRedraw_ = true;
}

void RecorderApp::activateHomeTile()
{
    switch (selectedHomeTile_) {
        case HomeTile::kRecord:
            startRecording();
            break;
        case HomeTile::kMeetings:
            returnToMeetings();
            break;
        case HomeTile::kWifi:
            openWifiSetup();
            break;
        case HomeTile::kSettings:
            openSettings();
            break;
    }
}

bool RecorderApp::recoverPendingDeletions()
{
    std::string error;
    if (recoverPendingMeetingDeletions(storage_, error)) {
        deletionRecoveryBlocked_ = false;
        return true;
    }
    deletionRecoveryBlocked_ = true;
    state_ = State::kError;
    message_ = error.empty()
                   ? "Не удалось завершить удаление встречи"
                   : String(error.c_str());
    forceRedraw_ = true;
    return false;
}

void RecorderApp::returnToMeetings()
{
    state_ = State::kBrowsing;
    selectedHomeTile_ = HomeTile::kMeetings;
    selectedMeetingAction_ = 0;
    renameOriginalName_ = "";
    renameText_ = "";
    message_ = storage_.isMounted() ? "Выберите встречу"
                                    : "Нет карты памяти";
    forceRedraw_ = true;
}

void RecorderApp::openMeetingDetail()
{
    const MeetingEntry* meeting = selectedMeetingEntry();
    if (meeting == nullptr) return;
    selectedSegment_ = 0;
    state_ = State::kMeetingDetail;
    message_ = "LEFT/RIGHT segment  P play  N title";
    forceRedraw_ = true;
}

void RecorderApp::openMeetingActions()
{
    if (selectedMeetingEntry() == nullptr) return;
    selectedMeetingAction_ = 0;
    state_ = State::kMeetingActions;
    message_ = "Выберите действие";
    forceRedraw_ = true;
}

bool RecorderApp::authorizeSelectedMeeting()
{
    if (state_ == State::kSavedActions &&
        !selectMeetingById(savedMeetingId_)) {
        message_ = "Новая запись ещё не появилась в списке";
        forceRedraw_ = true;
        return false;
    }
    const MeetingEntry* meeting = selectedMeetingEntry();
    if (meeting == nullptr || meeting->legacy || !meeting->done ||
        meeting->partial) {
        message_ = "Эту встречу пока нельзя отправить";
        forceRedraw_ = true;
        return false;
    }
    if (meeting->remoteOnly) {
        message_ = "Встреча уже есть на сервере";
        forceRedraw_ = true;
        return false;
    }
    if (meeting->remoteDeleted || meeting->remoteDeletePending) {
        message_ = meeting->remoteDeleted ? "Удалено из Hermes"
                                          : "Удаление из Hermes уже в очереди";
        forceRedraw_ = true;
        return false;
    }
    const String remoteDeletePath =
        "/H" + String(meeting->sessionId.c_str()) + ".RDEL";
    const String remoteGonePath =
        "/H" + String(meeting->sessionId.c_str()) + ".RGONE";
    const bool rawRemoteGone = storage_.exists(remoteGonePath.c_str());
    const bool rawRemoteDelete = storage_.exists(remoteDeletePath.c_str());
    if (rawRemoteGone || rawRemoteDelete) {
        message_ = "Состояние удаления требует проверки";
        forceRedraw_ = true;
        return false;
    }
    sync_.cancel();
    if (isBusy() || !sync_.waitForIdle(2000)) {
        message_ = "Дождитесь завершения текущей операции";
        forceRedraw_ = true;
        return false;
    }
    char path[kSessionPathCapacity];
    if (!makeSessionSendPath(meeting->sessionId.c_str(), path,
                             sizeof(path))) {
        message_ = "Не удалось подготовить отправку";
        forceRedraw_ = true;
        return false;
    }

    bool alreadyAuthorized = false;
    File marker = storage_.open(path, FILE_READ);
    if (marker && marker.size() == 5) {
        char contents[5];
        const std::size_t read = marker.read(
            reinterpret_cast<std::uint8_t*>(contents), sizeof(contents));
        alreadyAuthorized = isValidSendIntent(contents, read, read == 5);
    }
    if (marker) marker.close();
    if (!alreadyAuthorized &&
        !storage_.writeDurableText(path, "send\n")) {
        message_ = "Не удалось сохранить разрешение на отправку";
        forceRedraw_ = true;
        return false;
    }

    char holdPath[kSessionPathCapacity];
    if (!makeSessionHoldPath(meeting->sessionId.c_str(), holdPath,
                             sizeof(holdPath))) {
        message_ = "Не удалось подготовить отправку";
        forceRedraw_ = true;
        return false;
    }
    if (storage_.exists(holdPath) && !storage_.remove(holdPath)) {
        message_ = "Не удалось снять режим только на устройстве";
        forceRedraw_ = true;
        return false;
    }

    refreshMeetingCatalog();
    sync_.requestSync();
    if (sync_.isConfigured()) {
        returnHome();
        message_ = "Встреча отправляется";
    } else {
        openWifiSetup();
        savedMeetingId_ = "";
        savedMeetingTitle_ = "";
        savedMeetingDurationMs_ = 0;
        message_ = "Разрешение сохранено. Настройте Wi-Fi";
    }
    forceRedraw_ = true;
    return true;
}

bool RecorderApp::holdSelectedMeeting()
{
    if (state_ == State::kSavedActions &&
        !selectMeetingById(savedMeetingId_)) {
        message_ = "Новая запись ещё не появилась в списке";
        forceRedraw_ = true;
        return false;
    }
    const MeetingEntry* meeting = selectedMeetingEntry();
    if (meeting == nullptr || meeting->legacy || meeting->remoteOnly) {
        message_ = "Локальная запись недоступна";
        forceRedraw_ = true;
        return false;
    }
    sync_.cancel();
    if (isBusy() || !sync_.waitForIdle(2000)) {
        message_ = "Не удалось остановить начавшуюся отправку";
        forceRedraw_ = true;
        return false;
    }

    const String syncPath = "/H" + String(meeting->sessionId.c_str()) +
                            ".SYNC";
    if (meeting->synced) {
        message_ = "Встреча уже принята сервером";
        forceRedraw_ = true;
        sync_.requestSync();
        return false;
    }
    if (storage_.exists(syncPath.c_str())) {
        message_ = "Состояние отправки требует проверки";
        forceRedraw_ = true;
        sync_.requestSync();
        return false;
    }
    char holdPath[kSessionPathCapacity];
    char sendPath[kSessionPathCapacity];
    if (!makeSessionHoldPath(meeting->sessionId.c_str(), holdPath,
                             sizeof(holdPath)) ||
        !makeSessionSendPath(meeting->sessionId.c_str(), sendPath,
                             sizeof(sendPath)) ||
        !storage_.writeDurableText(holdPath, "hold\n")) {
        message_ = "Не удалось сохранить режим только на устройстве";
        forceRedraw_ = true;
        return false;
    }
    if (storage_.exists(sendPath)) storage_.remove(sendPath);
    refreshMeetingCatalog();
    returnHome();
    message_ = "Останется только на Cardputer";
    forceRedraw_ = true;
    return true;
}

void RecorderApp::handleSavedActions(const InputEvent& event)
{
    if (event.back) {
        returnHome();
        sync_.requestSync();
        return;
    }
    if (event.up) {
        selectedSavedAction_ = static_cast<std::uint8_t>(
            moveMenuSelection(selectedSavedAction_, -1, 5));
        forceRedraw_ = true;
        return;
    }
    if (event.down) {
        selectedSavedAction_ = static_cast<std::uint8_t>(
            moveMenuSelection(selectedSavedAction_, 1, 5));
        forceRedraw_ = true;
        return;
    }
    if (event.sync) selectedSavedAction_ = 0;
    else if (event.renameMeeting) selectedSavedAction_ = 2;
    else if (!event.confirm) return;

    switch (selectedSavedAction_) {
        case 0:
            authorizeSelectedMeeting();
            break;
        case 1:
            holdSelectedMeeting();
            break;
        case 2:
            beginRenameSelected();
            break;
        case 3:
            returnHome();
            sync_.requestSync();
            break;
        default:
            openDeleteConfirm(State::kSavedActions, false);
            break;
    }
}

void RecorderApp::openDeleteConfirm(State returnState, bool fromHermes)
{
    if (isBusy() || sync_.isActive()) {
        message_ = "Удаление доступно после завершения операции";
        forceRedraw_ = true;
        return;
    }
    if (returnState == State::kSavedActions &&
        !selectMeetingById(savedMeetingId_)) {
        message_ = "Новая запись ещё не появилась в списке";
        forceRedraw_ = true;
        return;
    }
    const MeetingEntry* meeting = selectedMeetingEntry();
    if (meeting == nullptr) return;
    if (!fromHermes && meeting->filenames.empty()) {
        message_ = "Локального аудио уже нет";
        forceRedraw_ = true;
        return;
    }
    if (fromHermes &&
        (meeting->remoteDeleted || meeting->remoteDeletePending)) {
        message_ = meeting->remoteDeleted ? "Удалено из Hermes"
                                          : "Удаление из Hermes уже в очереди";
        forceRedraw_ = true;
        return;
    }
    deleteReturnState_ = returnState;
    deleteMeetingId_ = meeting->sessionId.c_str();
    deleteMeetingTitle_ = meeting->title.c_str();
    deleteMeetingDate_ = meetingMoscowDateLabel(meeting->startedEpoch).c_str();
    deleteFromHermes_ = fromHermes;
    selectedDeleteChoice_ = 0;
    state_ = State::kDeleteConfirm;
    message_ = fromHermes ? "Подтвердите удаление из Hermes"
                          : "Подтвердите удаление с Cardputer";
    forceRedraw_ = true;
}

void RecorderApp::handleDeleteConfirm(const InputEvent& event)
{
    if (event.back) {
        state_ = deleteReturnState_;
        selectedDeleteChoice_ = 0;
        deleteMeetingId_ = "";
        deleteMeetingTitle_ = "";
        deleteMeetingDate_ = "";
        deleteFromHermes_ = false;
        message_ = "Удаление отменено";
        forceRedraw_ = true;
        return;
    }
    if (event.up || event.left) {
        selectedDeleteChoice_ = static_cast<std::uint8_t>(
            moveMenuSelection(selectedDeleteChoice_, -1, 2));
        forceRedraw_ = true;
    } else if (event.down || event.right) {
        selectedDeleteChoice_ = static_cast<std::uint8_t>(
            moveMenuSelection(selectedDeleteChoice_, 1, 2));
        forceRedraw_ = true;
    } else if (event.confirm) {
        if (selectedDeleteChoice_ == 0) {
            state_ = deleteReturnState_;
            deleteMeetingId_ = "";
            deleteMeetingTitle_ = "";
            deleteMeetingDate_ = "";
            deleteFromHermes_ = false;
            message_ = "Удаление отменено";
            forceRedraw_ = true;
        } else {
            if (deleteFromHermes_) requestRemoteDeleteSelected();
            else deleteSelectedMeeting();
        }
    }
}

void RecorderApp::deleteSelectedMeeting()
{
    if (!selectMeetingById(deleteMeetingId_)) {
        state_ = deleteReturnState_;
        deleteMeetingId_ = "";
        message_ = "Выбранная встреча больше недоступна";
        forceRedraw_ = true;
        return;
    }
    const MeetingEntry* meeting = selectedMeetingEntry();
    if (meeting == nullptr) {
        state_ = deleteReturnState_;
        return;
    }
    sync_.cancel();
    if (isBusy() || !sync_.waitForIdle(2000)) {
        state_ = deleteReturnState_;
        message_ = "Удаление доступно после завершения операции";
        forceRedraw_ = true;
        return;
    }

    const MeetingEntry target = *meeting;
    const MeetingDeleteResult result = deleteLocalMeeting(storage_, target);
    if (!result.success) {
        deletionRecoveryBlocked_ = result.pending;
        state_ = State::kError;
        message_ = result.error.empty()
                       ? "Удаление не завершено; повторите позже"
                       : String(result.error.c_str());
        forceRedraw_ = true;
        return;
    }

    scanFiles();
    refreshMeetingCatalog();
    deleteMeetingId_ = "";
    if (deleteReturnState_ == State::kBrowsing) {
        deleteMeetingTitle_ = "";
        deleteMeetingDate_ = "";
        returnToMeetings();
    } else {
        returnHome();
    }
    message_ = "Встреча удалена с Cardputer";
    forceRedraw_ = true;
}

bool RecorderApp::requestRemoteDeleteSelected()
{
    const State nextScreen = deleteReturnState_ == State::kBrowsing
                                 ? State::kBrowsing : State::kMeetingDetail;
    if (!selectMeetingById(deleteMeetingId_)) {
        state_ = deleteReturnState_;
        message_ = "Выбранная встреча больше недоступна";
        deleteMeetingId_ = "";
        deleteMeetingTitle_ = "";
        deleteMeetingDate_ = "";
        deleteFromHermes_ = false;
        forceRedraw_ = true;
        return false;
    }
    const MeetingEntry* meeting = selectedMeetingEntry();
    if (meeting == nullptr || meeting->remoteDeleted) {
        state_ = nextScreen;
        message_ = "Уже удалено из Hermes";
        forceRedraw_ = true;
        return false;
    }
    if (sync_.isActive() ||
        !sync_.requestRemoteDelete(deleteMeetingId_)) {
        state_ = deleteReturnState_;
        message_ = "Не удалось поставить удаление в очередь";
        forceRedraw_ = true;
        return false;
    }
    refreshMeetingCatalog();
    state_ = nextScreen;
    message_ = "Удаление из Hermes в очереди";
    deleteMeetingId_ = "";
    deleteMeetingTitle_ = "";
    deleteMeetingDate_ = "";
    deleteFromHermes_ = false;
    forceRedraw_ = true;
    return true;
}

void RecorderApp::activateMeetingAction()
{
    switch (selectedMeetingAction_) {
        case 0:
            startSelectedMeetingSegment();
            break;
        case 1:
            beginRenameSelected();
            break;
        case 2:
            authorizeSelectedMeeting();
            break;
        case 3:
            openDeleteConfirm(State::kMeetingActions, false);
            break;
        case 4:
            openDeleteConfirm(State::kMeetingActions, true);
            break;
        default:
            state_ = State::kMeetingDetail;
            message_ = "Карточка встречи";
            forceRedraw_ = true;
            break;
    }
}

void RecorderApp::selectMeetingSegment(int offset)
{
    const MeetingEntry* meeting = selectedMeetingEntry();
    if (meeting == nullptr || meeting->filenames.empty()) return;
    const int count = static_cast<int>(meeting->filenames.size());
    selectedSegment_ = (selectedSegment_ + count + offset) % count;
    forceRedraw_ = true;
}

bool RecorderApp::startSelectedMeetingSegment(bool continuingMeeting)
{
    const MeetingEntry* meeting = selectedMeetingEntry();
    if (meeting == nullptr || meeting->filenames.empty() ||
        selectedSegment_ < 0 ||
        selectedSegment_ >= static_cast<int>(meeting->filenames.size())) {
        message_ = "No playable segment.";
        forceRedraw_ = true;
        return false;
    }
    if (sync_.isActive()) {
        message_ = "Sync owns SD. Press R to stop sync first.";
        forceRedraw_ = true;
        return false;
    }
    if (continuingMeeting &&
        (!playbackSequence_.active() ||
         playbackMeetingId_ != meeting->sessionId.c_str() ||
         playbackSequence_.count() != meeting->filenames.size() ||
         playbackSequence_.index() != static_cast<std::size_t>(selectedSegment_))) {
        message_ = "Встреча изменилась, воспроизведение остановлено";
        return false;
    }

    String filename = meeting->filenames[static_cast<std::size_t>(
        selectedSegment_)].c_str();
    if (filename.startsWith("/")) filename.remove(0, 1);
    const String path = "/" + filename;
    if (!storage_.exists(path.c_str())) {
        message_ = "Segment is no longer available.";
        catalogRefreshPending_ = true;
        forceRedraw_ = true;
        return false;
    }
    files_.clear();
    files_.push_back(filename);
    selected_ = 0;
    if (!continuingMeeting) {
        if (!playbackSequence_.begin(static_cast<std::size_t>(selectedSegment_),
                                      meeting->filenames.size())) {
            message_ = "Не удалось открыть части встречи";
            forceRedraw_ = true;
            return false;
        }
        playbackMeetingId_ = meeting->sessionId.c_str();
        playbackMeetingTitle_ = meetingFallbackTitle(meeting->title,
            meeting->sessionId, meeting->sequence).c_str();
    }
    return startPlayback(continuingMeeting);
}
bool RecorderApp::chooseRecordingPath(char* path, std::size_t capacity)
{
    for (std::uint32_t index = 1; index <= 9999; ++index) {
        if (!makeRecordingPath(index, path, capacity)) {
            return false;
        }
        if (!storage_.exists(path)) {
            return true;
        }
    }
    return false;
}
String RecorderApp::storageUsageText() const
{
    if (!storage_.isMounted()) {
        return "SD unavailable";
    }
    const std::uint64_t capacity = storage_.capacityBytes();
    const std::uint64_t used = storage_.usedBytes();
    if (capacity == 0 || used > capacity) {
        return "SD size unknown";
    }
    return "FREE " + formatByteCount(capacity - used) + " / " +
           formatByteCount(capacity);
}
String RecorderApp::selectedRecordingDetail()
{
    if (files_.empty() || selected_ < 0 ||
        selected_ >= static_cast<int>(files_.size())) {
        return storageUsageText();
    }

    const String path = "/" + files_[selected_];
    const std::uint32_t size = storage_.fileSize(path.c_str());
    String detail = formatByteCount(size);

    File file = storage_.open(path.c_str(), FILE_READ);
    WavReader detailReader;
    if (detailReader.begin(file)) {
        const WavInfo& wav = detailReader.info();
        const std::uint32_t bytesPerSecond =
            wav.spec.sampleRate * wav.spec.channels *
            (wav.spec.bitsPerSample / 8);
        if (bytesPerSecond > 0) {
            const unsigned long durationMs =
                static_cast<unsigned long>(
                    static_cast<std::uint64_t>(wav.dataSize) * 1000ULL /
                    bytesPerSecond);
            detail += "  " + formatTime(durationMs);
        }
        detailReader.end();
    } else if (file) {
        file.close();
    }
    return detail + "  " + storageUsageText();
}
void RecorderApp::beginRenameSelected()
{
    if (state_ == State::kSavedActions &&
        !selectMeetingById(savedMeetingId_)) {
        message_ = "Новая запись ещё не появилась в списке";
        forceRedraw_ = true;
        return;
    }
    const MeetingEntry* meeting = selectedMeetingEntry();
    if (meeting == nullptr) return;
    if (meeting->legacy) {
        message_ = "Для старой записи название недоступно";
        forceRedraw_ = true;
        return;
    }
    renameReturnState_ = state_;
    renameOriginalName_ = meeting->sessionId.c_str();
    renameText_ = meeting->title.c_str();
    state_ = State::kRename;
    message_ = "Введите понятное название";
    forceRedraw_ = true;
}
void RecorderApp::handleRenameInput(const InputEvent& event)
{
    if (event.back) {
        state_ = renameReturnState_;
        renameOriginalName_ = "";
        renameText_ = "";
        message_ = "Название не изменено";
        forceRedraw_ = true;
        return;
    }
    if (event.deletePressed && renameText_.length() > 0) {
        renameText_.remove(renameText_.length() - 1);
        forceRedraw_ = true;
    }
    for (std::size_t index = 0; index < event.text.length(); ++index) {
        const char character = event.text[index];
        if (character < 0x20 || character > 0x7e ||
            renameText_.length() >= 48) {
            continue;
        }
        renameText_ += character;
        forceRedraw_ = true;
    }
    if (event.confirm) {
        commitRename();
    }
}
void RecorderApp::commitRename()
{
    renameText_.trim();
    if (renameText_.length() == 0) {
        message_ = "Введите название";
        forceRedraw_ = true;
        return;
    }

    if (!selectMeetingById(renameOriginalName_)) {
        state_ = renameReturnState_;
        renameOriginalName_ = "";
        renameText_ = "";
        message_ = "Встреча больше недоступна";
        forceRedraw_ = true;
        return;
    }
    const MeetingEntry* meeting = selectedMeetingEntry();
    if (meeting == nullptr) return;
    if (meeting->title == renameText_.c_str()) {
        state_ = renameReturnState_;
        renameOriginalName_ = "";
        renameText_ = "";
        message_ = "Название не изменилось";
        forceRedraw_ = true;
        return;
    }
    if (sync_.isActive()) {
        message_ = "Дождитесь окончания отправки";
        forceRedraw_ = true;
        return;
    }
    if (!meetings_.rename(storage_, meeting->sessionId,
                          std::string(renameText_.c_str()))) {
        message_ = String("Не удалось сохранить: ") + meetings_.lastError();
        forceRedraw_ = true;
        return;
    }
    state_ = renameReturnState_;
    if (renameReturnState_ == State::kSavedActions) {
        savedMeetingTitle_ = renameText_;
    }
    message_ = "Название сохранено";
    renameOriginalName_ = "";
    renameText_ = "";
    forceRedraw_ = true;
}

}  // namespace cardputer_recorder
