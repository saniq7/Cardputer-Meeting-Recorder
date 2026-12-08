#include <unity.h>

#include <array>
#include <cstdio>
#include <string>
#include <vector>

#include "recorder/media/wav_format.h"
#include "recorder/meetings/meeting_catalog_core.h"

using namespace cardputer_recorder;

namespace {

constexpr const char* kFirstId = "0123456789ABCDEF";
constexpr const char* kHash =
    "0000000000000000000000000000000000000000000000000000000000000000";

std::array<std::uint8_t, kPcmWavHeaderSize> fixedHeader(
    std::uint32_t pcmBytes)
{
    std::array<std::uint8_t, kPcmWavHeaderSize> header{};
    encodePcmWavHeader(header.data(), {16000, 1, 16}, pcmBytes);
    return header;
}

void observeWav(MeetingCatalogIndex& index, const std::string& filename,
                std::uint32_t pcmBytes)
{
    const auto header = fixedHeader(pcmBytes);
    index.observeAudio(filename, kPcmWavHeaderSize + pcmBytes,
                       header.data(), header.size());
}

void observeText(MeetingCatalogIndex& index, const std::string& filename,
                 const std::string& text)
{
    index.observeText(filename, text.data(), text.size(), true);
}

}  // namespace

void setUp() {}
void tearDown() {}

void test_managed_segments_are_grouped_without_reading_audio_payloads()
{
    MeetingCatalogIndex index;
    observeWav(index, "/H0123456789ABCDEF_00001.WAV", 32000);

    std::array<std::uint8_t, kPcmWavHeaderSize> streaming{};
    encodeStreamingPcmWavHeader(streaming.data(), {16000, 1, 16});
    index.observeAudio("H0123456789ABCDEF_00002.PART", 16044,
                       streaming.data(), streaming.size());
    observeText(index, "/H0123456789ABCDEF.OPEN", "recording\n");
    observeText(index, "/H0123456789ABCDEF.META",
                "version=1\nsequence=7\ntitle=Meeting #7\n");

    const auto entries = index.finish();
    TEST_ASSERT_EQUAL_UINT32(1, entries.size());
    TEST_ASSERT_EQUAL_STRING(kFirstId, entries[0].sessionId.c_str());
    TEST_ASSERT_EQUAL_STRING("Meeting #7", entries[0].title.c_str());
    TEST_ASSERT_EQUAL_UINT64(48000, entries[0].pcmBytes);
    TEST_ASSERT_EQUAL_UINT64(0, entries[0].startedEpoch);
    TEST_ASSERT_EQUAL_UINT64(7, entries[0].sequence);
    TEST_ASSERT_EQUAL_UINT32(2, entries[0].segmentCount);
    TEST_ASSERT_EQUAL_UINT32(2, entries[0].filenames.size());
    TEST_ASSERT_EQUAL_STRING("/H0123456789ABCDEF_00001.WAV",
                             entries[0].filenames[0].c_str());
    TEST_ASSERT_EQUAL_STRING("/H0123456789ABCDEF_00002.PART",
                             entries[0].filenames[1].c_str());
    TEST_ASSERT_TRUE(entries[0].open);
    TEST_ASSERT_TRUE(entries[0].partial);
    TEST_ASSERT_FALSE(entries[0].done);
}

void test_status_requires_sane_sidecars_and_counts_only_matching_acks()
{
    MeetingCatalogIndex index;
    observeWav(index, "/H0123456789ABCDEF_00001.WAV", 32000);
    observeWav(index, "/H0123456789ABCDEF_00002.WAV", 16000);
    observeText(index, "/H0123456789ABCDEF.DONE", "recovered\n");
    observeText(index, "/H0123456789ABCDEF_00001.ACK",
                std::string(kHash) + " 32044\n");
    observeText(index, "/H0123456789ABCDEF_00002.ACK",
                std::string(kHash) + " 123\n");
    observeText(index, "/H0123456789ABCDEF.SYNC",
                std::string("{\"segments\":[") +
                    "{\"id\":\"00001\",\"sha256\":\"" + kHash +
                    "\",\"bytes\":32044}," +
                    "{\"id\":\"00002\",\"sha256\":\"" + kHash +
                    "\",\"bytes\":16044}],\"recovered\":true}\n");
    observeText(index, "/H0123456789ABCDEF.STT", "complete\n");

    const auto entries = index.finish();
    TEST_ASSERT_EQUAL_UINT32(1, entries.size());
    TEST_ASSERT_EQUAL_UINT32(1, entries[0].ackCount);
    TEST_ASSERT_TRUE(entries[0].done);
    TEST_ASSERT_TRUE(entries[0].recovered);
    TEST_ASSERT_TRUE(entries[0].synced);
    TEST_ASSERT_TRUE(entries[0].hermes);
    TEST_ASSERT_FALSE(entries[0].open);
    TEST_ASSERT_FALSE(entries[0].partial);
}

void test_sync_and_hermes_are_not_inferred_from_file_existence()
{
    MeetingCatalogIndex index;
    observeWav(index, "/H0123456789ABCDEF_00001.WAV", 32000);
    observeText(index, "/H0123456789ABCDEF.DONE", "normal\n");
    observeText(index, "/H0123456789ABCDEF.SYNC", "committed\n");
    observeText(index, "/H0123456789ABCDEF.STT", "complete");

    observeWav(index, "/H1111111111111111_00001.WAV", 32000);
    observeText(index, "/H1111111111111111.DONE", "normal\n");
    observeText(index, "/H1111111111111111.STT", "complete\n");

    const auto entries = index.finish();
    TEST_ASSERT_EQUAL_UINT32(2, entries.size());
    for (const auto& entry : entries) {
        TEST_ASSERT_FALSE(entry.synced);
        TEST_ASSERT_FALSE(entry.hermes);
    }
}

void test_remote_delete_and_local_only_markers_are_exact_and_visible_without_audio()
{
    MeetingCatalogIndex index;
    observeText(index, "/H0123456789ABCDEF.RDEL", "delete\n");
    observeText(index, "/H0123456789ABCDEF.HOLD", "hold\n");
    observeText(index, "/H0123456789ABCDEF.STT", "complete\n");
    observeWav(index, "/H1111111111111111_00001.WAV", 32000);
    observeText(index, "/H1111111111111111.RDEL", "delete\n");
    observeText(index, "/H1111111111111111.RGONE", "deleted\n");
    observeText(index, "/H2222222222222222.REMOTE",
                "1704148200\t64000\tcomplete\n");
    observeText(index, "/H3333333333333333.RGONE", "deleted\n");
    observeText(index, "/H4444444444444444.RGONE", "broken\n");

    const auto entries = index.finish();
    TEST_ASSERT_EQUAL_UINT32(3, entries.size());
    const auto pending = std::find_if(
        entries.begin(), entries.end(), [](const MeetingEntry& entry) {
            return entry.sessionId == "0123456789ABCDEF";
        });
    TEST_ASSERT_TRUE(pending != entries.end());
    TEST_ASSERT_TRUE(pending->remoteDeletePending);
    TEST_ASSERT_FALSE(pending->remoteDeleted);
    TEST_ASSERT_TRUE(pending->localOnly);
    TEST_ASSERT_TRUE(pending->filenames.empty());

    const auto deleted = std::find_if(
        entries.begin(), entries.end(), [](const MeetingEntry& entry) {
            return entry.sessionId == "1111111111111111";
        });
    TEST_ASSERT_TRUE(deleted != entries.end());
    TEST_ASSERT_FALSE(deleted->remoteDeletePending);
    TEST_ASSERT_TRUE(deleted->remoteDeleted);

    const auto remote = std::find_if(
        entries.begin(), entries.end(), [](const MeetingEntry& entry) {
            return entry.sessionId == "2222222222222222";
        });
    TEST_ASSERT_TRUE(remote != entries.end());
    TEST_ASSERT_TRUE(remote->remoteOnly);
    TEST_ASSERT_TRUE(remote->hermes);
    TEST_ASSERT_EQUAL_UINT64(1704148200, remote->startedEpoch);
    TEST_ASSERT_EQUAL_UINT64(64000, remote->pcmBytes);
    TEST_ASSERT_EQUAL_STRING(u8"Встреча в Hermes", remote->title.c_str());

    for (const auto& entry : entries) {
        TEST_ASSERT_TRUE(entry.sessionId != "3333333333333333");
        TEST_ASSERT_TRUE(entry.sessionId != "4444444444444444");
    }
}

void test_metadata_preserves_unknown_date_and_sorts_by_sequence()
{
    MeetingCatalogIndex index;
    observeWav(index, "/H0123456789ABCDEF_00001.WAV", 32000);
    observeText(index, "/H0123456789ABCDEF.META",
                "version=1\nsequence=8\ntitle=Later\n");
    observeWav(index, "/H1111111111111111_00001.WAV", 32000);
    observeText(index, "/H1111111111111111.META",
                "version=1\nsequence=7\nstarted_epoch=1799701200\ntitle=Earlier\n");

    const auto entries = index.finish();
    TEST_ASSERT_EQUAL_UINT32(2, entries.size());
    TEST_ASSERT_EQUAL_STRING("Later", entries[0].title.c_str());
    TEST_ASSERT_EQUAL_UINT64(0, entries[0].startedEpoch);
    TEST_ASSERT_EQUAL_STRING("Earlier", entries[1].title.c_str());
    TEST_ASSERT_EQUAL_UINT64(1799701200, entries[1].startedEpoch);
}

void test_legacy_wav_is_a_separate_local_entry_with_unknown_date()
{
    MeetingCatalogIndex index;
    observeWav(index, "/REC0007.WAV", 64000);

    const auto entries = index.finish();
    TEST_ASSERT_EQUAL_UINT32(1, entries.size());
    TEST_ASSERT_TRUE(entries[0].legacy);
    TEST_ASSERT_TRUE(entries[0].done);
    TEST_ASSERT_FALSE(entries[0].synced);
    TEST_ASSERT_FALSE(entries[0].hermes);
    TEST_ASSERT_EQUAL_UINT64(0, entries[0].sequence);
    TEST_ASSERT_EQUAL_UINT64(0, entries[0].startedEpoch);
    TEST_ASSERT_EQUAL_STRING("REC0007", entries[0].title.c_str());
    TEST_ASSERT_EQUAL_STRING("REC0007.WAV", entries[0].sessionId.c_str());
}

void test_title_validation_accepts_bounded_utf8_and_rejects_injection()
{
    TEST_ASSERT_TRUE(isValidMeetingTitle("Weekly sync"));
    TEST_ASSERT_TRUE(isValidMeetingTitle(u8"Встреча с командой"));
    TEST_ASSERT_FALSE(isValidMeetingTitle(""));
    TEST_ASSERT_FALSE(isValidMeetingTitle("bad\nname"));
    TEST_ASSERT_FALSE(isValidMeetingTitle("../meeting"));
    TEST_ASSERT_FALSE(isValidMeetingTitle("folder\\meeting"));
    TEST_ASSERT_FALSE(isValidMeetingTitle(std::string(49, 'a')));
    TEST_ASSERT_FALSE(isValidMeetingTitle("\xF0\x28\x8C\x28"));

    MeetingMetadata metadata;
    metadata.sequence = 42;
    metadata.startedEpoch = 0;
    metadata.title = u8"Итоги недели";
    const std::string encoded = encodeMeetingMetadata(metadata);
    TEST_ASSERT_EQUAL_STRING(
        u8"version=1\nsequence=42\ntitle=Итоги недели\n", encoded.c_str());
    MeetingMetadata parsed;
    TEST_ASSERT_TRUE(parseMeetingMetadata(encoded, parsed));
    TEST_ASSERT_EQUAL_UINT64(42, parsed.sequence);
    TEST_ASSERT_EQUAL_UINT64(0, parsed.startedEpoch);
    TEST_ASSERT_EQUAL_STRING(metadata.title.c_str(), parsed.title.c_str());
}

void test_catalog_reports_when_the_streaming_ram_bound_is_reached()
{
    MeetingCatalogIndex index;
    for (unsigned number = 0; number < 65; ++number) {
        char filename[16];
        std::snprintf(filename, sizeof(filename), "/REC%04u.WAV", number);
        observeWav(index, filename, 32000);
    }

    const auto entries = index.finish();
    TEST_ASSERT_EQUAL_UINT32(64, entries.size());
    TEST_ASSERT_TRUE(index.truncated());
    TEST_ASSERT_EQUAL_UINT32(1, index.omittedFiles());
}

void test_metadata_transaction_fallback_keeps_a_title_after_power_loss()
{
    MeetingCatalogIndex index;
    observeWav(index, "/H0123456789ABCDEF_00001.WAV", 32000);
    observeText(index, "/H0123456789ABCDEF.MBAK",
                "version=1\nsequence=9\ntitle=Old title\n");
    observeText(index, "/H0123456789ABCDEF.MTMP",
                "version=1\nsequence=9\ntitle=New title\n");

    const auto entries = index.finish();
    TEST_ASSERT_EQUAL_UINT32(1, entries.size());
    TEST_ASSERT_EQUAL_STRING("New title", entries[0].title.c_str());

    MeetingCatalogIndex committed;
    observeWav(committed, "/H0123456789ABCDEF_00001.WAV", 32000);
    observeText(committed, "/H0123456789ABCDEF.MTMP",
                "version=1\nsequence=9\ntitle=Stale temporary\n");
    observeText(committed, "/H0123456789ABCDEF.META",
                "version=1\nsequence=9\ntitle=Committed title\n");
    const auto committedEntries = committed.finish();
    TEST_ASSERT_EQUAL_STRING("Committed title",
                             committedEntries[0].title.c_str());
}

void test_done_marker_does_not_hide_missing_or_gapped_audio()
{
    MeetingCatalogIndex empty;
    observeText(empty, "/H0123456789ABCDEF.DONE", "normal\n");
    const auto emptyEntries = empty.finish();
    TEST_ASSERT_EQUAL_UINT32(1, emptyEntries.size());
    TEST_ASSERT_TRUE(emptyEntries[0].partial);

    MeetingCatalogIndex gapped;
    observeWav(gapped, "/H0123456789ABCDEF_00001.WAV", 32000);
    observeWav(gapped, "/H0123456789ABCDEF_00003.WAV", 32000);
    observeText(gapped, "/H0123456789ABCDEF.DONE", "normal\n");
    const auto gappedEntries = gapped.finish();
    TEST_ASSERT_EQUAL_UINT32(1, gappedEntries.size());
    TEST_ASSERT_TRUE(gappedEntries[0].partial);
    TEST_ASSERT_FALSE(gappedEntries[0].synced);
}

void test_legacy_wav_extension_is_case_insensitive()
{
    MeetingCatalogIndex index;
    TEST_ASSERT_TRUE(isMeetingAudioFilename("/REC0042.WaV"));
    observeWav(index, "/REC0042.WaV", 32000);
    const auto entries = index.finish();
    TEST_ASSERT_EQUAL_UINT32(1, entries.size());
    TEST_ASSERT_TRUE(entries[0].legacy);
    TEST_ASSERT_EQUAL_STRING("REC0042", entries[0].title.c_str());
}

int main(int, char**)
{
    UNITY_BEGIN();
    RUN_TEST(test_managed_segments_are_grouped_without_reading_audio_payloads);
    RUN_TEST(test_status_requires_sane_sidecars_and_counts_only_matching_acks);
    RUN_TEST(test_sync_and_hermes_are_not_inferred_from_file_existence);
    RUN_TEST(test_remote_delete_and_local_only_markers_are_exact_and_visible_without_audio);
    RUN_TEST(test_metadata_preserves_unknown_date_and_sorts_by_sequence);
    RUN_TEST(test_legacy_wav_is_a_separate_local_entry_with_unknown_date);
    RUN_TEST(test_title_validation_accepts_bounded_utf8_and_rejects_injection);
    RUN_TEST(test_catalog_reports_when_the_streaming_ram_bound_is_reached);
    RUN_TEST(test_metadata_transaction_fallback_keeps_a_title_after_power_loss);
    RUN_TEST(test_done_marker_does_not_hide_missing_or_gapped_audio);
    RUN_TEST(test_legacy_wav_extension_is_case_insensitive);
    return UNITY_END();
}
