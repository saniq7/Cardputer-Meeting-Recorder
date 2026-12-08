#pragma once

#include <cstdint>

namespace cardputer_recorder {

constexpr std::uint32_t syncRetryDelayMs(std::uint8_t attempt)
{
    return attempt == 0 ? 15000UL
         : attempt == 1 ? 30000UL
                         : 60000UL;
}

constexpr std::uint32_t nexaraPollDelayMs()
{
    return 60000UL;
}

}  // namespace cardputer_recorder
