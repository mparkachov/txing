#pragma once

#include "agent/core.hpp"

namespace txing::agent {
enum class LiveBackend { luna, astra };
struct LiveTurnOptions {
    bool telemetry_only = false;
};
// Only the media owner samples the peer. The conversation worker reads a copy.
struct LiveChatStatus {
    Time sampled{}, last_turn{};
    bool mcp = false, session = false, sideband = false, unavailable = false;
    std::int64_t verified_at = 0;
    bool proof_failed = false, mcp_failed = false;
    const char* video = "paused";
    const char* outcome = "none";
    LiveBackend last_model = LiveBackend::astra;
    std::uint64_t turn = 0;
};
const char* live_backend_model(LiveBackend);
}
