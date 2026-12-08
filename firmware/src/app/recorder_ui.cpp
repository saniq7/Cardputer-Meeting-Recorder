#include "recorder/recorder_app.h"

#include "recorder/app/app_shared.h"
#include "recorder/app/meeting_views.h"
#include "recorder/visuals/visual_renderers.h"

namespace cardputer_recorder {
namespace {

String clippedText(M5Canvas& display, const String& value, int width)
{
    if (display.textWidth(value) <= width) return value;
    String result = value;
    while (result.length() > 0 && display.textWidth(result + "...") > width) {
        std::size_t start = result.length() - 1;
        while (start > 0 &&
               (static_cast<unsigned char>(result[start]) & 0xC0) == 0x80) {
            --start;
        }
        result.remove(start);
    }
    return result + "...";
}

String meetingTitle(const MeetingEntry& meeting)
{
    return meetingFallbackTitle(meeting.title, meeting.sessionId,
                                meeting.sequence).c_str();
}

String meetingDuration(const MeetingEntry& meeting)
{
    return formatTime(static_cast<unsigned long>(meeting.pcmBytes / 32ULL));
}

String meetingDate(const MeetingEntry& meeting)
{
    const std::string dated = meetingMoscowDateLabel(meeting.startedEpoch);
    if (!dated.empty()) return dated.c_str();
    return meetingSequenceLabel(meeting.sequence).c_str();
}

MeetingStatusFacts meetingFacts(const MeetingEntry& meeting,
                                const SyncSnapshot& sync)
{
    MeetingStatusFacts facts;
    facts.legacy = meeting.legacy;
    facts.open = meeting.open;
    facts.partial = meeting.partial;
    facts.done = meeting.done;
    facts.synced = meeting.synced;
    facts.hermes = meeting.hermes;
    facts.recovered = meeting.recovered;
    facts.segmentCount = meeting.segmentCount;
    facts.acknowledgedCount = meeting.ackCount;
    const bool activeMeeting = meeting.sessionId == sync.sessionId;
    if (activeMeeting && sync.acknowledged > facts.acknowledgedCount) {
        facts.acknowledgedCount = sync.acknowledged;
    }
    facts.activeNexara = activeMeeting && sync.state == SyncState::kNexara;
    facts.activeError = activeMeeting &&
                        (sync.state == SyncState::kError ||
                         sync.state == SyncState::kAttention);
    facts.remoteDeletePending = meeting.remoteDeletePending;
    facts.remoteDeleted = meeting.remoteDeleted;
    facts.localOnly = meeting.localOnly;
    return facts;
}

std::uint32_t meetingAcknowledged(const MeetingEntry& meeting,
                                  const SyncSnapshot& sync)
{
    if (meeting.sessionId == sync.sessionId &&
        sync.acknowledged > meeting.ackCount) {
        return sync.acknowledged;
    }
    return meeting.ackCount;
}

bool meetingServerComplete(const MeetingEntry& meeting,
                           const SyncSnapshot& sync)
{
    return meeting.synced ||
           (meeting.sessionId == sync.sessionId &&
            sync.state == SyncState::kNexara);
}

std::uint16_t meetingStatusColor(MeetingStatus status)
{
    if (status == MeetingStatus::kError || status == MeetingStatus::kPartial) {
        return TFT_RED;
    }
    if (status == MeetingStatus::kRemoteDeletePending) return 0xFD20;
    if (status == MeetingStatus::kRemoteDeleted) return 0xF920;
    if (status == MeetingStatus::kHermes) return TFT_GREEN;
    return 0x05FF;
}

std::uint16_t homeTileColor(HomeTile tile, bool selected)
{
    static constexpr std::uint16_t muted[] = {
        0x40E3, 0x124F, 0x1265, 0x4A43};
    static constexpr std::uint16_t active[] = {
        0x81E5, 0x247F, 0x2508, 0x8C04};
    const std::size_t index = static_cast<std::size_t>(tile);
    return selected ? active[index] : muted[index];
}

void drawHomeIcon(M5Canvas& display, HomeTile tile, int x, int y,
                  std::uint16_t color)
{
    if (tile == HomeTile::kRecord) {
        display.drawCircle(x, y, 9, color);
        display.fillCircle(x, y, 5, color);
    } else if (tile == HomeTile::kMeetings) {
        display.drawRoundRect(x - 8, y - 7, 14, 17, 2, color);
        display.drawRoundRect(x - 4, y - 10, 14, 17, 2, color);
        display.drawLine(x, y - 5, x + 6, y - 5, color);
        display.drawLine(x, y - 1, x + 6, y - 1, color);
    } else if (tile == HomeTile::kWifi) {
        display.fillCircle(x, y + 7, 2, color);
        display.drawLine(x, y + 3, x - 6, y - 2, color);
        display.drawLine(x, y + 3, x + 6, y - 2, color);
        display.drawLine(x - 6, y - 2, x - 11, y - 7, color);
        display.drawLine(x + 6, y - 2, x + 11, y - 7, color);
    } else {
        display.drawCircle(x, y, 7, color);
        display.fillCircle(x, y, 3, color);
        for (int offset = -1; offset <= 1; offset += 2) {
            display.drawLine(x + offset * 10, y, x + offset * 7, y,
                             color);
            display.drawLine(x, y + offset * 10, x, y + offset * 7,
                             color);
        }
    }
}

void drawHomeTile(M5Canvas& display, HomeTile tile, bool selected,
                  int x, int y, const String& title,
                  const String& subtitle)
{
    const std::uint16_t fill = homeTileColor(tile, selected);
    display.fillRoundRect(x, y, 113, 40, 7, fill);
    if (selected) {
        display.drawRoundRect(x, y, 113, 40, 7, TFT_WHITE);
        display.drawRoundRect(x + 1, y + 1, 111, 38, 6, TFT_WHITE);
    }
    drawHomeIcon(display, tile, x + 18, y + 20,
                 selected ? TFT_WHITE : 0xBDF7);
    display.setFont(&fonts::efontCN_12);
    display.setTextColor(TFT_WHITE, fill);
    display.setCursor(x + 34, y + 6);
    display.print(clippedText(display, title, 73));
    display.setTextColor(selected ? TFT_WHITE : 0xBDF7, fill);
    display.setCursor(x + 34, y + 22);
    display.print(clippedText(display, subtitle, 73));
}

void drawActionIcon(M5Canvas& display, std::uint8_t action, int x, int y,
                    std::uint16_t color)
{
    if (action == 0) {
        display.fillTriangle(x - 4, y - 7, x - 4, y + 7, x + 7, y,
                             color);
    } else if (action == 1) {
        display.drawLine(x - 6, y + 6, x + 5, y - 5, color);
        display.drawLine(x - 5, y + 7, x - 8, y + 8, color);
        display.drawLine(x + 4, y - 6, x + 7, y - 3, color);
    } else if (action == 2) {
        display.drawLine(x, y + 8, x, y - 7, color);
        display.drawLine(x, y - 7, x - 5, y - 2, color);
        display.drawLine(x, y - 7, x + 5, y - 2, color);
        display.drawLine(x - 7, y + 4, x - 7, y + 9, color);
        display.drawLine(x - 7, y + 9, x + 7, y + 9, color);
        display.drawLine(x + 7, y + 9, x + 7, y + 4, color);
    } else if (action == 3) {
        display.drawRect(x - 6, y - 5, 12, 13, color);
        display.drawLine(x - 8, y - 7, x + 8, y - 7, color);
        display.drawLine(x - 3, y - 9, x + 3, y - 9, color);
        display.drawFastVLine(x - 2, y - 2, 7, color);
        display.drawFastVLine(x + 2, y - 2, 7, color);
    } else {
        display.drawLine(x + 7, y - 6, x - 5, y, color);
        display.drawLine(x - 5, y, x + 7, y + 6, color);
    }
}

}  // namespace

void RecorderApp::draw()
{
    const unsigned long now = millis();
    const bool active =
        state_ == State::kRecording || state_ == State::kSaving ||
        state_ == State::kPlaying || state_ == State::kWifiSetup ||
        sync_.isActive() || screenSaverState_ == ScreenSaverState::kDim;
    if (!forceRedraw_ &&
        (!active || now - lastDrawMs_ < kActiveDrawIntervalMs)) {
        return;
    }
    forceRedraw_ = false;
    lastDrawMs_ = now;

    if (screenSaverState_ == ScreenSaverState::kOff) {
        return;
    }
    if (screenSaverState_ == ScreenSaverState::kDim) {
        drawScreenSaver(now);
        return;
    }

    auto& display = recorderCanvas;
    constexpr std::uint16_t background = 0x0841;
    constexpr std::uint16_t panel = 0x10C3;
    constexpr std::uint16_t selectedPanel = 0x1948;
    constexpr std::uint16_t muted = 0x8410;
    constexpr std::uint16_t accent = 0x05FF;

    display.fillSprite(background);
    display.fillRect(0, 0, display.width(), 24, panel);
    display.setTextFont(2);
    display.setTextColor(TFT_WHITE, panel);
    display.setCursor(8, 5);
    display.print("HERMES");
    display.setTextFont(1);
    display.setTextColor(
        battery_.valid && battery_.levelPercent <= 15
            ? TFT_RED
            : TFT_LIGHTGREY,
        panel);
    display.setTextDatum(top_center);
    if (battery_.valid) {
        display.drawString(String(battery_.levelPercent) + "%",
                           display.width() / 2, 8);
    } else {
        display.drawString("--%", display.width() / 2, 8);
    }

    display.setTextDatum(top_right);
    display.setTextFont(1);
    display.setTextColor(accent, panel);
    const char* pageLabel = "HOME";
    if (state_ == State::kRecording) pageLabel = "RECORDING";
    else if (state_ == State::kSaving) pageLabel = "SAVING";
    else if (state_ == State::kPlaying) pageLabel = "PLAYING";
    else if (state_ == State::kSettings) {
        pageLabel = settingsPage_ == SettingsPage::kScreenSaver
                        ? "SCREEN"
                        : "SETTINGS";
    } else if (state_ == State::kRename) pageLabel = "RENAME";
    else if (state_ == State::kWifiSetup) pageLabel = "WI-FI";
    else if (state_ == State::kMeetingDetail) pageLabel = "MEETING";
    else if (state_ == State::kMeetingActions) pageLabel = "ACTIONS";
    else if (state_ == State::kSavedActions) pageLabel = "SAVED";
    else if (state_ == State::kDeleteConfirm) pageLabel = "DELETE";
    else if (state_ == State::kBrowsing) pageLabel = "MEETINGS";
    else if (state_ == State::kHelp) pageLabel = "HELP";
    else if (state_ == State::kError) pageLabel = "ERROR";
    display.drawString(pageLabel, display.width() - 8, 8);
    display.setTextDatum(top_left);

    if (state_ == State::kHome) {
        const String meetingCount =
            remoteIndexLimited_
                ? String("Первые 64")
                : String("Всего: ") +
                      static_cast<unsigned>(meetings_.entries().size());
        const String connectedWifi = sync_.connectedWifiSsid();
        const String wifiStatus =
            connectedWifi.length() > 0
                ? connectedWifi
                : (sync_.wifiProfileCount() > 0
                       ? String("Сохранено: ") +
                             static_cast<unsigned>(sync_.wifiProfileCount())
                       : String("Настроить"));
        drawHomeTile(display, HomeTile::kRecord,
                     selectedHomeTile_ == HomeTile::kRecord,
                     5, 27, "Записать",
                     storage_.isMounted() ? "Готово" : "Нет карты");
        drawHomeTile(display, HomeTile::kMeetings,
                     selectedHomeTile_ == HomeTile::kMeetings,
                     122, 27, "Встречи", meetingCount);
        drawHomeTile(display, HomeTile::kWifi,
                     selectedHomeTile_ == HomeTile::kWifi,
                     5, 70, "Wi-Fi",
                     wifiStatus);
        drawHomeTile(display, HomeTile::kSettings,
                     selectedHomeTile_ == HomeTile::kSettings,
                     122, 70, "Настройки", String("v") + kAppVersion);
        display.fillRect(0, 113, display.width(), 22, 0x2128);
        display.setFont(&fonts::efontCN_12);
        display.setTextColor(TFT_WHITE, 0x2128);
        display.setTextDatum(middle_center);
        display.drawString("СТРЕЛКИ  +  ENTER", display.width() / 2, 124);
        display.setTextDatum(top_left);
    } else if (state_ == State::kSavedActions) {
        display.fillCircle(20, 39, 10, 0x07E0);
        display.drawLine(15, 39, 19, 43, TFT_WHITE);
        display.drawLine(19, 43, 26, 34, TFT_WHITE);
        display.setFont(&fonts::efontCN_12);
        display.setTextColor(TFT_WHITE, background);
        display.setCursor(38, 29);
        display.print(clippedText(
            display,
            savedMeetingTitle_.length() > 0 ? savedMeetingTitle_
                                            : String("Запись сохранена"),
            194));
        display.setFont(&fonts::efontCN_12);
        display.setTextColor(muted, background);
        display.setCursor(38, 46);
        display.print("Авто по Wi-Fi  ");
        display.print(formatTime(savedMeetingDurationMs_));

        const char* labels[] = {
            "Отправить сейчас", "Только на устройстве",
            "Название", "Позже", "Удалить"};
        const std::uint16_t colors[] = {
            0x07E0, 0x05FF, 0xFD20, 0xBDF7, 0xF920};
        const std::uint8_t icons[] = {2, 4, 1, 4, 3};
        for (std::uint8_t index = 0; index < 5; ++index) {
            const int y = 57 + index * 13;
            const bool selected = selectedSavedAction_ == index;
            const std::uint16_t rowBackground =
                selected ? 0x2B5F : background;
            if (selected) {
                display.fillRoundRect(8, y, 224, 12, 4, rowBackground);
                display.drawRoundRect(8, y, 224, 12, 4, TFT_WHITE);
            }
            drawActionIcon(display, icons[index], 21, y + 6,
                           selected ? TFT_WHITE : colors[index]);
            display.setFont(&fonts::efontCN_12);
            display.setTextColor(selected ? TFT_WHITE : colors[index],
                                 rowBackground);
            display.setCursor(38, y - 1);
            display.print(labels[index]);
        }
        display.setFont(&fonts::efontCN_12);
        display.setTextDatum(bottom_right);
        display.setTextColor(muted, background);
        display.drawString("ESC = ПОЗЖЕ", 232, 133);
        display.setTextDatum(top_left);
    } else if (state_ == State::kDeleteConfirm) {
        const auto& rows = meetings_.entries();
        const std::size_t deleteIndex = findExactMeetingIndex(
            rows, std::string(deleteMeetingId_.c_str()));
        const MeetingEntry* meeting =
            deleteIndex < rows.size() ? &rows[deleteIndex] : nullptr;
        display.fillRoundRect(9, 27, 222, 96, 8, 0x2128);
        display.drawRoundRect(9, 27, 222, 96, 8, 0xF920);
        display.setFont(&fonts::efontCN_12);
        display.setTextColor(TFT_WHITE, 0x2128);
        display.setTextDatum(top_center);
        display.drawString(
            clippedText(display,
                        deleteMeetingTitle_.length() > 0
                            ? deleteMeetingTitle_
                            : String("Встреча"),
                        202),
            120, 31);
        if (deleteMeetingDate_.length() > 0) {
            display.setTextFont(1);
            display.setTextColor(muted, 0x2128);
            display.drawString(deleteMeetingDate_, 120, 46);
            display.setFont(&fonts::efontCN_12);
            display.setTextColor(TFT_WHITE, 0x2128);
        }
        display.drawString(deleteFromHermes_ ? "Удалить из Hermes?"
                                             : "Удалить с Cardputer?",
                           120, 58);
        display.setTextColor(TFT_RED, 0x2128);
        if (deleteFromHermes_) {
            display.drawString("Текст в Hermes будет удалён", 120, 72);
        } else {
            display.drawString(
                meeting == nullptr || !meeting->synced
                    ? "Ещё не отправлена"
                    : (meeting->hermes ? "В Hermes останется"
                                       : "На сервере останется"),
                120, 72);
        }
        display.setTextColor(muted, 0x2128);
        display.drawString(
            deleteFromHermes_
                ? (meeting != nullptr && !meeting->filenames.empty()
                       ? "Аудио на Cardputer останется"
                       : "Локальной копии нет")
                : "Удалится только с устройства",
            120, 85);

        const char* choices[] = {"Отмена", "Удалить"};
        for (std::uint8_t index = 0; index < 2; ++index) {
            const int x = index == 0 ? 20 : 126;
            const bool selected = selectedDeleteChoice_ == index;
            const std::uint16_t fill = selected ? 0x2B5F : 0x294A;
            display.fillRoundRect(x, 101, 94, 17, 5, fill);
            if (selected) {
                display.drawRoundRect(x, 101, 94, 17, 5, TFT_WHITE);
            }
            display.setTextColor(index == 0 ? TFT_WHITE : TFT_RED, fill);
            display.drawString(choices[index], x + 47, 104);
        }
        display.setTextDatum(top_left);
    } else if (state_ == State::kRecording) {
        const std::uint32_t recordingBytes =
            recordingBytes_.load(std::memory_order_relaxed);
        display.fillCircle(16, 39, 5, TFT_RED);
        display.setTextFont(4);
        display.setTextDatum(middle_center);
        display.setTextColor(TFT_WHITE, background);
        display.drawString(
            formatTime(now - operationStartedMs_),
            display.width() / 2, 52);
        display.setTextDatum(top_left);
        display.setFont(&fonts::efontCN_12);
        display.setTextColor(muted, background);
        display.setCursor(8, 64);
        display.print("На карту памяти");
        display.setTextDatum(top_right);
        display.setTextFont(1);
        display.drawString(
            String(static_cast<unsigned long>(
                       recordingBytes / 1024)) +
                " KB",
            display.width() - 8, 64);
        display.setTextDatum(top_left);
        visuals::drawRecordingHistogram(
            display, audioHistogram_.snapshot(),
            visuals::VisualRect{8, 75, 224, 31});
        display.setTextColor(TFT_WHITE, background);
        display.setCursor(8, 112);
        display.print("ENTER / R");
        display.setTextDatum(top_right);
        display.setTextColor(muted, background);
        display.drawString("STOP & SAVE", display.width() - 8, 112);
        display.setTextDatum(top_left);
    } else if (state_ == State::kSaving) {
        const std::uint32_t percent =
            saveTotalBytes_ == 0
                ? 0
                : saveCopiedBytes_ * 100 / saveTotalBytes_;
        display.setTextFont(4);
        display.setTextDatum(middle_center);
        display.setTextColor(TFT_WHITE, background);
        display.drawString(String(percent) + "%",
                           display.width() / 2, 53);
        display.setTextDatum(top_left);
        display.drawRoundRect(12, 78, display.width() - 24, 14, 5,
                              muted);
        const int progress =
            (display.width() - 28) * percent / 100;
        display.fillRoundRect(14, 80, progress, 10, 4, accent);
        display.setTextFont(1);
        display.setTextColor(muted, background);
        display.setCursor(12, 101);
        display.printf("%lu / %lu KB",
                       static_cast<unsigned long>(
                           saveCopiedBytes_ / 1024),
                       static_cast<unsigned long>(
                           saveTotalBytes_ / 1024));
        display.setTextDatum(top_right);
        display.drawString("KEEP DEVICE ON",
                           display.width() - 12, 101);
        display.setTextDatum(top_left);
    } else if (state_ == State::kPlaying) {
        const unsigned long elapsed = playbackElapsedMs();
        const std::uint32_t percent =
            playbackDurationMs_ == 0
                ? 0
                : elapsed * 100 / playbackDurationMs_;
        const bool meetingPlayback = playbackSequence_.active();
        const String playerTitle = playbackMeetingTitle_.length() > 0
                                       ? playbackMeetingTitle_
                                       : "Запись";
        display.setFont(&fonts::efontCN_12);
        display.setTextColor(TFT_WHITE, background);
        display.setCursor(8, 31);
        display.print(clippedText(display, playerTitle,
                                  meetingPlayback ? 145 : 224));
        if (meetingPlayback) {
            display.fillRoundRect(158, 28, 74, 17, 5, 0x2B5F);
            display.setTextDatum(middle_center);
            display.setFont(&fonts::efontCN_12);
            display.setTextColor(TFT_WHITE, 0x2B5F);
            display.drawString(
                "Часть " + String(playbackSequence_.index() + 1) + "/" +
                    String(playbackSequence_.count()),
                195, 36);
            display.setTextDatum(top_left);
        }
        display.setTextFont(4);
        display.setTextDatum(middle_center);
        display.setTextColor(TFT_WHITE, background);
        display.drawString(playbackPaused_ ? "PAUSED"
                                           : formatTime(elapsed),
                           display.width() / 2, 59);
        display.setTextDatum(top_left);
        display.drawRoundRect(8, 81, display.width() - 16, 10, 4,
                              muted);
        display.fillRoundRect(
            10, 83, (display.width() - 20) * percent / 100, 6, 3,
            TFT_GREEN);
        display.setTextFont(1);
        display.setTextColor(muted, background);
        display.setCursor(8, 98);
        display.printf("%s left",
                       formatTime(playbackDurationMs_ - elapsed).c_str());
        display.setTextDatum(top_right);
        display.drawString(
            "VOL " +
                String(static_cast<unsigned int>(
                    playbackVolume_ * 100U / 255U)) +
                "% " + playbackSpeedText(playbackSpeedIndex_),
            display.width() - 8, 98);
        display.setTextDatum(top_left);
        display.setTextColor(TFT_WHITE, background);
        display.setCursor(8, 116);
        display.print("LEFT/RIGHT seek");
        display.setTextDatum(top_right);
        display.drawString("ENTER pause", display.width() - 8, 116);
        display.setTextDatum(top_left);
    } else if (state_ == State::kSettings) {
        const bool screenSaverPage =
            settingsPage_ == SettingsPage::kScreenSaver;
        const char* mainLabels[kSettingsCount] = {
            "Brightness", "Screen Saver", "Low Battery Save",
            "Seek Step", "Reset to Default", "Version"};
        const char* screenSaverLabels[kScreenSaverSettingsCount] = {
            "When Home", "While Recording", "While Playing",
            "Triple-Press Wake"};
        const std::uint8_t settingCount =
            screenSaverPage ? kScreenSaverSettingsCount : kSettingsCount;
        int first = static_cast<int>(selectedSetting_) - 1;
        if (first < 0) {
            first = 0;
        }
        if (first + 4 > settingCount) {
            first = max(0, static_cast<int>(settingCount) - 4);
        }
        for (int row = 0; row < 4 && first + row < settingCount; ++row) {
            const int index = first + row;
            const int y = 31 + row * 19;
            const bool selected =
                index == static_cast<int>(selectedSetting_);
            if (selected) {
                display.fillRoundRect(5, y - 2, display.width() - 10,
                                      18, 4, selectedPanel);
            }
            display.setTextFont(1);
            display.setTextColor(selected ? TFT_WHITE : muted,
                                 selected ? selectedPanel : background);
            display.setCursor(10, y + 3);
            display.print(screenSaverPage ? screenSaverLabels[index]
                                          : mainLabels[index]);
            display.setTextDatum(middle_right);
            display.drawString(settingValueText(index),
                               display.width() - 10, y + 8);
            display.setTextDatum(top_left);
        }
        display.fillRect(0, 111, display.width(), 24, panel);
        display.setTextFont(1);
        display.setTextColor(accent, panel);
        display.setCursor(8, 120);
        if (!screenSaverPage && selectedSetting_ == 4) {
            display.print(resetSettingsConfirm_ ? "ENTER reset"
                                                : "ENTER confirm");
        } else if (!screenSaverPage && selectedSetting_ == 5) {
            display.print("VERSION");
        } else {
            display.print("LEFT/RIGHT value");
        }
        display.setTextDatum(top_right);
        display.setTextColor(muted, panel);
        display.drawString(screenSaverPage ? "ESC BACK" : "ESC SAVE",
                           display.width() - 8, 120);
        display.setTextDatum(top_left);
    } else if (state_ == State::kWifiSetup) {
        wifiSetup_.draw(display);
    } else if (state_ == State::kRename) {
        display.setFont(&fonts::efontCN_12);
        display.setTextColor(muted, background);
        display.setCursor(8, 34);
        display.print("Название встречи");
        display.fillRoundRect(8, 54, display.width() - 16, 24, 4,
                              panel);
        display.setFont(&fonts::efontCN_12);
        display.setTextColor(TFT_WHITE, panel);
        display.setCursor(14, 59);
        display.print(renameText_.length() == 0
                          ? "<введите название>"
                          : clippedText(display, renameText_, 210));
        display.setFont(&fonts::efontCN_12);
        display.setTextColor(muted, background);
        display.setCursor(8, 88);
        display.print(clippedText(display, message_, 224));
        display.fillRect(0, 111, display.width(), 24, panel);
        display.setTextColor(accent, panel);
        display.setCursor(8, 120);
        display.print("ТЕКСТ");
        display.setTextDatum(top_right);
        display.setTextColor(muted, panel);
        display.drawString("ENTER СОХР.", display.width() - 8, 120);
        display.setTextDatum(top_left);
    } else if (state_ == State::kHelp) {
        const char* titles[] = {
            "Meetings", "Meeting", "Recording", "Playback", "System"};
        const char* rows[][4] = {
            {"ARROWS  choose", "ENTER  open", "R  quick record", ""},
            {"ENTER  actions", "U  send selected", "N  edit title", "ESC  meetings"},
            {"ENTER  save", "ESC / R  save", "G0  screen saver", ""},
            {"ENTER  pause", "ESC  stop", "LEFT/RIGHT seek",
             "UP/DOWN vol  [ ] speed"},
            {"Hold G0  settings", "H  help", "G0  screen saver", ""},
        };

        display.setTextFont(2);
        display.setTextColor(TFT_WHITE, background);
        display.setCursor(8, 32);
        display.print(titles[helpPage_]);
        display.setTextFont(1);
        display.setTextColor(muted, background);
        display.setTextDatum(top_right);
        display.drawString(
            String(helpPage_ + 1) + "/5", display.width() - 8, 35);
        display.setTextDatum(top_left);
        display.setTextFont(2);
        display.setTextColor(TFT_WHITE, background);
        for (std::uint8_t row = 0; row < 4; ++row) {
            if (rows[helpPage_][row][0] == '\0') {
                continue;
            }
            display.setCursor(12, 50 + row * 16);
            display.print(rows[helpPage_][row]);
        }
        display.fillRect(0, 117, display.width(), 18, panel);
        display.setTextFont(1);
        display.setTextColor(accent, panel);
        display.setCursor(8, 124);
        display.print("LEFT/RIGHT page");
        display.setTextDatum(top_right);
        display.setTextColor(muted, panel);
        display.drawString("ENTER/ESC BACK", display.width() - 8, 124);
        display.setTextDatum(top_left);
    } else if (state_ == State::kError) {
        display.fillRoundRect(8, 34, display.width() - 16, 70, 6,
                              panel);
        display.setFont(&fonts::efontCN_12);
        display.setTextColor(TFT_RED, panel);
        display.setCursor(18, 44);
        display.print("Нужна помощь");
        display.setFont(&fonts::efontCN_12);
        display.setTextColor(TFT_WHITE, panel);
        display.setCursor(18, 66);
        display.setTextWrap(true);
        display.print(message_);
        display.setTextWrap(false);
        display.setFont(&fonts::efontCN_12);
        display.setTextColor(accent, background);
        display.setCursor(8, 116);
        display.print(deletionRecoveryBlocked_
                          ? "ENTER / ESC  ПОВТОР"
                          : "ENTER ПОВТОР   ESC ДОМОЙ");
    } else if (state_ == State::kMeetingDetail) {
        const MeetingEntry* meeting = selectedMeetingEntry();
        if (meeting == nullptr) {
            returnToMeetings();
        } else {
            const SyncSnapshot syncStatus = sync_.snapshot();
            const MeetingStatus status =
                meetingStatus(meetingFacts(*meeting, syncStatus));
            display.setFont(&fonts::efontCN_12);
            display.setTextColor(TFT_WHITE, background);
            display.setCursor(8, 31);
            display.print(clippedText(display, meetingTitle(*meeting), 224));

            display.setTextFont(1);
            display.setTextColor(muted, background);
            display.setCursor(8, 49);
            display.print(meetingDate(*meeting));
            display.setTextDatum(top_right);
            display.setTextColor(meetingStatusColor(status), background);
            display.drawString(meetingStatusText(status), 232, 49);
            display.setTextDatum(top_left);

            display.setFont(&fonts::efontCN_12);
            display.setTextColor(TFT_WHITE, background);
            display.setCursor(8, 62);
            display.print("Длительность  ");
            display.print(meetingDuration(*meeting));
            display.setCursor(8, 77);
            if (meeting->filenames.empty()) {
                display.print("На Cardputer аудио нет");
            } else {
                display.printf("Аудио: часть %d из %u", selectedSegment_ + 1,
                               static_cast<unsigned>(meeting->filenames.size()));
            }
            display.setCursor(8, 92);
            display.setTextColor(accent, background);
            if (meeting->remoteDeleted) {
                display.print("Hermes: удалено");
            } else if (meeting->remoteDeletePending) {
                display.print("Удаление: в очереди");
            } else if (meeting->localOnly) {
                display.print("Только на устройстве");
            } else if (meetingServerComplete(*meeting, syncStatus)) {
                display.print("Сервер: принято");
            } else {
                display.printf("Сервер: %u из %u",
                               static_cast<unsigned>(meetingAcknowledged(
                                   *meeting, syncStatus)),
                               static_cast<unsigned>(meeting->segmentCount));
            }
            display.setFont(&fonts::efontCN_12);
            display.setCursor(8, 103);
            display.setTextColor(meeting->hermes && !meeting->remoteDeleted
                                     ? TFT_GREEN
                                     : muted,
                                 background);
            if (meeting->remoteDeleted) {
                display.print("Удалено из Hermes");
            } else if (meeting->remoteDeletePending) {
                display.print("Удалится при подключении");
            } else if (meeting->localOnly) {
                display.print("Автоотправка выключена");
            } else if (meeting->hermes) {
                display.print("В Hermes");
            } else if (meeting->remoteStatus == "failed" ||
                       meeting->remoteStatus == "uncertain") {
                display.print("Нужна проверка отправки");
            } else {
                display.print("Отправится по Wi-Fi");
            }
            if (meeting->recovered) {
                display.setTextDatum(top_right);
                display.setTextFont(1);
                display.setTextColor(TFT_RED, background);
                display.drawString("RECOVERED", 232, 107);
                display.setTextDatum(top_left);
            }
            display.fillRect(0, 116, display.width(), 19, panel);
            display.setFont(&fonts::efontCN_12);
            display.setTextColor(accent, panel);
            display.setCursor(8, 120);
            display.print("ENTER  ДЕЙСТВИЯ");
            display.setTextDatum(top_right);
            display.setTextColor(muted, panel);
            display.drawString("ESC", 232, 120);
            display.setTextDatum(top_left);
        }
    } else if (state_ == State::kMeetingActions) {
        const MeetingEntry* meeting = selectedMeetingEntry();
        if (meeting == nullptr) {
            returnToMeetings();
        } else {
            const char* labels[] = {
                "Слушать", "Название", "Отправить",
                "Удалить с Cardputer", "Удалить из Hermes", "Назад"};
            const std::uint16_t actionColors[] = {
                0x05FF, 0xFD20, 0x07E0, 0xF920, 0xF920, 0xBDF7};
            int first = static_cast<int>(selectedMeetingAction_) - 2;
            if (first < 0) first = 0;
            if (first + 5 > 6) first = 1;
            for (std::uint8_t row = 0; row < 5; ++row) {
                const std::uint8_t index =
                    static_cast<std::uint8_t>(first + row);
                const int y = 28 + row * 16;
                const bool selected = selectedMeetingAction_ == index;
                const std::uint16_t rowBackground =
                    selected ? 0x2B5F : background;
                if (selected) {
                    display.fillRoundRect(6, y, 228, 15, 4, rowBackground);
                    display.drawRoundRect(6, y, 228, 15, 4, TFT_WHITE);
                }
                drawActionIcon(display, index == 4 ? 3 : index, 20, y + 7,
                               selected ? TFT_WHITE : actionColors[index]);
                display.setFont(&fonts::efontCN_12);
                display.setTextColor(selected ? TFT_WHITE : actionColors[index],
                                     rowBackground);
                display.setCursor(38, y + 1);
                if (index == 0 && meeting->filenames.empty()) {
                    display.print("Аудио недоступно");
                } else if (index == 1 && meeting->legacy) {
                    display.print("Название недоступно");
                } else if (index == 2 && meeting->remoteDeleted) {
                    display.print("Удалено из Hermes");
                } else if (index == 2 && meeting->remoteOnly) {
                    display.print("Уже на сервере");
                } else if (index == 3 && meeting->filenames.empty()) {
                    display.print("Нет локального аудио");
                } else if (index == 4 && meeting->remoteDeletePending) {
                    display.print("Удаление в очереди");
                } else if (index == 4 && meeting->remoteDeleted) {
                    display.print("Удалено из Hermes");
                } else {
                    display.print(labels[index]);
                }
                if (index == 0 && meeting->filenames.size() > 1) {
                    display.setTextDatum(top_right);
                    display.setTextFont(1);
                    display.drawString(
                        String(selectedSegment_ + 1) + "/" +
                            String(meeting->filenames.size()),
                        224, y + 3);
                    display.setTextDatum(top_left);
                }
            }
            display.fillRect(0, 112, display.width(), 23, panel);
            display.setFont(&fonts::efontCN_12);
            display.setTextColor(TFT_WHITE, panel);
            display.setTextDatum(middle_center);
            display.drawString("СТРЕЛКИ  +  ENTER", display.width() / 2,
                               123);
            display.setTextDatum(top_left);
        }
    } else {
        const auto& rows = meetings_.entries();
        const SyncSnapshot syncStatus = sync_.snapshot();
        if (rows.empty()) {
            display.drawRoundRect(14, 34, display.width() - 28, 52, 8,
                                  muted);
            display.setFont(&fonts::efontCN_12);
            display.setTextDatum(middle_center);
            display.setTextColor(TFT_WHITE, background);
            display.drawString(storage_.isMounted() ? "Встречей пока нет"
                                                    : "Нет карты памяти",
                               display.width() / 2, 56);
            display.setFont(&fonts::efontCN_12);
            display.setTextColor(muted, background);
            display.drawString(storage_.isMounted()
                                   ? "Начните с записи"
                                   : "Wi-Fi доступен",
                               display.width() / 2, 76);
            display.setTextDatum(top_left);
        } else {
            int first = selectedMeeting_ - 1;
            if (first < 0) first = 0;
            if (first + 3 > static_cast<int>(rows.size())) {
                first = max(0, static_cast<int>(rows.size()) - 3);
            }
            for (int row = 0; row < 3 &&
                              first + row < static_cast<int>(rows.size());
                 ++row) {
                const int index = first + row;
                const int y = 28 + row * 24;
                const MeetingEntry& meeting =
                    rows[static_cast<std::size_t>(index)];
                const bool selected = index == selectedMeeting_;
                const std::uint16_t rowBackground =
                    selected ? selectedPanel : background;
                if (selected) {
                    display.fillRoundRect(5, y - 1, 230, 24, 4,
                                          selectedPanel);
                }
                const MeetingStatus status =
                    meetingStatus(meetingFacts(meeting, syncStatus));
                display.setFont(&fonts::efontCN_12);
                display.setTextColor(selected ? TFT_WHITE : muted,
                                     rowBackground);
                display.setCursor(9, y + 1);
                display.print(clippedText(display, meetingTitle(meeting), 144));
                display.setTextDatum(top_right);
                display.setTextFont(1);
                display.setTextColor(meetingStatusColor(status), rowBackground);
                display.drawString(meetingStatusText(status), 231, y + 2);
                display.setTextDatum(top_left);
                display.setTextColor(selected ? TFT_LIGHTGREY : muted,
                                     rowBackground);
                display.setCursor(9, y + 15);
                display.print(meetingDate(meeting));
                display.setTextDatum(top_right);
                display.drawString(meetingDuration(meeting), 231, y + 15);
                display.setTextDatum(top_left);
            }
        }

        display.setTextFont(1);
        display.setTextColor(syncStatus.state == SyncState::kError ||
                                     syncStatus.state == SyncState::kAttention
                                 ? TFT_RED
                                 : accent,
                             background);
        display.setCursor(8, 102);
        if (sync_.isActive()) {
            display.print("SYNC ");
            display.print(sync_.stateText());
            if (syncStatus.total > 0) {
                display.printf(" %u/%u", syncStatus.acknowledged,
                               syncStatus.total);
            }
        } else if (meetings_.truncated()) {
            display.printf("LIST LIMITED: %lu file(s) omitted",
                           static_cast<unsigned long>(meetings_.omittedFiles()));
        } else if (remoteIndexLimited_) {
            display.setFont(&fonts::efontCN_12);
            display.setTextColor(TFT_RED, background);
            display.print("Первые 64 встречи из Hermes");
        } else {
            display.print(message_);
        }
        display.fillRect(0, 115, display.width(), 20, panel);
        display.setFont(&fonts::efontCN_12);
        display.setTextColor(accent, panel);
        display.setCursor(8, 120);
        display.print("ENTER  ОТКРЫТЬ");
        const MeetingEntry* meeting = selectedMeetingEntry();
        const bool canDelete = meeting != nullptr &&
            (!meeting->filenames.empty() ||
             (meeting->remoteOnly && !meeting->remoteDeletePending &&
              !meeting->remoteDeleted));
        if (canDelete) {
            display.setTextDatum(top_center);
            display.drawString("DEL УДАЛИТЬ", 152, 120);
        }
        display.setTextDatum(top_right);
        display.setTextColor(muted, panel);
        display.drawString(canDelete ? "ESC" : "ESC  ДОМОЙ", 232, 120);
        display.setTextDatum(top_left);
    }
    recorderCanvas.pushSprite(0, 0);
}

}  // namespace cardputer_recorder
