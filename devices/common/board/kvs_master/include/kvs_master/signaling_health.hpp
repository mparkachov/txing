#pragma once

#include <chrono>

namespace txing::board::kvs_master {

enum class SignalingStatus { offline, connected, refreshing, refresh_expired, transport_lost };
enum class SignalingEvent { connected, ice_config, ready, connecting, offline };

// The SDK revisits GET_ICE_CONFIG -> READY -> CONNECTING on an open WebSocket.
// Only a previously connected master can take this path. The caller serializes
// state callbacks and reads with the lifetime of the metrics handle.
class SignalingHealth {
  public:
    using Clock = std::chrono::steady_clock;
    static constexpr auto refresh_limit = std::chrono::seconds(10);

    void Observe(SignalingEvent event, Clock::time_point now) noexcept {
        if (event == SignalingEvent::connected) {
            status_ = SignalingStatus::connected;
        } else if (event == SignalingEvent::ice_config && status_ == SignalingStatus::connected) {
            status_ = SignalingStatus::refreshing;
            refresh_started_ = now;
        } else if (event == SignalingEvent::offline || status_ == SignalingStatus::connected) {
            status_ = SignalingStatus::offline;
        }
        // Intermediate states and retries never start or renew a refresh.
    }

    SignalingStatus Read(Clock::time_point now, bool socket_open) noexcept {
        if ((status_ == SignalingStatus::connected || status_ == SignalingStatus::refreshing) && !socket_open) {
            status_ = SignalingStatus::transport_lost;
        } else if (status_ == SignalingStatus::refreshing &&
                   (now < refresh_started_ || now - refresh_started_ >= refresh_limit)) {
            status_ = SignalingStatus::refresh_expired;
        }
        return status_;
    }

  private:
    SignalingStatus status_ = SignalingStatus::offline;
    Clock::time_point refresh_started_{};
};

}  // namespace txing::board::kvs_master
