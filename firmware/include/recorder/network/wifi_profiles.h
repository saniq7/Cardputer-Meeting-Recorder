#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "recorder/network/wifi_picker.h"

#if defined(ARDUINO)
#include <Preferences.h>
#endif

namespace cardputer_recorder {

struct WifiProfile {
    WifiProfile() = default;
    WifiProfile(const std::string& networkSsid,
                const std::string& networkPassword, bool networkSecured)
        : ssid(networkSsid), password(networkPassword),
          secured(networkSecured)
    {
    }

    std::string ssid;
    std::string password;
    bool secured = true;
};

enum class WifiProfileUpsertResult : std::uint8_t {
    kAdded,
    kUpdated,
    kFull,
    kInvalid,
};

inline bool isValidWifiProfile(const WifiProfile& profile)
{
    if (profile.ssid.empty() || profile.ssid.size() > 32 ||
        profile.password.size() > 63 ||
        (profile.secured && profile.password.size() < 8) ||
        (!profile.secured && !profile.password.empty())) {
        return false;
    }
    const auto containsControl = [](const std::string& value) {
        return std::any_of(value.begin(), value.end(), [](unsigned char byte) {
            return byte < 0x20 || byte == 0x7f;
        });
    };
    return !containsControl(profile.ssid) &&
           !containsControl(profile.password);
}

class WifiProfiles {
public:
    static constexpr std::size_t kCapacity = 6;

    std::size_t size() const { return profiles_.size(); }
    bool empty() const { return profiles_.empty(); }

    const WifiProfile* at(std::size_t index) const
    {
        return index < profiles_.size() ? &profiles_[index] : nullptr;
    }

    const WifiProfile* find(const std::string& ssid) const
    {
        const auto match = std::find_if(
            profiles_.begin(), profiles_.end(),
            [&ssid](const WifiProfile& profile) {
                return profile.ssid == ssid;
            });
        return match == profiles_.end() ? nullptr : &*match;
    }

    const WifiProfile* findCompatible(const std::string& ssid,
                                      bool secured) const
    {
        const WifiProfile* profile = find(ssid);
        return profile != nullptr && profile->secured == secured
                   ? profile
                   : nullptr;
    }

    WifiProfileUpsertResult upsert(const WifiProfile& profile)
    {
        if (!isValidWifiProfile(profile)) {
            return WifiProfileUpsertResult::kInvalid;
        }
        // The caller may pass *find(...) or *at(...). Copy before erasing the
        // existing vector element so that this public operation is alias-safe.
        const WifiProfile replacement = profile;
        const auto existing = std::find_if(
            profiles_.begin(), profiles_.end(),
            [&replacement](const WifiProfile& item) {
                return item.ssid == replacement.ssid;
            });
        if (existing != profiles_.end()) {
            profiles_.erase(existing);
            profiles_.insert(profiles_.begin(), replacement);
            return WifiProfileUpsertResult::kUpdated;
        }
        if (profiles_.size() >= kCapacity) {
            return WifiProfileUpsertResult::kFull;
        }
        profiles_.insert(profiles_.begin(), replacement);
        return WifiProfileUpsertResult::kAdded;
    }

    bool serialize(std::vector<std::uint8_t>& output) const;
    static bool deserialize(const std::uint8_t* data, std::size_t size,
                            WifiProfiles& output);

private:
    std::vector<WifiProfile> profiles_;
};

namespace wifi_profile_detail {

constexpr std::uint8_t kMagic[] = {'W', 'F', 'P', '1'};
constexpr std::uint8_t kSchemaVersion = 1;
constexpr std::size_t kHeaderSize = sizeof(kMagic) + 2;
constexpr std::size_t kChecksumSize = 4;

inline std::uint32_t crc32(const std::uint8_t* data, std::size_t size)
{
    std::uint32_t crc = 0xffffffffU;
    for (std::size_t index = 0; index < size; ++index) {
        crc ^= data[index];
        for (std::uint8_t bit = 0; bit < 8; ++bit) {
            const std::uint32_t mask = 0U - (crc & 1U);
            crc = (crc >> 1U) ^ (0xedb88320U & mask);
        }
    }
    return ~crc;
}

inline void appendU32(std::vector<std::uint8_t>& bytes,
                      std::uint32_t value)
{
    for (std::uint8_t shift = 0; shift < 32; shift += 8) {
        bytes.push_back(static_cast<std::uint8_t>(value >> shift));
    }
}

inline bool readU32(const std::uint8_t* data, std::size_t size,
                    std::size_t offset, std::uint32_t& value)
{
    if (offset > size || size - offset < 4) return false;
    value = static_cast<std::uint32_t>(data[offset]) |
            (static_cast<std::uint32_t>(data[offset + 1]) << 8U) |
            (static_cast<std::uint32_t>(data[offset + 2]) << 16U) |
            (static_cast<std::uint32_t>(data[offset + 3]) << 24U);
    return true;
}

}  // namespace wifi_profile_detail

inline bool WifiProfiles::serialize(std::vector<std::uint8_t>& output) const
{
    using namespace wifi_profile_detail;
    output.clear();
    if (profiles_.size() > kCapacity) return false;
    output.reserve(kHeaderSize + profiles_.size() * 99 + kChecksumSize);
    output.insert(output.end(), kMagic, kMagic + sizeof(kMagic));
    output.push_back(kSchemaVersion);
    output.push_back(static_cast<std::uint8_t>(profiles_.size()));
    for (const WifiProfile& profile : profiles_) {
        if (!isValidWifiProfile(profile)) {
            output.clear();
            return false;
        }
        output.push_back(profile.secured ? 1U : 0U);
        output.push_back(static_cast<std::uint8_t>(profile.ssid.size()));
        output.push_back(static_cast<std::uint8_t>(profile.password.size()));
        output.insert(output.end(), profile.ssid.begin(), profile.ssid.end());
        output.insert(output.end(), profile.password.begin(),
                      profile.password.end());
    }
    appendU32(output, crc32(output.data(), output.size()));
    return true;
}

inline bool WifiProfiles::deserialize(const std::uint8_t* data,
                                      std::size_t size,
                                      WifiProfiles& output)
{
    using namespace wifi_profile_detail;
    WifiProfiles decoded;
    constexpr std::size_t kMaximumBlobSize =
        kHeaderSize + WifiProfiles::kCapacity * (3 + 32 + 63) +
        kChecksumSize;
    if (data == nullptr || size < kHeaderSize + kChecksumSize ||
        size > kMaximumBlobSize ||
        std::memcmp(data, kMagic, sizeof(kMagic)) != 0 ||
        data[sizeof(kMagic)] != kSchemaVersion ||
        data[sizeof(kMagic) + 1] > kCapacity) {
        return false;
    }
    std::uint32_t storedChecksum = 0;
    if (!readU32(data, size, size - kChecksumSize, storedChecksum) ||
        storedChecksum != crc32(data, size - kChecksumSize)) {
        return false;
    }

    const std::size_t count = data[sizeof(kMagic) + 1];
    const std::size_t contentEnd = size - kChecksumSize;
    std::size_t offset = kHeaderSize;
    std::vector<WifiProfile> ordered;
    ordered.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        if (offset > contentEnd || contentEnd - offset < 3) return false;
        const std::uint8_t flags = data[offset++];
        const std::size_t ssidLength = data[offset++];
        const std::size_t passwordLength = data[offset++];
        if (flags > 1 || ssidLength == 0 || ssidLength > 32 ||
            passwordLength > 63 || offset > contentEnd ||
            contentEnd - offset < ssidLength + passwordLength) {
            return false;
        }
        WifiProfile profile;
        profile.secured = flags == 1;
        profile.ssid.assign(reinterpret_cast<const char*>(data + offset),
                            ssidLength);
        offset += ssidLength;
        profile.password.assign(reinterpret_cast<const char*>(data + offset),
                                passwordLength);
        offset += passwordLength;
        const bool duplicate = std::any_of(
            ordered.begin(), ordered.end(), [&profile](const WifiProfile& item) {
                return item.ssid == profile.ssid;
            });
        if (!isValidWifiProfile(profile) || duplicate) return false;
        ordered.push_back(profile);
    }
    if (offset != contentEnd) return false;
    for (auto profile = ordered.rbegin(); profile != ordered.rend(); ++profile) {
        if (decoded.upsert(*profile) != WifiProfileUpsertResult::kAdded) {
            return false;
        }
    }
    output = decoded;
    return true;
}

// Known visible networks are returned strongest first. Saved hidden networks
// follow in most-recently-used order when includeHidden is true. A visible
// network whose security no longer matches its saved profile is never retried
// as hidden, preventing an accidental protected-to-open downgrade.
inline std::vector<std::size_t> rankWifiProfilesForScan(
    const WifiProfiles& profiles,
    const std::vector<WifiNetworkCandidate>& scanned,
    bool includeHidden = true)
{
    struct VisibleMatch {
        VisibleMatch(std::size_t index, int signal)
            : profileIndex(index), rssi(signal)
        {
        }

        std::size_t profileIndex = 0;
        int rssi = 0;
    };
    std::vector<VisibleMatch> visible;
    std::vector<bool> ssidWasVisible(profiles.size(), false);

    for (std::size_t profileIndex = 0; profileIndex < profiles.size();
         ++profileIndex) {
        const WifiProfile* profile = profiles.at(profileIndex);
        int strongest = -1000;
        bool found = false;
        for (const WifiNetworkCandidate& candidate : scanned) {
            if (profile != nullptr && candidate.ssid == profile->ssid) {
                ssidWasVisible[profileIndex] = true;
                if (candidate.secured == profile->secured &&
                    (!found || candidate.rssi > strongest)) {
                    strongest = candidate.rssi;
                    found = true;
                }
            }
        }
        if (found) visible.push_back(VisibleMatch(profileIndex, strongest));
    }

    std::sort(visible.begin(), visible.end(),
              [](const VisibleMatch& left, const VisibleMatch& right) {
                  if (left.rssi != right.rssi) return left.rssi > right.rssi;
                  return left.profileIndex < right.profileIndex;
              });

    std::vector<std::size_t> ranked;
    ranked.reserve(profiles.size());
    for (const VisibleMatch& match : visible) {
        ranked.push_back(match.profileIndex);
    }
    if (includeHidden) {
        for (std::size_t profileIndex = 0; profileIndex < profiles.size();
             ++profileIndex) {
            if (!ssidWasVisible[profileIndex]) ranked.push_back(profileIndex);
        }
    }
    return ranked;
}

#if defined(ARDUINO)
bool loadWifiProfiles(Preferences& preferences, WifiProfiles& profiles);
bool saveWifiProfiles(Preferences& preferences, const WifiProfiles& profiles);
#endif

}  // namespace cardputer_recorder
