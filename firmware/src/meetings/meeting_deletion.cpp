#include "recorder/meetings/meeting_deletion.h"

#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "recorder/hardware/storage_service.h"
#include "recorder/meetings/meeting_deletion_core.h"
#include "recorder/meetings/meeting_entry.h"

namespace cardputer_recorder {
namespace {

constexpr std::size_t kMaxDirectoryEntries = 8192;
constexpr std::size_t kMaxLockIndexBytes = 64 * 1024;

class DeletionStore {
public:
    explicit DeletionStore(StorageService& storage) : storage_(storage) {}
    bool mounted() const { return storage_.isMounted(); }
    bool exists(const char* path) const { return storage_.exists(path); }
    bool remove(const char* path) { return storage_.remove(path); }
    bool writeTombstone(const char* path)
    {
        // Only the private .DTMP path is written here. A confirmed retry may
        // repair a prior short write before publication through FAT rename.
        return storage_.writeDurableText(path, kMeetingDeletionMarker, false);
    }
    bool publishTombstone(const char* temporary, const char* marker)
    {
        return !storage_.exists(marker) && storage_.rename(temporary, marker);
    }

    bool validTombstone(const char* path) const
    {
        char mountedPath[64];
        if (!mountPath(path, mountedPath, sizeof(mountedPath))) return false;
        const int descriptor = ::open(mountedPath, O_RDONLY);
        if (descriptor < 0) return false;
        struct stat status {};
        char text[32] = {};
        const std::size_t expected = std::strlen(kMeetingDeletionMarker);
        const bool valid = ::fstat(descriptor, &status) == 0 &&
            status.st_size == static_cast<off_t>(expected) &&
            ::read(descriptor, text, expected) == static_cast<ssize_t>(expected) &&
            std::memcmp(text, kMeetingDeletionMarker, expected) == 0;
        const bool closed = ::close(descriptor) == 0;
        return valid && closed;
    }

    bool sessionLocked(const char* id, bool& locked)
    {
        return readLocks(locked, [id](const char* name) {
            ManagedSessionFile file;
            return parseManagedSessionFile(name, file) &&
                   file.kind == SessionFileKind::kWav &&
                   std::strcmp(file.sessionId, id) == 0;
        });
    }

    bool recordingLocked(const char* filename, bool& locked)
    {
        return readLocks(locked, [filename](const char* name) {
            if (*name == '/') ++name;
            return ::strcasecmp(name, filename) == 0;
        });
    }

    bool ownedBatch(const char* id, char paths[][kMeetingDeletionPathSize],
                    std::size_t capacity, std::size_t& count)
    {
        return scan(id, &paths[0][0], kMeetingDeletionPathSize, capacity, count);
    }

    bool pendingBatch(char ids[][17], std::size_t capacity, std::size_t& count)
    {
        return scan(nullptr, &ids[0][0], 17, capacity, count);
    }

private:
    template <class Matches>
    bool readLocks(bool& locked, Matches matches)
    {
        locked = false;
        const int descriptor = ::open("/sd/RECORDER.LCK", O_RDONLY);
        if (descriptor < 0) return errno == ENOENT;
        struct stat status {};
        bool success = ::fstat(descriptor, &status) == 0 &&
            status.st_size >= 0 &&
            static_cast<std::uint64_t>(status.st_size) <= kMaxLockIndexBytes;
        char line[96] = {};
        std::size_t length = 0;
        std::size_t total = 0;
        char buffer[128];
        while (success && !locked) {
            const ssize_t count = ::read(descriptor, buffer, sizeof(buffer));
            if (count < 0 && errno == EINTR) continue;
            if (count < 0) { success = false; break; }
            if (count == 0) break;
            total += static_cast<std::size_t>(count);
            if (total > kMaxLockIndexBytes) { success = false; break; }
            for (ssize_t index = 0; index < count; ++index) {
                const char character = buffer[index];
                if (character == '\n') {
                    line[length] = '\0';
                    locked = matches(normalizeLockName(line));
                    length = 0;
                    if (locked) break;
                } else if (length + 1 < sizeof(line) && character != '\0') {
                    line[length++] = character;
                } else {
                    success = false;
                    break;
                }
            }
        }
        if (success && !locked && length > 0) {
            line[length] = '\0';
            locked = matches(normalizeLockName(line));
        }
        if (::close(descriptor) != 0) success = false;
        return success;
    }

    static bool mountPath(const char* path, char* output, std::size_t capacity)
    {
        // StorageService fixes the ESP32 VFS mount to /sd. POSIX directory
        // reads distinguish I/O errors from EOF, unlike File::openNextFile.
        if (path == nullptr || path[0] != '/') return false;
        const int length = std::snprintf(output, capacity, "/sd%s", path);
        return length > 0 && static_cast<std::size_t>(length) < capacity;
    }

    static const char* normalizeLockName(char* line)
    {
        char* begin = line;
        while (*begin != '\0' && static_cast<unsigned char>(*begin) <= 0x20) ++begin;
        std::size_t length = std::strlen(begin);
        while (length > 0 && static_cast<unsigned char>(begin[length - 1]) <= 0x20) {
            begin[--length] = '\0';
        }
        for (std::size_t index = 0; index < length; ++index) {
            if (begin[index] >= 'a' && begin[index] <= 'z') begin[index] -= 'a' - 'A';
        }
        return begin;
    }

    bool scan(const char* id, char* output, std::size_t stride,
              std::size_t capacity, std::size_t& count)
    {
        count = 0;
        if (capacity == 0 || !mounted()) return false;
        DIR* directory = ::opendir("/sd");
        if (directory == nullptr) return false;
        bool success = true;
        std::size_t visited = 0;
        while (count < capacity) {
            errno = 0;
            struct dirent* entry = ::readdir(directory);
            if (entry == nullptr) {
                success = errno == 0;
                break;
            }
            if (++visited > kMaxDirectoryEntries) { success = false; break; }
            char parsedId[17] = {};
            const bool matches = id == nullptr
                ? parseMeetingDeletionMarker(entry->d_name, parsedId)
                : isMeetingDeletionFile(entry->d_name, id);
            if (!matches) continue;
            char path[kMeetingDeletionPathSize], mountedPath[64];
            const int length = std::snprintf(path, sizeof(path), "/%s", entry->d_name);
            if (length < 0 || static_cast<std::size_t>(length) >= sizeof(path) ||
                !mountPath(path, mountedPath, sizeof(mountedPath))) {
                success = false;
                break;
            }
            struct stat status {};
            if (::stat(mountedPath, &status) != 0 || !S_ISREG(status.st_mode)) {
                success = false;
                break;
            }
            const int copied = std::snprintf(output + count * stride, stride,
                                             "%s", id == nullptr ? parsedId : path);
            if (copied < 0 || static_cast<std::size_t>(copied) >= stride) {
                success = false;
                break;
            }
            ++count;
        }
        if (::closedir(directory) != 0) success = false;
        return success;
    }

    StorageService& storage_;
};

}  // namespace

bool deleteMeeting(StorageService& storage, const char* sessionId, std::string& error)
{
    DeletionStore adapter(storage);
    return deleteMeetingCore(adapter, sessionId, error);
}

MeetingDeleteResult deleteLocalMeeting(StorageService& storage, const MeetingEntry& meeting)
{
    MeetingDeleteResult result;
    if (meeting.legacy) {
        DeletionStore adapter(storage);
        result.success = deleteLegacyMeetingCore(adapter, meeting, result.error);
        return result;
    }
    result.success = deleteMeeting(storage, meeting.sessionId.c_str(), result.error);
    result.pending = isMeetingDeletionPending(storage, meeting.sessionId.c_str());
    return result;
}

bool recoverPendingMeetingDeletions(StorageService& storage, std::string& error)
{
    DeletionStore adapter(storage);
    return recoverMeetingDeletionsCore(adapter, error);
}

bool isMeetingDeletionPending(StorageService& storage, const char* sessionId)
{
    char path[kMeetingDeletionPathSize];
    return makeMeetingDeletionMarker(sessionId, path, sizeof(path)) && storage.exists(path);
}

}  // namespace cardputer_recorder
