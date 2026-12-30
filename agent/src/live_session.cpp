#include "agent/live_session.hpp"
#include "agent/live_direct.hpp"
#include "agent/discovery.hpp"
#include <mavlink/v2.0/common/mavlink.h>
#include <cctype>
#include "agent/conversation_answer.hpp"
#include "agent/json_input.hpp"
#include "agent/kvs.hpp"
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
using live_session::Exchange;
namespace {
constexpr std::size_t max_http_bytes = 128 * 1024;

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
        if (video && !live_session::accepts_h264(result.answer)) result.failure = "live_h264_not_negotiated";
        else result.failure.clear();
    }
    return result;
}
}

Exchange live_session::DirectProvider::exchange(const std::string& key, const std::string& body,
                                             std::atomic<bool>& cancel, std::chrono::milliseconds timeout) {
    return exchange_offer(key, body, cancel, timeout, true);
}

bool live_session::accepts_h264(const std::string& answer) {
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

// The device owns the only media peer. The agent owns HTTPS negotiation,
// the authenticated sideband and the media lifetime.
class LiveSession {
public:
    struct Event { Bytes bytes; Time arrived; };
    live_session::Evidence evidence;
    std::string key;
    Time started, close_deadline{};
    Queue<Event> events{128, 512 * 1024};
    std::atomic<bool> cancel_http{false};
    std::future<Exchange> http;
    LiveDirectConfig direct_config;
    std::unique_ptr<live_session::DirectSignaling> simulator;
    std::unique_ptr<live_session::Sideband> sideband;
    Time attach_at{};
    std::chrono::seconds attach_backoff{1};
    std::size_t dropped_events = 0;
    Time first_video{};
    Time answer_sent_at{}, sender_reported_video{}, last_sender_frame{};
    std::uint64_t sender_frames = 0, camera_event = 0;
    bool video_enabled = true;
    std::optional<bool> announced_video;
    // A reply may be waiting in the Office delivery queue when video stops.
    std::shared_ptr<const std::uint64_t> video_window;
    bool submitted = false, finished = false;

    LiveSession(LiveBackend backend, std::string api_key, Time start, LiveDirectConfig config)
        : evidence(backend), key(std::move(api_key)), started(start), direct_config(std::move(config)) {
        evidence.simulator_tools = direct_config.simulator;
        if (!direct_config.provider) direct_config.provider = std::make_shared<live_session::DirectProvider>();
    }
    ~LiveSession() { cancel_http = true; if (http.valid()) http.wait(); }

    bool send(const std::string& event) { return sideband && sideband->send(event); }
    bool typed_question(const std::string& question, const std::string& event_id) {
        const auto text = JsonValue().WithString("type", "input_text").WithString("text", question.c_str());
        Aws::Utils::Array<JsonValue> parts(1); parts[0] = text;
        const auto item = JsonValue().WithString("type", "message").WithString("role", "user").WithArray("content", std::move(parts));
        const auto event = JsonValue().WithString("type", "response.item.create").WithString("event_id", (event_id + "_input").c_str())
                                      .WithObject("item", item);
        const auto response = JsonValue().WithString("type", "response.create").WithString("event_id", event_id.c_str());
        return send(event.View().WriteCompact().c_str()) && send(response.View().WriteCompact().c_str());
    }

    void begin_close(Time now, const std::string&) {
        if (evidence.closing) return;
        cancel_http = true;
        evidence.begin_closing();
        if (simulator) simulator->stop();
        close_deadline = send(R"({"type":"session.close","event_id":"device_close"})") ? now + 2s : now;
    }
    bool finish() {
        sideband.reset();
        if (http.valid()) http.wait();
        finished = true;
        return false;
    }
    void drain() {
        const auto dropped = events.dropped();
        if (dropped != dropped_events) evidence.failure = "live_event_queue_overflow";
        dropped_events = dropped;
        for (unsigned count = 0; count < 128; ++count) {
            auto message = events.pop();
            if (!message) return;
            evidence.consume(std::string(message->bytes.begin(), message->bytes.end()), message->arrived);
            if (!evidence.passive_turn && evidence.delegated &&
                (evidence.first_delegation < first_video || sender_reported_video == Time{}))
                evidence.failure = "delegation_before_visual_input";
            if (evidence.completed && !evidence.closing) return;
        }
    }
    void submit(const std::string& offer) {
        const auto body = live_session::session_request(evidence.backend, offer, direct_config.https_mcp);
        direct_config.https_mcp.reset();
        http = std::async(std::launch::async, [this, body] {
            return direct_config.provider->exchange(key, body, cancel_http, 12s);
        });
        submitted = true;
    }

    void sideband_lost(Time now) {
        sideband.reset();
        announced_video.reset();
        if (evidence.failure.empty()) evidence.failure = "live_sideband_lost";
        attach_at = now + attach_backoff;
        attach_backoff = std::min(10s, attach_backoff * 2);

    }

    void update_camera(Time now, const live_session::SimulatorPeerStatus& status) {
        const auto start = video_enabled && status.connected && now - last_sender_frame < 3s ? status.video_start : 0;
        if (video_window && *video_window != start) {
            video_window.reset();
            sender_reported_video = {};
            announced_video.reset();
        }
        if (start && !video_window) {
            video_window = std::make_shared<const std::uint64_t>(start);
            sender_reported_video = now;
        }
        if (!status.connected || !evidence.started || !sideband || !sideband->connected() ||
            announced_video == bool(video_window)) return;
        const auto notice = JsonValue().WithString("type", "session.instructions.append")
            .WithString("event_id", ("camera_state_" + std::to_string(++camera_event)).c_str()).WithNull("delegation_id")
            .WithString("content", video_window ?
                "Video is available again. Only new frames can establish the current view. Stay silent." :
                "No current camera view. Treat every earlier frame as history. Stay silent.");
        if (send(notice.View().WriteCompact().c_str())) {
            announced_video = bool(video_window);

        } else sideband_lost(now);
    }

    void run_direct(Time now, const std::string& activation) {
        if (!simulator) simulator = std::make_unique<live_session::DirectSignaling>(direct_config, activation, now);
        simulator->tick(now, video_enabled);
        const auto& status = simulator->status();
        if (status.failure) { begin_close(now, status.failure); return; }
        if (!submitted && !status.offer.empty()) submit(status.offer);
        if (http.valid() && http.wait_for(0s) == std::future_status::ready) {
            auto result = http.get();
            if (!result.failure.empty()) { begin_close(now, result.failure); return; }
            evidence.session_id = std::move(result.id);
            simulator_answer = std::move(result.answer);
        }
        // The WebSocket is an attachment. Its loss never implies that the
        // simulator's WebRTC sender or the provider's session has ended.
        if (sideband && sideband->failed()) {
            sideband_lost(now);
        }
        if (!sideband && !evidence.session_id.empty() && (attach_at == Time{} || now >= attach_at)) {
            try {
                sideband = direct_config.provider->attach(evidence.session_id, key, [this](Bytes bytes) {
                    const auto size = bytes.size();
                    events.push({std::move(bytes), std::chrono::steady_clock::now()}, size);
                });
            } catch (const std::exception&) {
                sideband_lost(now);
            }
        }
        if (sideband && sideband->connected() && attach_at != Time{}) {

            attach_at = {};
            attach_backoff = 1s;
        }
        if (sideband && sideband->connected() && answer_sent_at == Time{}) {
            if (!simulator->answer(simulator_answer)) { begin_close(now, "simulator_answer_send_failed"); return; }
            simulator_answer.clear();
            answer_sent_at = now;
            // HTTP 201 already started the session. Attaching may replay the
            // startup event, but does not require the device to send one.
            evidence.started = true;
            first_video = now;
        }
        if (status.frames > sender_frames) {
            last_sender_frame = now;
            sender_frames = status.frames;
        }
        update_camera(now, status);
        drain();
        if (evidence.session_failed) begin_close(now, evidence.failure);
        else if (!status.connected && now - started >= 60s) begin_close(now, "device_peer_unavailable");
    }
    std::string simulator_answer;

    bool tick(Time now, const std::string& activation) {
        if (finished) return false;
        try {
            if (evidence.closing) {
                drain();
                if (evidence.closed || now >= close_deadline || (sideband && sideband->failed())) return finish();
            } else run_direct(now, activation);
        } catch (const std::exception&) {
            begin_close(now, "live_negotiation_or_transport_failed");
            return finish();
        }
        return true;
    }
    void stop(const char* reason) {
        if (finished) return;
        begin_close(std::chrono::steady_clock::now(), reason);
        while (!evidence.closed && sideband && !sideband->failed() &&
               std::chrono::steady_clock::now() < close_deadline) {
            drain();
            if (!evidence.closed) std::this_thread::sleep_for(10ms);
        }
        finish();
    }
};

namespace {
// Compare the independent autopilot heartbeat with the mode names in the
// pinned pymavlink Copter and Rover tables. Reserved modes cannot verify.
bool heartbeat_matches(const VehicleDiscovery& current, const live_session::VehicleStatus& status) {
    constexpr const char* copter[] = {
        "STABILIZE", "ACRO", "ALT_HOLD", "AUTO", "GUIDED", "LOITER", "RTL", "CIRCLE", "POSITION",
        "LAND", "OF_LOITER", "DRIFT", "", "SPORT", "FLIP", "AUTOTUNE", "POSHOLD", "BRAKE", "THROW",
        "AVOID_ADSB", "GUIDED_NOGPS", "SMART_RTL", "FLOWHOLD", "FOLLOW", "ZIGZAG", "SYSTEMID",
        "AUTOROTATE", "AUTO_RTL", "TURTLE", "RATE_ACRO"};
    constexpr const char* rover[] = {
        "MANUAL", "ACRO", "LEARNING", "STEERING", "HOLD", "LOITER", "FOLLOW", "SIMPLE", "DOCK",
        "CIRCLE", "AUTO", "RTL", "SMART_RTL", "", "", "GUIDED", "INITIALISING"};
    if (!current.available || current.armed != status.armed || !current.custom_mode ||
        current.autopilot != MAV_AUTOPILOT_ARDUPILOTMEGA) return false;
    const auto index = *current.custom_mode;
    auto mode = status.mode;
    for (auto& ch : mode) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    if (mode.empty()) return false;
    if (current.vehicle_type == MAV_TYPE_GROUND_ROVER) return index < std::size(rover) && mode == rover[index];
    return current.vehicle_type == MAV_TYPE_QUADROTOR && index < std::size(copter) && mode == copter[index];
}

ChatAnswer chat_answer(const live_session::VehicleStatus& status, const std::string& scene, Time observed, Time deadline, bool rover = false) {
    std::string text;
    if (!scene.empty()) text = "The camera shows " + scene + ". ";
    text += rover ? "The rover is " : "The quad is ";
    text += status.armed ? "armed. " : "disarmed. ";
    text += rover ? "Mode is " : "Flight mode is ";
    text += status.mode + '.';
    const auto evidence = JsonValue().WithString("availability", "available").WithBool("armed", status.armed)
        .WithString("mode", status.mode.c_str()).View().WriteCompact();
    return {text, {{"get_status", "get_status", evidence.c_str(), observed}}, std::min(deadline, observed + 2500ms)};
}
}

struct LiveCameraChat::Impl {
    struct Turn {
        std::string question, activation;
        std::uint64_t number = 0;
        Time deadline;
        std::promise<std::optional<ChatAnswer>> reply;
        std::atomic<bool> cancelled{false};
        Time update_sent{}, sent{};
        bool passive = false, probe = false, model_rejected = false;
        LiveBackend backend = LiveBackend::astra;
        std::weak_ptr<const std::uint64_t> video_window;
    };

    LiveDirectConfig direct;
    std::string key, activation;
    std::ostream& log;
    LiveBackend backend;
    std::unique_ptr<LiveSession> live;
    Time retry_at{};
    std::chrono::seconds backoff{1};
    std::uint64_t connection_number = 0, turn_number = 0, completed_turn = 0;
    bool provider_content_stop = false;
    std::atomic<bool> visual_ready{false};
    std::mutex mutex;
    std::shared_ptr<Turn> pending;
    LiveChatStatus snapshot;
    // The media owner alone drives qualification. Only a snapshot crosses
    // threads. A failed check is latched until the next dependency recovery.
    std::int64_t verified_at = 0;
    bool proof_failed = false, mcp_failed = false;

    void invalidate() {
        verified_at = 0;
        proof_failed = mcp_failed = false;
    }

    Impl(LiveDirectConfig config, std::string api_key, std::ostream& diagnostics, LiveBackend model)
        : direct(std::move(config)), key(std::move(api_key)), log(diagnostics), backend(model) {}

    std::shared_ptr<Turn> current_turn() {
        std::lock_guard lock(mutex);
        return pending;
    }

    void settle(const std::shared_ptr<Turn>& turn, std::optional<ChatAnswer> answer = {}) {
        if (!turn) return;
        std::lock_guard lock(mutex);
        if (pending != turn) return;
        pending.reset();
        const auto* evidence = live ? &live->evidence : nullptr;
        if (turn->probe) {
            proof_failed = !answer;
            mcp_failed = proof_failed && evidence && (evidence->mcp_error ||
                evidence->failure == "mcp_discovery_failed" || evidence->failure == "unexpected_mcp_tools" ||
                (evidence->provider_area && std::string_view(evidence->provider_area) == "mcp"));
            verified_at = answer ? std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count() : 0;
            log << "live-chat verification=" << (answer ? "passed" : "failed")
                << " connection=" << connection_number << " backend=" << live_backend_model(backend) << '\n';
            return;
        }
        snapshot.turn = turn->number;
        snapshot.last_turn = std::chrono::steady_clock::now();
        snapshot.last_model = turn->backend;
        snapshot.outcome = answer ? "succeeded" : turn->model_rejected ? "model_rejected" :
            evidence && evidence->mcp_error ? "tool_failed" :
            evidence && evidence->completed ? "unverified" :
            evidence && evidence->delegated ? "failed" : "interrupted";
        turn->reply.set_value(std::move(answer));
    }

    void fail_turn(const std::shared_ptr<Turn>& turn, const std::string& reason) {
        completed_turn = 0;
        if (turn) {
            if (live) {
                const auto& evidence = live->evidence;
                turn->model_rejected = turn->sent == Time{} && (reason == "live_model_update_invalid" ||
                    (evidence.provider_area && std::string_view(evidence.provider_area) == "model"));
                // A failed individual tool or answer isn't a lost service.
                // A rejected dispatch or missing catalog requires a new proof.
                if (!turn->probe && (turn->model_rejected || (evidence.provider_error && !evidence.mcp_error) ||
                    reason == "live_provider_error" || reason == "responses_configuration_failed" ||
                    reason == "mcp_discovery_failed" || reason == "unexpected_mcp_tools" ||
                    reason == "live_tool_update_invalid" || reason == "live_model_mismatch" ||
                    reason == "live_tool_update_send_failed" || reason == "live_camera_question_send_failed"))
                    invalidate();
            }
            log << "live-chat turn failed reason=" << reason << '\n';
            settle(turn);
        }
        if (live && !live->evidence.closing) live->evidence.set_camera_turn();
    }

    void close(const char* reason) {
        visual_ready = false;
        invalidate();
        if (live) live->stop(reason);
        live.reset();
    }

    void retry(Time now) {
        retry_at = now + backoff;
        backoff = std::min(10s, backoff * 2);
    }
};

LiveCameraChat::LiveCameraChat(LiveDirectConfig direct, std::string key, std::ostream& log, LiveBackend backend)
    : impl_(std::make_unique<Impl>(std::move(direct), std::move(key), log, backend)) {}
LiveCameraChat::~LiveCameraChat() = default;
void LiveCameraChat::install_key(std::string key) {
    // The hosting thread pins the first grant for the life of this assignment.
    if (impl_->key.empty() && live_session::valid_api_key(key)) impl_->key = std::move(key);
}
std::uint64_t LiveCameraChat::active_turn() const {
    const auto turn = impl_->current_turn();
    return impl_->direct.simulator && turn && !turn->passive && !turn->cancelled && turn->sent != Time{} && std::chrono::steady_clock::now() < turn->deadline
        ? turn->number : 0;
}
std::uint64_t LiveCameraChat::completed_turn() const { return impl_->completed_turn; }

std::string live_session_activation(const std::optional<std::pair<Lifecycle, Time>>& state, Time now) {
    if (!state || now < state->second || now - state->second >= 15s || !state->first.born ||
        (state->first.redcon != 1 && state->first.redcon != 2) || now >= state->first.expires_at) return {};
    return state->first.agent_activation;
}

std::string live_camera_activation(const std::optional<std::pair<Lifecycle, Time>>& state, Time now) {
    return state && state->first.redcon == 1 ? live_session_activation(state, now) : std::string{};
}

void LiveCameraChat::stop(const char* reason) {
    impl_->settle(impl_->current_turn());
    impl_->completed_turn = 0;
    impl_->close(reason);
    std::lock_guard lock(impl_->mutex);
    impl_->snapshot = {};
}

std::uint64_t LiveCameraChat::streaming_connection() const {
    const auto& live = impl_->live;
    return live && !live->evidence.closing && live->sender_reported_video != Time{} &&
        live->simulator->status().connected ? impl_->connection_number : 0;
}

LiveChatStatus LiveCameraChat::status() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->snapshot;
}

void LiveCameraChat::tick(Time now, const std::string& activation, MicrovmMcpRef https_mcp, bool tools_available,
                          bool video_enabled, const VehicleDiscovery* heartbeat, bool service_ready) {
    const bool replaced = activation != impl_->activation;
    const bool tools = tools_available && https_mcp;
    const bool checking = impl_->direct.verify_chat;
    const bool healthy = !checking || (service_ready && https_mcp && heartbeat && heartbeat->available &&
        heartbeat->vehicle_type == (impl_->direct.simulator ? MAV_TYPE_QUADROTOR : MAV_TYPE_GROUND_ROVER) &&
        heartbeat->autopilot == MAV_AUTOPILOT_ARDUPILOTMEGA &&
        now >= heartbeat->heartbeat_received && now - heartbeat->heartbeat_received < 2500ms);
    advance(now, activation, std::move(https_mcp), tools_available && healthy, video_enabled, heartbeat);
    // Sample after every tick, including early exits during recovery. The chat
    // worker must never dereference a peer owned by the media thread.
    std::lock_guard lock(impl_->mutex);
    auto& snapshot = impl_->snapshot;
    if (replaced || activation.empty()) snapshot = {};
    if (activation.empty()) return;
    const auto* live = impl_->live.get();
    snapshot.sampled = now;
    snapshot.mcp = tools;
    snapshot.unavailable = impl_->provider_content_stop;
    snapshot.session = live && !live->evidence.closing && live->evidence.started &&
        live->simulator && live->simulator->status().connected;
    snapshot.sideband = snapshot.session && live->sideband && live->sideband->connected();
    if (checking) {
        const bool available = healthy && tools && snapshot.sideband;
        if (!available) impl_->invalidate();
        if (available && !impl_->verified_at && !impl_->proof_failed && !impl_->pending) {
            // Use the ordinary serialized dispatch and evidence path. A probe
            // never needs a viewer, simulator permissions or a response sink.
            auto probe = std::make_shared<Impl::Turn>();
            probe->number = ++impl_->turn_number;
            probe->probe = probe->passive = true;
            probe->question = "Call get_status exactly once. Is the vehicle armed and what is its current mode?";
            probe->activation = activation;
            probe->backend = impl_->backend;
            probe->deadline = now + 60s;
            impl_->pending = std::move(probe);
        }
        snapshot.verified_at = impl_->verified_at;
        snapshot.proof_failed = impl_->proof_failed;
        snapshot.mcp_failed = impl_->mcp_failed;
        snapshot.unavailable = snapshot.unavailable || !snapshot.verified_at;
    }
    snapshot.video = !video_enabled ? "paused" :
        !snapshot.session || live->last_sender_frame == Time{} || now - live->last_sender_frame >= 3s ? "waiting" :
        !live->video_window ? "sending" : impl_->visual_ready ? "ready" : "sampling";
}

void LiveCameraChat::advance(Time now, const std::string& activation, MicrovmMcpRef https_mcp, bool tools_available,
                             bool video_enabled, const VehicleDiscovery* heartbeat) {
    auto& owner = *impl_;
    auto turn = owner.current_turn();
    if (activation != owner.activation) {
        if (turn && turn->activation != activation) {
            owner.fail_turn(turn, "camera_activation_changed");
            turn.reset();
        }
        owner.close("camera_activation_changed");
        owner.completed_turn = 0;
        owner.activation = activation;
        owner.retry_at = {};
        owner.backoff = 1s;
        owner.provider_content_stop = false;
    }
    // Tool availability gates dispatch. Only the activation owns the camera.
    const bool ready = tools_available && https_mcp;
    const bool grant_changed = owner.direct.https_mcp != https_mcp;
    owner.direct.https_mcp = std::move(https_mcp);
    if (turn && (turn->activation != activation || now >= turn->deadline || turn->cancelled || !ready ||
                 grant_changed)) {
        owner.fail_turn(turn, !ready || grant_changed ? "live_tools_unavailable" :
                        now >= turn->deadline ? "office_turn_timeout" : "office_turn_cancelled");
        turn.reset();
    }
    if (grant_changed || !ready) owner.invalidate();
    if (activation.empty()) return;
    if (owner.provider_content_stop) {
        owner.settle(turn);
        return;
    }

    if (!owner.live) {
        if (!ready || owner.key.empty() || (owner.retry_at != Time{} && now < owner.retry_at)) return;
        owner.live = std::make_unique<LiveSession>(owner.backend, owner.key, now, owner.direct);
        ++owner.connection_number;
    }
    owner.live->video_enabled = video_enabled;
    if (!owner.live->tick(now, activation)) {
        const auto close_reason = owner.live->evidence.close_reason;
        owner.provider_content_stop = close_reason && std::string_view(close_reason) == "content";
        if (turn) owner.settle(turn);
        owner.completed_turn = 0;
        owner.close("live_camera_ended");
        owner.retry(now);
        return;
    }
    auto& live = *owner.live;
    const bool current_view = streaming_connection() && now - live.sender_reported_video >= 3s;
    owner.visual_ready = current_view;
    if (live.evidence.closing) {
        live.video_window.reset();
        if (turn) owner.settle(turn);
        owner.completed_turn = 0;
        return;
    }
    if (turn && (!live.simulator || !live.simulator->status().connected ||
            !live.sideband || !live.sideband->connected())) {
        owner.fail_turn(turn, "live_dependency_unavailable");
        return;
    }
    if (!live.evidence.failure.empty()) {
        owner.fail_turn(turn, live.evidence.failure);
        return;
    }
    if (turn && turn->update_sent != Time{} && !turn->passive && turn->video_window.expired()) {
        owner.fail_turn(turn, "camera_evidence_lost");
        return;
    }
    if (!streaming_connection() && !(live.evidence.started && live.simulator &&
                                     live.simulator->status().connected)) return;
    owner.backoff = 1s;
    // Let Live accumulate current samples before the first explicitly requested response.
    if (!turn || !live.sideband || !live.sideband->connected()) return;
    if (live.evidence.completed) {
        const auto status = live.evidence.verified_backend_status();
        std::optional<ChatAnswer> answer;
        const auto& results = live.evidence.simulator_results;
        if (!results.empty() && owner.direct.https_mcp && !turn->cancelled && live.evidence.failure.empty()) {
            const auto observed = live.evidence.backend_completed;
            ChatAnswer response{"", {}, std::min(turn->deadline, observed + 2500ms)};
            for (const auto& [name, text] : results) {
                if (!response.text.empty()) response.text += '\n';
                response.text += name + " — " + text;
                response.evidence.push_back({"mcp-" + std::to_string(response.evidence.size() + 1), name,
                    R"({"availability":"available"})", observed});
            }
            if (response.text.size() <= 4096) answer = std::move(response);
        } else if (status && !turn->cancelled) {
            const auto observed = live.evidence.status_received();
            if (now < observed + 2500ms) {
                answer = chat_answer(*status, live.evidence.landmark_claim(), observed, turn->deadline,
                    heartbeat && heartbeat->vehicle_type == MAV_TYPE_GROUND_ROVER);
                if (turn->passive) answer->text.insert(0, "Camera unavailable. ");
            }
        }
        if (answer) {
            answer->recheck = [passive = turn->passive, window = turn->video_window,
                               verified = results.empty() ? status : std::nullopt](const VehicleDiscovery& current) {
                return (passive || !window.expired()) && (!verified || heartbeat_matches(current, *verified));
            };
            if (!heartbeat || !answer->recheck(*heartbeat)) answer.reset();
        }
        if (turn->probe && (!status || !results.empty() || !live.evidence.delegated)) answer.reset();
        owner.completed_turn = answer && !turn->probe ? turn->number : 0;
        owner.settle(turn, std::move(answer));
        live.evidence.set_camera_turn();
    } else if (turn->sent == Time{} && !turn->cancelled) {
        const auto event = "office_camera_" + std::to_string(turn->number);
        if (turn->update_sent == Time{}) {
            // Pin the catalog and evidence path before the update goes out.
            // A passive question can never turn into a command on recovery.
            turn->passive = turn->passive || !current_view;
            turn->video_window = live.video_window;
            live.evidence.set_camera_turn(event, true, turn->passive);
            live.evidence.verify_model_update = true;
            turn->update_sent = now;
            if (!live.send(live.evidence.tools_update(owner.direct.https_mcp, turn->number, turn->question)))
                owner.fail_turn(turn, "live_tool_update_send_failed");
            return;
        }
        // Until this session acknowledges this turn's headers there is
        // no response.create and active_turn() cannot open the bridge.
        if (!live.evidence.tools_updated) return;
        live.evidence.asked = true;
        turn->sent = std::chrono::steady_clock::now();
        if (!live.typed_question(turn->question, event))
            owner.fail_turn(turn, "live_camera_question_send_failed");
    }
}

ChatAnswer LiveCameraChat::turn(const std::string& text, const std::string& activation, Time deadline,
                                  const std::function<bool()>& fresh, LiveTurnOptions options) {
    const auto unavailable = [] { return std::runtime_error("stale or unavailable current evidence"); };
    if (activation.empty() || !fresh()) throw unavailable();
    auto turn = std::make_shared<Impl::Turn>();
    turn->question = text;
    turn->activation = activation;
    turn->deadline = deadline;
    turn->backend = impl_->backend;
    turn->passive = (options.telemetry_only || !impl_->visual_ready);
    auto reply = turn->reply.get_future();
    {
        std::lock_guard lock(impl_->mutex);
        if (impl_->direct.verify_chat && (!impl_->snapshot.verified_at || impl_->snapshot.unavailable)) throw unavailable();
        if (impl_->pending) throw std::runtime_error("camera turn already in progress");
        turn->number = ++impl_->turn_number;
        impl_->pending = turn;
    }
    try {
        while (fresh() && std::chrono::steady_clock::now() < deadline) {
            if (reply.wait_for(20ms) != std::future_status::ready) continue;
            auto answer = reply.get();
            if (turn->model_rejected) throw std::runtime_error("live model update rejected");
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
