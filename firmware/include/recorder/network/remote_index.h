#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include "recorder/media/session_format.h"

namespace cardputer_recorder {

struct RemoteMeetingInfo {
    std::string sessionId;
    std::uint64_t epoch = 0;
    std::uint64_t pcmBytes = 0;
    std::string status;
};

struct RemoteIndexPage {
    std::array<RemoteMeetingInfo, 16> meetings{};
    std::size_t count = 0;
    std::string nextCursor;
};

namespace remote_index_detail {
inline bool number(const std::string& value, std::uint64_t maximum,
                   std::uint64_t& result)
{
    if (value.empty() || value.size() > 20) return false;
    std::uint64_t parsed = 0;
    for (char c : value) {
        if (c < '0' || c > '9') return false;
        const unsigned digit = static_cast<unsigned>(c - '0');
        if (parsed > maximum / 10 ||
            (parsed == maximum / 10 && digit > maximum % 10)) return false;
        parsed = parsed * 10 + digit;
    }
    result = parsed;
    return true;
}
inline bool status(const std::string& value)
{
    return value == "complete" || value == "queued" ||
           value == "processing" || value == "retry" ||
           value == "failed" || value == "uncertain" ||
           value == "deleting";
}
}  // namespace remote_index_detail

// Cache files contain metadata only. An invalid/truncated cache leaves output
// unchanged, so a failed refresh cannot turn unverified data into a meeting.
inline bool parseRemoteMetadata(const char* data, std::size_t size,
                                RemoteMeetingInfo& output)
{
    if (!data || size == 0 || size > 96 || data[size - 1] != '\n') return false;
    const std::string text(data, size - 1);
    const auto first = text.find('\t');
    const auto second = first == std::string::npos ? first : text.find('\t', first + 1);
    if (second == std::string::npos || text.find('\t', second + 1) != std::string::npos)
        return false;
    RemoteMeetingInfo parsed;
    constexpr std::uint64_t maximumPcm = 999ULL * 25ULL * 1024ULL * 1024ULL;
    if (!remote_index_detail::number(text.substr(0, first), 4102444800ULL, parsed.epoch) ||
        !remote_index_detail::number(text.substr(first + 1, second - first - 1), maximumPcm, parsed.pcmBytes) ||
        parsed.pcmBytes % 2 != 0) return false;
    parsed.status = text.substr(second + 1);
    if (!remote_index_detail::status(parsed.status)) return false;
    output = parsed;
    return true;
}

inline std::string encodeRemoteMetadata(const RemoteMeetingInfo& info)
{
    const std::string text = std::to_string(info.epoch) + "\t" +
        std::to_string(info.pcmBytes) + "\t" + info.status + "\n";
    RemoteMeetingInfo verified;
    return parseRemoteMetadata(text.data(), text.size(), verified) ? text : std::string();
}

inline bool parseRemoteIndex(const char* data, std::size_t size,
                             RemoteIndexPage& output,
                             const std::string& after = std::string())
{
    if (!data || size == 0 || size > 2048 || data[size - 1] != '\n' ||
        (!after.empty() && (after.size() != 16 || !isSessionId(after.c_str())))) return false;
    const std::string text(data, size);
    const auto endHeader = text.find('\n');
    const std::string prefix = "CARDPUTER1\t";
    if (text.compare(0, prefix.size(), prefix) != 0 || endHeader == std::string::npos)
        return false;
    RemoteIndexPage page;
    const std::string cursor = text.substr(prefix.size(), endHeader - prefix.size());
    if (cursor != "-" && (cursor.size() != 16 || !isSessionId(cursor.c_str()))) return false;
    if (cursor != "-") page.nextCursor = cursor;
    std::string previous = after;
    std::size_t offset = endHeader + 1;
    while (offset < text.size()) {
        const auto end = text.find('\n', offset);
        const auto tab = text.find('\t', offset);
        if (end == std::string::npos || tab == std::string::npos || tab >= end ||
            page.count >= page.meetings.size()) return false;
        const std::string id = text.substr(offset, tab - offset);
        if (id.size() != 16 || !isSessionId(id.c_str()) || (!previous.empty() && id <= previous)) return false;
        RemoteMeetingInfo info;
        if (!parseRemoteMetadata(text.data() + tab + 1, end - tab, info)) return false;
        info.sessionId = id;
        page.meetings[page.count++] = info;
        previous = id;
        offset = end + 1;
    }
    if (!page.nextCursor.empty() && (page.count == 0 || page.nextCursor != previous)) return false;
    output = page;
    return true;
}

}  // namespace cardputer_recorder
