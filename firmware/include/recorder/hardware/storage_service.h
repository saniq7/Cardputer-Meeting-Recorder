#pragma once

#include <Arduino.h>
#include <FS.h>

#include "recorder/hardware/service.h"

namespace cardputer_recorder {

struct StorageCardInfo {
    bool mounted = false;
    std::uint8_t cardType = 0;
    std::uint64_t capacityBytes = 0;
    std::uint64_t usedBytes = 0;
    std::uint32_t sectors = 0;
    std::uint32_t sectorSize = 0;
};

class StorageService {
public:
    bool begin();
    bool remount();
    // Destructive fallback for an unreadable FAT volume. Call only after an
    // explicit erase confirmation; ordinary begin/remount never format.
    bool formatIfEmpty();
    StorageCardInfo cardInfo() const;
    void update();
    void end();

    ServiceState state() const;
    ErrorCode lastError() const;
    bool isMounted() const;
    std::uint64_t capacityBytes() const;
    std::uint64_t usedBytes() const;
    std::uint32_t fileSize(const char* path);

    File open(const char* path, const char* mode = FILE_READ);
    int openWriteDescriptor(const char* path, bool exclusive = false);
    int openUpdateDescriptor(const char* path);
    bool writeDurableText(const char* path, const char* text,
                          bool exclusive = false);
    bool exists(const char* path) const;
    bool remove(const char* path);
    bool rename(const char* from, const char* to);
private:
    bool mount(bool allowFormat);
    ServiceState state_ = ServiceState::kStopped;
    ErrorCode error_ = ErrorCode::kNone;
};

}  // namespace cardputer_recorder
