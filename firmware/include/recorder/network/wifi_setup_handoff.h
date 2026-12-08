#pragma once

#include <cstring>

namespace cardputer_recorder {

// The sync task owns its radio/TLS cleanup until isActive() becomes false.
// The UI may wait or cancel, but must not reset the scan buffers in that window.
class WifiSetupHandoff {
public:
    template <class Sync>
    bool begin(Sync& sync)
    {
        waiting_ = true;
        ownsRadio_ = false;
        interrupted_ = sync.isActive();
        if (interrupted_) sync.cancel();
        return takeRadio(sync);
    }

    template <class Sync>
    bool takeRadio(Sync& sync)
    {
        if (!waiting_ || sync.isActive()) return false;
        waiting_ = false;
        ownsRadio_ = true;
        return true;
    }

    // Returns whether the picker, rather than the sync worker, owns cleanup.
    bool release()
    {
        waiting_ = false;
        const bool cleanup = ownsRadio_;
        ownsRadio_ = false;
        return cleanup;
    }

    template <class Sync>
    bool resume(Sync& sync)
    {
        if (waiting_ || ownsRadio_ || !interrupted_) return false;
        interrupted_ = false;
        sync.requestSync();
        return true;
    }

private:
    bool waiting_ = false;
    bool ownsRadio_ = false;
    bool interrupted_ = false;
};

// This is only an exception to the busy-sync USB guard. Other recorder-state
// guards and the normal wake/input routing still apply in RecorderApp.
inline bool usbWifiHandoffAllowed(const char* key, bool shortcutRoutesToWifi,
                                  bool homeWifiSelected, bool waitingForSync)
{
    return key && ((std::strcmp(key, "W") == 0 && shortcutRoutesToWifi) ||
        (std::strcmp(key, "ENTER") == 0 && homeWifiSelected) ||
        (std::strcmp(key, "ESC") == 0 && waitingForSync));
}

}  // namespace cardputer_recorder
