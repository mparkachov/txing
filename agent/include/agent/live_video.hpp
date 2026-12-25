#pragma once

#include "agent/core.hpp"

namespace txing::agent::live_poc {
inline constexpr auto camera_freshness = std::chrono::milliseconds(2500);

struct PreparedVideo {
    bool keyframe, recovered;
};

// Translates the virtual quad's 90 kHz clock to the SDK sender clock. Only a
// complete Annex B IDR with parameter sets can start a decodable sequence.
class VideoSequence {
public:
    std::optional<PreparedVideo> prepare(EncodedVideo&);
    void resync() { synced_ = false; }
private:
    std::optional<VideoRtp> previous_;
    Time emitted_{};
    std::uint64_t output_ticks_ = 0;
    bool synced_ = false;
};

struct VideoStats {
    Time last_ready{}, first_sent{}, last_sent{};
    std::size_t usable = 0, sent = 0, keyframes = 0, recoveries = 0, dropped = 0, send_failures = 0;
};

// Source callbacks only enqueue frames. Outbound SDK calls run on this worker
// and are joined before the owning Live peer can close.
class VideoForwarder {
public:
    using Sender = std::function<bool(const EncodedVideo&, bool keyframe)>;
    VideoForwarder();
    ~VideoForwarder();
    void observe(EncodedVideo);
    void start(Sender);
    void stop();
    VideoStats stats() const;
private:
    void forward();
    Queue<EncodedVideo> queue_{6, 4 * 1024 * 1024};
    std::atomic<bool> stopping_{false};
    mutable std::mutex mutex_;
    VideoStats stats_;
    Sender sender_;
    std::thread worker_;
};
}
