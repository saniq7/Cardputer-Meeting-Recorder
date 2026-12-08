#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "recorder/meetings/meeting_entry.h"

namespace cardputer_recorder {

class StorageService;

class MeetingCatalog {
public:
    bool refresh(StorageService& storage);
    const std::vector<MeetingEntry>& entries() const { return entries_; }
    bool rename(StorageService& storage, const std::string& id,
                const std::string& title);
    bool truncated() const { return truncated_; }
    std::uint32_t omittedFiles() const { return omittedFiles_; }
    const char* lastError() const { return error_.c_str(); }

private:
    std::vector<MeetingEntry> entries_;
    bool truncated_ = false;
    std::uint32_t omittedFiles_ = 0;
    std::string error_;
};

}  // namespace cardputer_recorder
