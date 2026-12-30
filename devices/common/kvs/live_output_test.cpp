#include "live_output.hpp"
#include "live_signaling.hpp"
#include "video_feedback.hpp"

#include <atomic>
#include <chrono>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <thread>

#include <json-c/json.h>
extern "C" {
#include <com/amazonaws/kinesis/video/webrtcclient/Include.h>
}

namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using txing::live_media::LiveOutput;
using Json = std::unique_ptr<json_object, decltype(&json_object_put)>;

void check(bool yes, const char* message) {
    if (!yes) throw std::runtime_error(message);
}

class Viewer {
public:
    ~Viewer() { if (peer_) { closePeerConnection(peer_); freePeerConnection(&peer_); } }
    void start(const std::string& offer) {
        RtcConfiguration config{};
        config.kvsRtcConfiguration.iceLocalCandidateGatheringTimeout = HUNDREDS_OF_NANOS_IN_A_SECOND;
        check(STATUS_SUCCEEDED(createPeerConnection(&config, &peer_)), "create test viewer");
        const auto context = reinterpret_cast<UINT64>(this);
        check(STATUS_SUCCEEDED(peerConnectionOnIceCandidate(peer_, context, [](UINT64 p, PCHAR candidate) {
            if (!candidate) reinterpret_cast<Viewer*>(p)->gathered = true;
        })), "register test ICE callback");
        check(STATUS_SUCCEEDED(peerConnectionOnDataChannel(peer_, context, [](UINT64 p, PRtcDataChannel channel) {
            reinterpret_cast<Viewer*>(p)->events = std::strcmp(channel->name, "oai-events") == 0;
        })), "register test data channel callback");
        auto* audio = add(MEDIA_STREAM_TRACK_KIND_AUDIO, RTC_CODEC_OPUS, "audio", RTC_RTP_TRANSCEIVER_DIRECTION_SENDRECV);
        check(STATUS_SUCCEEDED(transceiverOnFrame(audio, context, [](UINT64 p, PFrame frame) {
            if (frame && frame->size) ++reinterpret_cast<Viewer*>(p)->silence;
        })), "register test Opus callback");
        auto* video = add(MEDIA_STREAM_TRACK_KIND_VIDEO, RTC_CODEC_H264_PROFILE_42E01F_LEVEL_ASYMMETRY_ALLOWED_PACKETIZATION_MODE,
                          "video", RTC_RTP_TRANSCEIVER_DIRECTION_RECVONLY);
        check(STATUS_SUCCEEDED(transceiverOnFrame(video, context, [](UINT64 p, PFrame frame) {
            if (frame && frame->size) ++reinterpret_cast<Viewer*>(p)->frames;
        })), "register test H.264 callback");
        RtcSessionDescriptionInit description{};
        description.type = SDP_TYPE_OFFER;
        check(offer.size() < sizeof(description.sdp), "oversized test offer");
        std::memcpy(description.sdp, offer.c_str(), offer.size() + 1);
        check(STATUS_SUCCEEDED(setRemoteDescription(peer_, &description)), "apply simulator offer");
        RtcSessionDescriptionInit answer{};
        // The SDK frees the remote description on createAnswer. Gather first
        // so the single answer already contains complete ICE candidates.
        check(STATUS_SUCCEEDED(setLocalDescription(peer_, &answer)), "gather test answer");
    }
    std::string answer() {
        if (!gathered) return {};
        RtcSessionDescriptionInit answer{};
        check(STATUS_SUCCEEDED(createAnswer(peer_, &answer)), "create test answer");
        return answer.sdp;
    }
    std::atomic<bool> gathered{false}, events{false};
    std::atomic<unsigned> frames{0}, silence{0};
private:
    PRtcPeerConnection peer_ = nullptr;
    PRtcRtpTransceiver add(MEDIA_STREAM_TRACK_KIND kind, RTC_CODEC codec, const char* name,
                           RTC_RTP_TRANSCEIVER_DIRECTION direction) {
        RtcMediaStreamTrack track{};
        track.kind = kind;
        track.codec = codec;
        std::strcpy(track.streamId, "test");
        std::strcpy(track.trackId, name);
        RtcRtpTransceiverInit init{};
        init.direction = direction;
        PRtcRtpTransceiver transceiver = nullptr;
        check(STATUS_SUCCEEDED(addSupportedCodec(peer_, codec)) &&
              STATUS_SUCCEEDED(addTransceiver(peer_, &track, &init, &transceiver)), "add test viewer track");
        return transceiver;
    }
};

Json request(LiveOutput& output, const char* attempt, const char* type, const std::string& sdp = {}, const char* activation = "test-activation", const char* peer = "agent-one",
             int epoch = 0) {
    const Json body(json_object_new_object(), json_object_put);
    json_object_object_add(body.get(), "activation", json_object_new_string(activation));
    json_object_object_add(body.get(), "attempt", json_object_new_string(attempt));
    json_object_object_add(body.get(), "type", json_object_new_string(type));
    if (epoch >= 0) {
        json_object_object_add(body.get(), "videoEpoch", json_object_new_int(epoch));
        json_object_object_add(body.get(), "videoEnabled", json_object_new_boolean(epoch % 2));
    }
    if (!sdp.empty()) json_object_object_add(body.get(), "sdp", json_object_new_string(sdp.c_str()));
    const auto response = output.Signal(peer, json_object_to_json_string_ext(body.get(), JSON_C_TO_STRING_PLAIN));
    return Json(response ? json_tokener_parse(response->c_str()) : nullptr, json_object_put);
}

json_object* member(const Json& obj, const char* field) {
    json_object* result = nullptr;
    json_object_object_get_ex(obj.get(), field, &result);
    return result;
}

std::string text(const Json& result, const char* key) {
    const auto value = json_object_get_string(member(result, key));
    return value ? value : "";
}

void frame(LiveOutput& output, std::uint64_t& index) {
    // Synthetic Annex B SPS, PPS and IDR. The fixture verifies RTP delivery.
    static const std::uint8_t unit[] = {0,0,0,1,0x67,0x42,0xe0,0x1f, 0,0,0,1,0x68,0xce,0x06,0xe2, 0,0,0,1,0x65,0x88,0x84};
    output.Observe(unit, sizeof(unit), index++ * 666667, 666667, true);
}

void remote_progress() {
    using Feedback = txing::live_media::VideoFeedback;
    using State = Feedback::State;
    const auto now = Clock::now();
    Feedback receiver;
    check(receiver.Sample(now, {}) == State::unverified, "sender mistaken for receiver evidence");
    check(receiver.Sample(now + 20s, {}) == State::unverified, "absent feedback inferred a failure");
    check(receiver.Sample(now + 21s, 0xfffffff0u) == State::unverified, "single report proved progress");
    check(receiver.Sample(now + 22s, 2u) == State::advancing, "extended sequence wrap lost progress");
    check(receiver.Sample(now + 33s, 1u) == State::advancing, "reordered report broke freshness");
    check(receiver.Sample(now + 36s, 2u) == State::advancing, "frozen report expired early");
    check(receiver.Sample(now + 37s, 2u) == State::stale, "repeated report refreshed a stalled receiver");
    Feedback silent;
    silent.Sample(now, 0);
    silent.Sample(now + 1s, 1);
    check(silent.Sample(now + 16s, {}) == State::stale, "feedback loss hidden by transmission");
}

void scenario(LiveOutput& output, const char* attempt, std::uint64_t& index, bool expire) {
    Viewer viewer;
    const auto signal = [&](const char* type, int epoch, const std::string& answer = {}) {
        return request(output, attempt, type, answer, "test-activation", "agent-one", epoch);
    };
    check(bool(signal("start", 0)),
          "start refused for current activation");
    check(!request(output, attempt, "poll", {}, "test-activation", "agent-two"), "another peer renewed the attempt");
    bool offer_applied = false, answered = false;
    const auto end = Clock::now() + 10s;
    auto ready = Clock::time_point{};
    while (Clock::now() < end) {
        const auto status = signal("poll", 0);
        check(status && text(status, "reason").empty(), "simulator peer failed during qualification fixture");
        const auto offer = text(status, "offer");
        if (!offer_applied && !offer.empty()) { viewer.start(offer); offer_applied = true; }
        if (offer_applied && !answered) {
            const auto answer = viewer.answer();
            if (!answer.empty()) {
                check(!request(output, attempt, "answer", answer, "replacement"), "stale answer accepted");
                check(bool(signal("answer", 0, answer)), "answer refused");
                answered = true;
            }
        }
        if (json_object_get_boolean(member(status, "connected")) && viewer.events) {
            if (ready == Clock::time_point{}) ready = Clock::now();
            if (viewer.silence >= 3) break;
        }
        std::this_thread::sleep_for(35ms);
    }
    check(ready != Clock::time_point{}, "simulator media peer did not connect");
    if (!expire) {
        check(!viewer.frames && viewer.silence >= 3, "missing audio-only startup");
        for (const int epoch : {1, 2, 3}) {
            const auto prior = viewer.frames.load(), audio = viewer.silence.load();
            const auto until = Clock::now() + (epoch == 2 ? 3s : 2s);
            unsigned sent = 0;
            while (Clock::now() < until) {
                const auto status = signal("poll", epoch);
                check(status && text(status, "reason").empty() && json_object_get_boolean(member(status, "connected")) &&
                      json_object_get_int(member(status, "videoEpoch")) == epoch, "media session interrupted");
                if (epoch == 2) {
                    const unsigned count = json_object_get_int(member(status, "videoSent"));
                    check((!sent || count == sent) && !json_object_get_int(member(status, "videoStart")),
                          "stale video while paused");
                    sent = count;
                } else if (viewer.frames >= prior + 3) break;
                if (epoch != 2 || Clock::now() + 300ms > until) frame(output, index);
                std::this_thread::sleep_for(35ms);
            }
            check(viewer.silence > audio, "Opus interrupted across camera transition");
            if (epoch != 2) check(viewer.frames >= prior + 3, "video did not resume");
            check(!signal("poll", epoch - 1), "stale camera generation accepted");
        }
        check(text(signal("stop", 3), "reason") == "agent_closed", "adaptive stop rejected");
        return;
    }
    {
        // Keep the encoder active while withholding the agent's signaling lease.
        const auto expiry = Clock::now() + txing::live_signaling::lease + 200ms;
        while (Clock::now() < expiry) { frame(output, index); std::this_thread::sleep_for(35ms); }
        check(text(request(output, attempt, "poll"), "reason") == "simulator_signaling_lease_expired", "signaling loss did not end attempt");
    }
}
}

int main() {
    if (STATUS_FAILED(initKvsWebRtc())) return 1;
    int result = 0;
    try {
        remote_progress();
        LiveOutput output("test-activation", "");
        check(!request(output, "old-attempt", "start", {}, "old-activation"), "wrong simulator activation accepted");
        std::uint64_t index = 0;
        scenario(output, "camera-transition", index, false);
        scenario(output, "expired-attempt", index, true);
        LiveOutput board("", "");
        check(bool(request(board, "board", "start")), "board did not accept a session");
        check(!request(board, "board", "poll", {}, "replacement"), "board failed to pin the active session");
        std::cout << "PASS direct WebRTC, camera transitions and signaling fences\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; result = 1; }
    deinitKvsWebRtc();
    return result;
}
