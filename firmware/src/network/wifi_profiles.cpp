#include "recorder/network/wifi_profiles.h"

namespace cardputer_recorder {
namespace {

#if defined(ARDUINO)
constexpr char kPreferencesKey[] = "wifi_profiles";
#endif

}  // namespace

#if defined(ARDUINO)
bool loadWifiProfiles(Preferences& preferences, WifiProfiles& profiles)
{
    const std::size_t size = preferences.getBytesLength(kPreferencesKey);
    if (size == 0) {
        profiles = WifiProfiles{};
        return true;
    }
    constexpr std::size_t kMaximumBlobSize =
        wifi_profile_detail::kHeaderSize +
        WifiProfiles::kCapacity * (3 + 32 + 63) +
        wifi_profile_detail::kChecksumSize;
    if (size > kMaximumBlobSize) return false;
    std::vector<std::uint8_t> bytes(size);
    if (preferences.getBytes(kPreferencesKey, bytes.data(), bytes.size()) !=
        bytes.size()) {
        return false;
    }
    return WifiProfiles::deserialize(bytes.data(), bytes.size(), profiles);
}

bool saveWifiProfiles(Preferences& preferences, const WifiProfiles& profiles)
{
    std::vector<std::uint8_t> bytes;
    return profiles.serialize(bytes) && !bytes.empty() &&
           preferences.putBytes(kPreferencesKey, bytes.data(), bytes.size()) ==
               bytes.size();
}
#endif

}  // namespace cardputer_recorder
