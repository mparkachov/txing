#pragma once

#include "kvs_master/signaling_health.hpp"

namespace txing::virtual_quad {

using board::kvs_master::SignalingStatus;

inline const char* SignalingName(SignalingStatus state) {
    switch (state) {
        case SignalingStatus::connected: return "connected";
        case SignalingStatus::refreshing: return "ice_refresh";
        case SignalingStatus::refresh_expired: return "refresh_expired";
        case SignalingStatus::transport_lost: return "transport_lost";
        default: return "offline";
    }
}

// Service readiness belongs to the master and source. No viewer is required
// at startup, and no individual viewer can supply or withdraw source health.
struct MediaHealth {
    bool mavlink = false;
    bool video = false;

    void Update(bool heartbeat, bool camera, SignalingStatus data_channel, SignalingStatus video_channel) {
        mavlink = heartbeat && Available(data_channel, mavlink);
        video = camera && Available(video_channel, video);
    }

  private:
    static bool Available(SignalingStatus status, bool established) {
        return status == SignalingStatus::connected || (established && status == SignalingStatus::refreshing);
    }
};

}  // namespace txing::virtual_quad
