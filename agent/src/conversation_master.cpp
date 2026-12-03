#include "agent/kvs.hpp"

#include <aws/core/utils/json/JsonSerializer.h>
#include <algorithm>
#include <cstring>
#include <iostream>
#include <map>
#include <stdexcept>

namespace txing::agent {
namespace {
using namespace std::chrono_literals;
using Aws::Utils::Json::JsonValue;
constexpr std::size_t max_viewers = 4;
constexpr std::size_t max_events = 256;
constexpr std::size_t max_frame = 16 * 1024;
constexpr std::size_t max_text = 4 * 1024;
constexpr auto setup_timeout = 25s;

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
    enum class Kind { offer, remote_ice, local_ice, open, close, data };
    struct Event {
        Kind kind;
        std::string id;
        std::string payload;
        std::uint64_t generation = 0;
    };
    struct Viewer {
        Time expires;
        std::vector<std::string> candidates;
        std::uint64_t generation = 0;
        std::unique_ptr<Peer> peer;
        std::optional<ConversationOperator> identity;
        std::int64_t latest_turn = 0;
        bool closing = false;
    };

    Impl(TransportConfig config, const std::string& thing, const std::string& run,
         std::shared_ptr<Aws::Auth::AWSCredentialsProvider> provider, Verify authorized, Verify verify_assignment,
         PrepareAuthentication prepare_authentication,
         bool start_worker = true)
        : config(std::move(config)), credentials(std::move(provider)), authorized(std::move(authorized)),
          verify_assignment(std::move(verify_assignment)), prepare_authentication(std::move(prepare_authentication)) {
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

    bool chat_message(const std::string& id, Viewer& viewer, const std::string& payload) {
        if (viewer.closing) return true;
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
            viewer.expires = std::chrono::steady_clock::now() + std::chrono::seconds(identity->expires_at - now);
            viewer.identity = std::move(identity);
            return send(viewer, JsonValue(R"({"type":"ready","features":["text"]})"));
        }
        if (viewer.identity->expires_at <= wall_seconds()) return false;
        if (type != "message" || !message.ValueExists("id") || !message.GetObject("id").IsIntegerType() ||
            !message.ValueExists("text") || !message.GetObject("text").IsString()) return false;
        const auto turn = message.GetInt64("id");
        const auto text = message.GetString("text");
        if (turn <= 0 || turn > 9007199254740991LL || text.size() > max_text ||
            text.find_first_not_of(" \t\r\n") == Aws::String::npos) return false;
        if (turn <= viewer.latest_turn) return true;
        viewer.latest_turn = turn;
        return send(viewer, JsonValue{}.WithString("type", "reply").WithInt64("id", turn).WithString("text", "Roger"));
    }

    auto remove(std::map<std::string, Viewer>::iterator viewer) {
        if (admitted_viewer == viewer->first) admitted_viewer.clear();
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
            for (auto it = viewers.begin(); it != viewers.end();) {
                if (now >= it->second.expires ||
                    (it->second.identity && it->second.identity->expires_at <= wall_seconds())) it = remove(it);
                else ++it;
            }
            for (const auto& event : batch) {
                if (stopping || signaling_lost || !authorized()) break;
                process(event);
            }
        }
    }

    void disconnect() noexcept {
        viewers.clear();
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
                    serve();
                }
            } catch (const std::exception&) {
                std::cerr << "conversation signaling unavailable\n";
            }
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
    AuthenticateConversation authenticate;
    Bytes hello;
    std::string admitted_viewer;
    std::atomic<bool> stopping{false}, signaling_lost{false}, connect_permit{false};
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<Event> events;
    std::map<std::string, Viewer> viewers;
    std::uint64_t peer_generation = 0;
    SIGNALING_CLIENT_HANDLE signaling = INVALID_SIGNALING_CLIENT_HANDLE_VALUE;
    std::thread worker;
#ifdef TXING_AGENT_TESTING
    std::function<void(SIGNALING_MESSAGE_TYPE, const std::string&, const std::string&)> test_signal;
#endif
};

ConversationMaster::ConversationMaster(TransportConfig config, std::string thing, std::string run,
    std::shared_ptr<Aws::Auth::AWSCredentialsProvider> provider, Verify authorized, Verify verify_assignment,
    PrepareAuthentication prepare_authentication)
    : impl_(std::make_unique<Impl>(std::move(config), thing, run, std::move(provider),
                                   std::move(authorized), std::move(verify_assignment), std::move(prepare_authentication))) {}
ConversationMaster::~ConversationMaster() = default;
void ConversationMaster::stop() noexcept { impl_->stop(); }

#ifdef TXING_AGENT_TESTING
void test_conversation_master() {
    using Impl = ConversationMaster::Impl;
    const TransportConfig config{"channel", "eu-central-1", conversation_channel_label, "ca", Media::data, Role::master};
    auto credentials = std::make_shared<Aws::Auth::SimpleAWSCredentialsProvider>("key", "secret");
    unsigned prepare_attempts = 0;
    Impl master(config, "tbot-test", "run-test", credentials, [] { return true; }, [] { return true; },
        [&]() -> AuthenticateConversation {
            if (++prepare_attempts == 1) return {};
            return [](std::string_view token) -> std::optional<ConversationOperator> {
                if (token == "test-token") return ConversationOperator{"operator", wall_seconds() + 30};
                return {};
            };
        }, false);
    auto require = [](bool condition, const char* message) {
        if (!condition) throw std::runtime_error(message);
    };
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
    struct Replies { std::atomic<unsigned> hellos{0}, ready{0}, busy{0}, roger{0}, rejected{0}; };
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
            if (type == "ready") ++replies.ready;
            if (type == "busy") ++replies.busy;
            if (type == "reply" && (view.GetInt64("id") == 7 || view.GetInt64("id") == 8) &&
                view.GetString("text") == "Roger") ++replies.roger;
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
    send(*first, R"({"type":"auth","token":"test-token"})");
    wait_for([&] { return first_replies.ready == 1; }, "first viewer was not admitted");
    send(*second, R"({"type":"auth","token":"test-token"})");
    wait_for([&] { return second_replies.busy == 1; }, "second valid viewer did not receive busy");
    send(*first, R"({"type":"message","id":7,"text":"hello"})");
    send(*first, R"({"type":"message","id":7,"text":"duplicate"})");
    send(*first, R"({"type":"message","id":8,"text":"another turn"})");
    wait_for([&] { return first_replies.roger >= 2; }, "Roger did not reach the rightful viewer twice");
    require(second_replies.roger == 0, "conversation reply leaked to another viewer");
    const auto retired = master.viewers.at("first").generation;
    master.viewers.at("first").identity->expires_at = wall_seconds();
    send(*first, R"({"type":"message","id":9,"text":"expired"})");
    wait_for([&] { return master.viewers.count("first") == 0; }, "an expired viewer kept the conversation slot");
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
    master.disconnect();
}
#endif
}
