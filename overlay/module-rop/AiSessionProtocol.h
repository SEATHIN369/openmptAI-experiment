#pragma once

#include <cstdint>

namespace rop::session
{

inline constexpr const char protocolVersion[] = "1G-6.1";
inline constexpr std::uint32_t maxFrameBytes = 65536;
inline constexpr std::uint32_t heartbeatTimeoutMs = 30000;

} // namespace rop::session
