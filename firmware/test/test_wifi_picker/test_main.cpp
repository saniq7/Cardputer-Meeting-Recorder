#include <unity.h>

#include <string>
#include <vector>

#include "recorder/network/wifi_picker.h"

using namespace cardputer_recorder;

void setUp() {}
void tearDown() {}

namespace {

class ArduinoLikeText {
public:
    ArduinoLikeText& operator+=(char character)
    {
        value_ += character;
        return *this;
    }

    ArduinoLikeText& operator+=(unsigned char number)
    {
        value_ += std::to_string(number);
        return *this;
    }

    const std::string& value() const { return value_; }

private:
    std::string value_;
};

}  // namespace

void test_picker_keeps_strongest_unique_networks_in_signal_order()
{
    const std::vector<WifiNetworkCandidate> scanned = {
        {"Office", -72, true},
        {"Cafe", -64, false},
        {"Office", -48, true},
        {"Guest", -81, false},
    };

    const auto networks = pickWifiNetworks(scanned, 12);

    TEST_ASSERT_EQUAL_UINT32(3, networks.size());
    TEST_ASSERT_EQUAL_STRING("Office", networks[0].ssid.c_str());
    TEST_ASSERT_EQUAL_INT32(-48, networks[0].rssi);
    TEST_ASSERT_TRUE(networks[0].secured);
    TEST_ASSERT_EQUAL_STRING("Cafe", networks[1].ssid.c_str());
    TEST_ASSERT_FALSE(networks[1].secured);
    TEST_ASSERT_EQUAL_STRING("Guest", networks[2].ssid.c_str());
}

void test_picker_ignores_hidden_names_and_limits_visible_results()
{
    std::vector<WifiNetworkCandidate> scanned = {{"", -20, true}};
    for (int index = 0; index < 15; ++index) {
        scanned.push_back({"network-" + std::to_string(index),
                           -30 - index, index % 2 == 0});
    }

    const auto networks = pickWifiNetworks(scanned, 12);

    TEST_ASSERT_EQUAL_UINT32(12, networks.size());
    TEST_ASSERT_EQUAL_STRING("network-0", networks.front().ssid.c_str());
    TEST_ASSERT_EQUAL_STRING("network-11", networks.back().ssid.c_str());
}

void test_picker_uses_strongest_access_point_security_semantics()
{
    const std::vector<WifiNetworkCandidate> scanned = {
        {"Mesh", -70, false},
        {"Mesh", -40, true},
        {"Open", -41, false},
    };

    const auto networks = pickWifiNetworks(scanned, 12);

    TEST_ASSERT_EQUAL_UINT32(2, networks.size());
    TEST_ASSERT_EQUAL_STRING("Mesh", networks[0].ssid.c_str());
    TEST_ASSERT_TRUE(networks[0].secured);
    TEST_ASSERT_EQUAL_STRING("Open", networks[1].ssid.c_str());
    TEST_ASSERT_FALSE(networks[1].secured);
}

void test_locked_scan_result_cannot_be_downgraded_with_empty_password()
{
    TEST_ASSERT_EQUAL(
        static_cast<int>(WifiPasswordDecision::kInvalid),
        static_cast<int>(decideWifiPassword(true, false, 0)));
    TEST_ASSERT_EQUAL(
        static_cast<int>(WifiPasswordDecision::kSecured),
        static_cast<int>(decideWifiPassword(true, false, 8)));
}

void test_manual_network_can_explicitly_use_open_or_secured_credentials()
{
    TEST_ASSERT_EQUAL(
        static_cast<int>(WifiPasswordDecision::kOpen),
        static_cast<int>(decideWifiPassword(true, true, 0)));
    TEST_ASSERT_EQUAL(
        static_cast<int>(WifiPasswordDecision::kInvalid),
        static_cast<int>(decideWifiPassword(true, true, 7)));
    TEST_ASSERT_EQUAL(
        static_cast<int>(WifiPasswordDecision::kSecured),
        static_cast<int>(decideWifiPassword(true, true, 63)));
}

void test_keyboard_byte_appends_one_character_not_its_decimal_value()
{
    ArduinoLikeText text;

    appendWifiAsciiCharacter(text, static_cast<unsigned char>('M'));

    TEST_ASSERT_EQUAL_STRING("M", text.value().c_str());
}

void test_known_network_security_change_requires_explicit_profile_edit()
{
    TEST_ASSERT_EQUAL(
        static_cast<int>(WifiNetworkSelectionDecision::kEditChangedSecurity),
        static_cast<int>(decideWifiNetworkSelection(false, true, false)));
    TEST_ASSERT_EQUAL(
        static_cast<int>(WifiNetworkSelectionDecision::kEditChangedSecurity),
        static_cast<int>(decideWifiNetworkSelection(true, true, false)));
}

void test_compatible_saved_and_unknown_networks_keep_expected_flow()
{
    TEST_ASSERT_EQUAL(
        static_cast<int>(WifiNetworkSelectionDecision::kUseSavedProfile),
        static_cast<int>(decideWifiNetworkSelection(true, true, true)));
    TEST_ASSERT_EQUAL(
        static_cast<int>(WifiNetworkSelectionDecision::kConnectOpen),
        static_cast<int>(decideWifiNetworkSelection(false, false, false)));
    TEST_ASSERT_EQUAL(
        static_cast<int>(WifiNetworkSelectionDecision::kRequestPassword),
        static_cast<int>(decideWifiNetworkSelection(true, false, false)));
}

int main(int, char**)
{
    UNITY_BEGIN();
    RUN_TEST(test_picker_keeps_strongest_unique_networks_in_signal_order);
    RUN_TEST(test_picker_ignores_hidden_names_and_limits_visible_results);
    RUN_TEST(test_picker_uses_strongest_access_point_security_semantics);
    RUN_TEST(test_locked_scan_result_cannot_be_downgraded_with_empty_password);
    RUN_TEST(test_manual_network_can_explicitly_use_open_or_secured_credentials);
    RUN_TEST(test_keyboard_byte_appends_one_character_not_its_decimal_value);
    RUN_TEST(test_known_network_security_change_requires_explicit_profile_edit);
    RUN_TEST(test_compatible_saved_and_unknown_networks_keep_expected_flow);
    return UNITY_END();
}
