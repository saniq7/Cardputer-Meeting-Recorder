#pragma once

#include <Arduino.h>

namespace cardputer_recorder {

enum class ProvisioningAction : std::uint8_t {
    kNone,
    kStatus,
    kRecordStart,
    kRecordStop,
    kSync,
    kSdInfo,
    kSdFormat,
    kScreenshot,
    kKey,
    kSetWifiSsid,
    kSetWifiPassword,
    kSetEndpoint,
    kSetToken,
    kSetCaPem,
    kError,
};

struct ProvisioningCommand {
    ProvisioningAction action = ProvisioningAction::kNone;
    String value;
    const char* field = nullptr;
    const char* errorCode = nullptr;
    const char* errorDetail = nullptr;
};

class ProvisioningProtocol {
public:
    bool poll(Stream& stream, ProvisioningCommand& command);

private:
    bool parseLine(const String& line, ProvisioningCommand& command);
    String line_;
    bool discarding_ = false;
};

}  // namespace cardputer_recorder
