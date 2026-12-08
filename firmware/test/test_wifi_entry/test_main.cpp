#include <unity.h>
#include <initializer_list>
#include "recorder/network/wifi_setup_handoff.h"
using namespace cardputer_recorder;
void setUp() {}
void tearDown() {}

struct FakeSync {
    bool active = false;
    bool requested = false;
    unsigned cancels = 0;
    unsigned requests = 0;
    bool isActive() const { return active; }
    void cancel() { ++cancels; requested = false; }
    void requestSync() { ++requests; requested = true; }
};

void test_busy_worker_is_canceled_once_then_radio_acquired_once()
{
    WifiSetupHandoff handoff;
    FakeSync sync; sync.active = true; sync.requested = true;
    TEST_ASSERT_FALSE(handoff.begin(sync));
    TEST_ASSERT_EQUAL(1, sync.cancels);
    for (int i = 0; i < 5; ++i) TEST_ASSERT_FALSE(handoff.takeRadio(sync));
    TEST_ASSERT_EQUAL(1, sync.cancels);
    sync.active = false;
    TEST_ASSERT_TRUE(handoff.takeRadio(sync));
    TEST_ASSERT_FALSE(handoff.takeRadio(sync));
    TEST_ASSERT_TRUE(handoff.release());
    TEST_ASSERT_FALSE(handoff.release());
}

void test_cancel_while_waiting_never_cleans_or_later_acquires_radio()
{
    WifiSetupHandoff handoff;
    FakeSync sync; sync.active = true;
    TEST_ASSERT_FALSE(handoff.begin(sync));
    TEST_ASSERT_FALSE(handoff.release());
    sync.active = false;
    TEST_ASSERT_FALSE(handoff.takeRadio(sync));
    TEST_ASSERT_FALSE(handoff.release());
}

void test_interrupted_request_resumes_once_after_exit_even_if_worker_still_stopping()
{
    WifiSetupHandoff handoff;
    FakeSync sync; sync.active = true; sync.requested = true;
    handoff.begin(sync);
    TEST_ASSERT_FALSE(sync.requested);
    TEST_ASSERT_FALSE(handoff.resume(sync)); // Still inside waiting UI.
    handoff.release();
    TEST_ASSERT_TRUE(handoff.resume(sync));
    TEST_ASSERT_TRUE(sync.requested);
    TEST_ASSERT_EQUAL(1, sync.requests);
    TEST_ASSERT_FALSE(handoff.resume(sync));
    TEST_ASSERT_EQUAL(1, sync.requests);
}

void test_idle_entry_preserves_existing_pending_request_without_unsolicited_work()
{
    for (const bool pending : {false, true}) {
        WifiSetupHandoff handoff;
        FakeSync sync; sync.requested = pending;
        TEST_ASSERT_TRUE(handoff.begin(sync));
        TEST_ASSERT_EQUAL(0, sync.cancels);
        TEST_ASSERT_EQUAL(pending, sync.requested);
        TEST_ASSERT_FALSE(handoff.resume(sync)); // Picker still owns radio.
        TEST_ASSERT_TRUE(handoff.release());
        TEST_ASSERT_FALSE(handoff.resume(sync));
        TEST_ASSERT_EQUAL(0, sync.requests);
        TEST_ASSERT_EQUAL(pending, sync.requested);
    }
}

void test_exit_after_scan_resumes_interrupted_work_and_new_visit_resets_state()
{
    WifiSetupHandoff handoff;
    FakeSync sync; sync.active = true;
    handoff.begin(sync); sync.active = false;
    TEST_ASSERT_TRUE(handoff.takeRadio(sync));
    TEST_ASSERT_FALSE(handoff.resume(sync));
    handoff.release();
    TEST_ASSERT_TRUE(handoff.resume(sync));
    sync.requested = false;
    TEST_ASSERT_TRUE(handoff.begin(sync));
    handoff.release();
    TEST_ASSERT_FALSE(handoff.resume(sync));
    TEST_ASSERT_FALSE(sync.requested);
}

void test_usb_preemption_is_limited_to_wifi_entry_and_waiting_cancel()
{
    TEST_ASSERT_TRUE(usbWifiHandoffAllowed("W", true, false, false));
    TEST_ASSERT_TRUE(usbWifiHandoffAllowed("ENTER", false, true, false));
    TEST_ASSERT_TRUE(usbWifiHandoffAllowed("ESC", false, false, true));
    TEST_ASSERT_FALSE(usbWifiHandoffAllowed("W", false, false, true));
    TEST_ASSERT_FALSE(usbWifiHandoffAllowed("ENTER", true, false, false));
    TEST_ASSERT_FALSE(usbWifiHandoffAllowed("ESC", true, true, false));
    for (const char* key : {"UP", "DOWN", "M", "N", "REC START", "DELETE", ""})
        TEST_ASSERT_FALSE(usbWifiHandoffAllowed(key, true, true, true));
    TEST_ASSERT_FALSE(usbWifiHandoffAllowed(nullptr, true, true, true));
}

int main(int, char**)
{
    UNITY_BEGIN();
    RUN_TEST(test_busy_worker_is_canceled_once_then_radio_acquired_once);
    RUN_TEST(test_cancel_while_waiting_never_cleans_or_later_acquires_radio);
    RUN_TEST(test_interrupted_request_resumes_once_after_exit_even_if_worker_still_stopping);
    RUN_TEST(test_idle_entry_preserves_existing_pending_request_without_unsolicited_work);
    RUN_TEST(test_exit_after_scan_resumes_interrupted_work_and_new_visit_resets_state);
    RUN_TEST(test_usb_preemption_is_limited_to_wifi_entry_and_waiting_cancel);
    return UNITY_END();
}
