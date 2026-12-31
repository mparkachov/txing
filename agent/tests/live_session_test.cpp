#include "agent/live_session.hpp"
#include "agent/kvs.hpp"
#include "agent/live_direct.hpp"
#include "agent/discovery.hpp"
#include "agent/hosted_mcp.hpp"
#include "agent/conversation_answer.hpp"
#include <future>
#include <aws/core/utils/json/JsonSerializer.h>
#include <iostream>
#include <string_view>
#include <sstream>
#include <stdexcept>

using namespace txing::agent;
using namespace std::chrono_literals;
using Aws::Utils::Json::JsonValue;

namespace {
const std::string status_item = R"({"type":"mcp_call","server_label":"txing_telemetry","name":"get_status","status":"completed","output":"mode=STABILIZE armed=False position=fixture"})";
const std::string simulator_status = R"({"type":"mcp_call","server_label":"virtual_quad_simulator","name":"get_status","status":"completed","output":"mode=STABILIZE armed=False position=fixture"})";

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void hosted_configuration() {
    require(parse_delegation_model("gpt-6-luna") == LiveBackend::luna &&
            parse_delegation_model("gpt-6.3-astra") == LiveBackend::astra, "configured model lost");
    for (const auto* invalid : {"", "astra", "gpt-6.3-astra ", "gpt-6-luna\n"}) {
        bool rejected = false;
        try { (void)parse_delegation_model(invalid); } catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "invalid model silently substituted");
    }
    require(std::string(delegation_parameter("virtual-quad")) == "/txing/town/cloud/virtual-quad/agent/delegationModel" &&
            std::string(delegation_parameter("tbot")) == "/txing/town/raspi/tbot/agent/delegationModel",
            "model paths diverged from type catalog");
    bool rejected = false;
    try { (void)delegation_parameter("unit"); } catch (const std::invalid_argument&) { rejected = true; }
    require(rejected, "type without agent received a model");
    const auto now = std::chrono::steady_clock::now();
    auto state = std::make_pair(Lifecycle{true, 2, now + 30s, "sim-current"}, now);
    require(live_camera_activation(state, now).empty(), "camera opened before REDCON 1");
    require(live_session_activation(state, now) == "sim-current", "REDCON 2 rejected the session");
    state.first.redcon = 3;
    require(live_session_activation(state, now).empty(), "REDCON 3 retained the session");
    state.first.redcon = 1;
    require(live_camera_activation(state, now) == "sim-current", "camera missed verified current readiness");
    require(live_camera_activation(state, now + 15s).empty(), "camera accepted stale lifecycle evidence");
    state.second = now + 29s;
    require(live_camera_activation(state, now + 30s).empty(), "camera accepted an expired simulator");

    const auto grant = std::make_shared<MicrovmMcp>(MicrovmMcp{
        "https://fixture.lambda-microvm.eu-central-1.on.aws", "fixture-token", "run-1.binding", 42});
    const JsonValue direct(live_session::session_request(LiveBackend::astra, "fixture", grant).c_str());
    const auto hosted = direct.View().GetObject("session").GetObject("delegation").GetObject("responses");
    require(hosted.GetString("model") == "gpt-6.3-astra" && !hosted.GetBool("include_input_audio") &&
            !direct.View().GetObject("session").GetBool("store"), "unexpected backend or data settings");
    const auto permissions = direct.View().GetObject("session").GetObject("client").GetObject("data_channel");
    require(permissions.KeyExists("allowed_client_events") && permissions.GetArray("allowed_client_events").GetLength() == 0 &&
            permissions.KeyExists("allowed_server_events") && permissions.GetArray("allowed_server_events").GetLength() == 0,
            "simulator data channel received Live command or event permissions");
    const auto instructions = hosted.GetString("instructions");
    require(instructions.find("camera is unavailable") != Aws::String::npos &&
            instructions.find("Armed <yes or no>. Mode <exact mode from get_status>.") != Aws::String::npos,
            "initial telemetry prompt omitted the verified status format");
    const auto tools = hosted.GetArray("tools");
    const auto headers = tools[0].GetObject("headers");
    require(tools.GetLength() == 1 && !tools[0].ValueExists("allowed_tools") && !tools[0].ValueExists("tunnel_id") &&
            tools[0].GetString("server_url") == (grant->endpoint + "/mcp").c_str() &&
            headers.GetString("X-aws-proxy-port") == "8082" && headers.GetString("X-aws-proxy-auth") == "fixture-token" &&
            headers.GetString("X-Txing-Run") == "run-1.binding" &&
            !headers.ValueExists("X-Txing-Turn"), "invalid HTTPS delegation");
}
template<class Event>
bool wait_until(Event ready, Time deadline) {
    do {
        if (ready()) return true;
        std::this_thread::sleep_for(10ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
}
void direct_signaling() {
    struct Wire final : Transport {
        TransportEvents events;
        TransportConfig config;
        std::string request;
        Connection current = Connection::connected;
        void start(const TransportConfig& options, TransportEvents callbacks) override {
            config = options; events = std::move(callbacks);
        }
        bool send(const Bytes& data, bool binary) override {
            require(!binary, "direct signaling sent binary data");
            request.assign(data.begin(), data.end());
            return true;
        }
        Connection state() const override { return current; }
        std::string error() const override { return {}; }
        bool finished() const override { return current == Connection::stopped; }
        void stop() noexcept override { current = Connection::stopped; }
        void receive(JsonValue status) {
            const auto response = status.View().WriteCompact();
            events.data(Bytes(response.begin(), response.end()), false);
        }
    };
    Wire* wire = nullptr;
    LiveDirectConfig config;
    config.factory = [&] { auto link = std::make_unique<Wire>(); wire = link.get(); return link; };
    const auto now = std::chrono::steady_clock::now();
    live_session::DirectSignaling signal(config, "sim-activation", now);
    require(wire->config.media == Media::data && wire->config.max_data_send_bytes > 4096,
            "direct signaling needs a data-only peer sized for SDP");
    signal.tick(now);
    const JsonValue request(wire->request.c_str());
    const auto id = request.View().GetString("attempt");
    require(!id.empty() && request.View().GetString("activation") == "sim-activation" &&
            request.View().GetString("type") == "start" && !request.View().GetBool("withhold"), "unfenced direct offer request");
    const std::string offer = "v=0\r\nm=video 9 UDP/TLS/RTP/SAVPF 102\r\na=candidate:fixture\r\n" + std::string(8192, 'x');
    auto status = [&](const char* activation) {
        return JsonValue().WithString("type", "status").WithString("attempt", id).WithString("activation", activation)
            .WithInteger("videoEpoch", 0).WithInteger("videoStart", 0).WithString("offer", offer.c_str()).WithBool("connected", false).WithInteger("videoSent", 0).WithInteger("videoKeyframes", 0);
    };
    wire->receive(status("sim-activation"));
    signal.tick(now + 10ms);
    require(!signal.status().failure && signal.status().offer == offer && signal.answer(offer), "simulator SDP not exchanged");
    const JsonValue answer(wire->request.c_str());
    require(answer.View().GetString("type") == "answer" && answer.View().GetString("sdp").c_str() == offer, "answer corrupted");
    wire->receive(status("replaced-activation"));
    signal.tick(now + 30ms);
    require(signal.status().failure && !signal.answer(offer), "response for the wrong simulator activation accepted");
    signal.stop();
    require(wire->current == Connection::stopped, "direct signaling link did not close");

}
struct TestProvider final : live_session::DirectProvider {
    struct Attachment : live_session::Sideband {
        TestProvider& owner;
        explicit Attachment(TestProvider& peer) : owner(peer) {}
        bool connected() const override { return !owner.offline; }
        bool failed() const override { return owner.offline; }
        bool send(std::string raw) override {
            const JsonValue event(raw.c_str());
            const auto type = event.View().GetString("type");
            if (type == "session.close") {
                ++owner.closes;
                owner.emit(R"({"type":"session.closed","session":{"id":"live_fixture"},"reason":"close_requested"})");
            } else if (type == "session.update") {
                ++owner.updates;
                const auto responses = event.View().GetObject("session").GetObject("delegation").GetObject("responses");
                require(!responses.ValueExists("model"), "per-turn update changed the pinned model");
                owner.passive = responses.GetString("instructions").find("camera is unavailable") != Aws::String::npos;
                owner.endpoint = responses.GetArray("tools")[0].GetString("server_url").c_str();
                owner.label = responses.GetArray("tools")[0].GetString("server_label").c_str();
                owner.choice = responses.ValueExists("tool_choice") ? responses.GetObject("tool_choice").Materialize() : JsonValue{};
                owner.headers = event.View().GetObject("session").GetObject("delegation").GetObject("responses")
                                    .GetArray("tools")[0].GetObject("headers").Materialize();
            } else if (type == "response.item.create") {
                const auto item = event.View().GetObject("item");
                require(item.GetString("role") == "user", "question changed roles");
                owner.input = item.GetArray("content")[0].GetString("text").c_str();
            } else if (type == "session.instructions.append") {
                require(event.View().KeyExists("delegation_id") && event.View().GetObject("delegation_id").IsNull(),
                        "camera notice addressed to a turn");
                require(owner.notices.insert(event.View().GetString("event_id").c_str()).second, "duplicate camera notice");
            } else if (type == "response.create") {
                ++owner.questions;
            }
            return true;
        }
    };
    bool offline = false, passive = false;
    std::string endpoint, model, label, input;
    JsonValue choice;
    std::unordered_set<std::string> notices;
    unsigned attachments = 0, closes = 0, updates = 0, questions = 0;
    std::atomic<unsigned> exchanges{0};
    JsonValue headers;
    live_session::Sideband::Event receive;
    void emit(const std::string& raw) { receive(Bytes(raw.begin(), raw.end())); }
    live_session::Exchange exchange(const std::string&, const std::string& body, std::atomic<bool>&,
                                std::chrono::milliseconds) override {
        const JsonValue request(body.c_str());
        model = request.View().GetObject("session").GetObject("delegation").GetObject("responses").GetString("model").c_str();
        ++exchanges;
        return {"live_fixture", "fixture-answer", {}, 201};
    }
    std::unique_ptr<live_session::Sideband> attach(const std::string& session, const std::string&,
                                               live_session::Sideband::Event event) override {
        require(session == "live_fixture", "sideband attached to a different session");
        receive = std::move(event);
        ++attachments;
        return std::make_unique<Attachment>(*this);
    }
};

struct Simulator final : Transport {
    struct Stats {
        int starts = 0, answers = 0, frames = 0, stops = 0;
        bool drop_poll = false, receiver = true;
        int keyframes = 0, epoch = 0;
    };
    Stats& stats;
    TransportEvents events;
    explicit Simulator(Stats& counters) : stats(counters) {}
    void start(const TransportConfig&, TransportEvents callbacks) override { events = std::move(callbacks); }
    bool send(const Bytes& data, bool binary) override {
        require(!binary, "unexpected binary signaling frame");
        const JsonValue request(std::string(data.begin(), data.end()).c_str());
        const auto type = request.View().GetString("type");
        if (type == "stop") { ++stats.stops; return true; }
        if (type == "poll" && stats.drop_poll) { stats.drop_poll = false; return false; }
        if (type == "start") ++stats.starts;
        if (type == "answer") ++stats.answers;
        const bool adaptive = request.View().ValueExists("videoEpoch");
        const int epoch = adaptive ? request.View().GetInt64("videoEpoch") : 1;
        const bool sending = stats.answers && (!adaptive || request.View().GetBool("videoEnabled"));
        if (sending && epoch != stats.epoch) ++stats.keyframes;
        if (sending) ++stats.frames;
        if (stats.answers) stats.epoch = epoch;
        const auto status = JsonValue().WithString("type", "status").WithString("activation", "sim")
            .WithString("attempt", request.View().GetString("attempt"))
            .WithString("offer", "v=0\r\nm=video 9 UDP/TLS/RTP/SAVPF 102\r\na=candidate:fixture\r\n")
            .WithBool("connected", stats.answers != 0).WithInteger("videoSent", stats.frames)
            .WithInteger("videoEpoch", epoch).WithInteger("videoStart", sending && stats.receiver ? stats.keyframes : 0)
            .WithInteger("videoKeyframes", stats.keyframes).View().WriteCompact();
        events.data(Bytes(status.begin(), status.end()), false);
        return true;
    }
    Connection state() const override { return Connection::connected; }
    std::string error() const override { return {}; }
    bool finished() const override { return false; }
    void stop() noexcept override {}
};

void hosted_tool_selection() {
    const auto grant = std::make_shared<MicrovmMcp>(MicrovmMcp{"https://fixture", "token", "binding", 42});
    for (auto model : {LiveBackend::astra, LiveBackend::luna}) {
        live_session::Evidence evidence(model);
        evidence.session_id = "live_fixture";
        evidence.simulator_tools = true;
        const auto update = [&](const char* question, bool passive = false) {
            evidence.set_camera_turn("turn", true, passive);
            return JsonValue(evidence.tools_update(grant, 1, question).c_str());
        };
        const auto ack = [&](const char* settings) {
            evidence.consume(std::string(R"({"type":"session.updated","client_event_id":"turn_tools","session":{"id":"live_fixture","status":"active","delegation":{"responses":)") +
                             settings + "}}}", std::chrono::steady_clock::now());
        };
        const auto read = update("Call get_param for FENCE_RADIUS");
        const auto config = read.View().GetObject("session").GetObject("delegation").GetObject("responses");
        require(config.GetObject("tool_choice").GetString("name") == "get_param" &&
                config.GetString("instructions").find("FENCE_RADIUS") == Aws::String::npos,
                "read changed the trusted instructions or missed the parameter tool");
        ack(R"({"tools":[{"server_label":"txing_telemetry"}]})");
        require(!evidence.tools_updated && evidence.failure == "live_tool_update_invalid", "stale catalog accepted");
        update("Call capture_camera");
        ack(R"({"tool_choice":"required"})");
        require(!evidence.tools_updated && !evidence.failure.empty(), "lost tool selection accepted");
        update("Call capture_camera");
        ack(R"({"tools":[{"server_label":"virtual_quad_simulator"}],"tool_choice":{"type":"mcp","server_label":"virtual_quad_simulator","name":"capture_camera"}})");
        require(evidence.tools_updated && evidence.failure.empty(), "matching simulator acknowledgement failed");
        for (auto question : {"What does the camera show?", "Do not call capture_camera", "Explain get_param",
                              "Read FENCE_ENABLE and FENCE_RADIUS", "Call check_armable and get_status",
                              "Set mode GUIDED", "Call arm", "Read FENCE_ENABLE then change it"}) {
            const auto next = update(question);
            const auto responses = next.View().GetObject("session").GetObject("delegation").GetObject("responses");
            require(responses.GetString("tool_choice") == "required" && !responses.ValueExists("model") &&
                    !responses.GetArray("tools")[0].ValueExists("allowed_tools"),
                    "generic or mixed request inherited a named tool or lost the full catalog");
        }
        const auto passive = update("Read FENCE_RADIUS", true);
        const auto responses = passive.View().GetObject("session").GetObject("delegation").GetObject("responses");
        const auto tool = responses.GetArray("tools")[0];
        require(tool.GetString("server_label") == "txing_telemetry" && tool.GetString("server_url") == "https://fixture/mcp" &&
                !tool.GetObject("headers").ValueExists("X-Txing-Turn") && responses.GetString("tool_choice") == "required",
                "a parameter request widened a passive turn");
    }
}

void hosted_camera_transitions() {
    Simulator::Stats stats;
    auto provider = std::make_shared<TestProvider>();
    LiveDirectConfig config;
    config.provider = provider;
    config.simulator = true;
    config.verify_chat = false;
    config.factory = [&] { return std::make_unique<Simulator>(stats); };
    const auto grant = std::make_shared<MicrovmMcp>(MicrovmMcp{"https://fixture", "secret", "binding", 42});
    std::ostringstream diagnostics;
    LiveCameraChat camera(config, "placeholder", diagnostics, LiveBackend::astra);
    // A steady clock may have any epoch, including one after the first tick.
    auto now = Time{} - 100s;
    bool video = false;
    VehicleDiscovery heartbeat;
    heartbeat.available = true;
    heartbeat.vehicle_type = 2;
    heartbeat.autopilot = 3;
    heartbeat.custom_mode = 0;
    const auto tick = [&](auto step) { camera.tick(now += step, "sim", grant, true, video, &heartbeat); };
    const auto until = [&](auto ready) {
        return wait_until([&] { tick(10ms); return ready(); }, std::chrono::steady_clock::now() + 1s);
    };
    const auto dispatch = [&](unsigned n, bool passive, LiveTurnOptions options) {
        const auto sent = provider->questions;
        auto reply = std::async(std::launch::async, [&, options] {
            return camera.turn("current view and status", "sim", std::chrono::steady_clock::now() + 3s, [] { return true; }, options);
        });
        require(until([&] { return provider->updates == n; }), "missing hosted update");
        require(provider->model == live_backend_model(LiveBackend::astra), "wrong backend requested");
        const auto headers = provider->headers.View();
        require(!camera.active_turn() && provider->passive == passive &&
                provider->endpoint == grant->endpoint + (passive ? "/mcp" : "/mcp/simulator") &&
                headers.GetString("X-Txing-Run") == "binding" && headers.GetString("X-aws-proxy-auth") == "secret" &&
                (passive ? !headers.ValueExists("X-Txing-Turn") :
                    headers.GetString("X-Txing-Turn") == std::to_string(n).c_str()), "wrong catalog or turn authority");
        provider->emit(std::string(R"({"type":"session.updated","session":{"id":"live_fixture","status":"active","delegation":{"responses":{"model":")") +
                       provider->model + R"("}}},"client_event_id":"office_camera_)" +
                       std::to_string(n) + R"(_tools"})");
        tick(10ms);
        require(provider->questions == sent + 1 && camera.active_turn() == (passive ? 0 : n), "wrong passive bridge state");
        return reply;
    };
    const auto ask = [&](unsigned n, bool passive, LiveTurnOptions options = {}) {
        auto reply = dispatch(n, passive, options);
        provider->emit(R"({"type":"session.delegation.created","client_event_id":"office_camera_)" + std::to_string(n) +
            R"(","delegation":{"id":"d)" + std::to_string(n) + R"(","target":"responses","response_id":"r"}})");
        tick(10ms);
        return reply;
    };
    const auto complete = [&](unsigned n, const std::string& prefix) {
        const auto event = R"({"type":"response.event","delegation_id":"d)" + std::to_string(n) + R"(","event":)";
        provider->emit(event + R"({"type":"response.output_item.done","item":)" +
                       (provider->passive ? status_item : simulator_status) + "}}");
        provider->emit(event + R"({"type":"response.output_item.done","item":{"type":"message","role":"assistant","content":[{"type":"output_text","text":")" +
                       prefix + R"(Armed no. Mode STABILIZE."}]}}})");
        provider->emit(event + R"({"type":"response.completed","response":{"status":"completed","id":"r","model":")" + provider->model + R"("}}})");
        tick(10ms);
    };
    const auto verify = [&](unsigned n, bool passive) {
        auto reply = ask(n, passive, {});
        complete(n, passive ? "" : "Landmark A copper tower. ");
        require(reply.wait_for(1s) == std::future_status::ready, "hosted reply stalled");
        auto answer = reply.get();
        require(answer.recheck && answer.recheck(heartbeat) && answer.evidence.size() == 1 &&
                answer.evidence.front().tool == "get_status" && answer.text.find("STABILIZE") != std::string::npos &&
                (answer.text.find("Camera unavailable") != std::string::npos) == passive &&
                (answer.text.find("copper tower") != std::string::npos) != passive, "hosted evidence mismatch");
        return answer;
    };
    require(until([&] { return !provider->notices.empty(); }), "audio-only connection did not start");
    for (int i = 0; i < 250; ++i) tick(250ms);
    require(!stats.frames && !camera.streaming_connection(), "REDCON 2 started video");
    require(camera.status().session && camera.status().sideband && camera.status().mcp &&
            std::string(camera.status().video) == "paused" && !camera.status().turn, "wrong initial telemetry state");
    auto status = verify(1, true);
    heartbeat.armed = true;
    require(!status.recheck(heartbeat), "armed disagreement accepted");
    heartbeat.armed = false;
    heartbeat.custom_mode = 4;
    require(!status.recheck(heartbeat), "mode disagreement accepted");
    heartbeat.custom_mode = 0;

    video = true;
    stats.receiver = false;
    for (int i = 0; i < 18; ++i) tick(250ms);
    require(stats.frames && !camera.streaming_connection(), "sender counts proved receiver progress");
    require(std::string(camera.status().video) == "sending", "unverified sender shown as receiving");
    auto in_flight = ask(2, true);
    stats.receiver = true;
    for (int i = 0; i < 16; ++i) tick(250ms);
    complete(2, "");
    require(in_flight.get().text.find("Camera unavailable") != std::string::npos, "passive turn gained a view");
    auto scene = verify(3, false);
    require(camera.status().last_model == LiveBackend::astra && std::string(camera.status().video) == "ready" &&
            std::string(camera.status().outcome) == "succeeded", "missing pinned visual success");
    auto late = ask(4, false);
    video = false;
    tick(10ms);
    require(!camera.streaming_connection() && !camera.active_turn() && !scene.recheck(heartbeat),
            "old scene or active lease survived camera loss");
    bool failed = false;
    try { (void)late.get(); } catch (const std::runtime_error&) { failed = true; }
    require(failed, "in-flight visual turn survived camera loss");
    complete(4, "Landmark Stale copper tower. ");
    verify(5, true);
    video = true;
    for (int i = 0; i < 16; ++i) tick(250ms);
    verify(6, false);
    require(camera.status().last_model == LiveBackend::astra, "pinned model changed");
    require(camera.streaming_connection() == 1 && stats.starts == 1 && stats.answers == 1 && stats.keyframes == 2 &&
            !stats.stops && provider->exchanges == 1 && provider->attachments == 1 && provider->notices.size() == 4 &&
            provider->questions == 6 && !provider->closes, "camera transition renegotiated or replayed");
    video = false;
    tick(10ms);
    const auto rejected = [&](auto& reply) {
        require(reply.wait_for(1s) == std::future_status::ready, "unverified reply stalled");
        try { (void)reply.get(); } catch (const std::runtime_error&) { return; }
        throw std::runtime_error("unverified reply escaped");
    };
    auto mismatch = ask(7, true);
    heartbeat.armed = true;
    complete(7, "");
    rejected(mismatch);
    heartbeat.armed = false;
    auto stale = ask(8, true);
    complete(8, "Landmark A stale tower. ");
    rejected(stale);
    auto action = ask(9, true);
    provider->emit(R"({"type":"response.event","delegation_id":"d9","event":{"type":"response.output_item.done","item":{"type":"mcp_call","server_label":"txing_telemetry","name":"arm","status":"completed","output":"armed"}}})");
    tick(10ms);
    rejected(action);
    auto expired = ask(10, true);
    camera.tick(now += 10ms, "sim", {}, false, false, &heartbeat);
    rejected(expired);
    require(!camera.status().mcp && camera.status().session, "tool loss should only revoke tools");
    require(!stats.stops && !provider->closes && !camera.active_turn(), "tool loss stopped Live or retained authority");
    video = true;
    for (int i = 0; i < 16; ++i) tick(250ms);
    camera.tick(now += 10ms, "sim", {}, false, true, &heartbeat);
    require(!camera.status().mcp && std::string(camera.status().video) == "ready", "tool loss hid direct video");
    tick(10ms);
    auto pinned = ask(11, true, {true});
    complete(11, "");
    require(pinned.get().text.find("Camera unavailable") != std::string::npos, "telemetry request gained control");
    auto wrong = std::async(std::launch::async, [&] {
        return camera.turn("test", "sim", std::chrono::steady_clock::now() + 3s, [] { return true; }, {});
    });
    require(until([&] { return provider->updates == 12; }), "missing catalog update");
    provider->emit(R"({"type":"session.updated","session":{"id":"live_fixture","status":"active","delegation":{"responses":{"model":"gpt-6-luna"}}},"client_event_id":"office_camera_12_tools"})");
    tick(10ms);
    rejected(wrong);
    require(provider->questions == 11 && !camera.active_turn() && std::string(camera.status().outcome) == "model_rejected" &&
            camera.streaming_connection() == 1, "wrong model confirmation dispatched or restarted media");
    auto recovery = ask(13, false, {});
    provider->emit(R"({"type":"response.event","delegation_id":"d13","event":{"type":"response.mcp_call.failed"}})");
    tick(10ms);
    rejected(recovery);
    const auto after_failure = camera.status();
    require(after_failure.mcp && after_failure.sideband && std::string(after_failure.video) == "ready" &&
            std::string(after_failure.outcome) == "tool_failed" && !camera.active_turn() &&
            provider->questions == 12 && provider->exchanges == 1, "isolated tool failure changed readiness or replayed");

    // A verified update is distinct from a delegation. Exercise both a delayed
    // update error and a response.create error after question dispatch.
    auto luna = dispatch(14, false, {});
    provider->emit(R"({"type":"error","error":{"client_event_id":"office_camera_14_tools","type":"server_error","code":"mcp_error","message":"Error getting MCP tool list. HTTP status code: 502. private fixture"}})");
    tick(10ms);
    rejected(luna);
    auto astra = dispatch(15, false, {});
    provider->emit(R"({"type":"error","client_event_id":"office_camera_15","error":{"type":"secret","param":"tools.secret","code":"secret","message":"MCP private fixture"}})");
    tick(10ms);
    rejected(astra);
    const auto log = diagnostics.str();
    require(log.find("private fixture") == std::string::npos && log.find("secret") == std::string::npos &&
            log.find("office_camera_") == std::string::npos, "Live error leaked data");
    require(provider->questions == 14 && !camera.active_turn() && camera.streaming_connection() == 1,
            "pre-delegation errors replayed a question, retained authority or interrupted media");
    verify(16, false);
    require(provider->questions == 15 && provider->exchanges == 1, "recovery replaced the session");
    camera.tick(now, {});
    require(!camera.status().session && !camera.status().turn, "replacement retained Live status");
    require(stats.stops == 1 && provider->closes == 1 && !camera.streaming_connection(), "assignment teardown failed");
}

void hosted_automatic_verification(bool rover) {
    Simulator::Stats stats;
    auto provider = std::make_shared<TestProvider>();
    LiveDirectConfig config;
    config.provider = provider;
    config.simulator = !rover;
    config.verify_chat = true;
    config.factory = [&] { return std::make_unique<Simulator>(stats); };
    auto grant = std::make_shared<MicrovmMcp>(MicrovmMcp{"https://fixture", "token", "binding", 42});
    std::ostringstream diagnostics;
    LiveCameraChat camera(config, "placeholder", diagnostics, LiveBackend::luna);
    auto now = std::chrono::steady_clock::now() - 50s;
    VehicleDiscovery heartbeat;
    heartbeat.available = true;
    heartbeat.vehicle_type = rover ? 10 : 2;
    heartbeat.autopilot = 3;
    heartbeat.custom_mode = 0;
    bool video = false, service = false;
    const auto tick = [&](auto step) {
        heartbeat.heartbeat_received = now += step;
        camera.tick(now, "sim", grant, true, video, &heartbeat, service);
    };
    const auto until = [&](auto ready) {
        return wait_until([&] { tick(10ms); return ready(); }, std::chrono::steady_clock::now() + 2s);
    };
    const auto dispatch = [&](unsigned n) {
        require(until([&] { return provider->updates == n; }), "missing automatic qualification");
        require(!camera.status().verified_at && camera.status().unavailable && !camera.active_turn() &&
                provider->model == "gpt-6-luna" && provider->passive && provider->endpoint == "https://fixture/mcp" &&
                !provider->headers.View().ValueExists("X-Txing-Turn"), "unverified or active startup");
        provider->emit(R"({"type":"session.updated","session":{"id":"live_fixture","status":"active"},"client_event_id":"office_camera_)" +
                       std::to_string(n) + R"(_tools"})");
        tick(10ms);
        require(provider->questions == n && !camera.active_turn(), "verification gained command authority");
        provider->emit(R"({"type":"session.delegation.created","client_event_id":"office_camera_)" + std::to_string(n) +
            R"(","delegation":{"id":"d)" + std::to_string(n) + R"(","target":"responses","response_id":"r"}})");
        tick(10ms);
    };
    const auto complete = [&](unsigned n) {
        const auto event = R"({"type":"response.event","delegation_id":"d)" + std::to_string(n) + R"(","event":)";
        auto status = status_item;
        if (rover) status.replace(status.find("STABILIZE"), 9, "MANUAL");
        provider->emit(event + R"({"type":"response.output_item.done","item":)" + status + "}}");
        provider->emit(event + R"({"type":"response.output_item.done","item":{"type":"message","role":"assistant","content":[{"type":"output_text","text":"Armed no. Mode )" + (rover ? "MANUAL" : "STABILIZE") + R"(."}]}}})");
        provider->emit(event + R"({"type":"response.completed","response":{"status":"completed","id":"r","model":"gpt-6-luna"}}})");
        tick(10ms);
    };
    tick(10ms);
    require(!camera.status().verified_at && !provider->updates, "missing conversation service qualified");
    service = true;
    dispatch(1);
    complete(1);
    const auto proof = camera.status().verified_at;
    require(proof && !camera.status().turn && !stats.frames && !camera.status().unavailable, "headless REDCON 2 failed");
    for (const bool enabled : {true, false, true}) {
        video = enabled;
        for (int i = 0; i < 18; ++i) tick(250ms);
        require((std::string(camera.status().video) == "ready") == enabled && camera.status().verified_at == proof &&
                provider->questions == 1 && provider->updates == 1, "camera change refreshed the proof");
    }
    auto answer = std::async(std::launch::async, [&] {
        return camera.turn("view", "sim", std::chrono::steady_clock::now() + 3s, [] { return true; });
    });
    require(until([&] { return provider->updates == 2; }), "operator turn missing");
    provider->emit(R"({"type":"session.updated","session":{"id":"live_fixture","status":"active"},"client_event_id":"office_camera_2_tools"})");
    tick(10ms);
    if (rover) {
        require(!provider->passive && !camera.active_turn() && provider->endpoint == "https://fixture/mcp" &&
                provider->label == "txing_telemetry" && !provider->headers.View().ValueExists("X-Txing-Turn"),
                "visual TBot turn widened the passive catalog");
        provider->emit(R"({"type":"session.delegation.created","client_event_id":"office_camera_2","delegation":{"id":"d2","target":"responses","response_id":"r"}})");
        auto status = status_item;
        status.replace(status.find("STABILIZE"), 9, "MANUAL");
        const std::string event = R"({"type":"response.event","delegation_id":"d2","event":)";
        provider->emit(event + R"({"type":"response.output_item.done","item":)" + status + "}}");
        provider->emit(event + R"({"type":"response.output_item.done","item":{"type":"message","role":"assistant","content":[{"type":"output_text","text":"Landmark A copper tower. Armed no. Mode MANUAL."}]}}})");
        provider->emit(event + R"({"type":"response.completed","response":{"status":"completed","id":"r","model":"gpt-6-luna"}}})");
        tick(10ms);
        require(answer.wait_for(1s) == std::future_status::ready, "visual TBot response stalled");
        auto result = answer.get();
        require(result.recheck && result.recheck(heartbeat) && result.text.find("copper tower") != std::string::npos &&
                result.text.find("MANUAL") != std::string::npos, "TBot answer missing scene or rover status");
        heartbeat.vehicle_type = 2;
        tick(10ms);
        require(!camera.status().verified_at && !result.recheck(heartbeat), "unexpected vehicle retained TBot readiness");
        return;
    }
    provider->emit(R"({"type":"error","client_event_id":"office_camera_2","error":{"type":"invalid_request_error"}})");
    tick(10ms);
    bool rejected = false;
    try { (void)answer.get(); } catch (const std::runtime_error&) { rejected = true; }
    require(rejected && !camera.status().verified_at, "provider rejection retained chat");
    dispatch(3);
    heartbeat.armed = true;
    complete(3);
    for (int i = 0; i < 20; ++i) tick(250ms);
    require(!camera.status().verified_at && camera.status().proof_failed && provider->updates == 3 &&
            camera.streaming_connection() == 1, "failed proof latched incorrectly or restarted video");
    heartbeat.armed = false;
    grant = std::make_shared<MicrovmMcp>(MicrovmMcp{"https://fixture", "next", "new", 42});
    dispatch(4);
    service = false;
    tick(10ms);
    complete(4);
    require(!camera.status().verified_at, "late evidence qualified a lost service");
    service = true;
    dispatch(5);
    complete(5);
    require(camera.status().verified_at && !camera.status().proof_failed && provider->exchanges == 1 &&
            !provider->closes && provider->questions == 5 && camera.status().turn == 2,
            "recovery did not preserve the media session or leaked an internal turn");
    const auto verified = camera.status().verified_at;
    const auto read = [&](std::string question, const char* expected, const std::vector<std::string>& items) {
        const auto n = provider->questions + 1;
        const auto id = std::to_string(n);
        auto reply = std::async(std::launch::async, [&] {
            return camera.turn(question, "sim", std::chrono::steady_clock::now() + 2s, [] { return true; });
        });
        require(until([&] { return provider->updates == n; }), "missing read update");
        const auto choice = provider->choice.View();
        require(provider->label == "virtual_quad_simulator" && provider->endpoint == "https://fixture/mcp/simulator" &&
                provider->headers.View().GetString("X-Txing-Turn") == id.c_str(), "operator read reused the startup catalog");
        if (expected) {
            require(choice.IsObject() && choice.GetString("type") == "mcp" &&
                    choice.GetString("server_label") == provider->label.c_str() && choice.GetString("name") == expected,
                    "explicit read allowed a status substitution");
        } else {
            require(choice.IsString() && choice.AsString() == "required", "mixed read lost the catalog");
        }
        provider->emit(R"({"type":"session.updated","session":{"id":"live_fixture","status":"active"},"client_event_id":"office_camera_)" +
                       id + R"(_tools"})");
        tick(10ms);
        require(provider->questions == n && provider->input == question && camera.active_turn() == n,
                "newest typed question was lost");
        provider->emit(R"({"type":"session.delegation.created","client_event_id":"office_camera_)" + id +
            R"(","delegation":{"id":"d)" + id + R"(","target":"responses","response_id":"r"}})");
        const auto event = R"({"type":"response.event","delegation_id":"d)" + id + R"(","event":)";
        if (items.empty()) provider->emit(event + R"({"type":"response.mcp_call.failed"}})");
        else {
            for (const auto& item : items)
                provider->emit(event + R"({"type":"response.output_item.done","item":)" + item + "}}");
            provider->emit(event + R"({"type":"response.completed","response":{"status":"completed","id":"r","model":"gpt-6-luna"}}})");
        }
        tick(10ms);
        require(reply.wait_for(1s) == std::future_status::ready && camera.status().verified_at == verified &&
                camera.streaming_connection() == 1 && provider->exchanges == 1 && !camera.active_turn(),
                "read changed the qualification or restarted Live");
        return reply;
    };
    const auto failed = [](auto reply) {
        try { (void)reply.get(); } catch (const std::runtime_error&) { return; }
        throw std::runtime_error("invalid tool evidence accepted");
    };
    failed(read("Read the parameter TXING_NO_PARAM using get_param exactly once. Report the result without retrying or changing anything.",
                "get_param", {}));
    const auto capture = read("Call capture_camera exactly once and report its result. Do not use any other tool.", "capture_camera",
        {R"({"type":"mcp_call","server_label":"virtual_quad_simulator","name":"capture_camera","status":"completed","output":"no camera configured"})"}).get();
    require(capture.text == "capture_camera — no camera configured", "camera tool output replaced with a visual answer");
    const auto parameter = R"({"type":"mcp_call","server_label":"virtual_quad_simulator","name":"get_param","status":"completed","output":"FENCE_ENABLE = 0"})";
    failed(read("Read FENCE_ENABLE", "get_param", {simulator_status}));
    failed(read("Read FENCE_RADIUS", "get_param", {parameter}));
    require(read("Read FENCE_ENABLE and report its value.", "get_param", {parameter}).get().text == "get_param — FENCE_ENABLE = 0",
            "parameter read lost the actual MCP result");

    const auto message = [](const std::string& text) {
        return R"({"type":"message","role":"assistant","content":[{"type":"output_text","text":")" + text + R"("}]})";
    };
    const auto describe = [](const std::string& text) {
        return R"({"type":"mcp_call","server_label":"virtual_quad_simulator","name":"describe_vehicle","status":"completed","output":")" + text + R"("})";
    };
    const auto vehicle = describe("Quadrotor");
    const auto armable = R"({"type":"mcp_call","server_label":"virtual_quad_simulator","name":"check_armable","status":"completed","output":"ready to arm"})";
    const auto verbose = message(std::string(1022, 'x') + "—"); // 1,025 UTF-8 bytes
    const auto preflight = "Call describe_vehicle, check_armable and get_status";
    for (const auto& items : std::vector<std::vector<std::string>>{
             {vehicle, armable, simulator_status, verbose},
             {message(std::string(512, 'x')), message(std::string(513, 'y')), vehicle, armable, simulator_status}}) {
        const auto answer = read(preflight, nullptr, items).get();
        require(answer.text == "describe_vehicle — Quadrotor\ncheck_armable — ready to arm\nget_status — disarmed, mode STABILIZE" &&
                answer.evidence.size() == 3, "unused model prose invalidated the verified preflight results");
    }
    const std::string scene = "Landmark A copper tower. Armed no. Mode STABILIZE.";
    const auto at_limit = message(scene + std::string(1024 - scene.size(), ' '));
    require(read("What does the camera show?", nullptr, {simulator_status, at_limit}).get().text.find("copper tower") != std::string::npos,
            "visual answer at the byte limit was rejected");
    failed(read("What does the camera show?", nullptr, {simulator_status, at_limit, message(" ")}));
    failed(read(preflight, nullptr, {verbose, vehicle, R"({"type":"mcp_call","name":"check_armable","error":"failed"})"}));
    const auto room = 4096 - std::string("describe_vehicle — ").size();
    require(read("Call describe_vehicle", "describe_vehicle", {describe(std::string(room, 'v')), verbose}).get().text.size() == 4096,
            "tool transcript at the byte limit was rejected");
    failed(read("Call describe_vehicle", "describe_vehicle", {describe(std::string(room + 1, 'v'))}));
    const auto recovery = provider->questions + 1;
    service = false;
    tick(10ms);
    service = true;
    dispatch(recovery);
    require(provider->label == "txing_telemetry" && provider->choice.View().IsString() &&
            provider->choice.View().AsString() == "required", "recovery retained the previous named choice");
    complete(recovery);
    require(camera.status().verified_at && provider->questions == recovery && provider->exchanges == 1,
            "passive recovery failed after simulator reads");
    camera.tick(now, {});
    require(!camera.status().verified_at, "run teardown retained proof");
}

void persistent_camera_failures() {
    Simulator::Stats stats;
    auto provider = std::make_shared<TestProvider>();
    LiveDirectConfig config;
    config.provider = provider;
    config.simulator = true;
    config.verify_chat = false;
    config.factory = [&] { return std::make_unique<Simulator>(stats); };
    auto grant = std::make_shared<MicrovmMcp>(MicrovmMcp{"https://fixture", "secret", "binding", 42});
    std::ostringstream diagnostics;
    LiveCameraChat camera(config, "placeholder", diagnostics, LiveBackend::astra);
    auto now = std::chrono::steady_clock::now() - 10s;
    VehicleDiscovery heartbeat;
    heartbeat.available = true;
    heartbeat.vehicle_type = 2;
    heartbeat.autopilot = 3;
    heartbeat.custom_mode = 0;
    const auto tick = [&](auto step) { camera.tick(now += step, "sim", grant, true, true, &heartbeat); };
    const auto until = [&](auto ready) {
        return wait_until([&] { tick(10ms); return ready(); }, std::chrono::steady_clock::now() + 1s);
    };
    require(until([&] { return camera.streaming_connection() == 1; }), "camera did not start");
    for (int i = 0; i < 15; ++i) tick(250ms);
    std::atomic<bool> fresh{true};
    const auto ask = [&](unsigned number, bool accept_update = true) {
        fresh = true;
        const auto deadline = std::max(now, std::chrono::steady_clock::now()) + 4s;
        auto reply = std::async(std::launch::async, [&, deadline] {
            return camera.turn("private fixture", "sim", deadline, [&] { return fresh.load(); });
        });
        require(until([&] { return provider->updates == number; }), "missing tool update");
        require(provider->headers.View().GetString("X-Txing-Turn") == std::to_string(number).c_str() &&
                provider->headers.View().GetString("X-Txing-Run") == grant->binding.c_str(), "incorrect turn binding");
        const auto ack = [&](unsigned turn) {
            provider->emit(R"({"type":"session.updated","session":{"id":"live_fixture","status":"active"},"client_event_id":"office_camera_)" +
                           std::to_string(turn) + R"(_tools"})");
            tick(10ms);
        };
        ack(number - 1);
        require(!camera.active_turn() && provider->questions == number - 1, "dispatched before matching tool update");
        if (accept_update) {
            ack(number);
            require(camera.active_turn() == number && provider->questions == number, "missing question");
        } else {
            provider->emit(R"({"type":"error","error":{"client_event_id":"office_camera_)" +
                           std::to_string(number) + R"(_tools","code":"responses_validation_failed"}})");
            tick(10ms);
        }
        return reply;
    };
    const auto failed = [&](auto& reply) {
        require(reply.wait_for(1s) == std::future_status::ready, "failed turn did not end");
        bool unavailable = false;
        try { (void)reply.get(); } catch (const std::runtime_error&) { unavailable = true; }
        require(unavailable && !camera.active_turn() && !camera.completed_turn(), "failed turn retained authority");
        require(camera.streaming_connection() == 1 && !provider->closes && !stats.stops, "turn failure closed media");
    };
    auto first = ask(1);
    provider->emit(R"({"type":"session.delegation.created","client_event_id":"office_camera_1","delegation":{"id":"a","target":"responses","response_id":"r1"}})");
    provider->emit(R"({"type":"response.event","delegation_id":"a","event":{"type":"response.mcp_call.failed"}})");
    tick(10ms);
    failed(first);
    const int frames = stats.frames;
    stats.drop_poll = true;
    tick(250ms);
    tick(250ms);
    require(!stats.drop_poll && stats.frames > frames && !stats.stops, "a dropped poll stopped active media");
    auto second = ask(2);
    provider->emit(R"({"type":"response.event","delegation_id":"a","event":{"type":"response.failed"}})");
    provider->emit(R"({"type":"session.delegation.created","client_event_id":"office_camera_2","delegation":{"id":"b","target":"responses","response_id":"r2"}})");
    provider->emit(R"({"type":"response.event","delegation_id":"b","event":{"type":"response.output_item.done","item":)" + simulator_status + "}}");
    provider->emit(R"({"type":"response.event","delegation_id":"b","event":{"type":"response.output_item.done","item":{"type":"message","role":"assistant","content":[{"type":"output_text","text":"Landmark A copper tower. Armed no. Mode STABILIZE."}]}}})");
    provider->emit(R"({"type":"response.event","delegation_id":"b","event":{"type":"response.completed","response":{"status":"completed","id":"r2","model":"gpt-6.3-astra"}}})");
    tick(10ms);
    require(second.wait_for(1s) == std::future_status::ready && second.get().text.find("copper tower") != std::string::npos &&
            camera.completed_turn() == 2, "fresh verified answer missing after tool failure");

    auto third = ask(3);
    fresh = false;
    require(third.wait_for(1s) == std::future_status::ready, "Office cancellation stalled");
    tick(10ms);
    failed(third);
    auto fourth = ask(4);
    provider->offline = true;
    tick(10ms);
    failed(fourth);
    provider->offline = false;
    for (int i = 0; i < 6; ++i) tick(250ms);
    require(provider->attachments == 2 && provider->questions == 4, "failed to reattach or replayed a question");

    auto fifth = ask(5);
    camera.tick(now += 50ms, "sim", {}, false);
    failed(fifth);
    grant = std::make_shared<MicrovmMcp>(MicrovmMcp{"https://fixture", "replacement", "fresh-binding", 42});
    auto sixth = ask(6);
    for (int i = 0; i < 45; ++i) tick(250ms);
    failed(sixth);
    auto seventh = ask(7);
    provider->emit(R"({"type":"session.delegation.created","delegation":{"id":"stale","target":"responses","response_id":"r6"}})");
    provider->emit(R"({"type":"response.event","delegation_id":"stale","event":{"type":"response.failed"}})");
    tick(10ms);
    require(camera.active_turn() == 7, "accepted an uncorrelated delegation after a timeout");
    const std::string error = R"({"type":"error","event_id":"error_7","error":{"code":"responses_validation_failed"}})";
    provider->emit(error);
    tick(10ms);
    failed(seventh);
    auto eighth = ask(8);
    provider->emit(error);
    tick(10ms);
    require(camera.active_turn() == 8, "replayed sideband event failed the next turn");
    provider->emit(R"({"type":"session.delegation.created","client_event_id":"office_camera_8","delegation":{"id":"h","target":"responses","response_id":"r8"}})");
    provider->emit(R"({"type":"response.event","delegation_id":"h","event":{"type":"response.incomplete"}})");
    tick(10ms);
    failed(eighth);
    auto ninth = ask(9, false);
    failed(ninth);
    require(stats.frames > frames + 40 && stats.starts == 1 && stats.answers == 1 &&
            provider->exchanges == 1 && provider->questions == 8, "camera or SDP restarted during recovery");
    camera.tick(now, {});
    require(stats.stops == 1 && provider->closes == 1 && !camera.streaming_connection(), "lost activation did not stop media");
    const auto log = diagnostics.str();
    require(log.find("reason=mcp_call_failed") != std::string::npos &&
            log.find("reason=office_turn_timeout") != std::string::npos &&
            log.find("secret") == std::string::npos && log.find("private fixture") == std::string::npos, "camera diagnostics");

}
}

int main() {
    try {
        hosted_configuration();
        direct_signaling();
        hosted_tool_selection();
        hosted_camera_transitions();
        hosted_automatic_verification(false);
        hosted_automatic_verification(true);
        persistent_camera_failures();
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
