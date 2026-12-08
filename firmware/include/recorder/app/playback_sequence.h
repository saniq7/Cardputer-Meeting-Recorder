#pragma once

#include <cstddef>

#include "recorder/meetings/meeting_catalog_core.h"

namespace cardputer_recorder {

enum class PlaybackFinishReason { kEof, kStopped, kError };

// Keeps only a cursor into the existing, bounded meeting catalog. Manual stop
// and failure discard the listening intent; only natural EOF advances it.
class MeetingPlaybackSequence {
public:
    bool begin(std::size_t first, std::size_t count)
    {
        clear();
        if (count == 0 || count > kMeetingCatalogMaxSegmentsPerEntry || first >= count) {
            return false;
        }
        index_ = first;
        count_ = count;
        active_ = true;
        return true;
    }

    bool finish(PlaybackFinishReason reason)
    {
        if (active_ && reason == PlaybackFinishReason::kEof && index_ + 1 < count_) {
            ++index_;
            return true;
        }
        clear();
        return false;
    }

    bool active() const { return active_; }
    std::size_t index() const { return index_; }
    std::size_t count() const { return count_; }

private:
    void clear()
    {
        active_ = false;
        index_ = 0;
        count_ = 0;
    }

    std::size_t index_ = 0;
    std::size_t count_ = 0;
    bool active_ = false;
};

}  // namespace cardputer_recorder
