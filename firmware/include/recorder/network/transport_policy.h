#pragma once

#include <cstdint>

namespace cardputer_recorder {

constexpr std::int32_t kTcpConnectTimeoutMs = 4000;
constexpr unsigned long kTlsHandshakeTimeoutSeconds = 8;
constexpr std::uint32_t kSocketIoTimeoutSeconds = 3;
constexpr std::uint32_t kTransportCancelWaitMs = 2000;

}  // namespace cardputer_recorder
