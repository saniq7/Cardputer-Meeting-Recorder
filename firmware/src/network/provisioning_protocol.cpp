#include "recorder/network/provisioning_protocol.h"

#include <mbedtls/base64.h>
#include <memory>
#include <new>

namespace cardputer_recorder {
namespace {

constexpr std::size_t kMaximumCommandBytes = 8192;

void setError(ProvisioningCommand& command, const char* code,
              const char* detail)
{
    command = {};
    command.action = ProvisioningAction::kError;
    command.errorCode = code;
    command.errorDetail = detail;
}

bool decodeValue(const String& encoded, String& decoded,
                 std::size_t maximumBytes)
{
    if (encoded == "-") {
        decoded = "";
        return true;
    }
    if (encoded.length() == 0 || encoded.length() >
            ((maximumBytes + 2U) / 3U) * 4U + 4U) {
        return false;
    }

    const std::size_t capacity =
        (encoded.length() * 3U) / 4U + 3U;
    std::unique_ptr<unsigned char[]> bytes(new (std::nothrow)
                                               unsigned char[capacity]);
    if (!bytes) {
        return false;
    }
    std::size_t length = 0;
    if (mbedtls_base64_decode(bytes.get(), capacity, &length,
                              reinterpret_cast<const unsigned char*>(
                                  encoded.c_str()),
                              encoded.length()) != 0 ||
        length > maximumBytes) {
        return false;
    }
    for (std::size_t index = 0; index < length; ++index) {
        if (bytes[index] == '\0') {
            return false;
        }
    }
    decoded = String(reinterpret_cast<const char*>(bytes.get()), length);
    return true;
}

bool containsLineBreak(const String& value)
{
    return value.indexOf('\r') >= 0 || value.indexOf('\n') >= 0;
}

}  // namespace

bool ProvisioningProtocol::poll(Stream& stream,
                                ProvisioningCommand& command)
{
    command = {};
    while (stream.available() > 0) {
        const int next = stream.read();
        if (next < 0) {
            break;
        }
        const char character = static_cast<char>(next);
        if (character == '\n') {
            if (discarding_) {
                discarding_ = false;
                line_ = "";
                setError(command, "LINE_TOO_LONG",
                         "command exceeds 8192 bytes");
                return true;
            }
            if (line_.endsWith("\r")) {
                line_.remove(line_.length() - 1);
            }
            const String complete = line_;
            line_ = "";
            if (complete.length() == 0) {
                continue;
            }
            return parseLine(complete, command);
        }
        if (discarding_) {
            continue;
        }
        if (line_.length() >= kMaximumCommandBytes) {
            line_ = "";
            discarding_ = true;
            continue;
        }
        line_ += character;
    }
    return false;
}

bool ProvisioningProtocol::parseLine(const String& line,
                                     ProvisioningCommand& command)
{
    command = {};
    if (line == "STATUS") {
        command.action = ProvisioningAction::kStatus;
        return true;
    }
    if (line == "REC START") {
        command.action = ProvisioningAction::kRecordStart;
        return true;
    }
    if (line == "REC STOP") {
        command.action = ProvisioningAction::kRecordStop;
        return true;
    }
    if (line == "SYNC") {
        command.action = ProvisioningAction::kSync;
        return true;
    }
    if (line == "SD INFO") {
        command.action = ProvisioningAction::kSdInfo;
        return true;
    }
    if (line == "SD FORMAT CONFIRM_ERASE_CARD") {
        command.action = ProvisioningAction::kSdFormat;
        return true;
    }
    if (line == "SCREENSHOT") {
        command.action = ProvisioningAction::kScreenshot;
        return true;
    }
    constexpr const char* kKeyPrefix = "KEY ";
    if (line.startsWith(kKeyPrefix)) {
        const String key = line.substring(strlen(kKeyPrefix));
        if (key == "UP" || key == "DOWN" || key == "LEFT" ||
            key == "RIGHT" || key == "ENTER" || key == "ESC" ||
            key == "W" || key == "M" || key == "N" || key == "P") {
            command.action = ProvisioningAction::kKey;
            command.value = key;
        } else {
            setError(command, "UNSAFE_KEY",
                     "allowed: UP DOWN LEFT RIGHT ENTER ESC W M N P");
        }
        return true;
    }

    constexpr const char* kPrefix = "CONFIG ";
    if (!line.startsWith(kPrefix)) {
        setError(command, "UNKNOWN_COMMAND",
                 "use STATUS, REC, SYNC, SCREENSHOT, KEY or CONFIG");
        return true;
    }
    const int fieldEnd = line.indexOf(' ', strlen(kPrefix));
    if (fieldEnd < 0 || fieldEnd + 1 > static_cast<int>(line.length())) {
        setError(command, "BAD_CONFIG", "CONFIG requires field and base64 value");
        return true;
    }
    const String field = line.substring(strlen(kPrefix), fieldEnd);
    const String encoded = line.substring(fieldEnd + 1);

    std::size_t maximumBytes = 0;
    ProvisioningAction action = ProvisioningAction::kError;
    const char* fieldName = nullptr;
    if (field == "WIFI_SSID") {
        maximumBytes = 32;
        action = ProvisioningAction::kSetWifiSsid;
        fieldName = "WIFI_SSID";
    } else if (field == "WIFI_PASSWORD") {
        maximumBytes = 63;
        action = ProvisioningAction::kSetWifiPassword;
        fieldName = "WIFI_PASSWORD";
    } else if (field == "ENDPOINT") {
        maximumBytes = 192;
        action = ProvisioningAction::kSetEndpoint;
        fieldName = "ENDPOINT";
    } else if (field == "TOKEN") {
        maximumBytes = 512;
        action = ProvisioningAction::kSetToken;
        fieldName = "TOKEN";
    } else if (field == "CA_PEM") {
        maximumBytes = 4096;
        action = ProvisioningAction::kSetCaPem;
        fieldName = "CA_PEM";
    } else {
        setError(command, "UNKNOWN_FIELD", "unsupported CONFIG field");
        return true;
    }

    String decoded;
    if (!decodeValue(encoded, decoded, maximumBytes)) {
        setError(command, "BAD_BASE64", "invalid or oversized value");
        return true;
    }
    if (action != ProvisioningAction::kSetCaPem &&
        containsLineBreak(decoded)) {
        setError(command, "BAD_VALUE", "line breaks are not allowed");
        return true;
    }
    if (action == ProvisioningAction::kSetWifiSsid &&
        decoded.length() == 0) {
        setError(command, "BAD_VALUE", "SSID must not be empty");
        return true;
    }
    if (action == ProvisioningAction::kSetWifiPassword &&
        decoded.length() != 0 && decoded.length() < 8) {
        setError(command, "BAD_VALUE", "password must be empty or 8-63 bytes");
        return true;
    }
    if (action == ProvisioningAction::kSetEndpoint &&
        (!decoded.startsWith("https://") || decoded.length() < 12)) {
        setError(command, "BAD_VALUE", "endpoint must use https://");
        return true;
    }
    if (action == ProvisioningAction::kSetToken &&
        decoded.length() == 0) {
        setError(command, "BAD_VALUE", "token must not be empty");
        return true;
    }
    if (action == ProvisioningAction::kSetCaPem &&
        (!decoded.startsWith("-----BEGIN CERTIFICATE-----") ||
         decoded.indexOf("-----END CERTIFICATE-----") < 0)) {
        setError(command, "BAD_VALUE", "CA_PEM must contain a PEM certificate");
        return true;
    }

    command.action = action;
    command.field = fieldName;
    command.value = decoded;
    return true;
}

}  // namespace cardputer_recorder
