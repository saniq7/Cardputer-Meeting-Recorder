#include <unity.h>

#include "recorder/network/retry_policy.h"
#include "recorder/network/session_sync_policy.h"
#include "recorder/network/transport_policy.h"

using namespace cardputer_recorder;

void test_sync_retry_backoff_is_bounded()
{
    TEST_ASSERT_EQUAL_UINT32(15000, syncRetryDelayMs(0));
    TEST_ASSERT_EQUAL_UINT32(30000, syncRetryDelayMs(1));
    TEST_ASSERT_EQUAL_UINT32(60000, syncRetryDelayMs(2));
    TEST_ASSERT_EQUAL_UINT32(60000, syncRetryDelayMs(3));
    TEST_ASSERT_EQUAL_UINT32(60000, syncRetryDelayMs(4));
    TEST_ASSERT_EQUAL_UINT32(60000, syncRetryDelayMs(200));
}

void test_completed_session_uploads_automatically_unless_held()
{
    SessionSyncFacts facts;
    facts.completed = true;
    TEST_ASSERT_TRUE(sessionNeedsUpload(facts));

    facts.held = true;
    TEST_ASSERT_FALSE(sessionNeedsUpload(facts));
    facts.manualSend = true;
    TEST_ASSERT_FALSE(sessionNeedsUpload(facts));
}

void test_delivered_or_remotely_deleted_session_does_not_upload()
{
    SessionSyncFacts facts;
    facts.completed = true;
    facts.transcriptComplete = true;
    TEST_ASSERT_FALSE(sessionNeedsUpload(facts));

    facts.transcriptComplete = false;
    facts.remoteDeleteRequested = true;
    TEST_ASSERT_FALSE(sessionNeedsUpload(facts));

    facts.remoteDeleteRequested = false;
    facts.remoteGone = true;
    TEST_ASSERT_FALSE(sessionNeedsUpload(facts));
}

void test_remote_delete_queue_is_independent_of_local_audio()
{
    SessionSyncFacts facts;
    facts.remoteDeleteRequested = true;
    TEST_ASSERT_TRUE(sessionNeedsRemoteDelete(facts));

    facts.remoteGone = true;
    TEST_ASSERT_FALSE(sessionNeedsRemoteDelete(facts));
}

void test_server_tombstone_stops_upload_retry()
{
    TEST_ASSERT_TRUE(responseConfirmsRemoteGone(200, "{\"deleted\":true}"));
    TEST_ASSERT_TRUE(responseConfirmsRemoteGone(410, "{}"));
    TEST_ASSERT_FALSE(responseConfirmsRemoteGone(202,
                                                 "{\"status\":\"deleting\"}"));
    TEST_ASSERT_TRUE(responseSaysRemoteDeletePending(
        202, "{\"deleted\":false,\"status\":\"deleting\"}"));
}

void test_remote_delete_marker_parser_is_strict()
{
    char session[17] = {};
    TEST_ASSERT_TRUE(parseSessionSidecarName(
        "/H0123456789ABCDEF.RDEL", ".RDEL", session));
    TEST_ASSERT_EQUAL_STRING("0123456789ABCDEF", session);
    TEST_ASSERT_FALSE(parseSessionSidecarName(
        "/H0123456789ABCDEG.RDEL", ".RDEL", session));
    TEST_ASSERT_FALSE(parseSessionSidecarName(
        "/H0123456789ABCDEF.RDEL.bak", ".RDEL", session));
}

void test_remote_delete_actions_require_exact_marker_contents()
{
    TEST_ASSERT_TRUE(isValidRemoteDeleteIntent("delete\n", 7));
    TEST_ASSERT_FALSE(isValidRemoteDeleteIntent("", 0));
    TEST_ASSERT_FALSE(isValidRemoteDeleteIntent("delete", 6));
    TEST_ASSERT_FALSE(isValidRemoteDeleteIntent("DELETE\n", 7));
    TEST_ASSERT_TRUE(isValidRemoteGoneReceipt("deleted\n", 8));
    TEST_ASSERT_FALSE(isValidRemoteGoneReceipt("deleted", 7));
}

void test_remote_index_limit_marker_contract_is_stable()
{
    TEST_ASSERT_EQUAL_STRING("/HERMES.LIMIT", kRemoteIndexLimitMarkerPath);
    TEST_ASSERT_EQUAL_STRING("64\n", kRemoteIndexLimitMarkerContents);
}

void test_nexara_poll_is_slower_than_first_transport_retry()
{
    TEST_ASSERT_GREATER_THAN(syncRetryDelayMs(0), nexaraPollDelayMs());
}

void test_transport_budgets_allow_wan_tls_and_bounded_cancel()
{
    TEST_ASSERT_GREATER_OR_EQUAL(3000, kTcpConnectTimeoutMs);
    TEST_ASSERT_LESS_OR_EQUAL(5000, kTcpConnectTimeoutMs);
    TEST_ASSERT_GREATER_OR_EQUAL(8, kTlsHandshakeTimeoutSeconds);
    TEST_ASSERT_EQUAL_UINT32(3, kSocketIoTimeoutSeconds);
    TEST_ASSERT_LESS_THAN(kTcpConnectTimeoutMs, kTransportCancelWaitMs);
}

int main(int, char**)
{
    UNITY_BEGIN();
    RUN_TEST(test_sync_retry_backoff_is_bounded);
    RUN_TEST(test_completed_session_uploads_automatically_unless_held);
    RUN_TEST(test_delivered_or_remotely_deleted_session_does_not_upload);
    RUN_TEST(test_remote_delete_queue_is_independent_of_local_audio);
    RUN_TEST(test_server_tombstone_stops_upload_retry);
    RUN_TEST(test_remote_delete_marker_parser_is_strict);
    RUN_TEST(test_remote_delete_actions_require_exact_marker_contents);
    RUN_TEST(test_remote_index_limit_marker_contract_is_stable);
    RUN_TEST(test_nexara_poll_is_slower_than_first_transport_retry);
    RUN_TEST(test_transport_budgets_allow_wan_tls_and_bounded_cancel);
    return UNITY_END();
}
