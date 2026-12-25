#include "live_output.hpp"
#include "live_signaling.hpp"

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
using txing::virtual_quad::LiveOutput;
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
        add(MEDIA_STREAM_TRACK_KIND_AUDIO, RTC_CODEC_OPUS, "audio", RTC_RTP_TRANSCEIVER_DIRECTION_SENDRECV);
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
    std::atomic<unsigned> frames{0};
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

Json request(LiveOutput& output, const char* attempt, const char* type, bool withheld = false,
             const std::string& sdp = {}, const char* activation = "test-activation", const char* peer = "agent-one",
             bool continuous = false) {
    const Json body(json_object_new_object(), json_object_put);
    json_object_object_add(body.get(), "activation", json_object_new_string(activation));
    json_object_object_add(body.get(), "attempt", json_object_new_string(attempt));
    json_object_object_add(body.get(), "type", json_object_new_string(type));
    json_object_object_add(body.get(), "withhold", json_object_new_boolean(withheld));
    if (continuous) json_object_object_add(body.get(), "continuous", json_object_new_boolean(true));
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

void scenario(LiveOutput& output, const char* attempt, bool withheld, std::uint64_t& index, bool continuous = false) {
    Viewer viewer;
    frame(output, index);
    check(bool(request(output, attempt, "start", withheld, {}, "test-activation", "agent-one", continuous)),
          "start refused for current activation");
    check(!request(output, attempt, "poll", withheld, {}, "test-activation", "agent-two"), "another peer renewed the attempt");
    bool offer_applied = false, answered = false;
    const auto end = Clock::now() + 10s;
    auto ready = Clock::time_point{};
    while (Clock::now() < end) {
        frame(output, index);
        const auto status = request(output, attempt, "poll");
        check(status && text(status, "reason").empty(), "simulator peer failed during qualification fixture");
        const auto offer = text(status, "offer");
        if (!offer_applied && !offer.empty()) { viewer.start(offer); offer_applied = true; }
        if (offer_applied && !answered) {
            const auto answer = viewer.answer();
            if (!answer.empty()) {
                check(!request(output, attempt, "answer", withheld, answer, "replacement"), "stale answer accepted");
                check(bool(request(output, attempt, "answer", withheld, answer)), "answer refused");
                answered = true;
            }
        }
        if (json_object_get_boolean(member(status, "connected")) && viewer.events) {
            if (ready == Clock::time_point{}) ready = Clock::now();
            if (!withheld && viewer.frames >= 2) break;
            if (withheld && Clock::now() - ready >= 250ms) break;
        }
        std::this_thread::sleep_for(35ms);
    }
    check(ready != Clock::time_point{}, "simulator media peer did not connect");
    check(withheld ? viewer.frames == 0 : viewer.frames >= 2, "unexpected direct video delivery");
    if (!withheld) {
        check(text(request(output, attempt, "stop"), "reason") == "agent_closed", "direct stop rejected");
        check(text(request(output, attempt, "start"), "reason") == "agent_closed", "ended attempt reopened");
    } else {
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
        LiveOutput output("test-activation", "");
        check(!request(output, "old-attempt", "start", false, {}, "old-activation"), "wrong simulator activation accepted");
        std::uint64_t index = 0;
        scenario(output, "first-attempt", false, index);
        scenario(output, "withheld-attempt", true, index);
        scenario(output, "continuous-attempt", false, index, true);
        std::cout << "PASS direct simulator WebRTC, continuous media, withholding, and activation and signaling fences\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; result = 1; }
    deinitKvsWebRtc();
    return result;
}
