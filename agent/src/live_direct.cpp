#include "agent/live_direct.hpp"
#include "agent/json_input.hpp"
#include "live_signaling.hpp"

#include <aws/core/utils/json/JsonSerializer.h>
#include <libwebsockets.h>
#include <openssl/rand.h>

#include <algorithm>
#include <stdexcept>

namespace txing::agent::live_poc {
namespace {
using namespace std::chrono_literals;
using Aws::Utils::Json::JsonValue;
using Aws::Utils::Json::JsonView;
namespace protocol = txing::live_signaling;

std::string attempt_id() {
    unsigned char bytes[16];
    if (RAND_bytes(bytes, sizeof(bytes)) != 1) throw std::runtime_error("direct signaling randomness unavailable");
    constexpr char digits[] = "0123456789abcdef";
    std::string id;
    for (auto byte : bytes) { id += digits[byte >> 4]; id += digits[byte & 15]; }
    return id;
}

JsonView member(JsonView json, const char* field) {
    return json.IsObject() && json.ValueExists(field) ? json.GetObject(field) : JsonView{};
}

std::string string(JsonView json, const char* field) {
    const auto value = member(json, field);
    return value.IsString() ? value.AsString().c_str() : "";
}

std::string ice_kind(const std::string& kind) {
    return kind == "host" || kind == "srflx" || kind == "prflx" || kind == "relay" ? kind : "unknown";
}
}

DirectSignaling::DirectSignaling(LiveDirectConfig config, std::string activation, bool withhold, Time now, bool continuous)
    : activation_(std::move(activation)), attempt_(attempt_id()), withhold_(withhold), continuous_(continuous), started_(now) {
    if (!protocol::valid_token(activation_) || !config.factory) throw std::invalid_argument("invalid simulator activation");
    channel_ = config.factory();
    config.signaling.label = protocol::label;
    config.signaling.max_data_bytes = protocol::message_limit;
    config.signaling.max_data_send_bytes = protocol::message_limit;
    TransportEvents events;
    events.data = [this](Bytes bytes, bool binary) {
        if (binary) { unexpected_binary_ = true; return; }
        const auto size = bytes.size();
        messages_.push(std::move(bytes), size);
    };
    channel_->start(config.signaling, std::move(events));
}

DirectSignaling::~DirectSignaling() { stop(); }

bool DirectSignaling::send(const char* type, const std::string& sdp) {
    auto packet = JsonValue().WithString("type", type).WithString("activation", activation_.c_str())
        .WithString("attempt", attempt_.c_str());
    if (!requested_) {
        packet.WithBool("withhold", withhold_);
        if (continuous_) packet.WithBool("continuous", true);
    }
    if (!sdp.empty()) packet.WithString("sdp", sdp.c_str());
    const auto text = packet.View().WriteCompact();
    return channel_->send(Bytes(text.begin(), text.end()), false);
}

bool DirectSignaling::consume(const Bytes& bytes) {
    const std::string raw(bytes.begin(), bytes.end());
    if (json_contains_nul(raw)) return false;
    const JsonValue event(raw.c_str());
    if (!event.WasParseSuccessful() || !event.View().IsObject()) return false;
    const auto json = event.View();
    if (string(json, "type") != "status" || string(json, "attempt") != attempt_ || string(json, "activation") != activation_)
        return false;
    const auto reason = string(json, "reason");
    if (reason == "simulator_camera_lost") status_.failure = "simulator_camera_lost";
    else if (reason == "simulator_signaling_lease_expired") status_.failure = "simulator_signaling_lease_expired";
    else if (!reason.empty()) status_.failure = "simulator_live_media_failed";
    const auto connected = member(json, "connected");
    const auto frames = member(json, "videoSent"), keyframes = member(json, "videoKeyframes");
    if (!connected.IsBool() || !frames.IsIntegerType() || frames.AsInt64() < 0 || !keyframes.IsIntegerType() ||
        keyframes.AsInt64() < 0 || keyframes.AsInt64() > frames.AsInt64()) return false;
    if (static_cast<std::uint64_t>(frames.AsInt64()) < status_.frames ||
        static_cast<std::uint64_t>(keyframes.AsInt64()) < status_.keyframes || (withhold_ && frames.AsInt64())) return false;
    status_.connected = connected.AsBool();
    status_.frames = frames.AsInt64();
    status_.keyframes = keyframes.AsInt64();
    const auto requests = member(json, "iceRequests"), responses = member(json, "iceResponses"), received = member(json, "iceReceived");
    if (requests.IsIntegerType() && responses.IsIntegerType() && received.IsIntegerType()) {
        status_.ice_requests = requests.AsInt64();
        status_.ice_responses = responses.AsInt64();
        status_.ice_received = received.AsInt64();
    }
    status_.local_ice = ice_kind(string(json, "localIce"));
    status_.remote_ice = ice_kind(string(json, "remoteIce"));
    const auto offer = string(json, "offer");
    if (!offer.empty()) {
        if (offer.size() >= protocol::sdp_limit || offer.find("\nm=video ") == std::string::npos ||
            offer.find("a=candidate:") == std::string::npos || (!status_.offer.empty() && offer != status_.offer)) return false;
        status_.offer = offer;
    }
    return true;
}

void DirectSignaling::tick(Time now) {
    if (status_.failure) return;
    if (unexpected_binary_ || messages_.dropped()) { status_.failure = "invalid_simulator_signaling"; return; }
    for (unsigned count = 0; count < 16; ++count) {
        auto reply = messages_.pop();
        if (!reply) break;
        if (!consume(*reply)) { status_.failure = "invalid_simulator_signaling"; return; }
        last_status_ = now;
        if (status_.failure) return;
    }
    const auto state = channel_->state();
    if (state == Connection::failed || state == Connection::stopped ||
        (last_status_ != Time{} && now - last_status_ >= protocol::lease)) {
        status_.failure = "simulator_signaling_lost";
        return;
    }
    if (last_status_ == Time{} && now - started_ >= 25s) { status_.failure = "simulator_signaling_unavailable"; return; }
    if (state == Connection::connected && now >= next_poll_) {
        if (!send(requested_ ? "poll" : "start")) { status_.failure = "simulator_signaling_send_failed"; return; }
        requested_ = true;
        next_poll_ = now + 250ms;
    }
}

bool DirectSignaling::answer(const std::string& sdp) {
    return !status_.failure && !sdp.empty() && sdp.size() < protocol::sdp_limit && send("answer", sdp);
}

void DirectSignaling::stop() {
    if (requested_ && channel_->state() == Connection::connected) {
        try { send("stop"); } catch (...) {}
    }
    disconnect();
}

void DirectSignaling::disconnect() {
    requested_ = false;
    channel_->stop();
}

struct LiveSideband::Impl {
    Impl(std::string id, std::string key, Event on_event)
        : session(std::move(id)), authorization("Bearer " + key), event(std::move(on_event)) {
        if (!protocol::valid_token(session)) throw std::invalid_argument("invalid Live session ID");
        worker = std::thread([this] { run(); });
    }
    ~Impl() { stopping = true; worker.join(); }

    const std::string session, authorization;
    const Event event;
    Queue<std::string> outgoing{16, 64 * 1024};
    std::atomic<bool> stopping{false}, attached{false}, bad{false}, wants_write{false};
    lws* socket = nullptr;
    std::string incoming;
    std::deque<std::string> seen;
    std::thread worker;

    void receive(lws* wsi, void* data, std::size_t size) {
        if (lws_frame_is_binary(wsi) || size > 128 * 1024 - incoming.size()) throw std::runtime_error("invalid sideband message");
        incoming.append(static_cast<const char*>(data), size);
        if (!lws_is_final_fragment(wsi) || lws_remaining_packet_payload(wsi)) return;
        const JsonValue message(json_contains_nul(incoming) ? "" : incoming.c_str());
        if (!message.WasParseSuccessful() || !message.View().IsObject()) throw std::runtime_error("invalid sideband event");
        const auto type = string(message.View(), "type");
        // The sideband also reflects audio. Keep only the events used for
        // lifecycle, delegation and verification and never log their payloads.
        if (type == "session.started" || type == "session.closed" || type == "session.output_transcript.delta" ||
            type == "session.commentary.appended" || type == "session.delegation.created" || type == "response.event" ||
            type == "error" || type == "transport.failed") {
            auto id = string(message.View(), "event_id");
            if (id.size() > 256) throw std::runtime_error("invalid sideband event ID");
            if (id.empty() || std::find(seen.begin(), seen.end(), id) == seen.end()) {
                if (!id.empty()) {
                    if (seen.size() >= 256) seen.pop_front();
                    seen.push_back(std::move(id));
                }
                event(Bytes(incoming.begin(), incoming.end()));
            }
        }
        incoming.clear();
    }

    static int callback(lws* wsi, lws_callback_reasons reason, void*, void* data, std::size_t size) noexcept {
        if (!wsi) return 0;
        auto* owner = static_cast<Impl*>(lws_context_user(lws_get_context(wsi)));
        if (!owner) return 0;
        auto& self = *owner;
        try {
            switch (reason) {
                case LWS_CALLBACK_CLIENT_APPEND_HANDSHAKE_HEADER: {
                    auto** cursor = static_cast<unsigned char**>(data);
                    return lws_add_http_header_by_name(wsi, reinterpret_cast<const unsigned char*>("authorization:"),
                        reinterpret_cast<const unsigned char*>(self.authorization.data()), self.authorization.size(), cursor, *cursor + size);
                }
                case LWS_CALLBACK_CLIENT_ESTABLISHED:
                    self.socket = wsi; self.attached = true; return 0;
                case LWS_CALLBACK_CLIENT_RECEIVE:
                    self.receive(wsi, data, size); return 0;
                case LWS_CALLBACK_CLIENT_WRITEABLE:
                    if (auto message = self.outgoing.pop()) {
                        std::vector<unsigned char> buffer(LWS_PRE + message->size());
                        std::copy(message->begin(), message->end(), buffer.begin() + LWS_PRE);
                        if (lws_write(wsi, buffer.data() + LWS_PRE, message->size(), LWS_WRITE_TEXT) != static_cast<int>(message->size()))
                            throw std::runtime_error("sideband send failed");
                        lws_callback_on_writable(wsi);
                    }
                    return 0;
                case LWS_CALLBACK_CLIENT_CONNECTION_ERROR:
                case LWS_CALLBACK_CLIENT_CLOSED:
                    self.socket = nullptr; self.attached = false; self.bad = true; return 0;
                default: return 0;
            }
        } catch (...) { self.bad = true; return -1; }
    }

    void run() noexcept {
        try {
            static const lws_protocols protocols[] = {{"txing.live.sideband", callback, 0, 8192, 0, nullptr, 0}, LWS_PROTOCOL_LIST_TERM};
            lws_context_creation_info info{};
            info.port = CONTEXT_PORT_NO_LISTEN;
            info.protocols = protocols;
            info.options = LWS_SERVER_OPTION_DO_SSL_GLOBAL_INIT;
            info.user = this;
            const auto context = std::unique_ptr<lws_context, decltype(&lws_context_destroy)>(lws_create_context(&info), lws_context_destroy);
            if (!context) { bad = true; return; }
            const auto path = "/v1/live/sessions/" + session + "/attach";
            lws_client_connect_info connect{};
            connect.context = context.get();
            connect.address = connect.host = "api.openai.com";
            connect.port = 443;
            connect.path = path.c_str();
            connect.ssl_connection = LCCSCF_USE_SSL;
            connect.local_protocol_name = protocols[0].name;
            if (!lws_client_connect_via_info(&connect)) { bad = true; return; }
            const auto start = std::chrono::steady_clock::now();
            while (!stopping && !bad) {
                if (!attached && std::chrono::steady_clock::now() - start > 5s) { bad = true; break; }
                if (socket && wants_write.exchange(false)) lws_callback_on_writable(socket);
                // Wake libwebsockets even on releases where service ignores its timeout.
                lws_cancel_service(context.get());
                if (lws_service(context.get(), 0) < 0) { bad = true; break; }
                std::this_thread::sleep_for(5ms);
            }
        } catch (...) { bad = true; }
    }
};

LiveSideband::LiveSideband(std::string session_id, std::string key, Event on_event)
    : impl_(std::make_unique<Impl>(std::move(session_id), std::move(key), std::move(on_event))) {}
LiveSideband::~LiveSideband() = default;
bool LiveSideband::connected() const { return impl_->attached && !impl_->bad; }
bool LiveSideband::failed() const { return impl_->bad; }
bool LiveSideband::send(std::string message) {
    if (!connected()) return false;
    const auto size = message.size();
    if (!impl_->outgoing.push(std::move(message), size) || impl_->outgoing.dropped()) { impl_->bad = true; return false; }
    impl_->wants_write = true;
    return true;
}
}
