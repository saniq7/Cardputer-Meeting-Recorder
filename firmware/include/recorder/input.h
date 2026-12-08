#pragma once

#include <Arduino.h>

namespace cardputer_recorder {

struct InputEvent {
    bool g0 = false;
    bool left = false;
    bool right = false;
    bool up = false;
    bool down = false;
    bool speedDown = false;
    bool speedUp = false;
    bool confirm = false;
    bool back = false;
    bool fail = false;
    bool record = false;
    bool deletePressed = false;
    bool settings = false;
    bool help = false;
    bool wifi = false;
    bool sync = false;
    bool meetings = false;
    bool renameMeeting = false;
    bool playSegment = false;
    char primaryKey = '\0';
    String text;
};

class InputController {
public:
    InputEvent poll();
    static InputEvent fromUsbKey(const String& key);

private:
    bool settingsHoldReported_ = false;
};

}  // namespace cardputer_recorder
