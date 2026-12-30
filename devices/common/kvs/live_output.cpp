#include "live_output.hpp"

#if TXING_KVS_REAL_SDK
#include "kvs_master/video_peer_queue.hpp"
#include "live_signaling.hpp"
#include "video_feedback.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <unordered_set>

#include <json-c/json.h>
extern "C" {
#include <com/amazonaws/kinesis/video/webrtcclient/Include.h>
}

namespace txing::live_media {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using txing::board::kvs_master::H264AccessUnit;
using txing::board::kvs_master::VideoPeerQueue;
namespace protocol = txing::live_signaling;
using Json = std::unique_ptr<json_object, decltype(&json_object_put)>;
constexpr auto camera_freshness = 2500ms;

std::string field(json_object* object, const char* name) {
    json_object* member = nullptr;
    if (!json_object_object_get_ex(object, name, &member) || !json_object_is_type(member, json_type_string)) return {};
    return {json_object_get_string(member), static_cast<std::size_t>(json_object_get_string_len(member))};
}

void require(STATUS status) {
    if (STATUS_FAILED(status)) throw std::runtime_error("direct media SDK failure");
}

class MediaPeer {
public:
    ~MediaPeer() { if (peer_) { closePeerConnection(peer_); freePeerConnection(&peer_); } }

    void start(const std::string& region) {
        RtcConfiguration config{};
        config.iceTransportPolicy = ICE_TRANSPORT_POLICY_ALL;
        config.kvsRtcConfiguration.iceLocalCandidateGatheringTimeout = 2 * HUNDREDS_OF_NANOS_IN_A_SECOND;
        {
            config.kvsRtcConfiguration.sctpHeartbeatIntervalMs = 5000;
            config.kvsRtcConfiguration.iceSendConsentRequests = TRUE;
        }
        if (!region.empty()) {
            const auto stun = "stun:stun.kinesisvideo." + region + ".amazonaws.com:443";
            if (stun.size() >= sizeof(config.iceServers[0].urls)) throw std::invalid_argument("invalid direct media region");
            std::memcpy(config.iceServers[0].urls, stun.c_str(), stun.size() + 1);
        }
        require(createPeerConnection(&config, &peer_));
        const auto context = reinterpret_cast<UINT64>(this);
        require(peerConnectionOnConnectionStateChange(peer_, context, state));
        require(peerConnectionOnIceCandidate(peer_, context, ice));
        add_track(MEDIA_STREAM_TRACK_KIND_AUDIO, RTC_CODEC_OPUS, "audio", RTC_RTP_TRANSCEIVER_DIRECTION_SENDRECV, &audio_);
        add_track(MEDIA_STREAM_TRACK_KIND_VIDEO, RTC_CODEC_H264_PROFILE_42E01F_LEVEL_ASYMMETRY_ALLOWED_PACKETIZATION_MODE,
                  "camera", RTC_RTP_TRANSCEIVER_DIRECTION_SENDONLY, &video_);
        RtcDataChannelInit init{};
        init.ordered = TRUE;
        NULLABLE_SET_EMPTY(init.maxPacketLifeTime);
        NULLABLE_SET_EMPTY(init.maxRetransmits);
        PRtcDataChannel channel = nullptr;
        char label[] = "oai-events";
        require(createDataChannel(peer_, label, &init, &channel));

        RtcSessionDescriptionInit description{};
        require(createOffer(peer_, &description));
        require(setLocalDescription(peer_, &description));
    }

    std::string offer() {
        if (!gathered_) return {};
        RtcSessionDescriptionInit description{};
        require(createOffer(peer_, &description));
        return description.sdp;
    }

    void answer(const std::string& sdp) {
        RtcSessionDescriptionInit description{};
        description.type = SDP_TYPE_ANSWER;
        std::memcpy(description.sdp, sdp.c_str(), sdp.size() + 1);
        require(setRemoteDescription(peer_, &description));
    }

    STATUS video(const H264AccessUnit& unit, std::uint64_t origin) {
        Frame frame{};
        frame.version = FRAME_CURRENT_VERSION;
        if (unit.keyframe) frame.flags = FRAME_FLAG_KEY_FRAME;
        frame.frameData = const_cast<PBYTE>(unit.bytes.data());
        frame.size = unit.bytes.size();
        frame.presentationTs = frame.decodingTs = unit.presentation_ts_100ns - origin;
        frame.duration = unit.duration_100ns;
        return writeFrame(video_, &frame);
    }

    STATUS silence(std::uint64_t sequence) {
        BYTE packet[] = {0xf8, 0xff, 0xfe};
        Frame frame{};
        frame.version = FRAME_CURRENT_VERSION;
        frame.frameData = packet;
        frame.size = sizeof(packet);
        frame.duration = HUNDREDS_OF_NANOS_IN_A_SECOND / 50;
        frame.presentationTs = frame.decodingTs = sequence * frame.duration;
        return writeFrame(audio_, &frame);
    }

    std::optional<std::uint32_t> video_sequence() {
        RtcStats stats{};
        stats.requestedTypeOfStats = RTC_STATS_TYPE_REMOTE_INBOUND_RTP;
        if (STATUS_FAILED(rtcPeerConnectionGetMetrics(peer_, video_, &stats))) return {};
        const auto& report = stats.rtcStatsObject.remoteInboundRtpStreamStats;
        if (!report.reportsReceived) return {};
        return report.lastReportedSequence;
    }

    std::atomic<bool> connected{false}, failed{false};
private:
    PRtcPeerConnection peer_ = nullptr;
    PRtcRtpTransceiver audio_ = nullptr, video_ = nullptr;
    std::atomic<bool> gathered_{false};

    static void state(UINT64 context, RTC_PEER_CONNECTION_STATE state) noexcept {
        auto& self = *reinterpret_cast<MediaPeer*>(context);
        self.connected = state == RTC_PEER_CONNECTION_STATE_CONNECTED;
        if (state == RTC_PEER_CONNECTION_STATE_FAILED || state == RTC_PEER_CONNECTION_STATE_DISCONNECTED ||
            state == RTC_PEER_CONNECTION_STATE_CLOSED) self.failed = true;
    }
    static void ice(UINT64 context, PCHAR candidate) noexcept {
        if (!candidate) reinterpret_cast<MediaPeer*>(context)->gathered_ = true;
    }
    void add_track(MEDIA_STREAM_TRACK_KIND kind, RTC_CODEC codec, const char* name,
                   RTC_RTP_TRANSCEIVER_DIRECTION direction, PRtcRtpTransceiver* transceiver) {
        require(addSupportedCodec(peer_, codec));
        RtcMediaStreamTrack track{};
        track.kind = kind;
        track.codec = codec;
        std::strcpy(track.streamId, "quad");
        std::strcpy(track.trackId, name);
        RtcRtpTransceiverInit init{};
        init.direction = direction;
        require(addTransceiver(peer_, &track, &init, transceiver));
    }
};

struct Attempt {
    Attempt(std::string peer_id, std::string attempt_id, std::string session, Clock::time_point now)
        : peer(std::move(peer_id)), id(std::move(attempt_id)), activation(std::move(session)),
          lease_until(now + protocol::lease) {}
    const std::string peer, id, activation;
    Clock::time_point lease_until;
    VideoPeerQueue queue;
    std::string offer, answer, reason;
    bool answered = false, transmitting = false, connected = false;
    bool enabled = false;
    std::int64_t epoch = 0;
    std::uint64_t first_keyframe = 0, verified_start = 0;
    std::uint64_t sent = 0, keyframes = 0;
    VideoFeedback feedback;

    // Called with the output mutex held. Audio and the negotiated video
    // transceiver outlive the camera. Never reuse a previous RTCP baseline.
    void pause_video() {
        transmitting = false;
        queue.RequireKeyframe();
        first_keyframe = verified_start = 0;
        feedback = {};
    }
};
}

struct LiveOutput::Impl {
    Impl(std::string session, std::string aws_region) : activation(std::move(session)), region(std::move(aws_region)) {
        if ((!activation.empty() && !protocol::valid_token(activation)) || (!region.empty() && !protocol::valid_token(region)))
            throw std::invalid_argument("direct media requires an activation and region");
        worker = std::thread([this] { run(); });
    }
    ~Impl() { stopping = true; worker.join(); }

    const std::string activation, region;
    std::mutex mutex;
    std::shared_ptr<Attempt> active;
    std::unordered_set<std::string> attempted;
    Clock::time_point last_frame{}, last_key{};
    std::atomic<bool> stopping{false};
    std::thread worker;

    bool camera_ready(Clock::time_point now) const {
        return last_key != Clock::time_point{} && now - last_key < camera_freshness && now - last_frame < camera_freshness;
    }

    void end(Attempt& attempt, const char* reason) {
        if (attempt.reason.empty()) attempt.reason = reason;
        attempt.transmitting = false;
        attempt.queue.Close();
    }

    std::optional<std::string> signal(std::string_view peer, std::string_view message) {
        if (stopping || message.empty() || message.size() > protocol::message_limit || message.find('\0') != std::string_view::npos) return {};
        const auto parser = std::unique_ptr<json_tokener, decltype(&json_tokener_free)>(json_tokener_new_ex(8), json_tokener_free);
        if (!parser) return {};
        const Json request(json_tokener_parse_ex(parser.get(), message.data(), message.size()), json_object_put);
        if (json_tokener_get_error(parser.get()) != json_tokener_success || json_tokener_get_parse_end(parser.get()) != message.size() ||
            !json_object_is_type(request.get(), json_type_object)) return {};
        const auto id = field(request.get(), "attempt");
        const auto type = field(request.get(), "type");
        const auto session = field(request.get(), "activation");
        if (!protocol::valid_token(session) || (!activation.empty() && session != activation) ||
            !protocol::valid_token(id) || peer.empty()) return {};
        json_object *epoch = nullptr, *enabled = nullptr;
        if (!json_object_object_get_ex(request.get(), "videoEpoch", &epoch) ||
            !json_object_object_get_ex(request.get(), "videoEnabled", &enabled) ||
            !json_object_is_type(epoch, json_type_int) || json_object_get_int64(epoch) < 0 ||
            !json_object_is_type(enabled, json_type_boolean)) return {};
        std::lock_guard lock(mutex);
        const auto now = Clock::now();
        if (type == "start" && (!active || active->id != id)) {
            if ((active && active->reason.empty()) || attempted.size() >= 128 ||
                !attempted.insert(id).second) return {};
            active = std::make_shared<Attempt>(std::string(peer), id, session, now);
        }
        if (!active || active->id != id || active->peer != peer || active->activation != session) return {};
        {
            const auto sequence = json_object_get_int64(epoch);
            const bool permit = json_object_get_boolean(enabled);
            if (sequence < active->epoch || (sequence == active->epoch && permit != active->enabled)) return {};
            if (sequence != active->epoch) {
                active->pause_video();
                active->epoch = sequence;
                active->enabled = permit;
            }
        }
        if (now >= active->lease_until) end(*active, "simulator_signaling_lease_expired");
        if (active->reason.empty()) {
            if (type == "answer") {
                auto sdp = field(request.get(), "sdp");
                if (active->answered || active->offer.empty() || sdp.empty() || sdp.size() >= protocol::sdp_limit ||
                    sdp.find('\0') != std::string::npos) return {};
                active->answer = std::move(sdp);
                active->answered = true;
            } else if (type == "stop") end(*active, "agent_closed");
            else if (type != "start" && type != "poll") return {};
            active->lease_until = now + protocol::lease;
        }
        const Json response(json_object_new_object(), json_object_put);
        if (!response) return {};
        auto add = [&](const char* key, const std::string& value) {
            json_object_object_add(response.get(), key, json_object_new_string(value.c_str()));
        };
        add("type", "status"); add("activation", active->activation); add("attempt", id);
        add("reason", active->reason);
        if (!active->answered && active->reason.empty() && !active->offer.empty()) add("offer", active->offer);
        json_object_object_add(response.get(), "connected", json_object_new_boolean(active->connected));
        json_object_object_add(response.get(), "videoSent", json_object_new_int64(active->sent));
        json_object_object_add(response.get(), "videoKeyframes", json_object_new_int64(active->keyframes));
        json_object_object_add(response.get(), "videoEpoch", json_object_new_int64(active->epoch));
        json_object_object_add(response.get(), "videoStart", json_object_new_int64(active->verified_start));
        return json_object_to_json_string_ext(response.get(), JSON_C_TO_STRING_PLAIN);
    }

    void observe(const std::uint8_t* data, std::size_t size, std::uint64_t pts, std::uint64_t duration, bool key) {
        if (stopping || !data || !size || size > 2 * 1024 * 1024) return;
        std::lock_guard lock(mutex);
        last_frame = Clock::now();
        if (key) last_key = last_frame;
        if (active && active->transmitting) active->queue.Push(std::make_shared<const H264AccessUnit>(H264AccessUnit{
            std::vector<std::uint8_t>(data, data + size), pts, duration, key}));
    }

    void run() {
        std::shared_ptr<Attempt> serving;
        std::unique_ptr<MediaPeer> peer;
        Clock::time_point ice_deadline{}, first_audio{}, next_audio{}, next_stats{};
        std::optional<std::uint64_t> video_origin;
        while (!stopping) {
            const auto now = Clock::now();
            std::shared_ptr<Attempt> target;
            std::string answer;
            {
                std::lock_guard lock(mutex);
                if (active && active->reason.empty()) {
                    if (now >= active->lease_until) end(*active, "simulator_signaling_lease_expired");
                    else {
                        target = active;
                        answer.swap(target->answer);
                    }
                }
            }
            if (target != serving) {
                peer.reset();
                serving = target;
                first_audio = next_audio = next_stats = {};
                video_origin.reset();
            }
            if (serving) {
                try {
                    if (!peer) {
                        peer = std::make_unique<MediaPeer>();
                        peer->start(region);
                        ice_deadline = now + 5s;
                    }
                    bool offered = false;
                    { std::lock_guard lock(mutex); offered = !serving->offer.empty(); }
                    if (!offered) {
                        auto offer = peer->offer();
                        if (!offer.empty() && offer.find("a=candidate:") != std::string::npos) {
                            std::lock_guard lock(mutex);
                            serving->offer = std::move(offer);
                        } else if (now >= ice_deadline) throw std::runtime_error("direct ICE unavailable");
                    }
                    if (!answer.empty()) peer->answer(answer);
                    if (peer->failed) throw std::runtime_error("direct peer lost");
                    if (peer->connected) {
                        if (first_audio == Clock::time_point{}) {
                            first_audio = now;
                            std::lock_guard lock(mutex);
                            serving->connected = true;
                        }
                        {
                            std::lock_guard lock(mutex);
                            const bool send = serving->enabled && camera_ready(now) && serving->reason.empty();
                            if (!send && serving->transmitting) serving->pause_video();
                            serving->transmitting = send;
                        }
                        if (now >= next_stats) {
                            const auto sequence = peer->video_sequence();
                            std::lock_guard lock(mutex);
                            next_stats = now + 1s;
                            if (serving->first_keyframe) {
                                const auto feedback = serving->feedback.Sample(now, sequence);
                                if (feedback == VideoFeedback::State::advancing)
                                    serving->verified_start = serving->first_keyframe;
                                if (feedback == VideoFeedback::State::stale) {
                                    // Only this peer has lost reception evidence. Its next
                                    // status poll fences the active turn on the agent.
                                    end(*serving, "simulator_camera_lost");
                                    continue;
                                }
                            }
                        }
                        if (now >= next_audio) {
                            const auto frame = (now - first_audio) / 20ms;
                            const auto status = peer->silence(frame);
                            if (status != STATUS_SRTP_NOT_READY_YET) require(status);
                            next_audio = first_audio + (frame + 1) * 20ms;
                        }
                        // Never block the shared encoder or signaling on a WebRTC write.
                        VideoPeerQueue::Frame frame;
                        {
                            std::lock_guard lock(mutex);
                            if (serving->transmitting) frame = serving->queue.TryTake();
                        }
                        if (frame) {
                            if (!video_origin) video_origin = frame->presentation_ts_100ns;
                            const auto status = peer->video(*frame, *video_origin);
                            if (status == STATUS_SRTP_NOT_READY_YET) serving->queue.RequireKeyframe();
                            else {
                                require(status);
                                std::lock_guard lock(mutex);
                                ++serving->sent;
                                if (frame->keyframe) {
                                    ++serving->keyframes;
                                    if (serving->transmitting && !serving->first_keyframe)
                                        serving->first_keyframe = serving->keyframes;
                                }
                            }
                        }
                    }
                } catch (...) {
                    std::lock_guard lock(mutex);
                    end(*serving, "simulator_live_media_failed");
                }
            }
            std::this_thread::sleep_for(serving ? 5ms : 25ms);
        }
    }
};

LiveOutput::LiveOutput(std::string activation, std::string region)
    : impl_(std::make_unique<Impl>(std::move(activation), std::move(region))) {}
LiveOutput::~LiveOutput() = default;
std::optional<std::string> LiveOutput::Signal(std::string_view peer, std::string_view message) { return impl_->signal(peer, message); }
void LiveOutput::Observe(const std::uint8_t* data, std::size_t size, std::uint64_t pts, std::uint64_t duration, bool keyframe) {
    impl_->observe(data, size, pts, duration, keyframe);
}
void LiveOutput::Retire() noexcept { impl_->stopping = true; }
}
#else
#include <stdexcept>
namespace txing::live_media {
struct LiveOutput::Impl {};
LiveOutput::LiveOutput(std::string, std::string) { throw std::runtime_error("direct media requires the real KVS SDK"); }
LiveOutput::~LiveOutput() = default;
std::optional<std::string> LiveOutput::Signal(std::string_view, std::string_view) { return {}; }
void LiveOutput::Observe(const std::uint8_t*, std::size_t, std::uint64_t, std::uint64_t, bool) {}
void LiveOutput::Retire() noexcept {}
}
#endif
