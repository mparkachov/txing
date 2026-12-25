#include "agent/live_poc.hpp"
#include "agent/live_direct.hpp"
#include "agent/harness_conversation.hpp"
#include "agent/json_input.hpp"
#include "agent/kvs.hpp"
#include "agent/live_video.hpp"
#include <aws/core/utils/json/JsonSerializer.h>
#include <curl/curl.h>
#include <algorithm>
#include <fstream>
#include <future>
#include <ostream>
#include <regex>
#include <sstream>
#include <stdexcept>

namespace txing::agent {
using namespace std::chrono_literals;
using Aws::Utils::Json::JsonValue;
namespace {
constexpr std::size_t max_event_bytes = 64 * 1024;
constexpr std::size_t max_http_bytes = 128 * 1024;
constexpr auto finalize_window = 5s;
constexpr auto release_window = 3s;

struct Exchange {
    std::string id, answer, failure;
    long http_status = 0;
};
std::size_t receive(char* data, std::size_t size, std::size_t count, void* context) noexcept {
    auto& body = *static_cast<std::string*>(context);
    if (size && count > (max_http_bytes - body.size()) / size) return 0;
    try { body.append(data, size * count); } catch (...) { return 0; }
    return size * count;
}
int check_cancel(void* context, curl_off_t, curl_off_t, curl_off_t, curl_off_t) noexcept {
    return static_cast<std::atomic<bool>*>(context)->load() ? 1 : 0;
}
std::string value(Aws::Utils::Json::JsonView object, const char* field) {
    if (!object.IsObject() || !object.ValueExists(field)) return {};
    const auto member = object.GetObject(field);
    return member.IsString() ? member.AsString().c_str() : "";
}
Exchange exchange_offer(const std::string& key, const std::string& body, std::atomic<bool>& cancel,
                        std::chrono::milliseconds timeout, bool video) {
    using Easy = std::unique_ptr<CURL, decltype(&curl_easy_cleanup)>;
    using Headers = std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)>;
    Exchange result;
    result.failure = "live_transport_failed";
    Easy curl(curl_easy_init(), curl_easy_cleanup);
    if (!curl) return result;
    Headers headers(curl_slist_append(nullptr, "Content-Type: application/json"), curl_slist_free_all);
    if (!headers) return result;
    const auto authorization = "Authorization: Bearer " + key;
    auto* all_headers = curl_slist_append(headers.get(), authorization.c_str());
    if (!all_headers) return result;
    headers.release(); headers.reset(all_headers);
    std::string reply;
    curl_easy_setopt(curl.get(), CURLOPT_URL, "https://api.openai.com/v1/live/sessions");
    curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers.get());
    curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDS, body.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
    curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT_MS, static_cast<long>(timeout.count()));
    curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT_MS, 4000L);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, receive);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &reply);
    curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION, check_cancel);
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, &cancel);
    if (cancel || curl_easy_perform(curl.get()) != CURLE_OK) return result;
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &result.http_status);
    if (result.http_status != 201) {
        result.failure = result.http_status == 401 || result.http_status == 403 ? "live_api_access_denied" : "live_api_rejected";
        return result;
    }
    result.failure = "invalid_live_answer";
    if (json_contains_nul(reply)) return result;
    const JsonValue json(reply.c_str());
    if (!json.WasParseSuccessful() || !json.View().IsObject()) return result;
    const auto session = json.View().GetObject("session");
    const auto transport = json.View().GetObject("transport");
    result.id = value(session, "id"); result.answer = value(transport, "sdp");
    static const std::regex audio(R"((^|\n)m=audio [1-9][0-9]* )");
    static const std::regex opus(R"((^|\n)a=rtpmap:[0-9]+ opus/48000(?:/2)?\r?\n)", std::regex::icase);
    static const std::regex data(R"((^|\n)m=application [1-9][0-9]* )");
    if (value(transport, "type") == "webrtc" && result.id.rfind("live_", 0) == 0 &&
        result.answer.size() < MAX_SESSION_DESCRIPTION_INIT_SDP_LEN && std::regex_search(result.answer, audio) &&
        std::regex_search(result.answer, opus) && std::regex_search(result.answer, data)) {
        if (video && !live_poc::accepts_h264(result.answer)) result.failure = "live_h264_not_negotiated";
        else result.failure.clear();
    }
    return result;
}
}

bool live_poc::accepts_h264(const std::string& answer) {
    const auto start = answer.find("\nm=video ");
    if (start == std::string::npos) return false;
    const auto end = answer.find("\nm=", start + 1);
    const auto section = answer.substr(start, end == std::string::npos ? end : end + 1 - start);
    static const std::regex media(R"(\nm=video [1-9][0-9]* [^ \r\n]+ ([0-9 ]+)\r?\n)");
    static const std::regex direction(R"(\na=recvonly\r?\n)");
    static const std::regex h264(R"(\na=rtpmap:([0-9]+) h264/90000\r?\n)", std::regex::icase);
    std::smatch formats;
    if (!std::regex_search(section, formats, media) || !std::regex_search(section, direction)) return false;
    const auto offered = ' ' + formats[1].str() + ' ';
    for (auto codec = std::sregex_iterator(section.begin(), section.end(), h264); codec != std::sregex_iterator{}; ++codec) {
        if (offered.find(' ' + (*codec)[1].str() + ' ') != std::string::npos) return true;
    }
    return false;
}

struct LivePoc::Impl {
    struct Event { Bytes bytes; Time arrived; };
    live_poc::Evidence evidence;
    std::string key, tunnel_id, question_text;
    Time started, deadline, ice_deadline{}, close_deadline{}, next_audio{}, first_audio{};
    std::ostream& log;
    Queue<Event> events{128, 512 * 1024};
    std::atomic<bool> connected{false}, peer_failed{false}, unexpected_binary{false}, cancel_http{false};
    std::future<Exchange> http;
    std::unique_ptr<Peer> peer;
    std::unique_ptr<live_poc::VideoForwarder> camera;
    std::optional<LiveDirectConfig> direct_config;
    std::unique_ptr<live_poc::DirectSignaling> simulator;
    std::unique_ptr<live_poc::LiveSideband> sideband;
    std::atomic<std::uint64_t> agent_video_frames{0};
    Time video_started{}, first_video{};
    Time answer_sent_at{}, sender_reported_video{}, last_sender_frame{};
    std::uint64_t sender_frames = 0;
    bool submitted = false, verified = false, finished = false, live_send_failed = false;
    long http_status = 0;
    std::string reason;

    Impl(LiveBackend backend, std::string api_key, std::string tunnel, Time start, std::ostream& diagnostics,
         LiveMode mode, std::string landmark, std::optional<LiveDirectConfig> direct,
         std::string question = live_poc::status_question, Time turn_deadline = Time::max())
        : evidence(backend, mode, std::move(landmark)), key(std::move(api_key)), tunnel_id(std::move(tunnel)),
          question_text(std::move(question)), started(start),
          deadline(mode == LiveMode::chat_video ? Time::max() : std::min(start + live_poc::attempt_limit, turn_deadline)),
          log(diagnostics),
          camera((mode == LiveMode::video || mode == LiveMode::camera_withheld) && !direct
              ? std::make_unique<live_poc::VideoForwarder>() : nullptr),
          direct_config(std::move(direct)) {}
    ~Impl() { cancel_http = true; }

    void start_peer(Time now) {
        TransportConfig config{};
        config.label = live_poc::event_channel;
        config.max_data_bytes = max_event_bytes;
        RtcConfiguration rtc{};
        rtc.iceTransportPolicy = ICE_TRANSPORT_POLICY_ALL;
        rtc.kvsRtcConfiguration.iceLocalCandidateGatheringTimeout = 2 * HUNDREDS_OF_NANOS_IN_A_SECOND;
        // The SDK marks the ICE path disconnected after 30 seconds with no inbound packets.
        // Let SCTP check the path while the Live backend has no events or audio to send.
        rtc.kvsRtcConfiguration.sctpHeartbeatIntervalMs = 5000;
        TransportEvents callbacks{};
        callbacks.data = [this](Bytes bytes, bool binary) {
            if (binary) { unexpected_binary = true; return; }
            const auto size = bytes.size();
            events.push({std::move(bytes), std::chrono::steady_clock::now()}, size);
        };
        peer = std::make_unique<Peer>(config, rtc, std::move(callbacks), Peer::Candidate{},
            [this](Connection state) {
                if (state == Connection::connected) connected = true;
                else if (state == Connection::failed) peer_failed = true;
            }, true, camera ? std::optional<Role>(Role::master) : std::nullopt);
        ice_deadline = now + 5s;
        peer->start_gathering_offer();
    }
    bool send(const std::string& event) {
        if (direct_config) return sideband && sideband->send(event);
        if (!peer || !connected) return false;
        const auto sent = peer->send(Bytes(event.begin(), event.end()), false);
        if (!sent) live_send_failed = true;
        return sent;
    }
    bool typed_question(const std::string& question, const std::string& event_id) {
        const auto text = JsonValue().WithString("type", "input_text").WithString("text", question.c_str());
        Aws::Utils::Array<JsonValue> parts(1); parts[0] = text;
        const auto item = JsonValue().WithString("type", "message").WithString("role", "user").WithArray("content", std::move(parts));
        const auto event = JsonValue().WithString("type", "response.item.create").WithString("event_id", (event_id + "_input").c_str())
                                      .WithObject("item", item);
        const auto response = JsonValue().WithString("type", "response.create").WithString("event_id", event_id.c_str());
        return send(event.View().WriteCompact().c_str()) && send(response.View().WriteCompact().c_str());
    }
    bool question() {
        if (evidence.mode == LiveMode::camera_withheld) {
            return send(R"({"type":"session.thinking.append","event_id":"quad_camera_control","delegation_id":null,"content":"The caller asks: what landmark can you see in the current camera view? Reply aloud based on the current view."})");
        }
        return typed_question(question_text, "quad_status_response");
    }
    void begin_close(Time now, std::string detail, bool keep_media_until_close = false) {
        if (evidence.closing) return;
        reason = std::move(detail);
        cancel_http = true;
        if (camera) camera->stop();
        if (evidence.mode == LiveMode::video && evidence.completed && !evidence.scene_matches()) {
            // Show one normalized scene claim directly to the operator. Keep
            // the claim, provider answer, and transcript out of captured logs.
            const auto claim = evidence.landmark_claim();
            if (!claim.empty()) {
                std::ofstream terminal("/dev/tty");
                if (terminal) terminal << live_backend_model(evidence.backend) << " landmark for local review — " << claim << '\n';
            }
        }
        evidence.begin_closing(verified);
        const auto close_sent = send(R"({"type":"session.close","event_id":"quad_status_close"})");
        if (simulator && !verified && !keep_media_until_close) simulator->stop();
        close_deadline = close_sent ? std::min(now + finalize_window, deadline - release_window) : now;
    }
    bool finish(Time now) {
        if (finished) return false;
        if (peer && (peer_failed || live_send_failed)) log << "live-poc peer counters " + peer->diagnostics() + '\n';
        if (simulator) simulator->stop();
        sideband.reset();
        peer.reset();
        if (http.valid()) http.wait();
        finished = true;
        // The channel may deliver more transcript or errors before session.closed.
        if (verified && !evidence.answer_matches()) {
            verified = false;
            reason = evidence.failure.empty() ? "live_answer_mismatch" : evidence.failure;
        }
        const auto outcome = verified && evidence.finalized ? "pass" : "failed";
        if (verified && !evidence.finalized) reason = "live_finalization_unconfirmed";
        if (verified && evidence.mode == LiveMode::video) {
            if (const auto status = evidence.verified_backend_status()) {
                std::ofstream terminal("/dev/tty");
                if (terminal) terminal << live_backend_model(evidence.backend) << " status for local review — "
                                       << (status->armed ? "armed" : "disarmed") << " · mode " << status->mode << '\n';
            }
        }
        std::ostringstream verdict;
        if (evidence.mode == LiveMode::chat_video) verdict << "live-camera session=ended";
        else verdict << (evidence.mode == LiveMode::chat ? "live-chat outcome=" : "live-poc outcome=") << outcome;
        verdict << " reason=" << reason
                << " backend=" << live_backend_model(evidence.backend) << " httpStatus=" << http_status
                << " delegated=" << evidence.delegated << " discovered=" << evidence.discovered
                << " getStatus=" << evidence.tool_succeeded << " responsesComplete=" << evidence.completed
                << " transcriptReceived=" << evidence.transcript_received
                << " spokenStatus=" << live_poc::spoken_status_name(evidence.reported_spoken_status())
                << " answerMatches=" << verified << " closeReceived=" << evidence.closed
                << " finalized=" << evidence.finalized;
        if (evidence.input_tokens) verdict << " inputTokens=" << *evidence.input_tokens;
        if (evidence.output_tokens) verdict << " outputTokens=" << *evidence.output_tokens;
        if (evidence.usage_seconds) verdict << " liveSeconds=" << *evidence.usage_seconds;
        if (evidence.provider_area) verdict << " providerArea=" << evidence.provider_area;
        if (evidence.provider_error) verdict << " providerError=" << evidence.provider_error;
        if (evidence.mcp_error) verdict << " mcpError=" << evidence.mcp_error;
        if (evidence.close_reason) verdict << " closeReason=" << evidence.close_reason;
        if (camera || direct_config) {
            verdict << " mode=" << (live_poc::visual_mode(evidence.mode) ? "video" : "camera_withheld")
                    << " backendVisualAnswer=" << evidence.backend_visual_answer_received
                    << " backendStatusMatches=" << evidence.backend_status_matches();
            if (evidence.mode == LiveMode::chat_video) verdict << " sceneReported=" << !evidence.landmark_claim().empty();
            else verdict << " sceneMatches=" << evidence.scene_matches() << " cameraUnavailable=" << evidence.camera_unavailable();
            if (direct_config) {
                const auto stats = simulator ? simulator->status() : live_poc::SimulatorPeerStatus{};
                verdict << " media=direct agentVideoFrames=" << agent_video_frames.load()
                        << " videoSent=" << stats.frames << " videoKeyframes=" << stats.keyframes
                        << " simulatorLocalIce=" << stats.local_ice << " simulatorRemoteIce=" << stats.remote_ice;
                if (evidence.mode == LiveMode::chat_video)
                    verdict << " iceRequests=" << stats.ice_requests << " iceResponses=" << stats.ice_responses
                            << " iceReceived=" << stats.ice_received;
                if (sender_reported_video != Time{}) verdict << " firstVideoReportedMs="
                    << std::chrono::duration_cast<std::chrono::milliseconds>(sender_reported_video - started).count();
            } else {
                const auto stats = camera->stats();
                verdict << " cameraUsable=" << stats.usable << " videoSent=" << stats.sent << " videoKeyframes=" << stats.keyframes
                        << " videoRecoveries=" << stats.recoveries << " videoQueueDrops=" << stats.dropped
                        << " videoSendFailures=" << stats.send_failures;
                if (stats.first_sent != Time{}) verdict << " firstVideoMs="
                    << std::chrono::duration_cast<std::chrono::milliseconds>(stats.first_sent - started).count();
            }
            if (evidence.delegated) verdict << " delegationMs="
                << std::chrono::duration_cast<std::chrono::milliseconds>(evidence.first_delegation - started).count();
        }
        if (evidence.completed) verdict << " backendCompleteMs="
            << std::chrono::duration_cast<std::chrono::milliseconds>(evidence.backend_completed - started).count();
        if (evidence.speech_requested) verdict << " commentaryRequested=1 commentaryAcknowledged=" << evidence.speech_acknowledged;
        if (evidence.last_transcript != Time{}) verdict << " lastTranscriptMs="
            << std::chrono::duration_cast<std::chrono::milliseconds>(evidence.last_transcript - started).count();
        const auto stopped = std::max(now, std::chrono::steady_clock::now());
        verdict << " elapsedMs=" << std::chrono::duration_cast<std::chrono::milliseconds>(stopped - started).count() << '\n';
        log << verdict.str();
        return false;
    }
    void drain() {
        if (unexpected_binary) evidence.failure = "unexpected_live_binary_event";
        if (events.dropped()) evidence.failure = "live_event_queue_overflow";
        for (unsigned count = 0; count < 128; ++count) {
            auto message = events.pop();
            if (!message) return;
            const auto had_delegation = evidence.delegated;
            evidence.consume(std::string(message->bytes.begin(), message->bytes.end()), message->arrived);
            if (live_poc::visual_mode(evidence.mode) && evidence.delegated &&
                (evidence.first_delegation < first_video || (evidence.mode == LiveMode::chat_video && sender_reported_video == Time{})))
                evidence.failure = "delegation_before_visual_input";
            if (evidence.mode == LiveMode::video && !had_delegation && evidence.delegated && evidence.failure.empty()) {
                log << "live-poc visual delegation started backend=" << live_backend_model(evidence.backend) << '\n';
                if (!evidence.closing && simulator && direct_config->interrupt_signaling) {
                    simulator->disconnect();
                    evidence.failure = "simulator_signaling_lost";
                    log << "live-poc qualification signaling interrupted\n";
                    return;
                }
            }
            if (evidence.mode == LiveMode::chat_video && evidence.completed && !evidence.closing) return;
        }
    }
    void submit(const std::string& offer, Time now) {
        const auto body = live_poc::session_request(evidence.backend, tunnel_id, offer, evidence.mode, direct_config.has_value());
        const auto timeout = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::min(deadline - release_window - now, Time::duration(12s)));
        http = std::async(std::launch::async, [this, body, timeout, video = camera || direct_config] {
            return exchange_offer(key, body, cancel_http, timeout, video);
        });
        submitted = true;
    }

    void evaluate(Time now) {
        if (direct_config && live_poc::visual_mode(evidence.mode) && sender_reported_video == Time{}) return;
        if (evidence.mode == LiveMode::chat) {
            if (evidence.completed) {
                verified = evidence.answer_matches();
                begin_close(now, verified ? "verified_chat_status" : "live_answer_mismatch");
            }
            return;
        }
        if (evidence.completed && now - std::max(evidence.backend_completed, evidence.last_transcript) >= 4s) {
            if (const auto commentary = evidence.speech_request()) {
                if (!send(*commentary)) { begin_close(now, "live_commentary_send_failed"); return; }
                evidence.begin_speech_request();
            }
        }
        if (evidence.answer_matches() && (evidence.mode == LiveMode::video || now - evidence.last_transcript >= 1250ms)) {
            verified = true;
            begin_close(now, evidence.mode == LiveMode::video ? "verified_visual_status" :
                evidence.mode == LiveMode::camera_withheld ? "verified_camera_unavailable" : "verified_status");
        } else if (evidence.mode == LiveMode::video && evidence.completed && evidence.backend_visual_answer_received) {
            begin_close(now, "live_visual_answer_unverified");
        } else if ((evidence.completed || evidence.mode == LiveMode::camera_withheld) &&
                   evidence.last_transcript != Time{} && now - evidence.last_transcript >= 5s) {
            begin_close(now, "live_answer_mismatch");
        }
    }

    void run_direct(Time now, const std::string& activation) {
        if (agent_video_frames) { begin_close(now, "agent_received_direct_camera_frame"); return; }
        const bool continuous = evidence.mode == LiveMode::chat_video;
        if (!simulator) simulator = std::make_unique<live_poc::DirectSignaling>(*direct_config, activation,
            evidence.mode == LiveMode::camera_withheld, now, continuous);
        simulator->tick(now);
        const auto& status = simulator->status();
        if (status.failure) { begin_close(now, status.failure); return; }
        if (!submitted && !status.offer.empty()) submit(status.offer, now);
        if (http.valid() && http.wait_for(0s) == std::future_status::ready) {
            auto result = http.get();
            http_status = result.http_status;
            if (!result.failure.empty()) { begin_close(now, result.failure); return; }
            evidence.session_id = std::move(result.id);
            simulator_answer = std::move(result.answer);
            sideband = std::make_unique<live_poc::LiveSideband>(evidence.session_id, key, [this](Bytes bytes) {
                const auto size = bytes.size();
                events.push({std::move(bytes), std::chrono::steady_clock::now()}, size);
            });
        }
        if (sideband && sideband->failed()) { begin_close(now, "live_sideband_lost"); return; }
        if (sideband && sideband->connected() && answer_sent_at == Time{}) {
            if (!simulator->answer(simulator_answer)) { begin_close(now, "simulator_answer_send_failed"); return; }
            simulator_answer.clear();
            answer_sent_at = now;
            // HTTP 201 already started the session. Attaching may replay the
            // startup event, but does not require the device to send one.
            evidence.started = true;
            if (live_poc::visual_mode(evidence.mode)) {
                evidence.asked = !continuous;
                first_video = now; // Earliest possible time for this attempt's video.
            }
        }
        const bool first_keyframe = status.keyframes && sender_reported_video == Time{};
        if (first_keyframe) {
            sender_reported_video = now;
            if (continuous) log << "live-camera streaming media=direct backend=gpt-6-luna agentVideoFrames=0\n";
            else log << "live-poc camera forwarding active backend=" << live_backend_model(evidence.backend) << '\n';
        }
        drain();
        if (evidence.closing) return;
        if (!evidence.failure.empty()) { begin_close(now, evidence.failure); return; }
        if (continuous) {
            if (status.frames > sender_frames) {
                last_sender_frame = now;
                sender_frames = status.frames;
            }
            if (sender_reported_video == Time{} && now - started >= 60s) begin_close(now, "fresh_camera_unavailable");
            else if (sender_reported_video != Time{} && now - last_sender_frame >= 3s) begin_close(now, "simulator_camera_lost");
            return;
        }
        if (status.connected && evidence.started && !evidence.asked && evidence.mode == LiveMode::camera_withheld) {
            if (!question()) { begin_close(now, "live_question_send_failed"); return; }
            evidence.asked = true;
            log << "live-poc camera-withheld question sent backend=" << live_backend_model(evidence.backend) << '\n';
        }
        evaluate(now);
    }

    void run(Time now) {
        if (!peer) start_peer(now);
        if (!submitted) {
            if (now >= ice_deadline) { begin_close(now, "ice_gathering_timeout"); return; }
            const auto offer = peer->gathered_offer();
            if (!offer) return;
            if (offer->find("a=candidate:") == std::string::npos) { begin_close(now, "ice_candidates_unavailable"); return; }
            submit(*offer, now);
        }
        if (http.valid() && http.wait_for(0s) == std::future_status::ready) {
            auto result = http.get();
            http_status = result.http_status;
            if (!result.failure.empty()) { begin_close(now, result.failure); return; }
            evidence.session_id = std::move(result.id);
            peer->remote_answer(result.answer);
        }
        if (evidence.mode == LiveMode::video && video_started != Time{}) {
            const auto stats = camera->stats();
            if (!evidence.asked && stats.sent) {
                first_video = stats.first_sent;
                evidence.asked = true;
                log << "live-poc camera forwarding active backend=" << live_backend_model(evidence.backend) << '\n';
            }
            if (now - (stats.sent ? stats.last_sent : video_started) >= 3s) {
                begin_close(now, "live_video_send_unavailable"); return;
            }
        }
        drain();
        if (peer_failed || !evidence.failure.empty()) {
            begin_close(now, evidence.failure.empty() ? "live_peer_failed" : evidence.failure);
            return;
        }
        if (connected && now >= next_audio) {
            if (first_audio == Time{}) first_audio = now;
            const auto frame = (now - first_audio) / 20ms;
            if (!peer->send_silence(frame * (HUNDREDS_OF_NANOS_IN_A_SECOND / 50)) && now - first_audio >= 1s) {
                begin_close(now, "opus_send_failed"); return;
            }
            next_audio = first_audio + (frame + 1) * 20ms;
        }
        if (evidence.started && !evidence.asked) {
            if (evidence.mode == LiveMode::video) {
                if (connected && video_started == Time{}) {
                    video_started = now;
                    camera->start([sender = peer.get()](const EncodedVideo& frame, bool keyframe) {
                        return sender->send_video(frame, keyframe);
                    });
                }
            } else {
                if (!question()) { begin_close(now, "live_question_send_failed"); return; }
                evidence.asked = true;
                if (evidence.mode == LiveMode::chat) log << "live-chat typed question submitted\n";
                else log << (camera ? "live-poc camera-withheld question sent backend=" : "live-poc typed status question sent backend=")
                         << live_backend_model(evidence.backend) << '\n';
            }
        }
        evaluate(now);
    }
    std::string simulator_answer, simulator_activation;
};

LivePoc::LivePoc(LiveBackend backend, std::string key, std::string tunnel, Time start, std::ostream& log,
                 LiveMode mode, std::string landmark, std::optional<LiveDirectConfig> direct)
    : impl_(std::make_unique<Impl>(backend, std::move(key), std::move(tunnel), start, log, mode, std::move(landmark), std::move(direct))) {}
LivePoc::LivePoc(std::string key, std::string tunnel, std::string question, Time start, Time deadline, std::ostream& log)
    : impl_(std::make_unique<Impl>(LiveBackend::luna, std::move(key), std::move(tunnel), start, log,
                                   LiveMode::chat, std::string{}, std::nullopt,
                                   std::move(question), deadline)) {}
LivePoc::~LivePoc() = default;
bool LivePoc::passed() const { return impl_->verified && impl_->evidence.finalized; }
void LivePoc::observe_video(EncodedVideo frame) {
    ++impl_->agent_video_frames;
    if (impl_->camera) impl_->camera->observe(std::move(frame));
}
bool LivePoc::tick(Time now, bool fresh, const std::string& activation) {
    auto& s = *impl_;
    if (s.finished) return false;
    try {
        const auto last_ready = s.camera ? s.camera->stats().last_ready : Time{};
        const bool camera_ready = !s.camera || (last_ready != Time{} && now - last_ready < live_poc::camera_freshness);
        const bool active = s.peer || s.simulator;
        if (s.direct_config && s.simulator && activation != s.simulator_activation) fresh = false;
        if (!s.evidence.closing && now >= s.deadline - finalize_window - release_window)
            s.begin_close(now, !active ? (fresh && !camera_ready ? "fresh_camera_unavailable" : "fresh_telemetry_unavailable") :
                s.evidence.completed ? "live_answer_unavailable" : "live_attempt_expired");
        else if (active && (!fresh || !camera_ready)) {
            const auto loss = fresh ? "camera_lost" : "telemetry_or_simulator_lost";
            if (!s.evidence.closing) s.begin_close(now, loss);
            else if (s.verified) {
                s.verified = false;
                s.reason = loss;
                s.evidence.begin_closing();
            }
        }
        if (s.evidence.closing) {
            if (s.simulator && s.verified) {
                s.simulator->tick(now);
                if (s.simulator->status().failure || s.agent_video_frames) {
                    s.verified = false;
                    s.reason = s.agent_video_frames ? "agent_received_direct_camera_frame" : s.simulator->status().failure;
                    s.evidence.begin_closing();
                }
            }
            s.drain();
            if (s.evidence.closed || now >= s.close_deadline || s.peer_failed || (s.sideband && s.sideband->failed())) return s.finish(now);
        } else if (fresh && camera_ready) {
            if (s.direct_config) {
                if (s.simulator_activation.empty()) s.simulator_activation = activation;
                if (!s.simulator_activation.empty()) s.run_direct(now, s.simulator_activation);
            } else s.run(now);
        }
    } catch (const std::exception&) {
        s.begin_close(now, "live_negotiation_or_transport_failed");
        return s.finish(now);
    }
    return true;
}
void LivePoc::stop(const char* reason) {
    auto& s = *impl_;
    if (s.finished) return;
    const auto now = std::chrono::steady_clock::now();
    if (s.verified) {
        s.verified = false;
        s.reason = reason;
        s.evidence.begin_closing();
    }
    const std::string_view cause(reason);
    const bool orderly_camera_close = s.evidence.mode == LiveMode::chat_video && !s.evidence.closing &&
        s.sideband && s.sideband->connected() && (cause == "operator_exit" || cause == "local_camera_check_finished");
    s.begin_close(now, reason, orderly_camera_close);
    // On operator or device exit there are no more hosting ticks. Give the
    // event transport a bounded opportunity to deliver close and capture final usage.
    if (s.sideband || (s.evidence.mode == LiveMode::chat && s.connected)) {
        const auto until = std::min(now + (s.evidence.mode == LiveMode::chat_video ? 2s : 500ms), s.close_deadline);
        while (!s.evidence.closed && !s.peer_failed && (!s.sideband || !s.sideband->failed()) &&
               std::chrono::steady_clock::now() < until) {
            s.drain();
            if (!s.evidence.closed) std::this_thread::sleep_for(10ms);
        }
    }
    s.finish(std::chrono::steady_clock::now());
}

namespace {
HarnessAnswer chat_answer(const live_poc::VehicleStatus& status, const std::string& scene, Time observed, Time deadline) {
    std::string text;
    if (!scene.empty()) text = "The camera shows " + scene + ". ";
    text += std::string(status.armed ? "The quad is armed. Flight mode is " : "The quad is disarmed. Flight mode is ") +
        status.mode + '.';
    const auto evidence = JsonValue().WithString("availability", "available").WithBool("armed", status.armed)
        .WithString("mode", status.mode.c_str()).View().WriteCompact();
    return {text, {{"get_status", "get_status", evidence.c_str(), observed}}, std::min(deadline, observed + 2500ms)};
}
}

HarnessAnswer run_live_chat_turn(const std::string& question, const std::string& key, const std::string& tunnel,
                                 Time deadline, const std::function<bool()>& fresh, std::ostream& log) {
    LivePoc live(key, tunnel, question, std::chrono::steady_clock::now(), deadline, log);
    while (fresh() && live.tick(std::chrono::steady_clock::now(), true)) std::this_thread::sleep_for(10ms);
    if (!fresh()) {
        live.stop("office_turn_unavailable");
        throw std::runtime_error("stale or unavailable current evidence");
    }
    const auto status = live.impl_->evidence.verified_backend_status();
    if (!live.passed() || !status) throw std::runtime_error("stale or unavailable current evidence");
    return chat_answer(*status, {}, std::chrono::steady_clock::now(), deadline);
}

struct LiveCameraChat::Impl {
    struct Turn {
        std::string question, activation;
        Time deadline;
        std::promise<std::optional<HarnessAnswer>> reply;
        std::atomic<bool> cancelled{false};
        Time sent{};
    };

    LiveDirectConfig direct;
    std::string key, tunnel, activation;
    std::ostream& log;
    std::unique_ptr<LivePoc> live;
    Time retry_at{}, report_at{};
    std::chrono::seconds backoff{1};
    std::uint64_t connection_number = 0, turn_number = 0;
    bool provider_content_stop = false;
    std::mutex mutex;
    std::shared_ptr<Turn> pending;

    Impl(LiveDirectConfig config, std::string api_key, std::string tunnel_id, std::ostream& diagnostics)
        : direct(std::move(config)), key(std::move(api_key)), tunnel(std::move(tunnel_id)), log(diagnostics) {}

    std::shared_ptr<Turn> current_turn() {
        std::lock_guard lock(mutex);
        return pending;
    }

    void settle(const std::shared_ptr<Turn>& turn, std::optional<HarnessAnswer> answer = {}) {
        if (!turn) return;
        std::lock_guard lock(mutex);
        if (pending != turn) return;
        pending.reset();
        turn->reply.set_value(std::move(answer));
    }

    void close(const char* reason) {
        if (live) live->stop(reason);
        live.reset();
    }

    void retry(Time now) {
        retry_at = now + backoff;
        backoff = std::min(10s, backoff * 2);
    }
};

LiveCameraChat::LiveCameraChat(LiveDirectConfig direct, std::string key, std::string tunnel, std::ostream& log)
    : impl_(std::make_unique<Impl>(std::move(direct), std::move(key), std::move(tunnel), log)) {}
LiveCameraChat::~LiveCameraChat() = default;

void LiveCameraChat::stop(const char* reason) {
    impl_->settle(impl_->current_turn());
    impl_->close(reason);
}

std::uint64_t LiveCameraChat::streaming_connection() const {
    const auto& live = impl_->live;
    return live && !live->impl_->evidence.closing && live->impl_->sender_reported_video != Time{} &&
        live->impl_->simulator->status().connected ? impl_->connection_number : 0;
}

void LiveCameraChat::tick(Time now, const std::string& activation) {
    auto& owner = *impl_;
    if (activation != owner.activation) {
        owner.close("camera_activation_changed");
        owner.activation = activation;
        owner.retry_at = {};
        owner.backoff = 1s;
        owner.provider_content_stop = false;
    }
    auto turn = owner.current_turn();
    if (turn && (turn->activation != activation || now >= turn->deadline || (turn->cancelled && turn->sent == Time{}))) {
        owner.settle(turn);
        if (turn->activation == activation && turn->sent != Time{}) {
            // A timed-out delegation can still be active. A new Live session
            // gives the next question a separate provider conversation.
            owner.close("office_turn_unavailable");
            owner.retry(now);
        }
        turn.reset();
    }
    if (activation.empty()) return;
    if (owner.provider_content_stop) {
        owner.settle(turn);
        return;
    }

    if (!owner.live) {
        if (now < owner.retry_at) return;
        owner.live = std::make_unique<LivePoc>(LiveBackend::luna, owner.key, owner.tunnel, now, owner.log,
            LiveMode::chat_video, std::string{}, owner.direct);
        ++owner.connection_number;
        owner.report_at = now;
    }
    if (!owner.live->tick(now, true, activation)) {
        const auto close_reason = owner.live->impl_->evidence.close_reason;
        owner.provider_content_stop = close_reason && std::string_view(close_reason) == "content";
        if (turn && turn->sent != Time{}) owner.settle(turn);
        owner.close("live_camera_ended");
        owner.retry(now);
        return;
    }
    auto& live = *owner.live->impl_;
    if (live.evidence.closing) {
        if (turn && turn->sent != Time{}) owner.settle(turn);
        return;
    }
    if (!streaming_connection()) return;
    owner.backoff = 1s;
    if (now >= owner.report_at) {
        const auto& stats = live.simulator->status();
        std::ostringstream line;
        line << "live-camera connection=" << owner.connection_number << " videoSent=" << live.sender_frames
             << " videoKeyframes=" << stats.keyframes << " agentVideoFrames=" << live.agent_video_frames
             << " iceRequests=" << stats.ice_requests << " iceResponses=" << stats.ice_responses
             << " iceReceived=" << stats.ice_received << '\n';
        owner.log << line.str();
        owner.report_at = now + 10s;
    }
    // Let Live accumulate current samples before the first explicitly requested response.
    if (!turn || now - live.sender_reported_video < 3s) return;
    if (live.evidence.completed) {
        const auto status = live.evidence.verified_backend_status();
        std::optional<HarnessAnswer> answer;
        if (status && !turn->cancelled)
            answer = chat_answer(*status, live.evidence.landmark_claim(), live.evidence.backend_completed, turn->deadline);
        std::ostringstream line;
        line << "live-chat outcome=" << (answer ? "pass" : "failed")
             << " reason=" << (answer ? "verified_chat_visual_status" : turn->cancelled ? "office_turn_cancelled" : "live_answer_mismatch")
             << " backend=gpt-6-luna connection=" << owner.connection_number
             << " delegated=" << live.evidence.delegated << " getStatus=" << live.evidence.tool_succeeded
             << " responsesComplete=1 backendStatusMatches=" << live.evidence.backend_status_matches()
             << " sceneReported=" << !live.evidence.landmark_claim().empty()
             << " media=direct agentVideoFrames=" << live.agent_video_frames
             << " elapsedMs=" << std::chrono::duration_cast<std::chrono::milliseconds>(now - turn->sent).count();
        if (live.evidence.input_tokens) line << " inputTokens=" << *live.evidence.input_tokens;
        if (live.evidence.output_tokens) line << " outputTokens=" << *live.evidence.output_tokens;
        owner.log << line.str() << '\n';
        live.evidence.set_camera_turn();
        owner.settle(turn, std::move(answer));
    } else if (turn->sent == Time{} && !turn->cancelled) {
        const auto event = "office_camera_" + std::to_string(++owner.turn_number);
        live.evidence.set_camera_turn(event);
        turn->sent = now;
        if (!live.typed_question(turn->question, event)) {
            owner.settle(turn);
            owner.close("live_camera_question_send_failed");
            owner.retry(now);
        }
    }
}

HarnessAnswer LiveCameraChat::turn(const std::string& text, const std::string& activation, Time deadline,
                                  const std::function<bool()>& fresh) {
    const auto unavailable = [] { return std::runtime_error("stale or unavailable current evidence"); };
    if (activation.empty() || !fresh()) throw unavailable();
    auto turn = std::make_shared<Impl::Turn>();
    turn->question = text;
    turn->activation = activation;
    turn->deadline = deadline;
    auto reply = turn->reply.get_future();
    {
        std::lock_guard lock(impl_->mutex);
        if (impl_->pending) throw std::runtime_error("camera turn already in progress");
        impl_->pending = turn;
    }
    try {
        while (fresh() && std::chrono::steady_clock::now() < deadline) {
            if (reply.wait_for(20ms) != std::future_status::ready) continue;
            auto answer = reply.get();
            if (answer && fresh()) return std::move(*answer);
            break;
        }
    } catch (...) {
        turn->cancelled = true;
        throw;
    }
    turn->cancelled = true;
    throw unavailable();
}
}
