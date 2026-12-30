#include "agent/kvs.hpp"
#include "agent/conversation_answer.hpp"
#include "agent/discovery.hpp"
#include "agent/json_input.hpp"

#include <aws/core/utils/json/JsonSerializer.h>
#include <algorithm>
#include <cstring>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string_view>
#include <openssl/rand.h>
#ifdef TXING_AGENT_TESTING
#include <mavlink/v2.0/common/mavlink.h>
#endif

namespace txing::agent {
namespace {
using namespace std::chrono_literals;
using Aws::Utils::Json::JsonValue;
constexpr std::size_t max_viewers = 4;
constexpr std::size_t max_events = 256;
constexpr std::size_t max_frame = 16 * 1024;
constexpr std::size_t max_text = 4 * 1024;
constexpr auto setup_timeout = 25s;

// Exceptions may contain provider or device data. Compare against fixed
// internal messages and log only the corresponding fixed category.
const char* turn_failure_category(const std::exception& error) noexcept {
    const std::string_view reason(error.what());
    if (reason == "live model update rejected") return "model_rejected";
    if (reason == "invalid chat completion" || reason == "invalid chat answer" ||
        reason == "invalid or incomplete chat stream") return "format";
    if (reason == "missing current evidence") return "evidence_missing";
    if (reason == "invalid evidence reference" || reason == "invalid current evidence reference") return "evidence_reference";
    if (reason == "unknown evidence reference") return "evidence_unknown";
    if (reason == "duplicate evidence reference") return "evidence_duplicate";
    if (reason == "malformed evidence") return "evidence_malformed";
    if (reason == "stale or unavailable current evidence") return "evidence_current_unavailable";
    if (reason == "stale evidence" || reason == "stale heartbeat evidence") return "evidence_expired";
    if (reason == "telemetry changed during turn") return "evidence_changed";
    if (reason == "chat invocation failed" || reason == "chat configuration unavailable" ||
        reason == "chat unavailable") return "provider";
    if (reason == "chat turn cancelled" || reason == "turn cancelled") return "cancelled";
    return "other";
}

const char* turn_failure_code(const std::exception& error) noexcept {
    const std::string_view category(turn_failure_category(error));
    if (category == "model_rejected") return "model_rejected";
    if (category == "format") return "reply_invalid";
    if (category.substr(0, 9) == "evidence_") return "evidence_unavailable";
    if (category == "provider") return "provider_unavailable";
    if (category == "cancelled") return "turn_unavailable";
    return "turn_failed";
}

std::int64_t wall_seconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

template<std::size_t Size>
void copy(char (&target)[Size], const std::string& value) {
    if (value.size() >= Size) throw std::invalid_argument("conversation signaling field is too long");
    std::memcpy(target, value.c_str(), value.size() + 1);
}
}

struct ConversationMaster::Impl {
    enum class Kind { offer, remote_ice, local_ice, open, close, data, turn_complete };
    struct Event {
        Kind kind;
        std::string id;
        std::string payload;
        std::uint64_t generation = 0;
        std::int64_t turn_id = 0;
    };
    struct TurnContext {
        std::atomic<bool> cancelled{false};
        std::thread worker;
        bool pending = false;
        std::int64_t turn_id = 0;
        std::uint64_t identity_generation = 0;
        Time evidence_expires = Time::max();
        std::function<bool(const VehicleDiscovery&)> recheck;
        ~TurnContext() { cancelled = true; if (worker.joinable()) worker.join(); }
    };
    struct Viewer {
        Time expires;
        std::vector<std::string> candidates;
        std::uint64_t generation = 0;
        std::unique_ptr<Peer> peer;
        std::optional<ConversationOperator> identity;
        std::int64_t latest_turn = 0;
        std::int64_t latest_parameter_request = 0;
        std::uint64_t parameter_grant = 0;
        bool parameter_feature = false;
        bool telemetry_feature = false;
        bool live_feature = false;
        Time next_status{};
        Aws::String previous_status;
        std::int64_t status_sequence = 0;
        std::string parameter_status;
        std::unique_ptr<TurnContext> turn;
        bool closing = false;
    };

    Impl(TransportConfig config, const std::string& thing, const std::string& run,
         std::shared_ptr<Aws::Auth::AWSCredentialsProvider> provider, Verify authorized, Verify verify_assignment,
         PrepareAuthentication prepare_authentication, ParameterGrant parameter_grants = {}, Chat chat = {},
         bool start_worker = true)
        : config(std::move(config)), credentials(std::move(provider)), authorized(std::move(authorized)),
          verify_assignment(std::move(verify_assignment)), prepare_authentication(std::move(prepare_authentication)),
          parameter_grants(std::move(parameter_grants)), chat(std::move(chat)) {
        this->config.max_data_bytes = max_frame;
        JsonValue message;
        message.WithString("type", "hello").WithString("thingId", thing.c_str()).WithString("runId", run.c_str());
        const auto json = message.View().WriteCompact();
        hello.assign(json.begin(), json.end());
        if (start_worker) worker = std::thread([this] { run_worker(); });
    }

    ~Impl() {
        stop();
        if (worker.joinable()) worker.join();
    }

    void stop() noexcept {
        stopping = true;
        wake.notify_all();
    }

    static Impl& self(UINT64 data) { return *reinterpret_cast<Impl*>(data); }

    void enqueue(Event event) noexcept {
        try {
            std::lock_guard<std::mutex> lock(mutex);
            if (!stopping && events.size() < max_events) {
                events.push_back(std::move(event));
                wake.notify_one();
            }
        } catch (...) {}
    }

    static STATUS receive(UINT64 data, PReceivedSignalingMessage received) noexcept {
        if (!received) return STATUS_NULL_ARG;
        const auto& msg = received->signalingMessage;
        if (msg.messageType != SIGNALING_MESSAGE_TYPE_OFFER && msg.messageType != SIGNALING_MESSAGE_TYPE_ICE_CANDIDATE)
            return STATUS_SUCCESS;
        const auto id_length = strnlen(msg.peerClientId, sizeof(msg.peerClientId));
        if (!id_length || id_length >= sizeof(msg.peerClientId) || !msg.payloadLen || msg.payloadLen > sizeof(msg.payload))
            return STATUS_SUCCESS;
        try {
            self(data).enqueue({msg.messageType == SIGNALING_MESSAGE_TYPE_OFFER ? Kind::offer : Kind::remote_ice,
                                std::string(msg.peerClientId, id_length), std::string(msg.payload, msg.payloadLen)});
        } catch (...) {}
        return STATUS_SUCCESS;
    }

    static STATUS signaling_state(UINT64 data, SIGNALING_CLIENT_STATE state) noexcept {
        auto& master = self(data);
        if (state == SIGNALING_CLIENT_STATE_CREATE || state == SIGNALING_CLIENT_STATE_DELETE)
            return STATUS_INVALID_OPERATION;
        // The pinned SDK can still enter CONNECTING from its LWS reconnect
        // handler with ChannelInfo::reconnect false. Only the worker issues
        // a permit after checking the current device assignment.
        if (state == SIGNALING_CLIENT_STATE_CONNECTING &&
            (!master.connect_permit.exchange(false) || master.stopping)) {
            master.signaling_lost = true;
            master.wake.notify_one();
            return STATUS_INVALID_OPERATION;
        }
        if (state == SIGNALING_CLIENT_STATE_DISCONNECTED) master.signaling_lost = true;
        return STATUS_SUCCESS;
    }

    static STATUS signaling_error(UINT64 data, STATUS, PCHAR, UINT32) noexcept {
        auto& master = self(data);
        master.signaling_lost = true;
        master.wake.notify_one();
        return STATUS_SUCCESS;
    }

    bool connect() {
#ifdef TXING_AGENT_TESTING
        if (test_signal) return true;
#endif
        ChannelInfo channel{};
        channel.version = CHANNEL_INFO_CURRENT_VERSION;
        channel.pChannelName = const_cast<PCHAR>(config.channel.c_str());
        channel.pRegion = const_cast<PCHAR>(config.region.c_str());
        channel.pCertPath = const_cast<PCHAR>(config.ca_path.c_str());
        channel.channelType = SIGNALING_CHANNEL_TYPE_SINGLE_MASTER;
        channel.channelRoleType = SIGNALING_CHANNEL_ROLE_TYPE_MASTER;
        channel.asyncIceServerConfig = TRUE;
        channel.reconnect = FALSE;
        SignalingClientInfo client{};
        client.version = SIGNALING_CLIENT_INFO_CURRENT_VERSION;
        client.loggingLevel = LOG_LEVEL_WARN;
        client.signalingClientCreationMaxRetryAttempts = 1;
        copy(client.clientId, "agent-conversation-" + std::to_string(GETTIME()));
        SignalingClientCallbacks callbacks{};
        callbacks.version = SIGNALING_CLIENT_CALLBACKS_CURRENT_VERSION;
        callbacks.customData = reinterpret_cast<UINT64>(this);
        callbacks.messageReceivedFn = receive;
        callbacks.stateChangeFn = signaling_state;
        callbacks.errorReportFn = signaling_error;
        signaling_lost = false;
        check_kvs(createSignalingClientSync(&client, &channel, &callbacks, &credentials, &signaling),
                  "create conversation signaling client");
        check_kvs(signalingClientFetchSync(signaling), "fetch conversation signaling endpoint");
        if (stopping || !authorized() || !verify_assignment() || stopping || !authorized()) return false;
        connect_permit = true;
        const auto status = signalingClientConnectSync(signaling);
        connect_permit = false;
        check_kvs(status, "connect conversation master");
        // The assignment may have changed while the network call was in flight.
        return !stopping && authorized() && verify_assignment();
    }

    void send_signal(SIGNALING_MESSAGE_TYPE type, const std::string& viewer, const std::string& payload) {
#ifdef TXING_AGENT_TESTING
        if (test_signal) return test_signal(type, viewer, payload);
#endif
        SignalingMessage message{};
        message.version = SIGNALING_MESSAGE_CURRENT_VERSION;
        message.messageType = type;
        copy(message.peerClientId, viewer);
        copy(message.payload, payload);
        message.payloadLen = payload.size();
        check_kvs(signalingClientSendMessageSync(signaling, &message), "send conversation signaling");
    }

    void answer(const std::string& id, const std::string& offer, Viewer& viewer) {
        if (viewer.peer) return;
        const auto generation = ++peer_generation;
        viewer.generation = generation;
        RtcConfiguration rtc{};
#ifdef TXING_AGENT_TESTING
        if (!test_signal)
#endif
            rtc = kvs_ice_configuration(signaling, config);
        TransportEvents callbacks;
        callbacks.data = [this, id, generation](Bytes bytes, bool binary) {
            if (binary) enqueue({Kind::close, id, {}, generation});
            else enqueue({Kind::data, id, std::string(bytes.begin(), bytes.end()), generation});
        };
        viewer.peer = std::make_unique<Peer>(config, rtc, std::move(callbacks),
            [this, id, generation](std::string ice) {
                enqueue({Kind::local_ice, id, std::move(ice), generation});
            }, [this, id, generation](Connection state) {
                if (state == Connection::connected || state == Connection::failed)
                    enqueue({state == Connection::connected ? Kind::open : Kind::close, id, {}, generation});
            });
        viewer.peer->remote_description(offer);
        send_signal(SIGNALING_MESSAGE_TYPE_ANSWER, id, viewer.peer->description(false));
        for (const auto& candidate : viewer.candidates) viewer.peer->candidate(candidate);
        viewer.candidates.clear();
    }

    bool send(Viewer& viewer, const JsonValue& message) {
        if (stopping || !authorized()) return false;
        const auto text = message.View().WriteCompact();
        return viewer.peer->send(Bytes(text.begin(), text.end()), false);
    }

    LiveChatStatus current_live_status() const {
        auto state = chat.live_status();
        const auto now = std::chrono::steady_clock::now();
        if (!state.unavailable && (now < state.sampled || now - state.sampled >= 1s)) return {};
        return state;
    }

    bool publish_live_status(Viewer& viewer) {
        const auto state = current_live_status();
        const auto now = std::chrono::steady_clock::now();
        const auto vehicle = chat.session->discovery().identity(now);
        const bool telemetry = vehicle.available && now >= vehicle.heartbeat_received && now - vehicle.heartbeat_received < 2500ms;
        JsonValue update;
        update.WithString("type", "live_status").WithBool("telemetry", telemetry).WithBool("mcp", state.mcp)
            .WithBool("session", state.session).WithBool("sideband", state.sideband)
            .WithBool("unavailable", state.unavailable).WithString("video", state.video)
            .WithInt64("turn", state.turn).WithString("outcome", state.outcome);
        if (state.turn) update.WithString("model", live_backend_model(state.last_model));
        const auto data = update.View().WriteCompact();
        if (now < viewer.next_status && data == viewer.previous_status) return true;
        const auto epoch = std::chrono::system_clock::now().time_since_epoch();
        update.WithInt64("seq", ++viewer.status_sequence)
            .WithInt64("sentAtMs", std::chrono::duration_cast<std::chrono::milliseconds>(epoch).count());
        if (state.turn) update.WithInt64("ageMs", std::chrono::duration_cast<std::chrono::milliseconds>(
            std::max(Time::duration::zero(), now - state.last_turn)).count());
        viewer.previous_status = data;
        viewer.next_status = now + 1s;
        return send(viewer, update);
    }

    bool test_handler() const {
#ifdef TXING_AGENT_TESTING
        return static_cast<bool>(test_turn);
#else
        return false;
#endif
    }

    bool start_turn(const std::string& id, Viewer& viewer, std::int64_t turn, std::string text, LiveTurnOptions options) {
        if (!viewer.turn) viewer.turn = std::make_unique<TurnContext>();
        auto& context = *viewer.turn;
        if (context.pending) return send(viewer, JsonValue{}.WithString("type", "turn_error").WithInt64("id", turn).WithString("code", "turn_busy"));
        if (context.worker.joinable()) context.worker.join();
        context.cancelled = false; context.pending = true; context.turn_id = turn;
        context.identity_generation = chat.session->discovery().identity(std::chrono::steady_clock::now()).identity_generation;
        context.evidence_expires = Time::max();
        context.recheck = {};
        const auto generation = viewer.generation;
        const auto expires = viewer.identity->expires_at;
        const auto deadline = std::min(std::chrono::steady_clock::now() + (chat.direct_camera ? 60s : 30s), viewer.expires);
        context.worker = std::thread([this, id, generation, turn, text = std::move(text), expires, deadline, options, &context] {
            JsonValue reply;
            try {
                const auto valid = [this, &context, expires, deadline] {
                    const auto now = std::chrono::steady_clock::now();
                    if (stopping || context.cancelled || wall_seconds() >= expires || now >= deadline || !authorized()) return false;
                    const auto identity = chat.session->discovery().identity(now);
                    return identity.identity_generation == context.identity_generation &&
                           (!chat.turn_handler || (identity.available && now - identity.heartbeat_received < 2500ms));
                };
                ChatAnswer answer;
#ifdef TXING_AGENT_TESTING
                if (test_turn) answer = test_turn(text, valid);
                else
#endif
                if (chat.turn_handler) {
                    answer = chat.turn_handler(text, deadline, valid, options);
                    if (!valid()) throw std::runtime_error("turn cancelled");
                }
                context.evidence_expires = answer.evidence_expires;
                context.recheck = std::move(answer.recheck);
                Aws::Utils::Array<JsonValue> evidence(answer.evidence.size());
                for (std::size_t i = 0; i < answer.evidence.size(); ++i) {
                    const auto& item = answer.evidence[i]; JsonValue data(item.json.c_str());
                    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - item.captured_at).count();
                    for (const auto* key : {"ageMs", "heartbeatAgeMs", "capabilitiesAgeMs"})
                        if (data.View().ValueExists(key) && data.View().GetObject(key).IsIntegerType())
                            data.WithInt64(key, data.View().GetInt64(key) + elapsed);
                    JsonValue value; value.WithString("id", item.id.c_str()).WithString("tool", item.tool.c_str()).WithObject("data", std::move(data));
                    evidence[i] = std::move(value);
                }
                reply.WithString("type", "reply").WithInt64("id", turn).WithString("text", answer.text.c_str()).WithArray("evidence", std::move(evidence));
                if (reply.View().WriteCompact().size() > max_frame) throw std::runtime_error("reply too large");
            } catch (const std::exception& error) {
                std::cerr << "conversation turn failed: " << turn_failure_category(error) << '\n';
                reply.WithString("type", "turn_error").WithInt64("id", turn).WithString("code", turn_failure_code(error));
            } catch (...) {
                std::cerr << "conversation turn failed: other\n";
                reply.WithString("type", "turn_error").WithInt64("id", turn).WithString("code", "turn_failed");
            }
            const auto payload = reply.View().WriteCompact();
            enqueue({Kind::turn_complete, id, std::string(payload.begin(), payload.end()), generation, turn});
        });
        return true;
    }

    bool chat_message(const std::string& id, Viewer& viewer, const std::string& payload) {
        if (stopping || !authorized()) return false;
        if (viewer.closing) return true;
        if (json_contains_nul(payload)) return false;
        const JsonValue json(Aws::String(payload.data(), payload.size()));
        const auto message = json.View();
        if (!json.WasParseSuccessful() || !message.IsObject() || !message.ValueExists("type") ||
            !message.GetObject("type").IsString()) return false;
        const auto type = message.GetString("type");
        if (type == "close") return false;
        if (!viewer.identity) {
            if (type != "auth" || !message.ValueExists("token") || !message.GetObject("token").IsString())
                return false;
            const auto token = message.GetString("token");
            auto identity = authenticate(std::string_view(token.data(), token.size()));
            const auto now = wall_seconds();
            if (!identity || identity->expires_at <= now) {
                viewer.closing = true;
                viewer.expires = std::chrono::steady_clock::now() + 1s;
                return send(viewer, JsonValue(R"({"type":"error","code":"unauthorized"})"));
            }
            if (!admitted_viewer.empty()) {
                viewer.closing = true;
                viewer.expires = std::chrono::steady_clock::now() + 1s;
                return send(viewer, JsonValue(R"({"type":"busy"})"));
            }
            admitted_viewer = id;
            connected_viewer = viewer.generation;
            viewer.expires = std::chrono::steady_clock::now() + std::chrono::seconds(identity->expires_at - now);
            viewer.identity = std::move(identity);
            bool status = false;
            if (message.ValueExists("features") &&
                message.GetObject("features").IsListType()) {
                const auto features = message.GetArray("features");
                if (features.GetLength() > 16) return false;
                for (std::size_t i = 0; i < features.GetLength(); ++i)
                    if (features[i].IsString()) {
                        if (features[i].AsString() == "live_status_v1") status = true;
                        if (features[i].AsString() == "parameter_queries_v1" && parameter_grants.enable && parameter_grants.disable && parameter_grants.status)
                            viewer.parameter_feature = true;
                        if (features[i].AsString() == "telemetry_v1" && chat.session &&
                            (chat.turn_handler || test_handler())) viewer.telemetry_feature = true;
                    }
            }
            viewer.live_feature = status && viewer.telemetry_feature && chat.live_status;
            Aws::Utils::Array<Aws::String> accepted(1 + viewer.parameter_feature + viewer.telemetry_feature +
                                                    viewer.live_feature);
            accepted[0] = "text";
            unsigned index = 1;
            if (viewer.parameter_feature) accepted[index++] = "parameter_queries_v1";
            if (viewer.telemetry_feature) accepted[index++] = "telemetry_v1";
            if (viewer.live_feature) accepted[index++] = "live_status_v1";
            JsonValue ready; ready.WithString("type", "ready").WithArray("features", accepted);
            if (chat.direct_camera && viewer.telemetry_feature) ready.WithInteger("replyTimeoutMs", 65000);
            return send(viewer, ready);
        }
        if (viewer.identity->expires_at <= wall_seconds()) return false;
        if (type == "parameter_queries") {
            if (!viewer.parameter_feature || !message.ValueExists("id") || !message.GetObject("id").IsIntegerType() ||
                !message.ValueExists("enabled") || !message.GetObject("enabled").IsBool()) return false;
            const auto request = message.GetInt64("id");
            if (request <= 0 || request > 9007199254740991LL) return false;
            if (request > viewer.latest_parameter_request) {
                viewer.latest_parameter_request = request;
                if (message.GetBool("enabled")) {
                    if (!viewer.parameter_grant) viewer.parameter_grant = parameter_grants.enable();
                } else if (viewer.parameter_grant) {
                    if (viewer.turn && viewer.turn->pending) viewer.turn->cancelled = true;
                    parameter_grants.disable(viewer.parameter_grant); viewer.parameter_grant = 0;
                }
            }
            JsonValue reply;
            reply.WithString("type", "parameter_queries").WithInt64("id", request).WithBool("enabled", viewer.parameter_grant != 0);
            viewer.parameter_status = viewer.parameter_grant ? parameter_grants.status(viewer.parameter_grant) : "disabled";
            reply.WithString("status", viewer.parameter_status.c_str());
            return send(viewer, reply);
        }
        if (type != "message" || !message.ValueExists("id") || !message.GetObject("id").IsIntegerType() ||
            !message.ValueExists("text") || !message.GetObject("text").IsString()) return false;
        const auto turn = message.GetInt64("id");
        const auto text = message.GetString("text");
        if (turn <= 0 || turn > 9007199254740991LL || text.size() > max_text ||
            text.find_first_not_of(" \t\r\n") == Aws::String::npos) return false;
        if (turn <= viewer.latest_turn) return true;
        viewer.latest_turn = turn;
        LiveTurnOptions options;
        if (viewer.live_feature) {
            const auto reject = [&](const char* code) {
                return send(viewer, JsonValue{}.WithString("type", "turn_error").WithInt64("id", turn).WithString("code", code));
            };
            if (message.KeyExists("model")) return reject("model_rejected");
            if (!message.ValueExists("telemetryOnly") || !message.GetObject("telemetryOnly").IsBool())
                return reject("turn_unavailable");
            const auto current = current_live_status();
            if (!current.mcp || !current.session || !current.sideband || current.unavailable) return reject("turn_unavailable");
            options.telemetry_only = message.GetBool("telemetryOnly") || std::string_view(current.video) != "ready";
        } else if (message.KeyExists("model") || message.KeyExists("telemetryOnly")) return false;
        if (viewer.telemetry_feature) return start_turn(id, viewer, turn, std::string(text.data(), text.size()), options);
        return send(viewer, JsonValue{}.WithString("type", "reply").WithInt64("id", turn).WithString("text", "Roger"));
    }

    auto remove(std::map<std::string, Viewer>::iterator viewer) {
        if (viewer->second.turn) viewer->second.turn->cancelled = true;
        if (viewer->second.parameter_grant) parameter_grants.disable(viewer->second.parameter_grant);
        if (admitted_viewer == viewer->first) { connected_viewer = 0; admitted_viewer.clear(); }
        return viewers.erase(viewer);
    }

    void process(const Event& event) {
        auto found = viewers.find(event.id);
        if (found == viewers.end()) {
            if (event.generation || viewers.size() >= max_viewers) return;
            found = viewers.try_emplace(event.id).first;
            found->second.expires = std::chrono::steady_clock::now() + setup_timeout;
        }
        auto& viewer = found->second;
        if (event.generation && event.generation != viewer.generation) return;
        if (std::chrono::steady_clock::now() >= viewer.expires) {
            remove(found);
            return;
        }
        try {
            switch (event.kind) {
            case Kind::offer:
                answer(event.id, event.payload, viewer);
                break;
            case Kind::remote_ice:
                if (viewer.peer) viewer.peer->candidate(event.payload);
                else if (viewer.candidates.size() < 32) viewer.candidates.push_back(event.payload);
                break;
            case Kind::local_ice:
                send_signal(SIGNALING_MESSAGE_TYPE_ICE_CANDIDATE, event.id, event.payload);
                break;
            case Kind::open:
                if (!viewer.peer->send(hello, false)) remove(found);
                break;
            case Kind::data:
                if (!chat_message(event.id, viewer, event.payload)) remove(found);
                break;
            case Kind::close:
                remove(found);
                break;
            case Kind::turn_complete: {
                if (!viewer.turn || !viewer.turn->pending || event.turn_id != viewer.turn->turn_id) break;
                if (viewer.turn->worker.joinable()) viewer.turn->worker.join();
                viewer.turn->pending = false;
                const auto now = std::chrono::steady_clock::now();
                const auto identity = chat.session->discovery().identity(now);
                const bool evidence_expired = now >= viewer.turn->evidence_expires ||
                    (viewer.turn->recheck && !viewer.turn->recheck(identity)) ||
                    (chat.turn_handler && (!identity.available || now - identity.heartbeat_received >= 2500ms));
                const bool invalidated = viewer.turn->cancelled || evidence_expired ||
                    identity.identity_generation != viewer.turn->identity_generation;
                if (invalidated) std::cerr << "conversation delivery failed: "
                    << (viewer.turn->cancelled ? "cancelled" : evidence_expired ? "evidence_expired" : "identity_changed") << '\n';
                JsonValue response = invalidated
                    ? JsonValue{}.WithString("type", "turn_error").WithInt64("id", viewer.turn->turn_id).WithString("code", "turn_unavailable")
                    : JsonValue(event.payload.c_str());
                if (!response.WasParseSuccessful() || !send(viewer, response)) remove(found);
                break;
            }
            }
        } catch (const std::exception&) {
            remove(found);
        }
    }

    void serve() {
        while (!stopping && !signaling_lost && authorized()) {
            std::unique_lock<std::mutex> lock(mutex);
            wake.wait_for(lock, 100ms, [this] { return stopping || signaling_lost || !events.empty(); });
            std::deque<Event> batch;
            batch.swap(events);
            lock.unlock();
            const auto now = std::chrono::steady_clock::now();
            const auto admitted = viewers.find(admitted_viewer);
            if (admitted != viewers.end() && (now >= admitted->second.expires ||
                (admitted->second.identity && admitted->second.identity->expires_at <= wall_seconds())))
                remove(admitted);
            for (auto it = viewers.begin(); it != viewers.end();) {
                if (now >= it->second.expires ||
                    (it->second.identity && it->second.identity->expires_at <= wall_seconds())) it = remove(it);
                else ++it;
            }
            for (const auto& event : batch) {
                if (stopping || signaling_lost || !authorized()) break;
                process(event);
            }
            for (auto it = viewers.begin(); it != viewers.end();) {
                auto& viewer = it->second;
                if (viewer.live_feature && viewer.identity && !viewer.closing &&
                    (viewer.identity->expires_at <= wall_seconds() || !publish_live_status(viewer))) {
                    it = remove(it);
                    continue;
                }
                if (!viewer.parameter_grant || !parameter_grants.status) { ++it; continue; }
                const auto status = parameter_grants.status(viewer.parameter_grant);
                if (status == viewer.parameter_status) { ++it; continue; }
                viewer.parameter_status = status;
                JsonValue update; update.WithString("type", "parameter_queries_status").WithString("status", status.c_str());
                if (!send(viewer, update)) it = remove(it);
                else ++it;
            }
        }
    }

    void disconnect() noexcept {
        connected_viewer = 0;
        // Revoke the admitted viewer before any peer destructor can block.
        const auto admitted = viewers.find(admitted_viewer);
        if (admitted != viewers.end() && admitted->second.parameter_grant) {
            parameter_grants.disable(admitted->second.parameter_grant);
            admitted->second.parameter_grant = 0;
        }
        while (!viewers.empty()) remove(viewers.begin());
        admitted_viewer.clear();
        if (IS_VALID_SIGNALING_CLIENT_HANDLE(signaling)) {
            signalingClientDisconnectSync(signaling);
            freeSignalingClient(&signaling);
        }
        std::lock_guard<std::mutex> lock(mutex);
        events.clear();
    }

    bool authentication_ready() {
        if (!authenticate) {
            authenticate = prepare_authentication();
            std::cerr << (authenticate ? "conversation authentication initialized\n" :
                                         "conversation authentication unavailable\n");
        }
        return static_cast<bool>(authenticate);
    }

    void run_worker() noexcept {
        auto delay = 1s;
        while (!stopping) {
            try {
                if (authorized() && authentication_ready() && !stopping && authorized() && connect()) {
                    delay = 1s;
                    serving = true;
                    serve();
                }
            } catch (const std::exception&) {
                std::cerr << "conversation signaling unavailable\n";
            }
            serving = false;
            disconnect();
            std::unique_lock<std::mutex> lock(mutex);
            wake.wait_for(lock, delay, [this] { return stopping.load(); });
            delay = std::min(2 * delay, 10s);
        }
    }

    TransportConfig config;
    Credentials credentials;
    Verify authorized, verify_assignment;
    PrepareAuthentication prepare_authentication;
    ParameterGrant parameter_grants;
    Chat chat;
    AuthenticateConversation authenticate;
    Bytes hello;
    std::string admitted_viewer;
    std::atomic<std::uint64_t> connected_viewer{0};
    std::atomic<bool> serving{false}, stopping{false}, signaling_lost{false}, connect_permit{false};
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<Event> events;
    std::map<std::string, Viewer> viewers;
    std::uint64_t peer_generation = 0;
    SIGNALING_CLIENT_HANDLE signaling = INVALID_SIGNALING_CLIENT_HANDLE_VALUE;
    std::thread worker;
#ifdef TXING_AGENT_TESTING
    std::function<void(SIGNALING_MESSAGE_TYPE, const std::string&, const std::string&)> test_signal;
    std::function<ChatAnswer(const std::string&, const std::function<bool()>&)> test_turn;
#endif
};

ConversationMaster::ConversationMaster(TransportConfig config, std::string thing, std::string run,
    std::shared_ptr<Aws::Auth::AWSCredentialsProvider> provider, Verify authorized, Verify verify_assignment,
    PrepareAuthentication prepare_authentication, ParameterGrant parameter_grants, Chat chat)
    : impl_(std::make_unique<Impl>(std::move(config), thing, run, std::move(provider),
                                   std::move(authorized), std::move(verify_assignment), std::move(prepare_authentication),
                                   std::move(parameter_grants), std::move(chat))) {}
ConversationMaster::~ConversationMaster() = default;
bool ConversationMaster::serving() const { return impl_->serving && !impl_->signaling_lost && !impl_->stopping; }
std::uint64_t ConversationMaster::connected_viewer() const { return impl_->connected_viewer; }
void ConversationMaster::stop() noexcept { impl_->stop(); }
#ifdef TXING_AGENT_TESTING
void test_conversation_master() {
    using Impl = ConversationMaster::Impl;
    const TransportConfig config{"channel", "eu-central-1", conversation_channel_label, "ca", Media::data, Role::master};
    auto credentials = std::make_shared<Aws::Auth::SimpleAWSCredentialsProvider>("key", "secret");
    unsigned prepare_attempts = 0;
    std::atomic<unsigned> grants_enabled{0}, grants_disabled{0};
    Impl master(config, "tbot-test", "run-test", credentials, [] { return true; }, [] { return true; },
        [&]() -> AuthenticateConversation {
            if (++prepare_attempts == 1) return {};
            return [](std::string_view token) -> std::optional<ConversationOperator> {
                if (token == "test-token") return ConversationOperator{"operator", wall_seconds() + 30};
                return {};
            };
        }, { [&] { return static_cast<std::uint64_t>(++grants_enabled); },
             [&](std::uint64_t) { ++grants_disabled; }, [](std::uint64_t) { return std::string("ready"); } }, {}, false);
    auto require = [](bool condition, const char* message) {
        if (!condition) throw std::runtime_error(message);
    };
    require(std::string_view(turn_failure_category(std::runtime_error("invalid chat completion"))) == "format" &&
            std::string_view(turn_failure_category(std::runtime_error("stale evidence"))) == "evidence_expired" &&
            std::string_view(turn_failure_category(std::runtime_error("chat invocation failed"))) == "provider" &&
            std::string_view(turn_failure_category(std::runtime_error("sensitive synthetic provider detail"))) == "other",
            "conversation diagnostics must use fixed privacy-safe categories");
    require(std::string_view(turn_failure_code(std::runtime_error("invalid chat completion"))) == "reply_invalid" &&
            std::string_view(turn_failure_code(std::runtime_error("stale evidence"))) == "evidence_unavailable" &&
            std::string_view(turn_failure_code(std::runtime_error("chat invocation failed"))) == "provider_unavailable" &&
            std::string_view(turn_failure_code(std::runtime_error("sensitive synthetic provider detail"))) == "turn_failed",
            "conversation errors must use fixed privacy-safe codes");
    require(!master.authentication_ready(), "conversation allowed setup without an authenticator");
    require(master.authentication_ready(), "conversation did not recover from an authentication setup failure");
    require(master.authentication_ready() && prepare_attempts == 2, "conversation did not reuse prepared authentication");
    const auto context = reinterpret_cast<UINT64>(&master);
    master.connect_permit = true;
    require(STATUS_SUCCEEDED(Impl::signaling_state(context, SIGNALING_CLIENT_STATE_CONNECTING)),
            "verified connect permit did not admit its first connection");
    require(STATUS_FAILED(Impl::signaling_state(context, SIGNALING_CLIENT_STATE_CONNECTING)) && master.signaling_lost,
            "SDK reconnect reused a verified connect permit");

    auto viewer_config = config;
    viewer_config.role = Role::viewer;
    struct Replies { std::atomic<unsigned> hellos{0}, ready{0}, busy{0}, roger{0}, rejected{0}, parameter_acks{0}, model{0}, errors{0};
                     std::atomic<bool> parameter_enabled{false}, feature{false}, telemetry{false}; };
    Replies first_replies, second_replies, third_replies;
    auto make_viewer = [&](std::string id, Replies& replies) {
        TransportEvents events;
        events.data = [&replies](Bytes payload, bool binary) {
            if (binary) return;
            const JsonValue json(Aws::String(payload.begin(), payload.end()));
            if (!json.WasParseSuccessful()) return;
            const auto view = json.View();
            const auto type = view.GetString("type");
            if (type == "hello" && view.GetString("thingId") == "tbot-test" && view.GetString("runId") == "run-test")
                ++replies.hellos;
            if (type == "ready") {
                const auto features = view.GetArray("features");
                for (std::size_t i = 0; i < features.GetLength(); ++i)
                    if (features[i].IsString() && features[i].AsString() == "parameter_queries_v1") replies.feature = true;
                    else if (features[i].IsString() && features[i].AsString() == "telemetry_v1") replies.telemetry = true;
                ++replies.ready;
            }
            if (type == "parameter_queries") { replies.parameter_enabled = view.GetBool("enabled"); ++replies.parameter_acks; }
            if (type == "busy") ++replies.busy;
            if (type == "reply" && (view.GetInt64("id") == 7 || view.GetInt64("id") == 8) &&
                view.GetString("text") == "Roger") ++replies.roger;
            if (type == "reply" && view.GetInt64("id") == 11 && view.GetString("text") == "synthetic answer") ++replies.model;
            if (type == "turn_error") ++replies.errors;
            if (type == "error" && view.GetString("code") == "unauthorized") ++replies.rejected;
        };
        return std::make_unique<Peer>(viewer_config, RtcConfiguration{}, std::move(events),
            [&master, id](std::string candidate) { master.enqueue({Impl::Kind::remote_ice, id, std::move(candidate)}); },
            [](Connection) {});
    };
    auto first = make_viewer("first", first_replies);
    auto second = make_viewer("second", second_replies);
    std::unique_ptr<Peer> third;
    master.test_signal = [&](auto type, const std::string& id, const std::string& payload) {
        require(id == "first" || id == "second" || id == "third", "signal sent to an unknown viewer");
        auto& viewer = id == "third" ? third : id == "first" ? first : second;
        if (type == SIGNALING_MESSAGE_TYPE_ANSWER) viewer->remote_description(payload);
        else viewer->candidate(payload);
    };
    master.process({Impl::Kind::offer, "first", first->description(true)});
    master.process({Impl::Kind::offer, "second", second->description(true)});
    const auto wait_for = [&](const auto& done, const char* message) {
        const auto limit = std::chrono::steady_clock::now() + 5s;
        while (!done() && std::chrono::steady_clock::now() < limit) {
            std::deque<Impl::Event> batch;
            { std::lock_guard<std::mutex> lock(master.mutex); batch.swap(master.events); }
            for (const auto& event : batch) master.process(event);
            std::this_thread::sleep_for(2ms);
        }
        require(done(), message);
    };
    wait_for([&] { return first_replies.hellos == 1 && second_replies.hellos == 1; },
             "conversation hello failed to reach both isolated peers");
    const auto send = [&](Peer& peer, std::string_view message) {
        require(peer.send(Bytes(message.begin(), message.end()), false), "viewer send failed");
    };
    send(*first, R"({"type":"auth","token":"test-token","features":["parameter_queries_v1"]})");
    wait_for([&] { return first_replies.ready == 1; }, "first viewer was not admitted");
    require(first_replies.feature && grants_enabled == 0, "feature negotiation enabled queries");
    require(!master.chat_message("first", master.viewers.at("first"),
        R"({"type":"message","id":9,"text":"prefix\u0000suffix"})"), "NUL in a client message was accepted");
    send(*second, R"({"type":"auth","token":"test-token"})");
    wait_for([&] { return second_replies.busy == 1; }, "second valid viewer did not receive busy");
    send(*first, R"({"type":"parameter_queries","id":1,"enabled":true})");
    wait_for([&] { return first_replies.parameter_acks == 1; }, "parameter grant was not acknowledged");
    require(first_replies.parameter_enabled && grants_enabled == 1, "parameter grant was not bound to admitted viewer");
    send(*first, R"({"type":"parameter_queries","id":1,"enabled":false})");
    wait_for([&] { return first_replies.parameter_acks == 2; }, "duplicate request was not acknowledged");
    require(first_replies.parameter_enabled && grants_disabled == 0, "duplicate request changed the grant");
    send(*first, R"({"type":"parameter_queries","id":2,"enabled":false})");
    wait_for([&] { return first_replies.parameter_acks == 3; }, "parameter revocation was not acknowledged");
    require(!first_replies.parameter_enabled && grants_disabled == 1, "parameter grant was not revoked");
    send(*first, R"({"type":"parameter_queries","id":3,"enabled":true})");
    wait_for([&] { return first_replies.parameter_acks == 4; }, "second parameter grant was not acknowledged");
    require(grants_enabled == 2, "second parameter grant was not issued");
    send(*first, R"({"type":"message","id":7,"text":"hello"})");
    send(*first, R"({"type":"message","id":7,"text":"duplicate"})");
    send(*first, R"({"type":"message","id":8,"text":"another turn"})");
    wait_for([&] { return first_replies.roger >= 2; }, "Roger did not reach the rightful viewer twice");
    require(second_replies.roger == 0, "conversation reply leaked to another viewer");
    const auto retired = master.viewers.at("first").generation;
    master.viewers.at("first").identity->expires_at = wall_seconds();
    send(*first, R"({"type":"message","id":9,"text":"expired"})");
    wait_for([&] { return master.viewers.count("first") == 0; }, "an expired viewer kept the conversation slot");
    require(grants_disabled == 2, "expired viewer retained parameter authorization");
    require(first_replies.roger == 2, "a duplicate or expired turn got a reply");
    master.process({Impl::Kind::close, "second", {}, retired});
    require(master.viewers.count("first") == 0 && master.viewers.count("second") == 1,
            "a stale event affected a different viewer");
    third = make_viewer("third", third_replies);
    master.process({Impl::Kind::offer, "third", third->description(true)});
    wait_for([&] { return third_replies.hellos == 1; }, "third viewer did not receive hello");
    send(*third, R"({"type":"auth","token":"invalid-token"})");
    wait_for([&] { return third_replies.rejected == 1; }, "invalid viewer did not receive rejection");
    require(master.admitted_viewer.empty(), "invalid viewer acquired the slot");
    third.reset();
    first = make_viewer("first", first_replies);
    master.process({Impl::Kind::offer, "first", first->description(true)});
    wait_for([&] { return first_replies.hellos == 2; }, "replacement viewer did not receive hello");
    send(*first, R"({"type":"auth","token":"test-token","features":["parameter_queries_v1"]})");
    wait_for([&] { return first_replies.ready == 2; }, "replacement viewer was not admitted");
    require(grants_enabled == 2, "replacement viewer inherited a grant");
    send(*first, R"({"type":"parameter_queries","id":1,"enabled":true})");
    wait_for([&] { return first_replies.parameter_acks == 5; }, "replacement grant was not acknowledged");
    master.disconnect();
    require(grants_enabled == 3 && grants_disabled == 3, "signaling disconnect retained a grant");
    struct TestOperator : Operator {
        void telemetry(const Bytes&) override {}
        void video(const EncodedVideo&) override {}
        void connection(Stream, Connection, const std::string&) override {}
        void control(bool, const std::string&) override {}
    } test_operator;
    Session test_session(Profile{}, [] { return std::unique_ptr<Transport>{}; }, test_operator, std::chrono::steady_clock::now());
    master.chat = {&test_session, {}, false, {}};
    std::atomic<unsigned> invocations{0};
    std::atomic<bool> waiting{false};
    master.test_turn = [&](const std::string& question, const std::function<bool()>& valid) -> ChatAnswer {
        ++invocations;
        if (question == "failure") throw std::runtime_error("synthetic provider failure");
        if (question == "wait") {
            waiting = true;
            while (valid()) std::this_thread::sleep_for(1ms);
            throw std::runtime_error("cancelled");
        }
        return {"synthetic answer", {}, Time::max()};
    };
    first = make_viewer("first", first_replies);
    master.process({Impl::Kind::offer, "first", first->description(true)});
    wait_for([&] { return first_replies.hellos == 3; }, "model viewer did not receive hello");
    send(*first, R"({"type":"auth","token":"test-token","features":["telemetry_v1"]})");
    wait_for([&] { return first_replies.ready == 3; }, "model viewer was not admitted");
    require(first_replies.telemetry && invocations == 0, "opening chat invoked the chat");
    send(*first, R"({"type":"message","id":11,"text":"open question"})");
    wait_for([&] { return first_replies.model == 1; }, "model answer was not delivered");
    send(*first, R"({"type":"message","id":11,"text":"duplicate"})");
    send(*first, R"({"type":"message","id":12,"text":"failure"})");
    wait_for([&] { return first_replies.errors == 1; }, "provider failure was not reported");
    require(invocations == 2, "duplicate turn was replayed");
    auto& active_viewer = master.viewers.at("first");
    const auto model_generation = active_viewer.generation;
    require(retired != model_generation && active_viewer.turn && !active_viewer.turn->pending,
            "test requires distinct viewer generations and an idle turn");
    active_viewer.turn->pending = true;
    active_viewer.turn->turn_id = 13;
    master.process({Impl::Kind::turn_complete, "first", R"({"type":"reply","id":11,"text":"stale"})", model_generation, 11});
    require(active_viewer.turn->pending, "an earlier turn completion displaced the pending turn");
    master.process({Impl::Kind::turn_complete, "first", R"({"type":"reply","id":13,"text":"stale"})", retired, 13});
    require(active_viewer.turn->pending, "a replaced viewer completion displaced the pending turn");
    active_viewer.turn->pending = false;
    send(*first, R"({"type":"message","id":13,"text":"wait"})");
    wait_for([&] { return waiting.load(); }, "cancellable turn did not start");
    master.process({Impl::Kind::close, "first", {}, model_generation});
    require(master.viewers.count("first") == 0, "disconnect did not cancel the model turn");
    master.disconnect();

    // Exercise the local turn handler with a real SDK peer and a passive heartbeat.
    struct LocalTelemetry : Transport {
        explicit LocalTelemetry(TransportEvents& callbacks) : callbacks(callbacks) {}
        void start(const TransportConfig&, TransportEvents events) override { callbacks = std::move(events); }
        void stop() noexcept override {}
        bool finished() const override { return true; }
        Connection state() const override { return Connection::connected; }
        std::string error() const override { return {}; }
        bool send(const Bytes&, bool) override { return false; }
        TransportEvents& callbacks;
    };
    TransportEvents telemetry;
    auto local_profile = profile("virtual-quad", "local-thing", "eu-central-1", "ca");
    local_profile.observe_video = false;
    local_profile.allows_control = false;
    const auto now = std::chrono::steady_clock::now();
    Session local_session(local_profile, [&] { return std::make_unique<LocalTelemetry>(telemetry); }, test_operator, now);
    local_session.verified({true, 1}, now);
    require(local_session.tick(now) && telemetry.data, "local telemetry observer did not start");
    mavlink_message_t heartbeat{};
    mavlink_msg_heartbeat_pack(1, 1, &heartbeat, MAV_TYPE_QUADROTOR, MAV_AUTOPILOT_ARDUPILOTMEGA, 0, 0, MAV_STATE_ACTIVE);
    Bytes heartbeat_bytes(MAVLINK_MAX_PACKET_LEN);
    heartbeat_bytes.resize(mavlink_msg_to_send_buffer(heartbeat_bytes.data(), &heartbeat));
    std::mutex wire_mutex;
    std::deque<std::pair<std::string, std::string>> wire;
    std::atomic<unsigned> local_hello{0}, local_ready{0}, local_reply{0}, local_error{0};
    std::atomic<bool> local_telemetry{false}, local_parameters{false}, live_status{false}, rejected_model{false};
    Impl local_master(config, "local-thing", "local-run", credentials, [] { return true; }, [] { return true; },
        [] { return AuthenticateConversation([](std::string_view token) -> std::optional<ConversationOperator> {
            if (token == "local-test-token") return ConversationOperator{"operator", wall_seconds() + 30};
            return {};
        }); }, {}, {&local_session, [&](const std::string& text, Time, const ConversationMaster::Verify& fresh,
                                                    LiveTurnOptions selection) -> ChatAnswer {
            if (text == "unavailable") throw std::runtime_error("stale or unavailable current evidence");
            require(selection.telemetry_only && text == "What flight mode is it in?" && fresh(), "local handler did not receive the typed message and telemetry");
            return {"Flight mode is Stabilize.", {{"status", "get_status", R"({"availability":"available","mode":"Stabilize"})",
                     std::chrono::steady_clock::now()}}, Time::max()};
        }, true, [] {
            LiveChatStatus sample;
            sample.sampled = std::chrono::steady_clock::now();
            sample.session = sample.sideband = sample.mcp = true;
            return sample;
        }}, false);
    local_master.test_signal = [&](auto type, const std::string&, const std::string& payload) {
        std::lock_guard<std::mutex> lock(wire_mutex);
        wire.emplace_back(type == SIGNALING_MESSAGE_TYPE_ANSWER ? "answer" : "ice", payload);
    };
    local_master.worker = std::thread([&] { local_master.run_worker(); });
    TransportEvents local_events;
    local_events.data = [&](Bytes payload, bool binary) {
        if (binary) return;
        const JsonValue json(Aws::String(payload.begin(), payload.end()));
        if (!json.WasParseSuccessful()) return;
        const auto v = json.View();
        if (v.GetString("type") == "hello" && v.GetString("thingId") == "local-thing" && v.GetString("runId") == "local-run") ++local_hello;
        if (v.GetString("type") == "ready") {
            const auto features = v.GetArray("features");
            for (std::size_t i = 0; i < features.GetLength(); ++i) {
                if (features[i].AsString() == "telemetry_v1") local_telemetry = true;
                if (features[i].AsString() == "parameter_queries_v1") local_parameters = true;
            }
            ++local_ready;
        }
        if (v.GetString("type") == "live_status" && v.GetBool("session") && v.GetBool("mcp") &&
            v.GetString("video") == "paused" && v.GetBool("telemetry") && v.GetInt64("seq") > 0) live_status = true;
        if (v.GetString("type") == "turn_error" && v.GetInt64("id") == 3 && v.GetString("code") == "model_rejected")
            rejected_model = true;
        if (v.GetString("type") == "reply" && v.GetInt64("id") == 1 && v.GetString("text") == "Flight mode is Stabilize." &&
            v.GetArray("evidence").GetLength() == 1 && v.GetArray("evidence")[0].GetString("tool") == "get_status") ++local_reply;
        if (v.GetString("type") == "turn_error" && v.GetInt64("id") == 2 && v.GetString("code") == "evidence_unavailable")
            ++local_error;
    };
    Peer local_viewer(viewer_config, RtcConfiguration{}, std::move(local_events),
        [&](std::string candidate) { local_master.enqueue({Impl::Kind::remote_ice, "viewer", candidate}); }, [](Connection) {});
    local_master.enqueue({Impl::Kind::offer, "viewer", local_viewer.description(true)});
    bool answered = false;
    std::vector<std::string> candidates;
    const auto pump = [&] {
        std::deque<std::pair<std::string, std::string>> pending;
        { std::lock_guard<std::mutex> lock(wire_mutex); pending.swap(wire); }
        for (const auto& [type, payload] : pending) {
            if (type == "answer") { local_viewer.remote_description(payload); answered = true; }
            else if (type == "ice") candidates.push_back(payload);
        }
        if (answered) { for (const auto& candidate : candidates) local_viewer.candidate(candidate); candidates.clear(); }
    };
    const auto local_wait = [&](auto done) {
        const auto deadline = std::chrono::steady_clock::now() + 8s;
        while (!done() && std::chrono::steady_clock::now() < deadline) { pump(); std::this_thread::sleep_for(2ms); }
        require(done(), "local conversation did not complete");
    };
    local_wait([&] { return local_hello.load() == 1; });
    send(local_viewer, R"({"type":"auth","token":"local-test-token","features":["telemetry_v1","parameter_queries_v1","live_status_v1"]})");
    local_wait([&] { return local_ready.load() == 1; });
    require(local_telemetry && !local_parameters, "read-only local handler advertised the wrong capabilities");
    telemetry.data(heartbeat_bytes, true);
    local_wait([&] { return live_status.load(); });
    send(local_viewer, R"({"type":"message","id":1,"telemetryOnly":false,"text":"What flight mode is it in?"})");
    local_wait([&] { return local_reply.load() == 1; });
    send(local_viewer, R"({"type":"message","id":2,"telemetryOnly":true,"text":"unavailable"})");
    local_wait([&] { return local_error.load() == 1; });
    send(local_viewer, R"({"type":"message","id":3,"model":"gpt-6-luna","telemetryOnly":true,"text":"reject"})");
    local_wait([&] { return rejected_model.load(); });
    local_master.enqueue({Impl::Kind::close, "viewer", {}});
    local_master.stop();
}
#endif
}
