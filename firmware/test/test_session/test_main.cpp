#include <unity.h>

#include <array>
#include <cstring>
#include <cstdlib>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "recorder/media/session_format.h"
#include "recorder/media/session_recovery.h"

using namespace cardputer_recorder;

void setUp() {}
void tearDown() {}

void test_managed_names_round_trip()
{
    char path[40];
    TEST_ASSERT_TRUE(makeSessionSegmentPath("0123456789ABCDEF", 1, true,
                                            path, sizeof(path)));
    TEST_ASSERT_EQUAL_STRING("/H0123456789ABCDEF_00001.PART", path);
    ManagedSessionFile parsed;
    TEST_ASSERT_TRUE(parseManagedSessionFile(path, parsed));
    TEST_ASSERT_EQUAL_STRING("0123456789ABCDEF", parsed.sessionId);
    TEST_ASSERT_EQUAL_STRING("00001", parsed.segmentId);
    TEST_ASSERT_EQUAL_UINT32(1, parsed.segmentNumber);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(SessionFileKind::kPart),
                         static_cast<int>(parsed.kind));
    TEST_ASSERT_TRUE(makeSessionSegmentPath(parsed.sessionId, 99999, false,
                                            path, sizeof(path)));
    TEST_ASSERT_TRUE(parseManagedSessionFile(path + 1, parsed));
    TEST_ASSERT_EQUAL_UINT32(99999, parsed.segmentNumber);
    TEST_ASSERT_TRUE(makeSessionMarkerPath("0123456789ABCDEF", true,
                                           path, sizeof(path)));
    TEST_ASSERT_EQUAL_STRING("/H0123456789ABCDEF.DONE", path);
    TEST_ASSERT_TRUE(parseManagedSessionFile(path, parsed));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(SessionFileKind::kDone),
                         static_cast<int>(parsed.kind));
}

void test_managed_names_reject_unsafe_or_ambiguous_input()
{
    ManagedSessionFile parsed;
    for (const char* path : {"/../H0123456789ABCDEF_00001.WAV",
                             "/H0123456789ABCDEG_00001.WAV",
                             "/H0123456789abcdef_00001.WAV",
                             "/H0123456789ABCDEF_00000.WAV",
                             "/H0123456789ABCDEF_100000.WAV",
                             "/H0123456789ABCDEF_00001.WAV/extra",
                             "/REC0001.WAV"}) {
        TEST_ASSERT_FALSE(parseManagedSessionFile(path, parsed));
    }
    char path[40];
    TEST_ASSERT_FALSE(makeSessionSegmentPath("0123456789ABCDEF", 0, true,
                                             path, sizeof(path)));
    TEST_ASSERT_FALSE(makeSessionSegmentPath("0123456789ABCDEF", 100000, true,
                                             path, sizeof(path)));
    TEST_ASSERT_FALSE(makeSessionSegmentPath("0123456789ABCDEF", 1, true,
                                             path, 10));
}

void test_send_intent_path_and_contents_are_exact()
{
    char path[kSessionPathCapacity];
    TEST_ASSERT_TRUE(makeSessionSendPath("0123456789ABCDEF", path,
                                        sizeof(path)));
    TEST_ASSERT_EQUAL_STRING("/H0123456789ABCDEF.SEND", path);
    TEST_ASSERT_FALSE(makeSessionSendPath("0123456789ABCDEG", path,
                                         sizeof(path)));
    TEST_ASSERT_FALSE(makeSessionSendPath("0123456789ABCDEF", path, 8));

    TEST_ASSERT_TRUE(isValidSendIntent("send\n", 5, true));
    TEST_ASSERT_FALSE(isValidSendIntent("send", 4, true));
    TEST_ASSERT_FALSE(isValidSendIntent("send\n", 5, false));
    TEST_ASSERT_FALSE(isValidSendIntent("SEND\n", 5, true));
}

void test_hold_is_exact_and_blocks_automatic_upload()
{
    char path[kSessionPathCapacity];
    TEST_ASSERT_TRUE(makeSessionHoldPath("0123456789ABCDEF", path,
                                        sizeof(path)));
    TEST_ASSERT_EQUAL_STRING("/H0123456789ABCDEF.HOLD", path);
    TEST_ASSERT_TRUE(isValidHoldIntent("hold\n", 5, true));
    TEST_ASSERT_FALSE(isValidHoldIntent("hold", 4, true));
    TEST_ASSERT_FALSE(isValidHoldIntent("hold\n", 5, false));

    TEST_ASSERT_TRUE(sessionAutoEligibleForUpload(true, false, false, false,
                                                  false));
    TEST_ASSERT_FALSE(sessionAutoEligibleForUpload(true, true, false, false,
                                                   false));
    TEST_ASSERT_FALSE(sessionAutoEligibleForUpload(true, false, true, false,
                                                   false));
    TEST_ASSERT_FALSE(sessionAutoEligibleForUpload(true, false, false, true,
                                                   false));
    TEST_ASSERT_FALSE(sessionAutoEligibleForUpload(true, false, false, false,
                                                   true));
}

void test_five_minutes_plus_one_sample_has_no_gap_or_overlap()
{
    constexpr std::size_t total = 4800001;
    std::size_t consumed = 0;
    std::uint32_t inSegment = 0;
    std::vector<std::uint32_t> segments;
    while (consumed < total) {
        const std::size_t blockSize = (total - consumed < 4096)
                                          ? total - consumed : 4096;
        std::size_t inBlock = 0;
        while (inBlock < blockSize) {
            const std::size_t count = sessionWriteSampleCount(
                inSegment, blockSize - inBlock);
            TEST_ASSERT_GREATER_THAN(0, count);
            inBlock += count;
            consumed += count;
            inSegment += count;
            if (inSegment == kSessionSegmentSamples) {
                segments.push_back(inSegment);
                inSegment = 0;
            }
        }
    }
    if (inSegment != 0) segments.push_back(inSegment);
    TEST_ASSERT_EQUAL_UINT32(4800001, consumed);
    TEST_ASSERT_EQUAL_UINT32(2, segments.size());
    TEST_ASSERT_EQUAL_UINT32(4800000, segments[0]);
    TEST_ASSERT_EQUAL_UINT32(1, segments[1]);
    TEST_ASSERT_EQUAL_UINT32(0, sessionWriteSampleCount(4800000, 4096));
    TEST_ASSERT_EQUAL_UINT32(1, sessionWriteSampleCount(4799999, 4096));
}

void test_recovery_uses_actual_length_and_drops_only_incomplete_sample()
{
    std::array<std::uint8_t, kPcmWavHeaderSize> original{}, repaired{};
    encodePcmWavHeader(original.data(), {16000, 1, 16}, 9600000);
    std::uint32_t bytes = 0;
    TEST_ASSERT_TRUE(makeRecoveredSessionHeader(original.data(), original.size(),
                                                44 + 32001, repaired.data(), bytes));
    TEST_ASSERT_EQUAL_UINT32(32000, bytes);
    WavInfo info;
    TEST_ASSERT_EQUAL_INT(static_cast<int>(WavError::kNone),
        static_cast<int>(parsePcmWavHeader(repaired.data(), repaired.size(),
                                          44 + bytes, info)));
    TEST_ASSERT_EQUAL_UINT32(32000, info.dataSize);
    TEST_ASSERT_TRUE(makeRecoveredSessionHeader(repaired.data(), repaired.size(),
                                                44 + bytes, original.data(), bytes));
    TEST_ASSERT_EQUAL_MEMORY(repaired.data(), original.data(), repaired.size());
}

void test_recovery_preserves_empty_corrupt_and_unexpected_files()
{
    std::array<std::uint8_t, kPcmWavHeaderSize> original{}, repaired{};
    encodeStreamingPcmWavHeader(original.data(), {16000, 1, 16});
    std::uint32_t bytes = 0;
    TEST_ASSERT_FALSE(makeRecoveredSessionHeader(original.data(), 20, 32044,
                                                 repaired.data(), bytes));
    TEST_ASSERT_FALSE(makeRecoveredSessionHeader(original.data(), 44, 45,
                                                 repaired.data(), bytes));
    TEST_ASSERT_FALSE(makeRecoveredSessionHeader(original.data(), 44, 9600046,
                                                 repaired.data(), bytes));
    original[0] = 'X';
    TEST_ASSERT_FALSE(makeRecoveredSessionHeader(original.data(), 44, 32044,
                                                 repaired.data(), bytes));
    encodeStreamingPcmWavHeader(original.data(), {44100, 1, 16});
    TEST_ASSERT_FALSE(makeRecoveredSessionHeader(original.data(), 44, 32044,
                                                 repaired.data(), bytes));
}

void test_descriptor_recovery_preserves_pcm_and_is_idempotent()
{
    char path[] = "/tmp/cardputer-recovery-XXXXXX";
    const int descriptor = mkstemp(path);
    TEST_ASSERT_GREATER_OR_EQUAL(0, descriptor);
    std::array<std::uint8_t, kPcmWavHeaderSize + 5> original{};
    encodePcmWavHeader(original.data(), {16000, 1, 16}, 9600000);
    for (std::size_t index = 44; index < original.size(); ++index) {
        original[index] = static_cast<std::uint8_t>(index);
    }
    TEST_ASSERT_EQUAL_INT(original.size(), ::write(descriptor, original.data(), original.size()));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(SessionRepairResult::kRecovered),
                         static_cast<int>(repairSessionDescriptor(descriptor)));
    std::array<std::uint8_t, kPcmWavHeaderSize + 4> recovered{};
    TEST_ASSERT_EQUAL_INT(0, ::lseek(descriptor, 0, SEEK_SET));
    TEST_ASSERT_EQUAL_INT(recovered.size(), ::read(descriptor, recovered.data(), recovered.size()));
    TEST_ASSERT_EQUAL_MEMORY(original.data() + 44, recovered.data() + 44, 4);
    struct stat status {};
    TEST_ASSERT_EQUAL_INT(0, ::fstat(descriptor, &status));
    TEST_ASSERT_EQUAL_INT(48, status.st_size);
    WavInfo info;
    TEST_ASSERT_EQUAL_INT(static_cast<int>(WavError::kNone),
                         static_cast<int>(parseWav(recovered.data(), recovered.size(), info)));
    TEST_ASSERT_EQUAL_UINT32(4, info.dataSize);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(SessionRepairResult::kRecovered),
                         static_cast<int>(repairSessionDescriptor(descriptor)));
    std::array<std::uint8_t, kPcmWavHeaderSize + 4> repeated{};
    ::lseek(descriptor, 0, SEEK_SET);
    TEST_ASSERT_EQUAL_INT(repeated.size(), ::read(descriptor, repeated.data(), repeated.size()));
    TEST_ASSERT_EQUAL_MEMORY(recovered.data(), repeated.data(), repeated.size());
    ::close(descriptor);
    ::unlink(path);
}

void test_descriptor_recovery_does_not_modify_unrecognized_file()
{
    char path[] = "/tmp/cardputer-invalid-XXXXXX";
    const int descriptor = mkstemp(path);
    TEST_ASSERT_GREATER_OR_EQUAL(0, descriptor);
    const char original[] = "not a recorder WAV; preserve these bytes";
    TEST_ASSERT_EQUAL_INT(sizeof(original), ::write(descriptor, original, sizeof(original)));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(SessionRepairResult::kInvalid),
                         static_cast<int>(repairSessionDescriptor(descriptor)));
    char actual[sizeof(original)] = {};
    ::lseek(descriptor, 0, SEEK_SET);
    TEST_ASSERT_EQUAL_INT(sizeof(actual), ::read(descriptor, actual, sizeof(actual)));
    TEST_ASSERT_EQUAL_MEMORY(original, actual, sizeof(actual));
    ::close(descriptor);
    ::unlink(path);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(SessionRepairResult::kIoError),
                         static_cast<int>(repairSessionDescriptor(-1)));
}

int main(int, char**)
{
    UNITY_BEGIN();
    RUN_TEST(test_managed_names_round_trip);
    RUN_TEST(test_managed_names_reject_unsafe_or_ambiguous_input);
    RUN_TEST(test_send_intent_path_and_contents_are_exact);
    RUN_TEST(test_hold_is_exact_and_blocks_automatic_upload);
    RUN_TEST(test_five_minutes_plus_one_sample_has_no_gap_or_overlap);
    RUN_TEST(test_recovery_uses_actual_length_and_drops_only_incomplete_sample);
    RUN_TEST(test_recovery_preserves_empty_corrupt_and_unexpected_files);
    RUN_TEST(test_descriptor_recovery_preserves_pcm_and_is_idempotent);
    RUN_TEST(test_descriptor_recovery_does_not_modify_unrecognized_file);
    return UNITY_END();
}
