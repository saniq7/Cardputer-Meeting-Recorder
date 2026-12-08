#include <unity.h>

#include <cstdint>
#include <string>
#include <vector>

#include "recorder/network/wifi_profiles.h"

using namespace cardputer_recorder;

void setUp() {}
void tearDown() {}

void test_add_update_and_full_capacity_never_evicts()
{
    WifiProfiles profiles;
    for (std::size_t index = 0; index < WifiProfiles::kCapacity; ++index) {
        const WifiProfile profile{"network-" + std::to_string(index),
                                  "password" + std::to_string(index), true};
        TEST_ASSERT_EQUAL(
            static_cast<int>(WifiProfileUpsertResult::kAdded),
            static_cast<int>(profiles.upsert(profile)));
    }
    const std::string oldest = profiles.at(WifiProfiles::kCapacity - 1)->ssid;
    TEST_ASSERT_EQUAL(
        static_cast<int>(WifiProfileUpsertResult::kFull),
        static_cast<int>(profiles.upsert({"overflow", "password9", true})));
    TEST_ASSERT_NOT_NULL(profiles.find(oldest));

    TEST_ASSERT_EQUAL(
        static_cast<int>(WifiProfileUpsertResult::kUpdated),
        static_cast<int>(profiles.upsert({oldest, "replacement", true})));
    TEST_ASSERT_EQUAL_STRING(oldest.c_str(), profiles.at(0)->ssid.c_str());
    TEST_ASSERT_EQUAL_STRING("replacement", profiles.at(0)->password.c_str());
}

void test_upsert_accepts_a_profile_aliased_from_the_collection()
{
    WifiProfiles profiles;
    profiles.upsert({"First", "first-pass", true});
    profiles.upsert({"Second", "second-pass", true});
    const WifiProfile* aliased = profiles.find("First");
    TEST_ASSERT_NOT_NULL(aliased);

    TEST_ASSERT_EQUAL(
        static_cast<int>(WifiProfileUpsertResult::kUpdated),
        static_cast<int>(profiles.upsert(*aliased)));

    TEST_ASSERT_EQUAL_STRING("First", profiles.at(0)->ssid.c_str());
    TEST_ASSERT_EQUAL_STRING("first-pass", profiles.at(0)->password.c_str());
    TEST_ASSERT_EQUAL_UINT32(2, profiles.size());
}

void test_validation_rejects_bad_credentials_and_security_downgrades()
{
    TEST_ASSERT_TRUE(isValidWifiProfile({"Guest", "", false}));
    TEST_ASSERT_TRUE(isValidWifiProfile({"Office", "password", true}));
    TEST_ASSERT_FALSE(isValidWifiProfile({"", "password", true}));
    TEST_ASSERT_FALSE(isValidWifiProfile({std::string(33, 's'), "password", true}));
    TEST_ASSERT_FALSE(isValidWifiProfile({"Office", "short", true}));
    TEST_ASSERT_FALSE(isValidWifiProfile({"Guest", "password", false}));
    TEST_ASSERT_FALSE(isValidWifiProfile({"Bad\nSSID", "password", true}));
}

void test_serialization_round_trip_preserves_mru_and_open_network()
{
    WifiProfiles profiles;
    TEST_ASSERT_EQUAL(
        static_cast<int>(WifiProfileUpsertResult::kAdded),
        static_cast<int>(profiles.upsert({"Office", "office-pass", true})));
    TEST_ASSERT_EQUAL(
        static_cast<int>(WifiProfileUpsertResult::kAdded),
        static_cast<int>(profiles.upsert({"Guest", "", false})));

    std::vector<std::uint8_t> encoded;
    TEST_ASSERT_TRUE(profiles.serialize(encoded));
    WifiProfiles decoded;
    TEST_ASSERT_TRUE(WifiProfiles::deserialize(encoded.data(), encoded.size(),
                                               decoded));
    TEST_ASSERT_EQUAL_UINT32(2, decoded.size());
    TEST_ASSERT_EQUAL_STRING("Guest", decoded.at(0)->ssid.c_str());
    TEST_ASSERT_FALSE(decoded.at(0)->secured);
    TEST_ASSERT_EQUAL_STRING("Office", decoded.at(1)->ssid.c_str());
    TEST_ASSERT_EQUAL_STRING("office-pass", decoded.at(1)->password.c_str());
}

void test_deserialization_rejects_truncation_tampering_and_trailing_data()
{
    WifiProfiles profiles;
    profiles.upsert({"Office", "office-pass", true});
    std::vector<std::uint8_t> encoded;
    TEST_ASSERT_TRUE(profiles.serialize(encoded));
    WifiProfiles decoded;

    TEST_ASSERT_FALSE(WifiProfiles::deserialize(encoded.data(),
                                                encoded.size() - 1, decoded));
    encoded[6] ^= 1U;
    TEST_ASSERT_FALSE(WifiProfiles::deserialize(encoded.data(), encoded.size(),
                                                decoded));

    const std::vector<std::uint8_t> oversized(
        wifi_profile_detail::kHeaderSize + WifiProfiles::kCapacity * 98 +
            wifi_profile_detail::kChecksumSize + 1,
        0);
    TEST_ASSERT_FALSE(WifiProfiles::deserialize(
        oversized.data(), oversized.size(), decoded));
}

void test_scan_ranking_prefers_strongest_known_then_hidden_mru()
{
    WifiProfiles profiles;
    profiles.upsert({"Office", "office-pass", true});
    profiles.upsert({"Hidden", "hidden-pass", true});
    profiles.upsert({"Home", "home-pass", true});
    const std::vector<WifiNetworkCandidate> scanned = {
        {"Home", -70, true},
        {"Office", -42, true},
        {"Unknown", -20, true},
    };

    const auto ranked = rankWifiProfilesForScan(profiles, scanned);

    TEST_ASSERT_EQUAL_UINT32(3, ranked.size());
    TEST_ASSERT_EQUAL_STRING("Office", profiles.at(ranked[0])->ssid.c_str());
    TEST_ASSERT_EQUAL_STRING("Home", profiles.at(ranked[1])->ssid.c_str());
    TEST_ASSERT_EQUAL_STRING("Hidden", profiles.at(ranked[2])->ssid.c_str());
}

void test_security_mismatch_is_neither_visible_match_nor_hidden_fallback()
{
    WifiProfiles profiles;
    profiles.upsert({"Office", "office-pass", true});
    profiles.upsert({"Guest", "", false});
    const std::vector<WifiNetworkCandidate> scanned = {
        {"Office", -30, false},
        {"Guest", -40, false},
    };

    const auto ranked = rankWifiProfilesForScan(profiles, scanned);

    TEST_ASSERT_EQUAL_UINT32(1, ranked.size());
    TEST_ASSERT_EQUAL_STRING("Guest", profiles.at(ranked[0])->ssid.c_str());
    TEST_ASSERT_NULL(profiles.findCompatible("Office", false));
}

int main(int, char**)
{
    UNITY_BEGIN();
    RUN_TEST(test_add_update_and_full_capacity_never_evicts);
    RUN_TEST(test_upsert_accepts_a_profile_aliased_from_the_collection);
    RUN_TEST(test_validation_rejects_bad_credentials_and_security_downgrades);
    RUN_TEST(test_serialization_round_trip_preserves_mru_and_open_network);
    RUN_TEST(test_deserialization_rejects_truncation_tampering_and_trailing_data);
    RUN_TEST(test_scan_ranking_prefers_strongest_known_then_hidden_mru);
    RUN_TEST(test_security_mismatch_is_neither_visible_match_nor_hidden_fallback);
    return UNITY_END();
}
