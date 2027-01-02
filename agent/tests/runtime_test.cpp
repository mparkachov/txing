#include "agent/core.hpp"
#include "agent/discovery.hpp"
#include "agent/parameter_inventory.hpp"
#include "read_tools.hpp"
#include <mavlink/v2.0/common/mavlink.h>
#include "agent/aws.hpp"
#include "agent/controller_shadow.hpp"
#include "agent/cloud.hpp"
#include "agent/runtime_sample.hpp"
#include "agent/reconcile.hpp"
#include "agent/kvs.hpp"
#include "agent/microvm.hpp"
#include "agent/hosted_mcp.hpp"
#include <sys/socket.h>
#include <unistd.h>
#include <aws/core/Aws.h>
#include <aws/core/auth/AWSCredentialsProviderChain.h>
#include <aws/core/utils/json/JsonSerializer.h>
#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <filesystem>
#include <fstream>
#include <future>
#include <map>
using namespace txing::agent;
using namespace std::chrono_literals;
using Aws::Utils::Json::JsonValue;
#define REQUIRE(...) do { if (!(__VA_ARGS__)) throw std::runtime_error(std::string(__func__) + ": " + #__VA_ARGS__); } while (false)
template<class F> void eventually(F f, std::chrono::milliseconds timeout = 3s) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!f()) {
        if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("event deadline exceeded");
        std::this_thread::sleep_for(5ms);
    }
}
Bytes frame(bool signed_frame = false) {
    Bytes b(12 + 2 + (signed_frame ? 13 : 0), 0);
    b[0] = 0xfd; b[1] = 2; b[2] = signed_frame ? 1 : 0;
    b[7] = 0xfe; b[8] = 0xee; b[9] = 0x7f;
    b.back() = 0x7a; return b;
}
struct RecordingOperator : Operator {
    std::atomic<int> telemetry_count{0}, video_count{0}, granted{0}, lost{0};
    std::atomic<bool> block_video{false}, in_video{false};
    std::string loss_reason;
    Actions* actions = nullptr;
    void telemetry(const Bytes&) override { ++telemetry_count; }
    void video(const EncodedVideo& f) override {
        REQUIRE(f.codec == "h264"); REQUIRE(!f.bytes.empty()); in_video = true;
        while (block_video) std::this_thread::sleep_for(1ms);
        ++video_count;
    }
    void connection(Stream, Connection, const std::string&) override {}
    std::atomic<int> mcp_granted{0}, mcp_released{0};
    void mcp_control(bool held, const std::string& reason) override {
        if (held) ++mcp_granted;
        else { loss_reason = reason; ++mcp_released; }
    }
    void control(bool held, const std::string& reason) override {
        if (held) { ++granted; if (actions) actions->send(frame(true)); }
        else { loss_reason = reason; ++lost; }
    }
};
struct FakeState {
    TransportConfig config; TransportEvents events;
    std::atomic<Connection> state{Connection::connected}; std::atomic<int> stops{0};
    bool renew = true, busy = false;
    int epoch = 7;
    std::atomic<bool> cleanup_complete{true};
    std::string error = "test connection failure after long healthy operation";
    std::vector<Bytes> binary; std::vector<std::string> text;
};
std::string reply(const std::string& id, const std::string& type, int epoch = 7) {
    return "{\"type\":\"" + type + "\",\"requestId\":\"" + id +
        "\",\"state\":{\"epoch\":" + std::to_string(epoch) +
        ",\"leaseTtlMs\":5000,\"activeControl\":{\"epoch\":" + std::to_string(epoch) +
        ",\"sessionId\":\"peer-1\",\"actor\":\"test\"}}}";
}
void receive(const std::shared_ptr<FakeState>& s, const std::string& json) {
    s->events.data(Bytes(json.begin(), json.end()), false);
}
struct FakeTransport : Transport {
    std::shared_ptr<FakeState> s;
    explicit FakeTransport(std::shared_ptr<FakeState> state) : s(std::move(state)) {}
    void start(const TransportConfig& c, TransportEvents e) override { s->config = c; s->events = std::move(e); }
    void stop() noexcept override { ++s->stops; }
    bool finished() const override { return s->cleanup_complete; }
    Connection state() const override { return s->state; }
    std::string error() const override { return s->error; }
    bool send(const Bytes& b, bool binary) override {
        if (binary) { s->binary.push_back(b); return true; }
        std::string json(b.begin(), b.end()); s->text.push_back(json);
        JsonValue parsed(json.c_str()); auto v = parsed.View();
        auto type = v.GetString("type"), id = v.GetString("requestId");
        if (type == "control.activate") {
            REQUIRE(!v.GetBool("takeover"));
            if (s->busy) receive(s, "{\"type\":\"control.error\",\"requestId\":\"" + std::string(id.c_str()) + "\",\"code\":\"control_busy\"}");
            else receive(s, reply(id.c_str(), "control.activated", s->epoch));
        } else if (type == "control.renew_active" && s->renew) receive(s, reply(id.c_str(), "control.renewed", s->epoch));
        return true;
    }
};
struct Fixture {
    RecordingOperator op; std::vector<std::shared_ptr<FakeState>> links;
    const Time now = Time{} + 100s;
    Session session;
    explicit Fixture(const std::string& type = "tbot")
        : session(profile(type, "id", "region", "ca"), [this] {
            auto s = std::make_shared<FakeState>(); links.push_back(s); return std::make_unique<FakeTransport>(s);
        }, op, now) { op.actions = &session; }
    void active(int redcon = 1) { session.verified({true, redcon}, now); REQUIRE(session.tick(now)); }
    void acquire() {
        REQUIRE(session.acquire("test")); session.tick(now); session.tick(now);
        eventually([&] { return op.granted == 1; });
        eventually([&] { session.tick(now); return !links[0]->binary.empty(); });
    }
};
void discovery_peer_lifecycle() {
    Fixture f;
    f.active(2);
    mavlink_message_t msg{};
    mavlink_msg_heartbeat_pack(1, 1, &msg, MAV_TYPE_GROUND_ROVER, MAV_AUTOPILOT_ARDUPILOTMEGA, 0, 0, MAV_STATE_ACTIVE);
    Bytes bytes(MAVLINK_MAX_PACKET_LEN);
    bytes.resize(mavlink_msg_to_send_buffer(bytes.data(), &msg));
    auto peer = f.links[0];
    peer->events.data(bytes, true);
    REQUIRE(f.session.discovery().snapshot(std::chrono::steady_clock::now()).available);
    peer->state = Connection::failed;
    REQUIRE(f.session.tick(f.now + 1s));
    REQUIRE(f.session.discovery().snapshot(std::chrono::steady_clock::now()).availability == "peer_unavailable");
    peer->events.data(bytes, true);
    REQUIRE(f.session.discovery().snapshot(std::chrono::steady_clock::now()).observed.empty());
    REQUIRE(f.session.tick(f.now + 2s));
    REQUIRE(f.links.size() == 2);
    f.links[1]->events.data(bytes, true);
    REQUIRE(f.session.discovery().snapshot(std::chrono::steady_clock::now()).available);
    f.session.shutdown("test run ended");
    REQUIRE(f.session.discovery().snapshot(std::chrono::steady_clock::now()).availability == "peer_unavailable");
}

void simulator_mcp_lease() {
    for (const std::string scenario : {"no_sim", "busy", "manual_first", "mcp_first", "lost", "stale", "invalid", "exit", "replacement",
                                       "armed", "armed_failure", "completed"}) {
        RecordingOperator op;
        auto peer = std::make_shared<FakeState>();
        peer->busy = scenario == "busy";
        auto config = profile("virtual-quad", "virtual-quad-test", "region", "ca");
        config.observe_video = false;
        config.simulator_mcp = true;
        auto now = std::chrono::steady_clock::now();
        Session session(config, [peer] { return std::make_unique<FakeTransport>(peer); }, op, now);
        session.verified({true, 1, now + 60s, "activation"}, now);
        REQUIRE(session.tick(now));
        int fd[2];
        REQUIRE(socketpair(AF_UNIX, SOCK_DGRAM, 0, fd) == 0);
        McpLease bridge;
        bridge.start(fd[0]);
        const auto encode = [](const mavlink_message_t& message) {
            Bytes data(MAVLINK_MAX_PACKET_LEN);
            data.resize(mavlink_msg_to_send_buffer(data.data(), &message));
            return data;
        };
        mavlink_message_t message{};
        mavlink_msg_heartbeat_pack(1, 1, &message, MAV_TYPE_QUADROTOR, MAV_AUTOPILOT_ARDUPILOTMEGA, 0, 0, MAV_STATE_ACTIVE);
        peer->events.data(encode(message), true);
        mavlink_sim_state_t sim{};
        sim.q1 = 1;
        mavlink_msg_sim_state_encode(1, 1, &message, &sim);
        if (scenario != "no_sim") peer->events.data(encode(message), true);
        now = std::chrono::steady_clock::now();
        bridge.drive(session, now, true, 0, 7, 0);
        REQUIRE(peer->text.empty() && peer->binary.empty());
        bridge.drive(session, now, true, 1, 7, 0);
        char buffer[16]{};
        REQUIRE(recv(fd[1], buffer, sizeof(buffer), MSG_DONTWAIT) > 0);
        REQUIRE(buffer[0] == (scenario == "no_sim" ? 'X' : 'P'));
        const auto transmit = [&](const Bytes& data) {
            Bytes packet{1, 0, 0, 0, 0, 0, 0, 0};
            packet.insert(packet.end(), data.begin(), data.end());
            REQUIRE(send(fd[1], packet.data(), packet.size(), 0) > 0);
        };
        if (scenario == "manual_first") {
            REQUIRE(session.acquire("manual") && session.tick(now) && session.tick(now));
        }
        transmit({'A'});
        bridge.drive(session, now, true, 1, 7, 0);
        REQUIRE(session.tick(now));
        bridge.drive(session, now, true, 1, 7, 0);
        if (scenario == "manual_first") {
            REQUIRE(recv(fd[1], buffer, sizeof(buffer), MSG_DONTWAIT) == 1 && buffer[0] == 'X');
            REQUIRE(peer->text.size() == 1 && session.control_leases_acquired() == 1);
            REQUIRE(session.send(frame(true)) && session.tick(now) && peer->binary.size() == 1);
            REQUIRE(!op.mcp_granted);
        } else if (scenario == "busy" || scenario == "no_sim") {
            REQUIRE(peer->text.size() == (scenario == "busy" ? 1u : 0u));
            REQUIRE(session.control_leases_acquired() == 0);
        } else {
            REQUIRE(recv(fd[1], buffer, sizeof(buffer), MSG_DONTWAIT) == 1 && buffer[0] == 'G');
            REQUIRE(session.control_leases_acquired() == 1);
            if (scenario == "mcp_first") {
                REQUIRE(session.acquire("manual"));
                session.client_activity();
                session.release();
                REQUIRE(session.tick(now) && !session.send(frame(true)));
                eventually([&] { return op.mcp_granted == 1 && op.lost == 1; });
                REQUIRE(!op.granted && peer->text.size() == 1);
            }
            const char parameter[MAVLINK_MSG_PARAM_REQUEST_READ_FIELD_PARAM_ID_LEN] = "FENCE_ENABLE";
            mavlink_msg_param_request_read_pack(255, 190, &message, 1, 1, parameter, -1);
            auto request = encode(message);
            if (scenario == "invalid") request.back() ^= 1;
            transmit(request);
            bridge.drive(session, now, true, 1, 7, 0);
            REQUIRE(peer->binary.size() == (scenario == "invalid" ? 0u : 1u));
            if (scenario == "exit" || scenario == "mcp_first") transmit({'X'});
            if (scenario == "completed") {
                bridge.drive(session, now, true, 0, 7, 1);
                eventually([&] { return op.mcp_released.load() == 1; });
                REQUIRE(op.loss_reason == "MCP turn completed");
            }
            if (scenario == "lost") {
                receive(peer, reply("unsolicited", "control.state", 8));
                REQUIRE(session.tick(now));
            }
            if (scenario == "armed" || scenario == "armed_failure") {
                mavlink_msg_heartbeat_pack(1, 1, &message, MAV_TYPE_QUADROTOR, MAV_AUTOPILOT_ARDUPILOTMEGA,
                                           MAV_MODE_FLAG_SAFETY_ARMED, 4, MAV_STATE_ACTIVE);
                peer->events.data(encode(message), true);
                now = std::chrono::steady_clock::now();
                bridge.drive(session, now, true, 0, 7, 1);
                REQUIRE(recv(fd[1], buffer, sizeof(buffer), MSG_DONTWAIT) == 1 && buffer[0] == 'D');
            }
            if (scenario == "armed_failure") {
                // The next turn failed before dispatch while the camera remained live.
                bridge.drive(session, now, true, 0, 7, 0);
                REQUIRE(peer->text.back().find("control.release_active") != std::string::npos);
            }
            if (scenario == "armed") {
                bridge.drive(session, now, true, 2, 7, 1);
                REQUIRE(recv(fd[1], buffer, sizeof(buffer), MSG_DONTWAIT) == 9 && buffer[0] == 'H');
                transmit(request);  // A delayed command from turn one.
                bridge.drive(session, now, true, 2, 7, 1);
                REQUIRE(peer->binary.size() == 1 && peer->text.size() == 1);
                bridge.drive(session, now, false, 0, 0, 1);
            }
            transmit(request);
            bridge.drive(session, now + (scenario == "stale" ? 2s : 0s), scenario != "replacement", 1, 7, 0);
            REQUIRE(peer->binary.size() == (scenario == "invalid" ? 0u : 1u));
            REQUIRE((peer->text.back().find("control.release_active") != std::string::npos) == (scenario != "lost"));
        }
        bridge.reset();
        ::close(fd[1]);
        session.shutdown("end");
    }
}
void direct_video_observation() {
    auto config = profile("virtual-quad", "id", "region", "ca");
    config.observe_video = false;
    config.allows_control = false;
    RecordingOperator op;
    auto peer = std::make_shared<FakeState>();
    unsigned connections = 0;
    const auto now = std::chrono::steady_clock::now();
    Session session(std::move(config), [&] {
        ++connections;
        return std::make_unique<FakeTransport>(peer);
    }, op, now);
    session.verified({true, 1, now + 5s, "sim-activation"}, now);
    REQUIRE(session.tick(now));
    REQUIRE(connections == 1 && peer->config.channel == "id-mavlink" && peer->config.media == Media::data);
    REQUIRE(!session.acquire("observer") && op.video_count == 0 && peer->binary.empty() && peer->text.empty());
    session.shutdown("test run ended");
    REQUIRE(session.upstream_mavlink_frames() == 0 && session.control_leases_acquired() == 0);
}
void parameter_tools_authority() {
    RecordingOperator op;
    std::vector<std::shared_ptr<FakeState>> links;
    Session session(profile("virtual-quad", "id", "region", "ca"), [&] {
        auto state = std::make_shared<FakeState>(); links.push_back(state); return std::make_unique<FakeTransport>(state);
    }, op, std::chrono::steady_clock::now());
    const auto tick = [&] {
        const auto now = std::chrono::steady_clock::now(); session.verified({true, 2}, now); REQUIRE(session.tick(now));
    };
    tick(); REQUIRE(links.size() == 1);
    mavlink_message_t heartbeat{};
    mavlink_msg_heartbeat_pack(1, 1, &heartbeat, MAV_TYPE_QUADROTOR, MAV_AUTOPILOT_ARDUPILOTMEGA,
                               MAV_MODE_FLAG_MANUAL_INPUT_ENABLED | MAV_MODE_FLAG_CUSTOM_MODE_ENABLED, 0, MAV_STATE_ACTIVE);
    Bytes bytes(MAVLINK_MAX_PACKET_LEN); bytes.resize(mavlink_msg_to_send_buffer(bytes.data(), &heartbeat));
    links[0]->events.data(bytes, true); tick();
    ReadTools passive(session, 0, std::chrono::steady_clock::now() + 2s, [] { return true; });
    JsonValue identity(passive.invoke("describe_vehicle", "{}").c_str());
    REQUIRE(identity.WasParseSuccessful() && identity.View().GetString("vehicleTypeName") == "quadcopter");
    JsonValue page(passive.invoke("describe_vehicle", R"({"message":"HEARTBEAT"})").c_str());
    REQUIRE(page.WasParseSuccessful() && page.View().GetArray("observedMessages").GetLength() == 1);
    JsonValue armed(passive.invoke("inspect_telemetry", R"({"message":"HEARTBEAT","field":"base_mode"})").c_str());
    REQUIRE(armed.WasParseSuccessful() && armed.View().GetString("availability") == "available" &&
            armed.View().ValueExists("armed") && !armed.View().GetBool("armed"));
    mavlink_msg_heartbeat_pack(1, 1, &heartbeat, MAV_TYPE_QUADROTOR, MAV_AUTOPILOT_ARDUPILOTMEGA,
                               MAV_MODE_FLAG_SAFETY_ARMED | MAV_MODE_FLAG_MANUAL_INPUT_ENABLED | MAV_MODE_FLAG_CUSTOM_MODE_ENABLED, 0, MAV_STATE_ACTIVE);
    bytes.resize(MAVLINK_MAX_PACKET_LEN); bytes.resize(mavlink_msg_to_send_buffer(bytes.data(), &heartbeat));
    links[0]->events.data(bytes, true); tick();
    JsonValue armed_set(passive.invoke("inspect_telemetry", R"({"message":"HEARTBEAT","field":"base_mode"})").c_str());
    REQUIRE(armed_set.WasParseSuccessful() && armed_set.View().ValueExists("armed") && armed_set.View().GetBool("armed"));
    mavlink_message_t position{};
    mavlink_msg_global_position_int_pack(1, 1, &position, 42, 10000000, 20000000, 0, 0, 0, 0, 0, 0);
    Bytes position_bytes(MAVLINK_MAX_PACKET_LEN);
    position_bytes.resize(mavlink_msg_to_send_buffer(position_bytes.data(), &position));
    links[0]->events.data(position_bytes, true); tick();
    JsonValue latitude(passive.invoke("inspect_telemetry", R"({"message":"GLOBAL_POSITION_INT","field":"lat"})").c_str());
    REQUIRE(latitude.WasParseSuccessful() && latitude.View().GetString("availability") == "available" &&
            latitude.View().ValueExists("heartbeatAgeMs") && latitude.View().GetInt64("heartbeatAgeMs") < 2500 &&
            latitude.View().ValueExists("degrees") && latitude.View().GetDouble("degrees") == 1.0 &&
            latitude.View().GetString("hemisphere") == "north");
    JsonValue east(passive.invoke("inspect_telemetry", R"({"message":"GLOBAL_POSITION_INT","field":"lon"})").c_str());
    REQUIRE(east.View().GetDouble("degrees") == 2.0 && east.View().GetString("hemisphere") == "east");
    mavlink_msg_global_position_int_pack(1, 1, &position, 43, -10000000, -20000000, 0, 0, 0, 0, 0, 0);
    position_bytes.resize(MAVLINK_MAX_PACKET_LEN);
    position_bytes.resize(mavlink_msg_to_send_buffer(position_bytes.data(), &position));
    links[0]->events.data(position_bytes, true); tick();
    JsonValue south(passive.invoke("inspect_telemetry", R"({"message":"GLOBAL_POSITION_INT","field":"lat"})").c_str());
    JsonValue west(passive.invoke("inspect_telemetry", R"({"message":"GLOBAL_POSITION_INT","field":"lon"})").c_str());
    REQUIRE(south.View().GetDouble("degrees") == -1.0 && south.View().GetString("hemisphere") == "south");
    REQUIRE(west.View().GetDouble("degrees") == -2.0 && west.View().GetString("hemisphere") == "west");
    mavlink_msg_global_position_int_pack(1, 1, &position, 44, 0, 0, 0, 0, 0, 0, 0, 0);
    position_bytes.resize(MAVLINK_MAX_PACKET_LEN);
    position_bytes.resize(mavlink_msg_to_send_buffer(position_bytes.data(), &position));
    links[0]->events.data(position_bytes, true); tick();
    JsonValue equator(passive.invoke("inspect_telemetry", R"({"message":"GLOBAL_POSITION_INT","field":"lat"})").c_str());
    JsonValue prime(passive.invoke("inspect_telemetry", R"({"message":"GLOBAL_POSITION_INT","field":"lon"})").c_str());
    REQUIRE(equator.View().GetDouble("degrees") == 0.0 && equator.View().GetString("hemisphere") == "equator");
    REQUIRE(prime.View().GetDouble("degrees") == 0.0 && prime.View().GetString("hemisphere") == "prime meridian");
    JsonValue denied(passive.invoke("search_parameters", R"({"query":"RATE"})").c_str());
    REQUIRE(denied.View().GetString("availability") == "parameter_queries_disabled");
    JsonValue unknown(passive.invoke("write_parameter", "{}").c_str());
    REQUIRE(unknown.View().GetString("availability") == "unknown_tool");
    JsonValue invalid(passive.invoke("describe_vehicle", R"({"extra":true})").c_str());
    REQUIRE(invalid.View().GetString("availability") == "invalid_request");
    JsonValue nul_message(passive.invoke("inspect_telemetry",
        R"({"message":"HEARTBEAT\u0000OTHER","field":"base_mode"})").c_str());
    REQUIRE(nul_message.View().GetString("availability") == "invalid_request");
    JsonValue nul_field(passive.invoke("inspect_telemetry",
        R"({"message":"HEARTBEAT","field":"base_mode\u0000other"})").c_str());
    REQUIRE(nul_field.View().GetString("availability") == "invalid_request");
    JsonValue nul_parameter(passive.invoke("read_parameter", R"({"name":"PARAM\u0000OTHER"})").c_str());
    REQUIRE(nul_parameter.View().GetString("availability") == "invalid_request");
    JsonValue literal_escape(passive.invoke("describe_vehicle", R"({"message":"\\u0000"})").c_str());
    REQUIRE(literal_escape.View().GetString("availability") == "available");
    const auto grant = session.enable_parameter_queries(); REQUIRE(grant);
    REQUIRE(session.parameter_query_status(grant) == "ineligible_redcon");
    REQUIRE(links[0]->text.empty() && links[0]->binary.empty());
    REQUIRE(session.query_parameters(grant)); tick();
    REQUIRE(session.parameter_result(grant) && session.parameter_result(grant)->availability == "ineligible_redcon");
    REQUIRE(links[0]->text.empty() && links[0]->binary.empty());
    const auto active_tick = [&] {
        const auto now = std::chrono::steady_clock::now(); session.verified({true, 1}, now); REQUIRE(session.tick(now));
    };
    REQUIRE(session.query_parameters(grant)); active_tick();
    REQUIRE(!links[0]->text.empty() && links[0]->binary.empty());
    active_tick(); REQUIRE(links[0]->binary.size() == 1);
    REQUIRE(session.upstream_mavlink_frames() == 1 && session.control_leases_acquired() == 1);
    REQUIRE(links[0]->binary[0][7] == MAVLINK_MSG_ID_PARAM_REQUEST_LIST);
    REQUIRE(!session.send(frame()));
    mavlink_message_t value{};
    const char name[16] = "RATE_TEST";
    mavlink_msg_param_value_pack(1, 1, &value, name, 42.0f, MAV_PARAM_TYPE_REAL32, 1, 0);
    bytes.resize(MAVLINK_MAX_PACKET_LEN); bytes.resize(mavlink_msg_to_send_buffer(bytes.data(), &value));
    links[0]->events.data(bytes, true); active_tick();
    auto inventory = session.parameter_result(grant);
    REQUIRE(inventory && inventory->availability == "available" && inventory->inventory.complete);
    REQUIRE(inventory->inventory.entries.size() == 1 && inventory->inventory.entries[0].name == "RATE_TEST");
    REQUIRE(links[0]->text.back().find("control.release_active") != std::string::npos);
    const auto sent_before_cache = links[0]->binary.size(), controls_before_cache = links[0]->text.size();
    REQUIRE(session.query_parameters(grant)); active_tick();
    REQUIRE(session.parameter_result(grant)->availability == "available");
    REQUIRE(links[0]->binary.size() == sent_before_cache && links[0]->text.size() == controls_before_cache);
    REQUIRE(session.search_parameters(grant, "rate")); active_tick();
    REQUIRE(session.parameter_result(grant)->inventory.complete && session.parameter_result(grant)->inventory.entries.size() == 1);
    REQUIRE(session.search_parameters(grant, "absent")); active_tick();
    REQUIRE(session.parameter_result(grant)->inventory.complete && session.parameter_result(grant)->inventory.entries.empty());
    REQUIRE(session.query_parameters(grant, "MISSING")); active_tick();
    REQUIRE(session.parameter_result(grant)->availability == "not_found");
    REQUIRE(links[0]->binary.size() == sent_before_cache && links[0]->text.size() == controls_before_cache);
    links[0]->busy = true;
    REQUIRE(session.query_parameters(grant, "RATE_TEST")); active_tick(); active_tick();
    REQUIRE(session.parameter_result(grant)->availability == "lease_busy");
    REQUIRE(session.parameter_query_status(grant) == "lease_busy");
    REQUIRE(links[0]->binary.size() == sent_before_cache);
    REQUIRE(session.discovery().identity(std::chrono::steady_clock::now()).available);
    links[0]->busy = false;
    REQUIRE(session.query_parameters(grant, "RATE_TEST")); active_tick(); active_tick();
    REQUIRE(links[0]->binary.size() == 2 && links[0]->binary.back()[7] == MAVLINK_MSG_ID_PARAM_REQUEST_READ);
    links[0]->events.data(bytes, true); active_tick();
    auto read = session.parameter_result(grant);
    REQUIRE(read && read->availability == "available" && read->value && read->value->name == "RATE_TEST" &&
            read->value_availability == "available" && std::get<double>(*read->decoded_value) == 42.0);
    const auto integer_read = [&](std::uint64_t capabilities, bool advertise, float raw) {
        if (advertise) {
            mavlink_message_t version{}; mavlink_autopilot_version_t info{}; info.capabilities = capabilities;
            mavlink_msg_autopilot_version_encode(1, 1, &version, &info);
            Bytes encoded(MAVLINK_MAX_PACKET_LEN); encoded.resize(mavlink_msg_to_send_buffer(encoded.data(), &version));
            links[0]->events.data(encoded, true); active_tick();
        }
        REQUIRE(session.query_parameters(grant, "RATE_TEST")); active_tick(); active_tick();
        mavlink_message_t response{};
        mavlink_msg_param_value_pack(1, 1, &response, name, raw, MAV_PARAM_TYPE_UINT32, 1, 0);
        Bytes encoded(MAVLINK_MAX_PACKET_LEN); encoded.resize(mavlink_msg_to_send_buffer(encoded.data(), &response));
        links[0]->events.data(encoded, true); active_tick(); return session.parameter_result(grant);
    };
    auto ardupilot_encoding = integer_read(0, false, 42.0f);
    REQUIRE(ardupilot_encoding->encoding == "c_cast_ardupilot" && ardupilot_encoding->decoded_value &&
            std::get<std::uint64_t>(*ardupilot_encoding->decoded_value) == 42);
    auto conflicting_encoding = integer_read(MAV_PROTOCOL_CAPABILITY_PARAM_ENCODE_BYTEWISE |
        MAV_PROTOCOL_CAPABILITY_PARAM_ENCODE_C_CAST, true, 42.0f);
    REQUIRE(conflicting_encoding->value_availability == "encoding_unknown" && !conflicting_encoding->decoded_value);
    auto cast_encoding = integer_read(MAV_PROTOCOL_CAPABILITY_PARAM_ENCODE_C_CAST, true, 42.0f);
    REQUIRE(cast_encoding->encoding == "c_cast" && std::get<std::uint64_t>(*cast_encoding->decoded_value) == 42);
    mavlink_param_union_t raw{}; raw.param_uint32 = 0xdeadbeef;
    auto byte_encoding = integer_read(MAV_PROTOCOL_CAPABILITY_PARAM_ENCODE_BYTEWISE, true, raw.param_float);
    REQUIRE(byte_encoding->encoding == "bytewise" && std::get<std::uint64_t>(*byte_encoding->decoded_value) == 0xdeadbeef);
    mavlink_message_t changed{};
    mavlink_msg_heartbeat_pack(1, 1, &changed, MAV_TYPE_GROUND_ROVER, MAV_AUTOPILOT_ARDUPILOTMEGA, 0, 0, MAV_STATE_ACTIVE);
    Bytes changed_frame(MAVLINK_MAX_PACKET_LEN); changed_frame.resize(mavlink_msg_to_send_buffer(changed_frame.data(), &changed));
    links[0]->events.data(changed_frame, true);
    Bytes original_frame(MAVLINK_MAX_PACKET_LEN); original_frame.resize(mavlink_msg_to_send_buffer(original_frame.data(), &heartbeat));
    links[0]->events.data(original_frame, true);
    REQUIRE(session.parameter_result(grant)->availability == "telemetry_unavailable");
    REQUIRE(session.query_parameters(grant, "RATE_TEST")); active_tick(); active_tick();
    REQUIRE(links[0]->binary.size() == 7 && links[0]->binary.back()[7] == MAVLINK_MSG_ID_PARAM_REQUEST_READ);
    session.disable_parameter_queries(grant); active_tick();
    REQUIRE(!session.parameter_result(grant));
    REQUIRE(links[0]->text.back().find("control.release_active") != std::string::npos);
    links[0]->events.data(bytes, true); active_tick(); REQUIRE(!session.parameter_result(grant));
    REQUIRE(session.acquire("manual")); active_tick(); active_tick();
    const auto manual_grant = session.enable_parameter_queries();
    REQUIRE(session.parameter_query_status(manual_grant) == "manual_busy");
    const auto manual_text_count = links[0]->text.size(), manual_frame_count = links[0]->binary.size();
    REQUIRE(session.query_parameters(manual_grant, "RATE_TEST")); active_tick();
    REQUIRE(session.parameter_result(manual_grant)->availability == "lease_busy");
    REQUIRE(links[0]->text.size() == manual_text_count && links[0]->binary.size() == manual_frame_count);
    session.release(); active_tick();
    REQUIRE(session.query_parameters(manual_grant, "RATE_TEST")); active_tick();
    session.disable_parameter_queries(manual_grant); active_tick();
    REQUIRE(links[0]->binary.size() == manual_frame_count && !session.parameter_result(manual_grant));
    REQUIRE(links[0]->text.back().find("control.release_active") != std::string::npos);
    for (const auto& frame : links[0]->binary)
        REQUIRE(frame[7] == MAVLINK_MSG_ID_PARAM_REQUEST_LIST || frame[7] == MAVLINK_MSG_ID_PARAM_REQUEST_READ);
    session.shutdown("test"); REQUIRE(!session.enable_parameter_queries());
}
void parameter_tools_failure_paths() {
    RecordingOperator op;
    std::vector<std::shared_ptr<FakeState>> links;
    Session session(profile("tbot", "id", "region", "ca"), [&] {
        auto state = std::make_shared<FakeState>(); links.push_back(state); return std::make_unique<FakeTransport>(state);
    }, op, std::chrono::steady_clock::now());
    const auto tick = [&](Time now) { session.verified({true, 2}, now); REQUIRE(session.tick(now)); };
    auto now = std::chrono::steady_clock::now(); tick(now);
    const auto grant = session.enable_parameter_queries(); REQUIRE(session.query_parameters(grant));
    now = std::chrono::steady_clock::now(); tick(now);
    REQUIRE(session.parameter_result(grant)->availability == "telemetry_unavailable" && links[0]->text.empty());
    mavlink_message_t heartbeat{};
    mavlink_msg_heartbeat_pack(1, 1, &heartbeat, MAV_TYPE_GROUND_ROVER, MAV_AUTOPILOT_ARDUPILOTMEGA, 0, 0, MAV_STATE_ACTIVE);
    Bytes bytes(MAVLINK_MAX_PACKET_LEN); bytes.resize(mavlink_msg_to_send_buffer(bytes.data(), &heartbeat));
    links[0]->events.data(bytes, true); now = std::chrono::steady_clock::now(); tick(now);
    REQUIRE(session.query_parameters(grant)); tick(now); tick(now);
    REQUIRE(links[0]->binary.size() == 1 && links[0]->binary.back()[7] == MAVLINK_MSG_ID_PARAM_REQUEST_LIST);
    mavlink_message_t value{}; const char name[16] = "PARTIAL";
    mavlink_msg_param_value_pack(1, 1, &value, name, 1.0f, MAV_PARAM_TYPE_REAL32, 2, 0);
    bytes.resize(MAVLINK_MAX_PACKET_LEN); bytes.resize(mavlink_msg_to_send_buffer(bytes.data(), &value));
    links[0]->events.data(bytes, true);
    for (int i = 1; i <= 10; ++i) tick(now + std::chrono::seconds(i));
    auto partial = session.parameter_result(grant);
    REQUIRE(partial && partial->availability == "partial" && !partial->inventory.complete && partial->inventory.entries.size() == 1);
    REQUIRE(links[0]->text.back().find("control.release_active") != std::string::npos);
    REQUIRE(session.query_parameters(grant, "PARTIAL"));
    tick(now + 10s); tick(now + 10s);
    REQUIRE(links[0]->binary.size() == 2 && links[0]->binary.back()[7] == MAVLINK_MSG_ID_PARAM_REQUEST_READ);
    links[0]->state = Connection::failed; tick(now + 11s);
    auto lost = session.parameter_result(grant);
    REQUIRE(lost && (lost->availability == "peer_replaced" || lost->availability == "telemetry_unavailable") && lost->inventory.entries.empty());
    links[0]->events.data(bytes, true); tick(now + 12s);
    auto after_replacement = session.parameter_result(grant);
    REQUIRE(!after_replacement || after_replacement->inventory.entries.empty());

    RecordingOperator other_op;
    std::shared_ptr<FakeState> other_link;
    Session other(profile("tbot", "id", "region", "ca"), [&] {
        other_link = std::make_shared<FakeState>(); return std::make_unique<FakeTransport>(other_link);
    }, other_op, std::chrono::steady_clock::now());
    auto other_now = std::chrono::steady_clock::now();
    const auto other_tick = [&](Time at) { other.verified({true, 2}, at); REQUIRE(other.tick(at)); };
    other_tick(other_now);
    Bytes hb(MAVLINK_MAX_PACKET_LEN); hb.resize(mavlink_msg_to_send_buffer(hb.data(), &heartbeat));
    other_link->events.data(hb, true); other_now = std::chrono::steady_clock::now(); other_tick(other_now);
    mavlink_message_t unqualified_position{};
    mavlink_msg_global_position_int_pack(1, 1, &unqualified_position, 1, 10000000, 20000000, 0, 0, 0, 0, 0, 0);
    Bytes unqualified_frame(MAVLINK_MAX_PACKET_LEN);
    unqualified_frame.resize(mavlink_msg_to_send_buffer(unqualified_frame.data(), &unqualified_position));
    other_link->events.data(unqualified_frame, true); other_now = std::chrono::steady_clock::now(); other_tick(other_now);
    ReadTools unqualified_tools(other, 0, std::chrono::steady_clock::now() + 2s, [] { return true; });
    JsonValue unqualified(unqualified_tools.invoke("inspect_telemetry", R"({"message":"GLOBAL_POSITION_INT","field":"lat"})").c_str());
    REQUIRE(unqualified.WasParseSuccessful() && unqualified.View().GetString("availability") == "position_unqualified" &&
            unqualified.View().ValueExists("reason") && !unqualified.View().ValueExists("values") && !unqualified.View().ValueExists("degrees"));
    const auto other_grant = other.enable_parameter_queries();
    REQUIRE(other.query_parameters(other_grant, "MISSING")); other_tick(other_now); other_tick(other_now);
    for (int i = 1; i <= 10; ++i) other_tick(other_now + std::chrono::seconds(i));
    REQUIRE(other.parameter_result(other_grant)->availability == "timeout");
    REQUIRE(other_link->text.back().find("control.release_active") != std::string::npos);
}
void parameter_search_pages() {
    RecordingOperator op;
    std::shared_ptr<FakeState> link;
    Session session(profile("tbot", "id", "region", "ca"), [&] {
        link = std::make_shared<FakeState>(); return std::make_unique<FakeTransport>(link);
    }, op, std::chrono::steady_clock::now());
    const auto tick = [&] { const auto now = std::chrono::steady_clock::now(); session.verified({true, 2}, now); REQUIRE(session.tick(now)); };
    tick();
    mavlink_message_t heartbeat{};
    mavlink_msg_heartbeat_pack(1, 1, &heartbeat, MAV_TYPE_GROUND_ROVER, MAV_AUTOPILOT_ARDUPILOTMEGA, 0, 0, MAV_STATE_ACTIVE);
    Bytes bytes(MAVLINK_MAX_PACKET_LEN); bytes.resize(mavlink_msg_to_send_buffer(bytes.data(), &heartbeat));
    link->events.data(bytes, true); tick();
    const auto grant = session.enable_parameter_queries();
    REQUIRE(session.search_parameters(grant, "")); tick(); tick();
    REQUIRE(link->binary.size() == 1 && link->binary[0][7] == MAVLINK_MSG_ID_PARAM_REQUEST_LIST);
    for (unsigned i = 0; i < 70; ++i) {
        const auto name = "PARAM_" + std::to_string(i);
        char id[16]{}; std::copy(name.begin(), name.end(), id);
        mavlink_message_t value{};
        mavlink_msg_param_value_pack(1, 1, &value, id, static_cast<float>(i), MAV_PARAM_TYPE_REAL32, 70, i);
        bytes.resize(MAVLINK_MAX_PACKET_LEN); bytes.resize(mavlink_msg_to_send_buffer(bytes.data(), &value));
        link->events.data(bytes, true);
    }
    tick(); REQUIRE(session.parameter_result(grant)->inventory.complete);
    const auto frames_before = link->binary.size(), controls_before = link->text.size();
    ReadTools tools(session, grant, std::chrono::steady_clock::now() + 5s, [] { return true; });
    ReadTools disabled(session, 0, std::chrono::steady_clock::now() + 5s, [] { return true; });
    JsonValue disabled_read(disabled.invoke("read_parameter", R"({"name":"PARAM_0"})").c_str());
    REQUIRE(disabled_read.View().GetString("availability") == "parameter_queries_disabled");
    JsonValue guessed(tools.invoke("read_parameter", R"({"name":"PARAM_0"})").c_str());
    REQUIRE(guessed.View().GetString("availability") == "search_required" && link->binary.size() == frames_before &&
            link->text.size() == controls_before);
    const auto invoke = [&](const std::string& input) {
        auto future = std::async(std::launch::async, [&] { return tools.invoke("search_parameters", input); });
        while (future.wait_for(1ms) != std::future_status::ready) tick();
        return future.get();
    };
    JsonValue first(invoke(R"({"query":""})").c_str());
    REQUIRE(first.WasParseSuccessful() && first.View().GetArray("matches").GetLength() == 64 &&
            first.View().GetBool("matchesTruncated") && first.View().GetInt64("nextOffset") == 64);
    JsonValue later_page(tools.invoke("read_parameter", R"({"name":"PARAM_64"})").c_str());
    REQUIRE(later_page.View().GetString("availability") == "search_required" && link->binary.size() == frames_before);
    JsonValue second(invoke(R"({"query":"","offset":64})").c_str());
    REQUIRE(second.WasParseSuccessful() && second.View().GetArray("matches").GetLength() == 6 &&
            !second.View().GetBool("matchesTruncated") && !second.View().ValueExists("nextOffset"));
    REQUIRE(first.View().GetArray("matches")[0].AsObject().GetString("name") == "PARAM_0" &&
            second.View().GetArray("matches")[0].AsObject().GetString("name") == "PARAM_64");
    JsonValue empty(invoke(R"({"query":"NO_MATCH"})").c_str());
    REQUIRE(empty.WasParseSuccessful() && empty.View().GetArray("matches").GetLength() == 0 && empty.View().ValueExists("searchAdvice"));
    REQUIRE(link->binary.size() == frames_before && link->text.size() == controls_before);
    ReadTools next_turn(session, grant, std::chrono::steady_clock::now() + 5s, [] { return true; });
    JsonValue old_name(next_turn.invoke("read_parameter", R"({"name":"PARAM_0"})").c_str());
    REQUIRE(old_name.View().GetString("availability") == "search_required" && link->binary.size() == frames_before);
    auto read = std::async(std::launch::async, [&] { return tools.invoke("read_parameter", R"({"name":"PARAM_0"})"); });
    bool replied = false;
    while (read.wait_for(1ms) != std::future_status::ready) {
        tick();
        if (!replied && link->binary.size() > frames_before) {
            char id[16] = "PARAM_0"; mavlink_message_t value{};
            mavlink_msg_param_value_pack(1, 1, &value, id, 42.0f, MAV_PARAM_TYPE_REAL32, 70, 0);
            bytes.resize(MAVLINK_MAX_PACKET_LEN); bytes.resize(mavlink_msg_to_send_buffer(bytes.data(), &value));
            link->events.data(bytes, true); replied = true;
        }
    }
    JsonValue verified(read.get().c_str());
    REQUIRE(replied && verified.View().GetString("availability") == "available" &&
            verified.View().GetString("name") == "PARAM_0" && verified.View().GetString("valueAvailability") == "available");
    for (const auto* invalid : {R"({"query":"","offset":-1})", R"({"query":"","offset":4097})", R"({"query":"","offset":"1"})"}) {
        JsonValue rejected(tools.invoke("search_parameters", invalid).c_str());
        REQUIRE(rejected.View().GetString("availability") == "invalid_request");
    }
    JsonValue rejected_read(tools.invoke("read_parameter", R"({"name":"PARAM_0","offset":0})").c_str());
    REQUIRE(rejected_read.View().GetString("availability") == "invalid_request");
}
void profile_and_framing() {
    auto p = profile("tbot", "unrelated-name", "region", "ca");
    REQUIRE(p.telemetry.channel == "unrelated-name-mavlink");
    REQUIRE(p.video.channel == "unrelated-name-board-video");
    REQUIRE(p.telemetry.region == "region" && p.telemetry.label == "txing.mavlink.v1");
    REQUIRE(!p.telemetry.force_relay && !p.video.force_relay);
    const auto virtual_quad = profile("virtual-quad", "unrelated-name", "region", "ca");
    REQUIRE(virtual_quad.allows_control && virtual_quad.telemetry.force_relay && virtual_quad.video.force_relay);
    bool rejected = false;
    try { profile("unit", "tbot-name", "region", "ca"); } catch (...) { rejected = true; }
    REQUIRE(rejected); REQUIRE(valid_mavlink2(frame())); REQUIRE(valid_mavlink2(frame(true)));
    auto bad = frame(); bad.push_back(0); REQUIRE(!valid_mavlink2(bad));
    bad = frame(); bad[2] = 2; REQUIRE(!valid_mavlink2(bad));
}
void virtual_quad_observation() {
    const std::string sparkplug = R"({"version":9,"state":{"reported":{"topic":{"deviceId":"id","namespace":"spBv1.0","messageType":"DDATA"},"payload":{"timestamp":2000,"metrics":{"redcon":1,"capability":{"agent":true},"virtualQuad":{"sessionId":"quad-1"}}}}}})";
    const std::string simulation = R"({"state":{"reported":{"phase":"operational","sessionId":"quad-1","flightDeadlineMs":12000,"availabilityWatermarkMs":2000,"availabilityExpiresAtMs":7000}}})";
    const auto ready = parse_simulation_projection(sparkplug, simulation, "id", 2100);
    REQUIRE(ready.active == true && ready.simulation_bound && ready.simulation &&
            ready.simulation->session_id == "quad-1" && ready.simulation->session_deadline == 12 &&
            ready.simulation->flight_deadline == 12);
    REQUIRE(parse_simulation_projection(sparkplug, simulation, "id", 7000).active == false);
    REQUIRE(parse_simulation_projection(sparkplug, R"({"state":{"reported":{"phase":"stopping"}}})", "id", 2100).active == false);
    auto changed = simulation;
    changed.replace(changed.find("quad-1"), 6, "quad-2");
    REQUIRE(parse_simulation_projection(sparkplug, changed, "id", 2100).active == false);
    const std::string newer_watermark = R"({"state":{"reported":{"phase":"operational","sessionId":"quad-1","flightDeadlineMs":12000,"availabilityWatermarkMs":2001,"availabilityExpiresAtMs":7000}}})";
    REQUIRE(!parse_simulation_projection(sparkplug, newer_watermark, "id", 2100).active.has_value());
    auto partial = sparkplug;
    partial.replace(partial.find("\"redcon\":1"), 10, "\"redcon\":2");
    const std::string starting = R"({"state":{"reported":{"phase":"starting","sessionId":"quad-1","startupDeadlineMs":6000,"shutdownDeadlineMs":17000,"availabilityWatermarkMs":2000,"availabilityExpiresAtMs":7000}}})";
    const auto early = parse_simulation_projection(partial, starting, "id", 2100);
    REQUIRE(early.active == true && early.redcon == 2 && early.simulation &&
            early.simulation->session_id == "quad-1" && early.simulation->session_deadline == 17 &&
            !early.simulation->flight_deadline);
    REQUIRE(parse_simulation_projection(partial, starting, "id", 6000).active == false);
    REQUIRE(parse_simulation_projection(sparkplug, starting, "id", 2100).active == false);
    REQUIRE(parse_simulation_projection(partial, simulation, "id", 2100).active == true);
    std::string generation;
    REQUIRE(observing_simulation(ready, generation).born && generation == "quad-1");
    auto replacement = ready;
    replacement.simulation->session_id = "quad-2";
    REQUIRE(!observing_simulation(replacement, generation).born);
    const MicrovmRun run{"vm-1", "id", "eu-central-1", "run-1", "quad-1", 12, true};
    const ControllerState assignment{{9, 2000, 0, true, true, Activation{"quad-1", 2, 12}},
        RunReservation{"run-1", "quad-1", "1.0.0", "request", "vm-1", RunPhase::running}};
    REQUIRE(assigned_run_lifecycle(run, ready, assignment).born);
    REQUIRE(!assigned_run_lifecycle(run, replacement, assignment).born);
    REQUIRE(!assigned_run_lifecycle(run, parse_projection_observation(sparkplug, "id"), assignment).born);

    MicrovmRun early_run = run;
    early_run.deadline = 17;
    auto early_assignment = assignment;
    early_assignment.activation.activation->deadline = 17;
    REQUIRE(assigned_run_lifecycle(early_run, early, early_assignment).redcon == 2);
    const auto waiting_for_projection = parse_simulation_projection(partial, newer_watermark, "id", 2100);
    bool pending = false;
    try { assigned_run_lifecycle(early_run, waiting_for_projection, early_assignment); }
    catch (const std::runtime_error&) { pending = true; }
    REQUIRE(pending);

    Fixture f("virtual-quad");
    f.session.verified({true, 2, f.now + 5s}, f.now);
    REQUIRE(f.session.tick(f.now) && f.links.size() == 1);
    auto telemetry = f.links[0];
    REQUIRE(f.session.acquire("test"));
    REQUIRE(f.session.tick(f.now) && telemetry->text.empty());
    f.session.verified({true, 1, f.now + 5s}, f.now);
    REQUIRE(f.session.tick(f.now) && f.links.size() == 2);
    f.links[0]->events.data(frame(), true);
    f.links[1]->events.video({Bytes{1, 2, 3}, "h264", 100, std::chrono::system_clock::now()});
    eventually([&] { return f.op.telemetry_count == 1 && f.op.video_count == 1; });
    REQUIRE(!f.session.send(frame()) && f.links[0]->text.empty() && f.links[0]->binary.empty());
    f.acquire();
    REQUIRE(f.links[0]->binary == std::vector<Bytes>{frame(true)});
    REQUIRE(f.session.send(frame()));
    f.session.verified({true, 2, f.now + 5s}, f.now + 1s);
    REQUIRE(f.session.tick(f.now + 1s) && telemetry->binary.size() == 1 && telemetry->stops == 0);
    REQUIRE(f.links[1]->stops == 1 && telemetry->text.back().find("control.release_active") != std::string::npos);
    REQUIRE(!f.session.tick(f.now + 5s));
    REQUIRE(f.links[0]->stops == 1 && f.links[1]->stops == 1);
    REQUIRE(!f.session.send(frame()));
}
void lifecycle_and_recovery() {
    Fixture f; REQUIRE(f.session.tick(f.now)); REQUIRE(f.links.empty());
    f.active(2); REQUIRE(f.links.size() == 1);
    f.session.verified({true, 1}, f.now); f.session.tick(f.now); REQUIRE(f.links.size() == 2);
    auto telemetry = f.links[0], video = f.links[1];
    video->state = Connection::failed; f.session.tick(f.now + 1s);
    REQUIRE(video->stops == 1 && telemetry->stops == 0);
    f.session.tick(f.now + 2s); REQUIRE(f.links.size() == 3);
    f.session.verified({true, 2}, f.now + 3s); f.session.tick(f.now + 3s);
    REQUIRE(f.links[2]->stops == 1 && telemetry->stops == 0);
    REQUIRE(f.session.tick(f.now + 17s));
    REQUIRE(!f.session.tick(f.now + 18s)); REQUIRE(telemetry->stops == 1);
    for (auto lifecycle : {Lifecycle{false, 1}, Lifecycle{true, 3}, Lifecycle{true, 4}}) {
        Fixture stopped; stopped.session.verified(lifecycle, stopped.now);
        REQUIRE(!stopped.session.tick(stopped.now)); REQUIRE(stopped.links.empty());
    }
    Fixture late; late.active(2); const auto hours = late.now + std::chrono::hours(24);
    late.links[0]->events.data(frame(), true);
    late.session.verified({true, 2}, hours); late.session.tick(hours);
    late.links[0]->state = Connection::failed; late.session.tick(hours + 1s);
    REQUIRE(late.links[0]->stops == 1); late.session.tick(hours + 2s); REQUIRE(late.links.size() == 2);
    Fixture slow; slow.active(); slow.acquire();
    slow.links[1]->cleanup_complete = false; slow.links[1]->state = Connection::failed;
    slow.session.tick(slow.now + 1s); slow.session.tick(slow.now + 2s);
    REQUIRE(slow.links.size() == 2 && slow.links[0]->stops == 0);
    slow.session.send(frame(true)); slow.session.tick(slow.now + 2s);
    REQUIRE(slow.links[0]->binary.size() == 2);
    slow.links[1]->cleanup_complete = true; slow.session.tick(slow.now + 3s);
    REQUIRE(slow.links.size() == 3);
}
void silent_telemetry_recovery() {
    Fixture f; f.active(); f.acquire();
    auto telemetry = f.links[0], video = f.links[1];
    telemetry->cleanup_complete = false;
    for (int second = 1; second <= 18; ++second) {
        if (second == 4) telemetry->events.data(frame(), true);
        // Control replies and lifecycle success must not hide missing MAVLink.
        f.session.client_activity();
        f.session.verified({true, 1}, f.now + std::chrono::seconds(second));
        REQUIRE(f.session.tick(f.now + std::chrono::seconds(second)));
        REQUIRE(telemetry->stops == 0 && video->stops == 0);
    }
    eventually([&] { return f.op.telemetry_count == 1; });
    telemetry->events.data({0}, true); // Invalid frames do not refresh receipt.
    const auto sent = telemetry->binary.size();
    REQUIRE(f.session.send(frame(true)));
    f.session.verified({true, 1}, f.now + 19s);
    REQUIRE(f.session.tick(f.now + 19s));
    eventually([&] { return f.op.lost == 1; });
    REQUIRE(telemetry->stops == 1 && video->stops == 0);
    REQUIRE(telemetry->binary.size() == sent); // Queued authority is fenced.
    REQUIRE(!f.session.send(frame(true)));
    telemetry->events.data(frame(), true); // Retired generation is ignored.
    f.session.verified({true, 1}, f.now + 20s); f.session.tick(f.now + 20s);
    REQUIRE(f.links.size() == 2); // Teardown never blocks or overlaps peers.
    telemetry->cleanup_complete = true;
    f.session.tick(f.now + 21s);
    REQUIRE(f.links.size() == 3 && video->stops == 0);
    auto replacement = f.links[2];
    replacement->events.data(frame(), true); f.session.tick(f.now + 22s);
    eventually([&] { return f.op.telemetry_count == 2; });
    REQUIRE(f.op.granted == 1 && replacement->binary.empty());
    telemetry->events.data(frame(), true);
    f.session.verified({true, 1}, f.now + 36s); f.session.tick(f.now + 36s);
    REQUIRE(replacement->stops == 0);
    f.session.verified({true, 1}, f.now + 37s); f.session.tick(f.now + 37s);
    REQUIRE(replacement->stops == 1 && video->stops == 0);

    Fixture negotiation; negotiation.active(2);
    negotiation.links[0]->state = Connection::connecting;
    negotiation.session.verified({true, 2}, negotiation.now + 14s);
    negotiation.session.tick(negotiation.now + 14s);
    negotiation.links[0]->state = Connection::connected;
    negotiation.session.verified({true, 2}, negotiation.now + 19s);
    negotiation.session.tick(negotiation.now + 19s);
    negotiation.session.verified({true, 2}, negotiation.now + 33s);
    negotiation.session.tick(negotiation.now + 33s);
    REQUIRE(negotiation.links[0]->stops == 0);
    negotiation.session.verified({true, 2}, negotiation.now + 34s);
    negotiation.session.tick(negotiation.now + 34s);
    REQUIRE(negotiation.links[0]->stops == 1);
}
void operator_and_authority() {
    Fixture f; f.active(); f.links[0]->events.data(frame(), true);
    f.links[1]->events.video({{0,0,0,1,0x65,1}, "h264", 7654, std::chrono::system_clock::now()});
    eventually([&] { return f.op.telemetry_count == 1 && f.op.video_count == 1; });
    REQUIRE(!f.session.send(frame())); f.session.tick(f.now); REQUIRE(f.links[0]->binary.empty());
    f.acquire(); REQUIRE(f.links[0]->binary.size() == 1 && f.links[0]->binary[0] == frame(true));
    REQUIRE(f.session.send(frame(true))); f.session.tick(f.now + 1s); f.session.tick(f.now + 1s);
    REQUIRE(f.links[0]->binary.size() == 2 && f.op.lost == 0);
    f.session.tick(f.now + 6s); eventually([&] { return f.op.lost == 1; });
    REQUIRE(f.links[0]->text.back().find("control.release_active") != std::string::npos);
    f.session.tick(f.now + 7s); REQUIRE(f.op.granted == 1);
    Fixture busy; busy.active(2); busy.links[0]->busy = true;
    busy.session.acquire("other"); busy.session.tick(busy.now); busy.session.tick(busy.now);
    eventually([&] { return busy.op.lost == 1; }); REQUIRE(busy.op.granted == 0);
}
void loss_and_shutdown() {
    Fixture f; f.active(); f.acquire();
    receive(f.links[0], reply("unrelated", "control.state", 8)); f.session.tick(f.now + 1s);
    eventually([&] { return f.op.lost == 1; });
    f.session.send(frame()); f.session.tick(f.now + 1s); REQUIRE(f.links[0]->binary.size() == 1);
    Fixture disconnect; disconnect.active(2); disconnect.acquire();
    disconnect.links[0]->state = Connection::failed; disconnect.session.tick(disconnect.now + 1s);
    eventually([&] { return disconnect.op.lost == 1; });
    disconnect.session.tick(disconnect.now + 2s); REQUIRE(disconnect.op.granted == 1);
    Fixture shutdown; shutdown.active(2); shutdown.acquire(); shutdown.session.shutdown("test shutdown");
    REQUIRE(shutdown.links[0]->text.back().find("control.release_active") != std::string::npos);
    REQUIRE(shutdown.links[0]->stops == 1);
    Fixture expiry; expiry.active(2); expiry.acquire(); expiry.links[0]->renew = false;
    expiry.session.client_activity(); expiry.session.tick(expiry.now + 1s);
    expiry.session.client_activity(); expiry.session.tick(expiry.now + 4s);
    eventually([&] { return expiry.op.lost == 1; });
}
void queued_authority() {
    Fixture f; f.active(2); f.op.actions = nullptr;
    REQUIRE(f.session.acquire("test")); f.session.tick(f.now);
    // The board reply is queued, but the operator has not been granted control.
    // A frame submitted now must never become authorized by that later reply.
    REQUIRE(!f.session.send(frame(true))); f.session.tick(f.now);
    eventually([&] { return f.op.granted == 1; });
    REQUIRE(f.links[0]->binary.empty());
    // A frame queued with authority must also be dropped if a takeover is
    // observed before dispatch. Explicit reacquisition permits only new work.
    REQUIRE(f.session.send(frame(true)));
    receive(f.links[0], reply("takeover", "control.state", 8)); f.session.tick(f.now);
    REQUIRE(f.links[0]->binary.empty());
    REQUIRE(!f.session.send(frame(true)));
    f.links[0]->epoch = 9;
    REQUIRE(f.session.acquire("test")); f.session.tick(f.now); f.session.tick(f.now);
    eventually([&] { return f.op.granted == 2; });
    REQUIRE(f.links[0]->binary.empty());
    REQUIRE(f.session.send(frame(true))); f.session.tick(f.now);
    REQUIRE(f.links[0]->binary == std::vector<Bytes>{frame(true)});
}
void malformed_control_diagnostics() {
    const std::string marker = "private-control-marker";
    for (const auto& payload : std::vector<std::string>{
            "", marker, "{\"" + marker + "\":",
            "{\"" + marker + "\":\"" + std::string(1, '\0') + "\"}"}) {
        Fixture f; f.active(); f.acquire();
        auto telemetry = f.links[0], video = f.links[1];
        telemetry->renew = false;
        f.session.client_activity(); f.session.tick(f.now + 1s);
        const auto sent = telemetry->binary.size();
        REQUIRE(f.session.send(frame(true)));
        receive(telemetry, payload); f.session.tick(f.now + 2s);
        eventually([&] { return f.op.lost == 1; });
        REQUIRE(telemetry->binary.size() == sent); // Fence queued authority.
        REQUIRE(!f.session.send(frame(true)));
        REQUIRE(telemetry->text.back().find("control.release_active") != std::string::npos);
        REQUIRE(f.op.loss_reason.find("invalid control JSON") == 0);
        REQUIRE(f.op.loss_reason.find("bytes=" + std::to_string(payload.size())) != std::string::npos);
        REQUIRE(f.op.loss_reason.find(marker) == std::string::npos);
        REQUIRE(f.op.loss_reason.size() < 180);
        telemetry->events.data(frame(), true);
        f.session.client_activity(); f.session.tick(f.now + 3s);
        eventually([&] { return f.op.telemetry_count == 1; });
        REQUIRE(telemetry->stops == 0 && video->stops == 0);
        REQUIRE(f.op.granted == 1); // Healthy traffic does not reacquire.
    }
}
void bounded_video() {
    Queue<Bytes> q(2, 3); REQUIRE(q.push({1,2}, 2)); REQUIRE(q.push({3,4}, 2)); REQUIRE(q.dropped() == 1);
    REQUIRE(!q.push({1,2,3,4}, 4)); REQUIRE(q.pop().value() == Bytes({3,4}));
    Fixture f; f.active(); f.op.block_video = true;
    struct Unblock { RecordingOperator& op; ~Unblock() { op.block_video = false; } } unblock{f.op};
    f.links[1]->events.video({{1}, "h264", 1, std::chrono::system_clock::now()});
    eventually([&] { return f.op.in_video.load(); });
    for (int i=0; i<100; ++i) f.links[1]->events.video({Bytes(1024*1024, 1), "h264", 42, std::chrono::system_clock::now()});
    REQUIRE(f.session.video_dropped() >= 96);
    f.links[0]->events.data(frame(), true); f.acquire();
    eventually([&] { return f.op.telemetry_count == 1; });
    f.session.release(); f.session.tick(f.now); eventually([&] { return f.op.lost == 1; });
}
struct RotatingCredentials : Aws::Auth::AWSCredentialsProvider {
    int generation = 1; bool expired = false, throwing = false;
    Aws::Auth::AWSCredentials GetAWSCredentials() override {
        if (throwing) throw std::runtime_error("secret should never appear");
        return {("key" + std::to_string(generation)).c_str(), "test-secret", "test-token",
            Aws::Utils::DateTime(Aws::Utils::DateTime::Now().Millis() + (expired ? -1000 : 60000))};
    }
};
void credentials_and_errors() {
    auto source = std::make_shared<RotatingCredentials>(); Credentials adapter(source); PAwsCredentials output = nullptr;
    REQUIRE(STATUS_SUCCEEDED(adapter.getCredentialsFn(&adapter, &output)));
    REQUIRE(std::string(output->accessKeyId) == "key1" && std::string(output->sessionToken) == "test-token");
    source->generation = 2; REQUIRE(STATUS_SUCCEEDED(adapter.getCredentialsFn(&adapter, &output)));
    REQUIRE(std::string(output->accessKeyId) == "key2"); source->expired = true;
    REQUIRE(STATUS_FAILED(adapter.getCredentialsFn(&adapter, &output)) && !output);
    REQUIRE(!adapter.error().empty()); source->throwing = true;
    REQUIRE(STATUS_FAILED(adapter.getCredentialsFn(&adapter, &output)));
    REQUIRE(adapter.error().find("secret") == std::string::npos);
    auto transport = make_kvs_transport(source);
    transport->start({"explicit-channel", "us-west-2", "custom-label", "ca", Media::data, Role::viewer}, {});
    eventually([&] { return transport->state() == Connection::failed; });
    REQUIRE(transport->error().find("KVS status 0x") != std::string::npos);
    REQUIRE(transport->error().find("credential") != std::string::npos); transport->stop();
    auto static_source = std::make_shared<Aws::Auth::SimpleAWSCredentialsProvider>("static-key", "static-secret");
    Credentials static_adapter(static_source);
    REQUIRE(STATUS_SUCCEEDED(static_adapter.getCredentialsFn(&static_adapter, &output)));
}
void sdk_credential_chain() {
    Aws::Auth::DefaultAWSCredentialsProviderChain chain;
    auto credentials = chain.GetAWSCredentials();
    REQUIRE(credentials.GetAWSAccessKeyId() == "profile-key");
    REQUIRE(credentials.GetSessionToken() == "profile-token");
    Aws::Client::ClientConfiguration config;
    REQUIRE(config.region == "eu-central-1");
    setenv("AWS_ACCESS_KEY_ID", "env-key", 1);
    setenv("AWS_SECRET_ACCESS_KEY", "env-secret", 1);
    setenv("AWS_SESSION_TOKEN", "env-token", 1);
    Aws::Auth::DefaultAWSCredentialsProviderChain environment;
    REQUIRE(environment.GetAWSCredentials().GetSessionToken() == "env-token");
    unsetenv("AWS_SESSION_TOKEN");
    Aws::Auth::DefaultAWSCredentialsProviderChain static_environment;
    REQUIRE(static_environment.GetAWSCredentials().GetAWSAccessKeyId() == "env-key");
    REQUIRE(static_environment.GetAWSCredentials().GetSessionToken().empty());
    unsetenv("AWS_ACCESS_KEY_ID"); unsetenv("AWS_SECRET_ACCESS_KEY");
}
void projected_lifecycle() {
    const std::string start = "{\"state\":{\"reported\":{\"topic\":{\"deviceId\":\"id\",\"namespace\":\"spBv1.0\",\"messageType\":\"";
    auto born = parse_lifecycle(start + "DDATA\"},\"payload\":{\"metrics\":{\"redcon\":2,\"capability\":{\"agent\":true}}}}}}", "id");
    REQUIRE(born.born && born.redcon == 2);
    REQUIRE(!parse_lifecycle(start + "DDEATH\"}}}}", "id").born);
    bool rejected = false;
    try { parse_lifecycle(start + "DDATA\"},\"payload\":{\"metrics\":{\"redcon\":2,\"capability\":{\"agent\":true}}}}}}", "wrong"); }
    catch (...) { rejected = true; } REQUIRE(rejected);
    const std::string versioned = "{\"version\":9,\"state\":{\"reported\":{\"topic\":{\"deviceId\":\"id\",\"namespace\":\"spBv1.0\",\"messageType\":\"";
    auto active = parse_projection_observation(versioned + "DDATA\"},\"payload\":{\"timestamp\":1000,\"metrics\":{\"redcon\":1,\"capability\":{\"agent\":true}}}}}}", "id");
    REQUIRE(active.version == 9 && active.active && *active.active && active.source_timestamp_ms == 1000);
    REQUIRE(active.redcon == 1);
    const auto disabled = parse_projection_observation(versioned + "DDATA\"},\"payload\":{\"timestamp\":1001,\"metrics\":{\"redcon\":1,\"capability\":{\"agent\":false}}}}}}", "id");
    REQUIRE(disabled.active && !*disabled.active);
    rejected = false;
    try { parse_projection_observation(versioned + "DDATA\"},\"payload\":{\"timestamp\":1001,\"metrics\":{\"redcon\":1}}}}}", "id"); }
    catch (...) { rejected = true; } REQUIRE(rejected);
    auto inactive = parse_projection_observation(versioned + "DDEATH\"},\"payload\":{\"timestamp\":1001,\"metrics\":{}}}}}", "id");
    REQUIRE(inactive.active && !*inactive.active);
    rejected = false;
    try { parse_projection_observation(versioned + "DDEATH\"},\"payload\":{}}}}", "id"); }
    catch (...) { rejected = true; } REQUIRE(rejected);
    rejected = false;
    try { parse_projection_observation(start + "DDATA\"},\"payload\":{\"metrics\":{\"redcon\":2,\"capability\":{\"agent\":true}}}}}}", "id"); }
    catch (...) { rejected = true; } REQUIRE(rejected);
    std::mutex mutex; std::vector<Time> calls;
    LifecyclePoller poller([&] {
        std::lock_guard<std::mutex> lock(mutex); calls.push_back(std::chrono::steady_clock::now()); return Lifecycle{true, 1};
    });
    eventually([&] { std::lock_guard<std::mutex> lock(mutex); return calls.size() >= 2; }, 2500ms);
    std::lock_guard<std::mutex> lock(mutex); REQUIRE(calls[1] - calls[0] >= 1900ms);
}
void controller_shadow() {
    auto snapshot = parse_controller_shadow(R"({"version":4,"state":{"reported":{"lifecycle":{"state":"stopped"}}}})");
    auto id = [] { return "activation-1"; };
    observe_activation(snapshot.state.activation, {9, false, 9000}, 100, 3000, id);
    observe_activation(snapshot.state.activation, {10, true, 10000, 1, {}, false, 100000}, 101, 3000, id);
    REQUIRE(reserve_run(snapshot.state, CurrentLifecycle::active, 101, "run-1", "1.0.0", "request"));
    snapshot.unverified_since = 100;
    snapshot.pending_cleanup = {"older", "oldest"};
    const auto patch = controller_shadow_patch(snapshot, 101, 101);
    auto restored = parse_controller_shadow(patch);
    REQUIRE(restored.pending_cleanup == snapshot.pending_cleanup);
    REQUIRE(!fenced_cleanup_patch(restored, "other"));
    const auto cleanup = fenced_cleanup_patch(restored, "older");
    REQUIRE(cleanup && cleanup->find("\"pendingCleanup\":[\"oldest\"]") != std::string::npos &&
            cleanup->find("\"version\":4") != std::string::npos &&
            cleanup->find("run-1") == std::string::npos && cleanup->find("lastShutdown") == std::string::npos);
    restored.pending_cleanup = {"oldest"};
    REQUIRE(fenced_cleanup_patch(restored, "oldest")->find("\"pendingCleanup\":null") != std::string::npos);
    REQUIRE(restored.shadow_version == 4 && restored.unverified_since == 100 && restored.state.activation.projection_version == 10 &&
            restored.state.activation.activation->deadline == 3100 && restored.state.run->run_id == "run-1" &&
            restored.state.run->request == "request" && restored.state.run->phase == RunPhase::reserved);
    REQUIRE(accept_launch(restored.state, "run-1", "vm-1", true, CurrentLifecycle::active, 102) == LaunchResult::accepted);
    auto running = parse_controller_shadow(controller_shadow_patch(restored, 102, 102));
    REQUIRE(running.state.run->microvm_id == "vm-1" && running.state.run->phase == RunPhase::running);
    fence_run(running.state, CurrentLifecycle::inactive, 103);
    running = parse_controller_shadow(controller_shadow_patch(running, 103, 102));
    REQUIRE(running.stop_requested_at == 103);
    running = parse_controller_shadow(controller_shadow_patch(running, 170, 102));
    REQUIRE(running.stop_requested_at == 103); // Repeated writes cannot postpone witness's grace period.
    REQUIRE(confirm_run_stopped(running.state, "run-1", "vm-1"));
    const auto stopped = parse_controller_shadow(controller_shadow_patch(running, 103, 102));
    REQUIRE(!stopped.state.run && stopped.stop_requested_at == 0 && stopped.state.activation.activation->deadline == 3100);
    running.completed_shutdown = ShutdownEvidence{"activation-1", "run-1", {}, "hosting_cutoff", 103, 0, 180};
    const auto absent = controller_shadow_patch(running, 180, 102);
    REQUIRE(absent.find("\"outcome\":\"absence_verified\"") != std::string::npos &&
            absent.find("\"microvmId\":null") != std::string::npos &&
            absent.find("\"terminatedAtMs\":null") != std::string::npos);
    const auto event = shutdown_event("tbot-test", *running.completed_shutdown);
    REQUIRE(event.find("agent_shutdown_verified") != std::string::npos &&
            event.find("tbot-test") != std::string::npos && event.find("launchRequest") == std::string::npos);
    bool rejected = false;
    try { parse_controller_shadow(R"({"version":5,"state":{"reported":{"lifecycle":{"state":"expired"},"activation":{"id":"old","startedAt":1,"deadline":3001}}}})"); }
    catch (...) { rejected = true; } REQUIRE(rejected);
}
void cloud_launch_request() {
    const CloudConfig config{"image-arn", "7", "execution-role", "log-group", "eu-central-1"};
    const auto first = make_cloud_request(config, "tbot-test", "run-1", "activation-1", 3100, 100);
    const auto retry = make_cloud_request(config, "tbot-test", "run-1", "activation-1", 3100, 100);
    REQUIRE(first == retry);
    JsonValue request(Aws::String(first.c_str()));
    auto view = request.View();
    REQUIRE(request.WasParseSuccessful() && view.GetInt64("maximumDurationInSeconds") == 3000 &&
            view.GetString("clientToken") == "run-1" && !view.ValueExists("idlePolicy"));
    JsonValue hook(view.GetString("runHookPayload"));
    REQUIRE(hook.WasParseSuccessful() && hook.View().GetString("runId") == "run-1" &&
            hook.View().GetString("activationId") == "activation-1" && hook.View().GetString("deadline") == "3100");
    auto replacement = make_cloud_request(config, "tbot-test", "run-2", "activation-1", 3100, 3090);
    JsonValue next(Aws::String(replacement.c_str()));
    REQUIRE(next.View().GetInt64("maximumDurationInSeconds") == 10);
    const auto observer = make_cloud_request(config, "virtual-quad-test", "run-3", "quad-1", 3100, 3090, true);
    JsonValue observer_request(Aws::String(observer.c_str()));
    JsonValue observer_hook(observer_request.View().GetString("runHookPayload"));
    REQUIRE(observer_hook.View().GetString("deviceType") == "virtual-quad");
    REQUIRE(saved_launch_lifetime_end(observer, "run-3") == 3110);
    REQUIRE(!hook.View().ValueExists("conversationProvider") && !observer_hook.View().ValueExists("conversationProvider"));
    REQUIRE(!observer_hook.View().ValueExists("openaiApiKey") && !hook.View().ValueExists("openaiApiKey"));
    bool rejected = false;
    try { make_cloud_request(config, "tbot-test", "run-2", "activation-1", 3100, 3100); }
    catch (...) { rejected = true; } REQUIRE(rejected);
}
void known_assignment_drain() {
    struct Fake : KnownDrainBackend {
        std::vector<std::string> names, described, fenced, terminated;
        std::map<std::string, ControllerSnapshot> shadows;
        std::string image;
        std::vector<std::string> things() override { return names; }
        std::optional<ControllerSnapshot> read(const std::string& thing) override {
            const auto it = shadows.find(thing); return it == shadows.end() ? std::nullopt : std::optional(it->second);
        }
        CloudRunDetails describe(const std::string& id) override {
            described.push_back(id);
            return {{id, id == "vm-terminal" ? "TERMINATED" : "RUNNING", {}},
                    id == "vm-mismatch" ? "arn:aws:lambda:eu-central-1:123456789012:microvm-image:other" : image};
        }
        bool fence(const std::string& thing, ControllerSnapshot&) override {
            fenced.push_back(thing); return thing != "conflict";
        }
        void terminate(const std::string& id) override { terminated.push_back(id); }
    } io;
    io.image = "arn:aws:lambda:eu-central-1:123456789012:microvm-image:agent";
    const CloudConfig config{io.image, "1", "execution-role", "log-group", "eu-central-1"};
    auto add = [&](const std::string& thing, const std::string& id, const std::string& request_thing) {
        ControllerSnapshot snapshot;
        snapshot.state.run = RunReservation{"run-1", "activation-1", "1.0.0",
            make_cloud_request(config, request_thing, "run-1", "activation-1", 3100, 100), id, RunPhase::running};
        io.shadows.emplace(thing, snapshot);
    };
    add("good", "vm-good", "good");
    add("mismatch", "vm-mismatch", "mismatch");
    add("conflict", "vm-conflict", "conflict");
    add("wrong-thing", "vm-wrong", "someone-else");
    add("wrong-activation", "vm-wrong-activation", "wrong-activation");
    io.shadows.at("wrong-activation").state.run->activation_id = "other-activation";
    add("wrong-token", "vm-wrong-token", "wrong-token");
    io.shadows.at("wrong-token").state.run->run_id = "other-run";
    add("unidentified", "", "unidentified");
    add("terminal", "vm-terminal", "terminal");
    io.names = {"good", "missing", "mismatch", "conflict", "wrong-thing", "wrong-activation",
                "wrong-token", "unidentified", "terminal"};
    REQUIRE(!drain_known_assignments(io));
    REQUIRE(io.terminated == std::vector<std::string>{"vm-good"});
    REQUIRE(io.fenced == std::vector<std::string>({"good", "conflict", "terminal"}));
    for (const std::string invalid : {"vm-wrong", "vm-wrong-activation", "vm-wrong-token"})
        REQUIRE(std::find(io.described.begin(), io.described.end(), invalid) == io.described.end());
    io.names = {"terminal"};
    REQUIRE(drain_known_assignments(io));
}
void runtime_sampling() {
    ControllerSnapshot snapshot; snapshot.shadow_version = 7;
    observe_activation(snapshot.state.activation, {1, false, 1000}, 100, 3000, [] { return "a"; });
    observe_activation(snapshot.state.activation, {2, true, 2000, 1, {}, false, 100000}, 101, 3000, [] { return "a"; });
    REQUIRE(reserve_run(snapshot.state, CurrentLifecycle::active, 101, "run", "1.0.0", "request"));
    REQUIRE(accept_launch(snapshot.state, "run", "vm", true, CurrentLifecycle::active, 101) == LaunchResult::accepted);
    const std::string stopped = R"({"phase":"stopped","thingId":"tbot-test","runId":"run","activationId":"a","microvmId":"vm","assignmentVerified":false})";
    REQUIRE(runtime_stopped_for(snapshot, "tbot-test", stopped));
    REQUIRE(!runtime_stopped_for(snapshot, "other-thing", stopped));
    REQUIRE(!runtime_stopped_for(snapshot, "tbot-test", "{"));
    REQUIRE(!runtime_stopped_for(snapshot, "tbot-test", R"({"phase":"stopped","thingId":"tbot-test","runId":"run","activationId":"old","microvmId":"vm"})"));
    REQUIRE(!runtime_stopped_for(snapshot, "tbot-test", R"({"phase":"running","thingId":"tbot-test","runId":"run","activationId":"a","microvmId":"vm"})"));
    auto superseded = snapshot; superseded.state.run->microvm_id = "new-vm";
    REQUIRE(!runtime_stopped_for(superseded, "tbot-test", stopped));
    superseded = snapshot; superseded.state.run->phase = RunPhase::stopping;
    REQUIRE(!runtime_stopped_for(superseded, "tbot-test", stopped));
    const std::string fresh = R"({"phase":"running","thingId":"tbot-test","runId":"run","activationId":"a","microvmId":"vm","deadline":3100,"assignmentVerified":true,"assignmentAgeMs":500})";
    REQUIRE(runtime_verified_for(snapshot, "tbot-test", fresh, 1000));
    REQUIRE(!runtime_verified_for(snapshot, "other", fresh, 1000));
    REQUIRE(!runtime_verified_for(snapshot, "tbot-test", fresh, 14500));
    REQUIRE(!runtime_verified_for(snapshot, "tbot-test", fresh, -1));
    REQUIRE(!runtime_verified_for(snapshot, "tbot-test", stopped, 0));
    REQUIRE(!runtime_verified_for(superseded, "tbot-test", fresh, 0));
    REQUIRE(!runtime_verified_for(snapshot, "tbot-test", R"({"phase":"running","thingId":"tbot-test","runId":"run","activationId":"a","microvmId":"vm","deadline":3100,"assignmentVerified":true})", 0));
    const std::string sample = R"({"phase":"running","runId":"run","activationId":"a","microvmId":"vm","deadline":3100,"assignmentVerified":true,"telemetry":{"state":2,"error":""},"video":{"state":3,"error":"KVS signaling callback: KVS status 0xbeef; private-token"},"control":{"state":"lost","error":"stale_epoch"},"videoFrames":42,"lastVideo":{"receiptUnixMs":105000}})";
    const auto patch = runtime_sample_patch(snapshot, "vm.lambda-microvm.eu-central-1.on.aws", sample, 105);
    JsonValue result(Aws::String(patch.c_str()));
    const auto reported = result.View().GetObject("state").GetObject("reported");
    const auto runtime = reported.GetObject("runtime");
    REQUIRE(result.View().GetInt64("version") == 7 && runtime.GetString("runId") == "run" &&
            runtime.GetObject("mavlink").GetString("state") == "connected" &&
            runtime.GetObject("video").GetString("state") == "error" &&
            runtime.GetObject("video").GetString("lastError") == "KVS signaling callback: KVS status 0xbeef" &&
            runtime.GetObject("control").GetString("lastError") == "stale_epoch" && patch.find("private-token") == std::string::npos);
    bool rejected = false;
    auto hosted = snapshot;
    hosted.state.run->live_mcp = true;
    REQUIRE(!runtime_sample_due(snapshot, 105));
    REQUIRE(runtime_sample_due(hosted, 105));
    auto recent = hosted;
    recent.sampled_at = 105;
    REQUIRE(!runtime_sample_due(recent, 109));
    REQUIRE(runtime_sample_due(recent, 110));
    REQUIRE(runtime_sample_due(recent, 104));
    REQUIRE(!runtime_sample_due(recent, 3100));
    recent.state.run->phase = RunPhase::stopping;
    REQUIRE(!runtime_sample_due(recent, 110));
    recent.state.run->phase = RunPhase::reserved;
    REQUIRE(!runtime_sample_due(recent, 110));
    recent = hosted;
    recent.state.activation.active = false;
    REQUIRE(!runtime_sample_due(recent, 110));
    // Both profiles use the same two-second authority poll. A quiet device
    // should stay current across multiple minute boundaries.
    recent = hosted;
    recent.sampled_at = 105;
    unsigned requests = 0;
    for (std::int64_t tick = 107; tick <= 285; tick += 2) {
        REQUIRE(tick - recent.sampled_at < 15);
        if (runtime_sample_due(recent, tick)) {
            ++requests;
            recent.sampled_at = tick;
        }
    }
    REQUIRE(requests == 30);
    const auto state = controller_shadow_patch(hosted, 105, 105);
    REQUIRE(parse_controller_shadow(state).state.run->live_mcp);
    const std::string thing = "virtual-quad-test";
    const std::string binding = "run.0123456789abcdef0123456789abcdef";
    JsonValue live(Aws::String(sample.c_str()));
    live.WithString("thingId", thing.c_str()).WithString("conversationProvider", "live-mcp")
        .WithString("mcpBinding", binding.c_str()).WithBool("mcpQualified", false)
        .WithInt64("telemetryMessages", 4).WithInt64("videoFrames", 0).WithInt64("assignmentAgeMs", 200);
    const auto data = [&]() -> std::string { return live.View().WriteCompact().c_str(); };
    REQUIRE(pending_mcp_binding(hosted, thing, data(), 0) == binding);
    live.WithString("thingId", "tbot-example");
    REQUIRE(pending_mcp_binding(hosted, "tbot-example", data(), 0) == binding);
    live.WithString("thingId", thing.c_str());
    REQUIRE(pending_mcp_binding(snapshot, thing, data(), 0).empty());
    REQUIRE(pending_mcp_binding(hosted, "other", data(), 0).empty());
    REQUIRE(pending_mcp_binding(hosted, thing, data(), 15000).empty());
    live.WithBool("mcpQualified", true);
    REQUIRE(pending_mcp_binding(hosted, thing, data(), 0).empty());
    JsonValue chat;
    chat.WithString("model", "gpt-6-luna").WithBool("available", true).WithBool("connected", true)
        .WithBool("videoConnected", true).WithString("reason", "").WithInt64("verifiedAt", 104)
        .WithString("token", "private-token");
    live.WithObject("chat", chat);
    const auto published = [&] {
        return runtime_sample_patch(hosted, "vm.lambda-microvm.eu-central-1.on.aws", data(), 105);
    };
    const auto verified = published();
    REQUIRE(verified.find("\"available\":true") != std::string::npos &&
            verified.find("\"videoConnected\":true") != std::string::npos &&
            verified.find("private-token") == std::string::npos && verified.find(binding) == std::string::npos);
    chat.WithString("model", "unsupported").WithString("reason", "private-token");
    live.WithObject("chat", chat);
    const auto invalid = published();
    REQUIRE(invalid.find("\"available\":false") != std::string::npos &&
            invalid.find("private-token") == std::string::npos && invalid.find("unsupported") == std::string::npos);
    try { runtime_sample_patch(snapshot, "example.com", sample, 105); }
    catch (...) { rejected = true; } REQUIRE(rejected);
    snapshot.state.run->run_id = "new-run"; rejected = false;
    try { runtime_sample_patch(snapshot, "vm.lambda-microvm.eu-central-1.on.aws", sample, 105); }
    catch (...) { rejected = true; } REQUIRE(rejected);
}
void assigned_cloud_streams() {
    const auto projection = [](int redcon, unsigned version, unsigned timestamp, bool available = true) {
        JsonValue metrics;
        JsonValue capability; capability.WithBool("agent", available);
        metrics.WithInteger("redcon", redcon).WithObject("capability", std::move(capability));
        JsonValue topic; topic.WithString("deviceId", "id").WithString("namespace", "spBv1.0").WithString("messageType", "DDATA");
        JsonValue payload; payload.WithInt64("timestamp", timestamp).WithObject("metrics", std::move(metrics));
        JsonValue reported; reported.WithObject("topic", std::move(topic)).WithObject("payload", std::move(payload));
        JsonValue state; state.WithObject("reported", std::move(reported));
        JsonValue document; document.WithInt64("version", version).WithObject("state", std::move(state));
        return parse_projection_observation(document.View().WriteCompact().c_str(), "id");
    };
    MicrovmRun run{"vm", "id", "region", "run", "activation", 3100};
    ControllerState assignment;
    assignment.activation = {9, 1000, 100, true, true, Activation{"activation", 100, 3100}};
    assignment.run = RunReservation{"run", "activation", "0.0.0", "request", "vm", RunPhase::running};
    Fixture f;
    f.session.verified(assigned_run_lifecycle(run, projection(1, 9, 1000), assignment), f.now);
    REQUIRE(f.session.tick(f.now));
    REQUIRE(f.links.size() == 2);
    auto telemetry = f.links[0], video = f.links[1];
    REQUIRE(telemetry->config.channel == "id-mavlink" && video->config.channel == "id-board-video");
    video->events.video({Bytes{1, 2, 3}, "h264", 1, std::chrono::system_clock::now()});
    eventually([&] { return f.op.video_count == 1; });

    f.session.verified(assigned_run_lifecycle(run, projection(2, 10, 2000), assignment), f.now + 1s);
    REQUIRE(f.session.tick(f.now + 1s));
    REQUIRE(video->stops == 1 && telemetry->stops == 0 && f.links.size() == 2);
    f.session.verified(assigned_run_lifecycle(run, projection(1, 11, 3000), assignment), f.now + 2s);
    REQUIRE(f.session.tick(f.now + 2s));
    REQUIRE(f.links.size() == 3 && telemetry->stops == 0 && f.links[2]->config.channel == "id-board-video");
    REQUIRE(assignment.activation.activation->deadline == 3100 && assignment.run->microvm_id == "vm");

    auto stale = projection(1, 8, 900);
    bool rejected = false;
    try { assigned_run_lifecycle(run, stale, assignment); } catch (...) { rejected = true; }
    REQUIRE(rejected);
    auto pending = assignment; pending.run->phase = RunPhase::reserved;
    rejected = false;
    try { assigned_run_lifecycle(run, projection(1, 9, 1000), pending); } catch (...) { rejected = true; }
    REQUIRE(rejected);
    auto replaced = assignment; replaced.run->microvm_id = "other-vm";
    REQUIRE(!assigned_run_lifecycle(run, projection(1, 9, 1000), replaced).born);
    auto expired_identity = run; ++expired_identity.deadline;
    REQUIRE(!assigned_run_lifecycle(expired_identity, projection(1, 9, 1000), assignment).born);
    f.session.verified(assigned_run_lifecycle(run, projection(1, 12, 4000, false), assignment), f.now + 3s);
    REQUIRE(!f.session.tick(f.now + 3s));
    REQUIRE(telemetry->stops == 1 && f.links[2]->stops == 1);
}
void sdk_peers();
void sdk_manual();
void sdk_concurrent_data_channel();
void sdk_conversation_cognito();
namespace txing::agent { void test_conversation_master(); }
namespace txing::agent { void test_parameter_encoding_fallback(); }
int main() {
    // Every SDK configuration read in tests stays inside repository scratch.
    const auto scratch = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() / "tmp/agent-test";
    std::filesystem::create_directories(scratch);
    const auto config_path = (scratch / "config").string(), credentials_path = (scratch / "credentials").string();
    std::ofstream(config_path) << "[profile fixture]\nregion = eu-central-1\n";
    std::ofstream(credentials_path) << "[fixture]\naws_access_key_id = profile-key\naws_secret_access_key = profile-secret\naws_session_token = profile-token\n";
    setenv("AWS_CONFIG_FILE", config_path.c_str(), 1); setenv("AWS_SHARED_CREDENTIALS_FILE", credentials_path.c_str(), 1);
    setenv("AWS_PROFILE", "fixture", 1); setenv("AWS_EC2_METADATA_DISABLED", "true", 1);
    for (const char* key : {"AWS_DEFAULT_PROFILE", "AWS_ACCESS_KEY_ID", "AWS_SECRET_ACCESS_KEY", "AWS_SESSION_TOKEN", "AWS_REGION", "AWS_DEFAULT_REGION"}) unsetenv(key);
    Aws::SDKOptions options; Aws::InitAPI(options); int result = 0;
    try {
        KvsRuntime runtime;
        for (const auto& test : std::vector<std::pair<const char*, void(*)()>>{
            {"profile and framing", profile_and_framing}, {"virtual quad observation", virtual_quad_observation},
            {"direct video observation", direct_video_observation},
            {"simulator MCP lease", simulator_mcp_lease},
            {"discovery peer lifecycle", discovery_peer_lifecycle},
            {"parameter tools authority", parameter_tools_authority},
            {"parameter encoding fallback", test_parameter_encoding_fallback},
            {"parameter tools failure paths", parameter_tools_failure_paths},
            {"parameter search pages", parameter_search_pages},
            {"lifecycle and recovery", lifecycle_and_recovery},
            {"silent telemetry recovery", silent_telemetry_recovery},
            {"operator and authority", operator_and_authority}, {"loss and shutdown", loss_and_shutdown},
            {"queued authority", queued_authority},
            {"malformed control diagnostics", malformed_control_diagnostics},
            {"bounded video", bounded_video}, {"credentials and errors", credentials_and_errors},
            {"SDK credential chain", sdk_credential_chain}, {"projected lifecycle", projected_lifecycle}, {"assigned cloud streams", assigned_cloud_streams}, {"controller shadow", controller_shadow}, {"cloud launch request", cloud_launch_request}, {"known assignment drain", known_assignment_drain}, {"runtime sampling", runtime_sampling},
            {"real SDK peers", sdk_peers}, {"real SDK manual UDP", sdk_manual},
            {"real SDK concurrent data channel", sdk_concurrent_data_channel},
            {"Office conversation master", test_conversation_master}, {"Office Cognito access tokens", sdk_conversation_cognito}}) {
            test.second(); std::cout << "PASS " << test.first << std::endl;
        }
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; result = 1; }
    Aws::ShutdownAPI(options); return result;
}
