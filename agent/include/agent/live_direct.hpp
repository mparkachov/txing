#pragma once

#include "agent/live_poc.hpp"

namespace txing::agent::live_poc {
struct SimulatorPeerStatus {
    std::string offer;
    const char* failure = nullptr;
    std::string local_ice = "unknown", remote_ice = "unknown";
    std::uint64_t frames = 0, keyframes = 0;
    std::int64_t ice_requests = 0, ice_responses = 0, ice_received = 0;
    bool connected = false;
};

class DirectSignaling {
public:
    DirectSignaling(LiveDirectConfig, std::string activation, bool withhold, Time, bool continuous = false);
    ~DirectSignaling();
    void tick(Time);
    bool answer(const std::string&);
    void stop();
    void disconnect();
    const SimulatorPeerStatus& status() const { return status_; }
private:
    bool send(const char* type, const std::string& sdp = {});
    bool consume(const Bytes&);
    std::string activation_, attempt_;
    bool withhold_, continuous_, requested_ = false;
    Time started_, next_poll_{}, last_status_{};
    SimulatorPeerStatus status_;
    Queue<Bytes> messages_{16, 512 * 1024};
    std::atomic<bool> unexpected_binary_{false};
    std::unique_ptr<Transport> channel_;
};

class LiveSideband {
public:
    using Event = std::function<void(Bytes)>;
    LiveSideband(std::string session_id, std::string api_key, Event);
    ~LiveSideband();
    bool connected() const;
    bool failed() const;
    bool send(std::string);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
