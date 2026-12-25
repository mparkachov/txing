#pragma once

#include <chrono>
#include <cstddef>
#include <string_view>

namespace txing::live_signaling {
inline constexpr char label[] = "txing.live-signaling.v1";
inline constexpr char channel_suffix[] = "-live-signaling";
inline constexpr std::size_t message_limit = 60 * 1024;
inline constexpr std::size_t sdp_limit = 25000;
inline constexpr auto lease = std::chrono::seconds(3);
inline constexpr auto attempt_limit = std::chrono::minutes(2);

inline bool valid_token(std::string_view value) {
    return !value.empty() && value.size() <= 128 && value.find_first_not_of(
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") == std::string_view::npos;
}
}
