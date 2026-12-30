#pragma once

#include <chrono>
#include <cstdint>
#include <optional>

namespace txing::live_media {

// Scope this evidence to one direct video transceiver. Neither successful
// writes, audio packets, ICE traffic nor repeated reports prove video progress.
class VideoFeedback {
  public:
    using Clock = std::chrono::steady_clock;
    enum class State { unverified, advancing, stale };
    static constexpr auto limit = std::chrono::seconds(15);

    State Sample(Clock::time_point now, std::optional<std::uint32_t> highest) {
        if (sequence_ && (now < observed_ || now - observed_ >= limit)) return State::stale;
        if (highest) {
            if (!sequence_) {
                sequence_ = highest;
                observed_ = now;
            } else {
                const std::uint32_t delta = *highest - *sequence_;
                if (delta && delta < 0x80000000u) {
                    sequence_ = highest;
                    observed_ = now;
                    advancing_ = true;
                }
            }
        }
        return advancing_ ? State::advancing : State::unverified;
    }

  private:
    std::optional<std::uint32_t> sequence_;
    Clock::time_point observed_{};
    bool advancing_ = false;
};

}  // namespace txing::live_media
