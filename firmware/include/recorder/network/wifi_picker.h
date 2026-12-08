#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

namespace cardputer_recorder {

struct WifiNetworkCandidate {
    WifiNetworkCandidate() = default;
    WifiNetworkCandidate(const std::string& networkSsid, int signalRssi,
                         bool networkSecured)
        : ssid(networkSsid), rssi(signalRssi), secured(networkSecured)
    {
    }

    std::string ssid;
    int rssi = 0;
    bool secured = true;
};

enum class WifiPasswordDecision {
    kInvalid,
    kOpen,
    kSecured,
};

enum class WifiNetworkSelectionDecision {
    kUseSavedProfile,
    kConnectOpen,
    kRequestPassword,
    kEditChangedSecurity,
};

inline WifiNetworkSelectionDecision decideWifiNetworkSelection(
    bool scannedSecured, bool knownSsid, bool compatibleProfile)
{
    if (compatibleProfile) {
        return WifiNetworkSelectionDecision::kUseSavedProfile;
    }
    if (knownSsid) {
        return WifiNetworkSelectionDecision::kEditChangedSecurity;
    }
    return scannedSecured
               ? WifiNetworkSelectionDecision::kRequestPassword
               : WifiNetworkSelectionDecision::kConnectOpen;
}

template <typename Text>
inline void appendWifiAsciiCharacter(Text& value, unsigned char character)
{
    value += static_cast<char>(character);
}

inline WifiPasswordDecision decideWifiPassword(bool scannedSecured,
                                               bool manualEntry,
                                               std::size_t length)
{
    if (length > 63 || (length > 0 && length < 8)) {
        return WifiPasswordDecision::kInvalid;
    }
    if (length == 0) {
        return scannedSecured && !manualEntry
                   ? WifiPasswordDecision::kInvalid
                   : WifiPasswordDecision::kOpen;
    }
    return WifiPasswordDecision::kSecured;
}

inline std::vector<WifiNetworkCandidate> pickWifiNetworks(
    const std::vector<WifiNetworkCandidate>& scanned,
    std::size_t maximum)
{
    std::vector<WifiNetworkCandidate> unique;
    unique.reserve(std::min(scanned.size(), maximum));

    for (const WifiNetworkCandidate& candidate : scanned) {
        if (candidate.ssid.empty()) continue;
        const auto existing = std::find_if(
            unique.begin(), unique.end(),
            [&candidate](const WifiNetworkCandidate& item) {
                return item.ssid == candidate.ssid;
            });
        if (existing == unique.end()) {
            unique.push_back(candidate);
        } else if (candidate.rssi > existing->rssi) {
            *existing = candidate;
        }
    }

    std::sort(unique.begin(), unique.end(),
              [](const WifiNetworkCandidate& left,
                 const WifiNetworkCandidate& right) {
                  if (left.rssi != right.rssi) return left.rssi > right.rssi;
                  return left.ssid < right.ssid;
              });
    if (unique.size() > maximum) unique.resize(maximum);
    return unique;
}

}  // namespace cardputer_recorder
