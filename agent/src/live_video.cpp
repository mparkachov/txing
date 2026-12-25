#include "agent/live_video.hpp"

#include <algorithm>
#include <utility>

namespace txing::agent::live_poc {
namespace {
using namespace std::chrono_literals;
// The quad emits 15 fps. A gap beyond 1.5 frame intervals can have lost a
// reference picture even when the SDK's delivered frame indexes are contiguous.
constexpr std::uint32_t frame_ticks = 6000;
constexpr auto max_queue_age = 500ms;

struct AccessUnit {
    bool picture = false, idr = false, has_parameters = false;
};

AccessUnit inspect(const Bytes& bytes) {
    AccessUnit unit;
    bool sps = false, pps = false;
    for (std::size_t i = 0; i + 4 < bytes.size(); ++i) {
        // This recognizes both start code lengths, including the last three
        // bytes of a four-byte start code.
        if (bytes[i] || bytes[i + 1] || bytes[i + 2] != 1) continue;
        const auto header = bytes[i + 3];
        if (header & 0x80) return {};
        const auto nal = header & 31;
        if (1 <= nal && nal <= 5) {
            if (!unit.picture) {
                unit.picture = true;
                unit.idr = nal == 5;
                unit.has_parameters = sps && pps;
            } else if (unit.idr != (nal == 5)) return {};
        } else if (!unit.picture) {
            if (nal == 7) sps = true;
            if (nal == 8) pps = true;
        }
        i += 3;
    }
    return unit;
}
}

std::optional<PreparedVideo> VideoSequence::prepare(EncodedVideo& frame) {
    if (!frame.rtp || frame.codec != "h264") { resync(); return {}; }
    const auto stamp = *frame.rtp;
    const auto previous = std::exchange(previous_, stamp);
    auto delta = stamp.timestamp_90khz - (previous ? previous->timestamp_90khz : stamp.timestamp_90khz);
    if (!previous || previous->source != stamp.source || previous->sequence + 1 != stamp.sequence ||
        stamp.received < previous->received || !delta || delta > frame_ticks * 3 / 2) resync();
    const auto unit = inspect(frame.bytes);
    if (!unit.picture) { resync(); return {}; }
    const bool recovered = !synced_;
    if (recovered && (!unit.idr || !unit.has_parameters)) return {};
    if (emitted_ != Time{}) {
        if (recovered) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(stamp.received - emitted_).count();
            output_ticks_ += std::max<std::int64_t>(frame_ticks, elapsed * 9 / 100);
        } else output_ticks_ += delta;
    }
    emitted_ = stamp.received;
    synced_ = true;
    // Round up so the SDK's integer conversion recreates the same RTP tick.
    frame.presentation_100ns = (output_ticks_ * 1000 + 8) / 9;
    return PreparedVideo{unit.idr, recovered};
}

VideoForwarder::VideoForwarder() : worker_([this] { forward(); }) {}
VideoForwarder::~VideoForwarder() { stop(); }

void VideoForwarder::observe(EncodedVideo frame) {
    if (stopping_) return;
    const auto size = frame.bytes.size();
    queue_.push(std::move(frame), size);
}

void VideoForwarder::start(Sender sender) {
    std::lock_guard lock(mutex_);
    sender_ = std::move(sender);
}

void VideoForwarder::stop() {
    stopping_ = true;
    queue_.close();
    if (worker_.joinable()) worker_.join();
}

VideoStats VideoForwarder::stats() const {
    std::lock_guard lock(mutex_);
    auto stats = stats_;
    stats.dropped = queue_.dropped();
    return stats;
}

void VideoForwarder::forward() {
    VideoSequence camera, outbound;
    while (auto frame = queue_.pop(true)) {
        if (stopping_) break;
        if (!frame->rtp || std::chrono::steady_clock::now() - frame->rtp->received > max_queue_age) {
            camera.resync(); outbound.resync(); continue;
        }
        const auto ready = camera.prepare(*frame);
        Sender send;
        {
            std::lock_guard lock(mutex_);
            if (ready) {
                ++stats_.usable;
                stats_.last_ready = frame->rtp->received;
            }
            send = sender_;
        }
        if (!send) continue;
        const auto prepared = outbound.prepare(*frame);
        if (!prepared) continue;
        bool sent = false;
        try { sent = send(*frame, prepared->keyframe); } catch (...) {}
        const auto now = std::chrono::steady_clock::now();
        std::lock_guard lock(mutex_);
        if (!sent) {
            outbound.resync();
            ++stats_.send_failures;
            continue;
        }
        if (!stats_.sent) stats_.first_sent = now;
        else if (prepared->recovered) ++stats_.recoveries;
        ++stats_.sent;
        if (prepared->keyframe) ++stats_.keyframes;
        stats_.last_sent = now;
    }
}
}
