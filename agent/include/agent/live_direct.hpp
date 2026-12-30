#pragma once

#include "agent/live_session.hpp"

namespace txing::agent::live_session {
struct SimulatorPeerStatus {
    std::string offer;
    const char* failure = nullptr;
    std::uint64_t frames = 0, keyframes = 0, video_start = 0;
    bool connected = false;
};

class DirectSignaling {
public:
    DirectSignaling(LiveDirectConfig, std::string activation, Time);
    ~DirectSignaling();
    void tick(Time, bool video_enabled = true);
    bool answer(const std::string&);
    void stop();
    void disconnect();
    const SimulatorPeerStatus& status() const { return status_; }
private:
    bool send(const char* type, const std::string& sdp = {});
    bool consume(const Bytes&);
    std::string activation_, attempt_;
    bool requested_ = false, video_enabled_ = false;
    std::int64_t video_epoch_ = 0;
    Time started_, next_poll_{}, last_status_{};
    SimulatorPeerStatus status_;
    Queue<Bytes> messages_{16, 512 * 1024};
    std::atomic<bool> unexpected_binary_{false};
    std::unique_ptr<Transport> channel_;
};

class Sideband {
public:
    using Event = std::function<void(Bytes)>;
    virtual ~Sideband() = default;
    virtual bool connected() const = 0;
    virtual bool failed() const = 0;
    virtual bool send(std::string) = 0;
};

struct Exchange {
    std::string id, answer, failure;
    long http_status = 0;
};

class DirectProvider {
public:
    virtual ~DirectProvider() = default;
    virtual Exchange exchange(const std::string& key, const std::string& body, std::atomic<bool>& cancel,
                              std::chrono::milliseconds timeout);
    virtual std::unique_ptr<Sideband> attach(const std::string& session, const std::string& key, Sideband::Event);
};
}
