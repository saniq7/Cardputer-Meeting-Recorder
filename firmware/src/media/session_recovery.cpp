#include "recorder/media/session_recovery.h"

#include <cerrno>
#include <sys/stat.h>
#include <unistd.h>

#include "recorder/media/session_format.h"

namespace cardputer_recorder {

SessionRepairResult repairSessionDescriptor(int descriptor)
{
    struct stat status {};
    if (::fstat(descriptor, &status) != 0 || ::lseek(descriptor, 0, SEEK_SET) != 0) {
        return SessionRepairResult::kIoError;
    }
    if (status.st_size < 0 || static_cast<std::uint64_t>(status.st_size) > UINT32_MAX) {
        return SessionRepairResult::kInvalid;
    }
    if (status.st_size == 0) return SessionRepairResult::kEmpty;

    std::uint8_t header[kPcmWavHeaderSize], repaired[kPcmWavHeaderSize];
    std::size_t readBytes = 0;
    while (readBytes < sizeof(header)) {
        const ssize_t count = ::read(descriptor, header + readBytes, sizeof(header) - readBytes);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) return SessionRepairResult::kIoError;
        if (count == 0) break;
        readBytes += static_cast<std::size_t>(count);
    }
    std::uint8_t emptyHeader[kPcmWavHeaderSize];
    encodeStreamingPcmWavHeader(emptyHeader, {16000, 1, 16});
    if (status.st_size == kPcmWavHeaderSize && readBytes == sizeof(header) &&
        std::memcmp(header, emptyHeader, sizeof(header)) == 0) {
        return SessionRepairResult::kEmpty;
    }

    std::uint32_t dataBytes = 0;
    if (!makeRecoveredSessionHeader(header, readBytes,
            static_cast<std::uint32_t>(status.st_size), repaired, dataBytes)) {
        return SessionRepairResult::kInvalid;
    }
    if (status.st_size != kPcmWavHeaderSize + dataBytes &&
        ::ftruncate(descriptor, kPcmWavHeaderSize + dataBytes) != 0) {
        return SessionRepairResult::kIoError;
    }
    if (::lseek(descriptor, 0, SEEK_SET) != 0) return SessionRepairResult::kIoError;
    std::size_t written = 0;
    while (written < sizeof(repaired)) {
        const ssize_t count = ::write(descriptor, repaired + written, sizeof(repaired) - written);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return SessionRepairResult::kIoError;
        written += static_cast<std::size_t>(count);
    }
    return ::fsync(descriptor) == 0 ? SessionRepairResult::kRecovered
                                   : SessionRepairResult::kIoError;
}

}  // namespace cardputer_recorder
