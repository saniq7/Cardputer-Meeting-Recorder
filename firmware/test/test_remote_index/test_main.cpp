#include <unity.h>
#include <string>
#include "recorder/network/remote_index.h"
using namespace cardputer_recorder;
void setUp() {}
void tearDown() {}

void test_valid_page_and_metadata_roundtrip()
{
    const std::string text = "CARDPUTER1\t-\n0123456789ABCDEF\t1789394400\t320000\tcomplete\n";
    RemoteIndexPage page;
    TEST_ASSERT_TRUE(parseRemoteIndex(text.data(), text.size(), page));
    TEST_ASSERT_EQUAL(1, page.count);
    TEST_ASSERT_EQUAL_STRING("0123456789ABCDEF", page.meetings[0].sessionId.c_str());
    const std::string cache = encodeRemoteMetadata(page.meetings[0]);
    RemoteMeetingInfo info;
    TEST_ASSERT_TRUE(parseRemoteMetadata(cache.data(), cache.size(), info));
    TEST_ASSERT_EQUAL_UINT64(320000, info.pcmBytes);
    TEST_ASSERT_EQUAL_STRING("complete", info.status.c_str());
}
void test_rejects_truncated_unsafe_or_overflowed_rows_without_mutating_output()
{
    const char* rows[] = {
        "0123456789ABCDEF\t1\t2\tcomplete", "../0123456789ABC\t1\t2\tcomplete\n",
        "0123456789abcdef\t1\t2\tcomplete\n", "0123456789ABCDEF\t1\t-2\tcomplete\n",
        "0123456789ABCDEF\t1\t3\tcomplete\n", "0123456789ABCDEF\t1\t2\tdeleted\n",
        "0123456789ABCDEF\t1\t18446744073709551616\tcomplete\n",
        "0123456789ABCDEF\t1\t2\tcomplete\n\n"};
    for (const char* row : rows) {
        RemoteIndexPage output; output.count = 7;
        const std::string text = std::string("CARDPUTER1\t-\n") + row;
        TEST_ASSERT_FALSE(parseRemoteIndex(text.data(), text.size(), output));
        TEST_ASSERT_EQUAL(7, output.count);
    }
}
void test_pagination_rejects_duplicates_wrong_cursor_and_backwards_pages()
{
    RemoteIndexPage page;
    const std::string row = "0123456789ABCDEF\t1\t2\tcomplete\n";
    std::string text = "CARDPUTER1\t0123456789ABCDEF\n" + row;
    TEST_ASSERT_TRUE(parseRemoteIndex(text.data(), text.size(), page));
    TEST_ASSERT_FALSE(parseRemoteIndex(text.data(), text.size(), page, "0123456789ABCDEF"));
    text += row;
    TEST_ASSERT_FALSE(parseRemoteIndex(text.data(), text.size(), page));
    text = "CARDPUTER1\tFFFFFFFFFFFFFFFF\n" + row;
    TEST_ASSERT_FALSE(parseRemoteIndex(text.data(), text.size(), page));
    text = "CARDPUTER1\t-\n";
    TEST_ASSERT_TRUE(parseRemoteIndex(text.data(), text.size(), page));
    TEST_ASSERT_EQUAL(0, page.count);
}
void test_page_has_bounded_row_count_and_body_size()
{
    std::string text = "CARDPUTER1\t-\n";
    char row[96];
    for (unsigned i=0; i<17; ++i) {
        snprintf(row, sizeof(row), "%016X\t1\t2\tqueued\n", i);
        text += row;
    }
    RemoteIndexPage page;
    TEST_ASSERT_FALSE(parseRemoteIndex(text.data(), text.size(), page));
    text.assign(2049, '\n');
    TEST_ASSERT_FALSE(parseRemoteIndex(text.data(), text.size(), page));
}
void test_embedded_nul_cannot_alias_a_valid_session_or_cursor()
{
    RemoteIndexPage page;
    std::string id = "0123456789ABCDEF";
    id.push_back('\0'); id += "other";
    std::string text = "CARDPUTER1\t-\n" + id + "\t1\t2\tcomplete\n";
    TEST_ASSERT_FALSE(parseRemoteIndex(text.data(), text.size(), page));
    text = "CARDPUTER1\t" + id + "\n0123456789ABCDEF\t1\t2\tcomplete\n";
    TEST_ASSERT_FALSE(parseRemoteIndex(text.data(), text.size(), page));
}
int main(int,char**)
{
    UNITY_BEGIN();
    RUN_TEST(test_valid_page_and_metadata_roundtrip);
    RUN_TEST(test_rejects_truncated_unsafe_or_overflowed_rows_without_mutating_output);
    RUN_TEST(test_pagination_rejects_duplicates_wrong_cursor_and_backwards_pages);
    RUN_TEST(test_page_has_bounded_row_count_and_body_size);
    RUN_TEST(test_embedded_nul_cannot_alias_a_valid_session_or_cursor);
    return UNITY_END();
}
