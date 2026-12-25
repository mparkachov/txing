#include "agent/live_poc.hpp"
#include "agent/kvs.hpp"
#include "agent/live_video.hpp"
#include "agent/live_direct.hpp"
#include <aws/core/utils/json/JsonSerializer.h>
#include <iostream>
#include <string_view>
#include <sstream>
#include <stdexcept>

using namespace txing::agent;
using namespace std::chrono_literals;
using Aws::Utils::Json::JsonValue;

namespace {
const std::string tunnel = "tunnel_0123456789abcdef0123456789abcdef";
const std::string status_item = R"({"type":"mcp_call","server_label":"virtual_quad_telemetry","name":"get_status","status":"completed","output":"mode=STABILIZE armed=False position=fixture"})";
// Small synthetic Annex B units for testing framing and transport, not decoding.
const Bytes idr{0,0,0,1,0x67,0x42,0xe0,0x1f, 0,0,1,0x68,0xce,0x06,0xe2, 0,0,0,1,0x65,0x88,0x84};
const Bytes delta{0,0,1,0x41,0x9a,0x22};
const Bytes bare_idr{0,0,1,0x65,0x88,0x84};

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
template<class Event>
bool wait_until(Event ready, Time deadline) {
    do {
        if (ready()) return true;
        std::this_thread::sleep_for(10ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
}
EncodedVideo encoded(const Bytes& bytes, std::uint32_t rtp, std::uint64_t sequence, Time now, std::uint64_t source = 1) {
    return {bytes, "h264", 0, {}, VideoRtp{rtp, now, source, sequence}};
}
void check_request(const std::string& offer, bool video) {
    for (const auto backend : {LiveBackend::luna, LiveBackend::astra}) {
        const auto mode = video ? LiveMode::video : LiveMode::telemetry;
        const JsonValue request(live_poc::session_request(backend, tunnel, offer, mode).c_str());
        require(request.WasParseSuccessful(), "invalid session request");
        const auto session = request.View().GetObject("session");
        const auto delegation = session.GetObject("delegation");
        const auto responses = delegation.GetObject("responses");
        const auto tools = responses.GetArray("tools");
        const auto transport = request.View().GetObject("transport");
        require(transport.GetString("type") == "webrtc" && transport.GetString("sdp").c_str() == offer, "offer not conveyed");
        require(session.GetString("model") == "gpt-live-1.2" && session.ValueExists("store") && !session.GetBool("store") &&
                delegation.GetString("type") == "responses", "wrong Live session settings");
        require(responses.GetString("model") == live_backend_model(backend) &&
                responses.ValueExists("include_input_audio") && !responses.GetBool("include_input_audio"), "wrong backend settings");
        require(tools.GetLength() == 1 && tools[0].GetString("type") == "mcp" &&
                tools[0].GetString("tunnel_id").c_str() == tunnel && tools[0].GetString("require_approval") == "never" &&
                tools[0].GetArray("allowed_tools").GetLength() == 1 &&
                tools[0].GetArray("allowed_tools")[0].AsString() == "get_status", "incorrect passive MCP allowlist");
        if (video) require(std::string_view(session.GetString("instructions").c_str()).find("stable current camera view") !=
                           std::string_view::npos && !session.ValueExists("input"), "video session does not delegate from the scene");
    }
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
    live_poc::DirectSignaling signal(config, "sim-activation", false, now);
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
            .WithString("offer", offer.c_str()).WithBool("connected", false).WithInteger("videoSent", 0).WithInteger("videoKeyframes", 0);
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

    const JsonValue direct(live_poc::session_request(LiveBackend::luna, tunnel, offer, LiveMode::video, true).c_str());
    const auto permissions = direct.View().GetObject("session").GetObject("client").GetObject("data_channel");
    require(permissions.KeyExists("allowed_client_events") && permissions.GetArray("allowed_client_events").GetLength() == 0 &&
            permissions.KeyExists("allowed_server_events") && permissions.GetArray("allowed_server_events").GetLength() == 0,
            "simulator data channel received Live command or event permissions");

    const JsonValue camera_chat(live_poc::session_request(LiveBackend::luna, tunnel, offer, LiveMode::chat_video, true).c_str());
    const auto chat_session = camera_chat.View().GetObject("session");
    require(!chat_session.ValueExists("input") &&
            std::string_view(chat_session.GetString("instructions").c_str()).find("do not initiate delegation") != std::string_view::npos,
            "headless Live startup should wait for an explicitly triggered turn");
    require(chat_session.GetObject("client").GetObject("data_channel").GetArray("allowed_client_events").GetLength() == 0 &&
            chat_session.GetObject("delegation").GetObject("responses").GetArray("tools")[0]
                .GetArray("allowed_tools")[0].AsString() == "get_status", "camera chat changed the direct peer or passive tool permissions");

    std::ostringstream diagnostics;
    LiveCameraChat camera(config, "placeholder", tunnel, diagnostics);
    auto* previous = wire;
    camera.tick(now, {});
    require(wire == previous, "camera started before device readiness");
    camera.tick(now, "sim-activation");
    const JsonValue continuous(wire->request.c_str());
    require(continuous.View().GetString("type") == "start" && continuous.View().GetBool("continuous"),
            "headless camera did not request continuous media");
    camera.tick(now + 25s, "sim-activation");
    camera.tick(now + 25s + 1ms, "sim-activation");
    camera.tick(now + 27s, "sim-activation");
    const JsonValue replacement(wire->request.c_str());
    require(replacement.View().GetString("type") == "start" &&
            replacement.View().GetString("attempt") != continuous.View().GetString("attempt"),
            "eligible camera did not reconnect after signaling loss");
    camera.tick(now + 28s, {});
    require(diagnostics.str().find("camera_activation_changed") != std::string::npos,
            "camera did not stop when the activation lost video readiness");
}
void negotiation(bool video) {
    KvsRuntime sdk;
    {
        const auto now = std::chrono::steady_clock::now();
        std::ostringstream diagnostics;
        LivePoc loss(LiveBackend::luna, "placeholder", tunnel, now, diagnostics);
        require(loss.tick(now, true), "fresh telemetry did not start negotiation");
        require(!loss.tick(now + 20ms, false) && !loss.passed(), "probe continued after losing telemetry");
        require(diagnostics.str().find("telemetry_or_simulator_lost") != std::string::npos, "telemetry loss not diagnosed");
    }
    using ConnectionQueue = Queue<std::string>;
    ConnectionQueue candidates(64, 64 * 1024);
    Queue<std::uint32_t> received_video(16, 16 * sizeof(std::uint32_t));
    std::atomic<bool> connected{false}, remote_got_close{false}, local_got_closed{false};
    TransportConfig local{}; local.label = live_poc::event_channel; local.max_data_bytes = 16 * 1024;
    const Bytes signaling_payload(12 * 1024, 's');
    std::atomic<bool> large_message_received{false};
    auto remote = local; remote.role = Role::master;
    RtcConfiguration rtc{};
    rtc.iceTransportPolicy = ICE_TRANSPORT_POLICY_ALL;
    rtc.kvsRtcConfiguration.iceLocalCandidateGatheringTimeout = HUNDREDS_OF_NANOS_IN_A_SECOND;
    auto live_rtc = rtc;
    live_rtc.kvsRtcConfiguration.sctpHeartbeatIntervalMs = 1000;
    TransportEvents local_events{}, remote_events{};
    local_events.data = [&](const Bytes& bytes, bool binary) {
        local_got_closed = !binary && std::string(bytes.begin(), bytes.end()) == R"({"type":"session.closed"})";
    };
    remote_events.data = [&](const Bytes& bytes, bool binary) {
        if (!binary && bytes == signaling_payload) { large_message_received = true; return; }
        remote_got_close = !binary && std::string(bytes.begin(), bytes.end()) == R"({"type":"session.close"})";
    };
    remote_events.video = [&](EncodedVideo frame) {
        if (frame.rtp) received_video.push(frame.rtp->timestamp_90khz, sizeof(std::uint32_t));
    };
    auto offerer = std::make_unique<Peer>(local, live_rtc, local_events, Peer::Candidate{}, [&](Connection state) {
        connected = state == Connection::connected;
    }, true, video ? std::optional<Role>(Role::master) : std::nullopt);
    Peer answerer(remote, rtc, remote_events, [&](const std::string& candidate) {
        candidates.push(candidate, candidate.size());
    }, [](Connection) {}, true, video ? std::optional<Role>(Role::viewer) : std::nullopt);
    offerer->start_gathering_offer();
    std::optional<std::string> offer;
    require(wait_until([&] { offer = offerer->gathered_offer(); return bool(offer); },
                       std::chrono::steady_clock::now() + 5s), "ICE did not finish");
    require(offer->find("m=audio ") != std::string::npos && offer->find("opus/48000/2") != std::string::npos &&
            offer->find("m=application ") != std::string::npos && offer->find("a=candidate:") != std::string::npos &&
            (offer->find("m=video ") != std::string::npos) == video, "non-trickle offer lacks required media or candidates");
    require(!video || offer->find("a=sendonly") != std::string::npos, "video is not send-only");
    check_request(*offer, video);
    const auto normal_offer = JsonValue().WithString("type", "offer").WithString("sdp", offer->c_str()).View().WriteCompact();
    answerer.remote_description(normal_offer.c_str());
    const JsonValue answer(answerer.description(false).c_str());
    const std::string answer_sdp = answer.View().GetString("sdp").c_str();
    require(live_poc::accepts_h264(answer_sdp) == video, "answer did not negotiate the expected video direction and codec");
    offerer->remote_answer(answer_sdp);
    require(wait_until([&] {
        while (auto candidate = candidates.pop()) offerer->candidate(*candidate);
        return connected.load();
    }, std::chrono::steady_clock::now() + 6s), "native event data channel did not open");
    const auto received = [&] {
        const auto diagnostics = offerer->diagnostics();
        const std::string key = " iceReceived=";
        const auto position = diagnostics.find(key);
        require(position != std::string::npos, "missing ICE receive counter");
        return std::stoull(diagnostics.substr(position + key.size()));
    };
    std::this_thread::sleep_for(500ms);
    const auto before_idle = received();
    require(wait_until([&] { return received() >= before_idle + 2; }, std::chrono::steady_clock::now() + 6s),
            "SCTP did not receive heartbeat acknowledgements on the idle path");
    require(offerer->send_silence(200000), "native Opus send failed");
    if (video) {
        require(offerer->send(signaling_payload, false) && wait_until([&] { return large_message_received.load(); },
            std::chrono::steady_clock::now() + 2s), "large SDP-sized native data-channel message was not preserved");
        const auto now = std::chrono::steady_clock::now();
        live_poc::VideoSequence sequence;
        for (std::uint64_t i = 0; i < 4; ++i) {
            auto frame = encoded(i == 0 ? idr : delta, 90000 + i * 6000, i, now + i * 67ms);
            const auto prepared = sequence.prepare(frame);
            require(prepared && offerer->send_video(frame, prepared->keyframe), "native H.264 send failed");
            std::this_thread::sleep_for(20ms);
        }
        std::optional<std::uint32_t> first, second;
        require(wait_until([&] {
            if (!first) first = received_video.pop();
            if (!second) second = received_video.pop();
            return first && second;
        }, std::chrono::steady_clock::now() + 2s), "H.264 did not arrive on the native peer");
        require(std::uint32_t(*second - *first) == 6000, "relayed RTP timestamps have the wrong spacing");
    }
    const std::string close = R"({"type":"session.close"})", closed = R"({"type":"session.closed"})";
    require(offerer->send(Bytes(close.begin(), close.end()), false), "could not send session close");
    require(wait_until([&] { return remote_got_close.load(); }, std::chrono::steady_clock::now() + 2s), "remote did not receive close");
    require(answerer.send(Bytes(closed.begin(), closed.end()), false), "could not return finalization");
    require(wait_until([&] { return local_got_closed.load(); }, std::chrono::steady_clock::now() + 2s), "local did not receive finalization");
    offerer.reset();
}

void video_sequence() {
    const auto now = std::chrono::steady_clock::now();
    live_poc::VideoSequence sequence;
    auto apply = [&](const Bytes& bytes, std::uint32_t rtp, std::uint64_t index, std::uint64_t source = 1) {
        auto frame = encoded(bytes, rtp, index, now + index * 67ms, source);
        return std::pair{sequence.prepare(frame), frame.presentation_100ns};
    };
    require(!apply(delta, 0xffffce7f, 1).first && !apply(bare_idr, 0xffffe5ef, 2).first,
            "accepted a camera without a complete keyframe");
    const auto initial = apply(idr, 0xffffff00, 3);
    require(initial.first && initial.first->keyframe && initial.first->recovered && initial.second == 0, "invalid first frame");
    const auto wrapped = apply(delta, std::uint32_t(0xffffff00u + 6000u), 4);
    require(wrapped.first && !wrapped.first->keyframe && !wrapped.first->recovered && wrapped.second == 666667,
            "RTP wrap did not preserve the source cadence");
    require(!apply(delta, 12000, 6).first && !apply(bare_idr, 18000, 7).first,
            "forwarded frames after queue loss without SPS and PPS");
    const auto resumed = apply(idr, 24000, 8);
    require(resumed.first && resumed.first->recovered && resumed.second > wrapped.second, "did not resume monotonically");
    require(!apply(delta, 36000, 9).first, "SDK receive loss did not fence dependent frames");
    require(apply(idr, 42000, 10).first.has_value(), "did not recover from SDK receive loss");
    require(!apply(delta, 48000, 11, 2).first, "new video peer reused the old keyframe");
}

void video_buffer() {
    std::atomic<bool> entered{false}, release{false};
    live_poc::VideoForwarder worker;
    worker.start([&](const EncodedVideo&, bool) {
        if (!entered.exchange(true)) return wait_until([&] { return release.load(); }, std::chrono::steady_clock::now() + 2s);
        return true;
    });
    auto enqueue = [&](const Bytes& bytes, unsigned i) {
        worker.observe(encoded(bytes, i * 6000, i, std::chrono::steady_clock::now()));
    };
    enqueue(idr, 1);
    require(wait_until([&] { return entered.load(); }, std::chrono::steady_clock::now() + 1s), "worker did not send the keyframe");
    for (unsigned i = 2; i < 24; ++i) enqueue(delta, i);
    enqueue(idr, 24);
    enqueue(delta, 25);
    require(worker.stats().dropped == 18, "worker did not enforce the six-frame bound");
    release = true;
    require(wait_until([&] { return worker.stats().sent >= 3; }, std::chrono::steady_clock::now() + 1s), "worker did not recover");
    worker.stop();
    const auto stats = worker.stats();
    require(stats.sent == 3 && stats.keyframes == 2 && stats.recoveries == 1 && !stats.send_failures,
            "worker forwarded unrecoverable delta frames");
}

void evidence() {
    const auto now = std::chrono::steady_clock::now();
    const auto setup = [&](LiveBackend backend, LiveMode mode = LiveMode::telemetry, const char* landmark = "copper tower") {
        live_poc::Evidence evidence(backend, mode, landmark);
        evidence.session_id = "live_fixture";
        evidence.consume(R"({"type":"session.started","session":{"id":"live_fixture"}})", now);
        require(evidence.started, "session did not start");
        evidence.asked = true;
        evidence.consume(R"({"type":"session.delegation.created","delegation":{"id":"dlg","target":"responses","response_id":"resp"}})", now);
        if (mode == LiveMode::telemetry)
            evidence.consume(R"({"type":"response.event","delegation_id":"dlg","event":{"type":"response.output_item.done","item":{"type":"mcp_list_tools","server_label":"virtual_quad_telemetry","tools":[{"name":"get_status"}]}}})", now);
        return evidence;
    };
    const auto tool = [&](live_poc::Evidence& evidence, const std::string& id) {
        evidence.consume("{\"type\":\"response.event\",\"delegation_id\":\"" + id +
                         "\",\"event\":{\"type\":\"response.output_item.done\",\"item\":" + status_item + "}}", now);
    };
    const auto complete = [&](live_poc::Evidence& evidence, const char* model, const char* delegation = "dlg", const char* id = "resp") {
        auto response = JsonValue().WithString("status", "completed").WithString("id", id).WithString("model", model)
                        .WithObject("usage", JsonValue().WithInteger("input_tokens", 55).WithInteger("output_tokens", 20));
        auto event = JsonValue().WithString("type", "response.completed").WithObject("response", std::move(response));
        evidence.consume(JsonValue().WithString("type", "response.event").WithString("delegation_id", delegation)
                         .WithObject("event", std::move(event)).View().WriteCompact().c_str(), now);
    };
    const std::string yes = R"({"type":"session.output_transcript.delta","delta":"Armed yes. Mode Stabilize.","start_ms":100,"end_ms":250})",
                      no = R"({"type":"session.output_transcript.delta","delta":"Armed no. Mode Stabilize.","start_ms":100,"end_ms":250})",
                      closed = R"({"type":"session.closed","session":{"id":"live_fixture"},"reason":"close_requested","usage":{"seconds":4}})";
    auto good = setup(LiveBackend::luna);
    tool(good, "another");
    require(!good.tool_succeeded && !good.speech_request(), "accepted a tool from another delegation");
    tool(good, "dlg");
    require(!good.speech_request(), "requested speech before Responses completed");
    complete(good, "gpt-6-luna");
    require(!good.answer_matches(), "accepted backend evidence without a Live answer");
    auto prompted = good;
    const auto command = prompted.speech_request();
    require(command.has_value(), "verified tool result did not produce commentary");
    const JsonValue commentary(command->c_str());
    const auto envelope = commentary.View();
    require(commentary.WasParseSuccessful() && envelope.GetString("type") == "session.commentary.append" &&
            envelope.KeyExists("delegation_id") && envelope.GetObject("delegation_id").IsNull() &&
            envelope.GetString("content") == "Armed no. Mode stabilize.", "commentary did not contain only the verified status");
    prompted.begin_speech_request();
    prompted.consume(R"({"type":"session.commentary.appended","client_event_id":"quad_status_speech"})", now);
    require(prompted.speech_acknowledged && !prompted.speech_request() && !prompted.answer_matches(),
            "accepted a commentary acknowledgement as spoken status");
    prompted.consume(R"({"type":"session.output_transcript.delta","delta":"Armed no. Mode Stabilize.","start_ms":50,"end_ms":50})", now);
    require(!prompted.answer_matches(), "accepted appended context without audio");
    prompted.consume(R"({"type":"session.output_transcript.delta","delta":"The virtual quad is disarmed and in Stabilize mode.","start_ms":100,"end_ms":250})", now);
    require(prompted.answer_matches(), "matching spoken commentary rejected");
    auto unclear = good;
    unclear.consume(R"({"type":"session.output_transcript.delta","delta":"Here's the current status.","start_ms":100,"end_ms":250})", now);
    require(unclear.spoken_status() == live_poc::SpokenStatus::unclear && unclear.speech_request(),
            "unclear speech did not allow clarification");
    auto closed_unclear = unclear;
    closed_unclear.begin_closing();
    require(closed_unclear.reported_spoken_status() == live_poc::SpokenStatus::unclear && !closed_unclear.answer_matches(),
            "losing the transcript also lost its diagnostic category");
    unclear.begin_speech_request();
    unclear.consume(R"({"type":"session.output_transcript.delta","delta":"The virtual quad is currently not armed. Its current flight mode is Stabilise.","start_ms":250,"end_ms":450})", now);
    require(unclear.answer_matches() && !unclear.speech_request(), "explicit status paraphrase rejected");
    good.consume(no, now);
    require(good.answer_matches() && !good.speech_request() && good.input_tokens == 55 && good.output_tokens == 20,
            "matching Live answer rejected or repeated");
    auto corrected = good;
    corrected.begin_closing(true);
    corrected.consume(R"({"type":"session.output_transcript.delta","delta":" Correction, armed yes.","start_ms":250,"end_ms":350})", now);
    corrected.consume(closed, now);
    require(corrected.finalized && !corrected.answer_matches(), "accepted a provisional answer after its correction");

    good.begin_closing(true);
    good.consume(R"({"type":"session.output_transcript.delta","delta":".","start_ms":250,"end_ms":251})", now);
    good.consume(closed, now);
    require(good.finalized && good.answer_matches() && good.usage_seconds == 4, "failed to finalize a matching answer");

    auto wrong_answer = setup(LiveBackend::astra);
    tool(wrong_answer, "dlg"); complete(wrong_answer, "gpt-6.3-astra-2026-12-01"); wrong_answer.consume(yes, now);
    require(wrong_answer.completed && wrong_answer.spoken_status() == live_poc::SpokenStatus::disagrees &&
            !wrong_answer.answer_matches() && !wrong_answer.speech_request(), "mismatching Live answer accepted or retried");
    auto wrong_backend = setup(LiveBackend::luna);
    tool(wrong_backend, "dlg"); complete(wrong_backend, "gpt-6.3-astra"); wrong_backend.consume(no, now);
    require(!wrong_backend.failure.empty() && !wrong_backend.answer_matches(), "different backend accepted");
    auto missing = setup(LiveBackend::luna);
    missing.consume(R"({"type":"response.event","delegation_id":"dlg","event":{"type":"response.mcp_call.failed"}})", now);
    missing.consume(no, now);
    require(missing.failure == "responses_or_mcp_failed" && !missing.answer_matches(), "MCP failure accepted");
    auto configuration = setup(LiveBackend::luna);
    configuration.consume(R"({"type":"error","error":{"code":"responses_validation_failed","param":"session.delegation.responses.tools[0]","message":"Timed out connecting to MCP tunnel private fixture"}})", now);
    require(configuration.failure == "responses_configuration_failed" &&
            configuration.provider_area && configuration.provider_error &&
            std::string_view(configuration.provider_area) == "mcp" &&
            std::string_view(configuration.provider_error) == "timeout", "configuration error not classified");
    auto late = setup(LiveBackend::luna);
    late.begin_closing(); tool(late, "dlg"); complete(late, "gpt-6-luna"); late.consume(no, now);
    require(!late.tool_succeeded && !late.answer_matches(), "accepted late evidence");

    auto chat = setup(LiveBackend::luna, LiveMode::chat);
    const auto chat_answer = [&](live_poc::Evidence& evidence, const char* delegation, const char* text) {
        auto item = JsonValue(R"({"type":"message","role":"assistant"})");
        Aws::Utils::Array<JsonValue> parts(1);
        parts[0] = JsonValue().WithString("type", "output_text").WithString("text", text);
        item.WithArray("content", std::move(parts));
        auto nested = JsonValue().WithString("type", "response.output_item.done").WithObject("item", std::move(item));
        evidence.consume(JsonValue().WithString("type", "response.event").WithString("delegation_id", delegation)
                         .WithObject("event", std::move(nested)).View().WriteCompact().c_str(), now);
    };
    auto chat_mismatch = chat;
    tool(chat_mismatch, "dlg");
    chat_answer(chat_mismatch, "dlg", "Armed yes. Mode Stabilize.");
    complete(chat_mismatch, "gpt-6-luna");
    require(!chat_mismatch.answer_matches(), "chat accepted a status that contradicted get_status");
    tool(chat, "another");
    require(!chat.tool_succeeded, "chat used another turn's tool result");
    tool(chat, "dlg");
    chat_answer(chat, "another", "Armed yes. Mode Stabilize.");
    chat_answer(chat, "dlg", "Armed no. Mode Stabilize.");
    complete(chat, "gpt-6-luna");
    require(chat.answer_matches() && !chat.verified_backend_status() && !chat.speech_request(),
            "typed reply required speech or was exposed before the session closed");
    auto chat_cancelled = chat;
    chat_cancelled.begin_closing();
    chat_cancelled.consume(closed, now);
    require(!chat_cancelled.verified_backend_status(), "cancelled chat exposed a verified status");
    chat.begin_closing(true);
    chat.consume(closed, now);
    const auto verified_chat = chat.verified_backend_status();
    require(verified_chat && !verified_chat->armed && verified_chat->mode == "STABILIZE", "matching text status was not returned");

    auto chat_no_tool = setup(LiveBackend::luna, LiveMode::chat);
    chat_answer(chat_no_tool, "dlg", "Armed no. Mode Stabilize.");
    complete(chat_no_tool, "gpt-6-luna");
    require(!chat_no_tool.answer_matches(), "chat accepted model text without a tool result");

    auto camera_chat = setup(LiveBackend::luna, LiveMode::chat_video);
    auto camera_unavailable = camera_chat;
    tool(camera_unavailable, "dlg");
    chat_answer(camera_unavailable, "dlg", "Landmark camera unavailable. Armed no. Mode Stabilize.");
    complete(camera_unavailable, "gpt-6-luna");
    require(!camera_unavailable.answer_matches(), "camera chat accepted an unavailable view");
    auto wrong_camera_turn = camera_chat;
    tool(wrong_camera_turn, "dlg");
    chat_answer(wrong_camera_turn, "previous-delegation", "Landmark A copper tower. Armed no. Mode Stabilize.");
    complete(wrong_camera_turn, "gpt-6-luna");
    require(!wrong_camera_turn.answer_matches(), "camera chat reused a previous delegation's view");
    tool(camera_chat, "dlg");
    chat_answer(camera_chat, "dlg", "Landmark A copper tower. Armed no. Mode Stabilize.");
    require(!camera_chat.verified_backend_status(), "camera chat reused incomplete response evidence");
    complete(camera_chat, "gpt-6-luna");
    require(camera_chat.verified_backend_status() && !camera_chat.closed && camera_chat.landmark_claim() == "a copper tower",
            "completed response did not verify while Live remained open");
    const auto camera_provider_error = R"({"type":"error","error":{"code":"server_error","message":"MCP error"}})";
    camera_chat.set_camera_turn();
    camera_chat.consume(camera_provider_error, now);
    require(camera_chat.failure.empty() && !camera_chat.verified_backend_status(), "idle session kept a prior turn's result");
    camera_chat.set_camera_turn("turn_two");
    camera_chat.consume(R"({"type":"session.delegation.created","delegation":{"id":"dlg","target":"responses","response_id":"resp"}})", now);
    camera_chat.consume(R"({"type":"session.delegation.created","client_event_id":"turn_one","delegation":{"id":"delayed","target":"responses","response_id":"late"}})", now);
    tool(camera_chat, "dlg");
    complete(camera_chat, "gpt-6-luna");
    require(!camera_chat.delegated && !camera_chat.tool_succeeded && !camera_chat.completed,
            "earlier events were applied to the pending turn");
    camera_chat.consume(R"({"type":"session.delegation.created","client_event_id":"turn_two","delegation":{"id":"second","target":"responses","response_id":"resp2"}})", now);
    tool(camera_chat, "second");
    chat_answer(camera_chat, "second", "Landmark A yellow wall. Armed no. Mode Stabilize.");
    auto camera_failed = camera_chat;
    camera_failed.consume(camera_provider_error, now);
    complete(camera_failed, "gpt-6-luna", "second", "resp2");
    require(!camera_failed.verified_backend_status(), "an errored turn exposed verified evidence");
    complete(camera_chat, "gpt-6-luna", "second", "resp2");
    require(camera_chat.verified_backend_status() && camera_chat.session_id == "live_fixture" &&
            camera_chat.landmark_claim() == "a yellow wall", "second camera turn did not verify in the same session");

    auto visual = setup(LiveBackend::luna, LiveMode::video);
    const auto backend_visual = [&](live_poc::Evidence& evidence, const char* id, const char* text) {
        Aws::Utils::Array<JsonValue> content(1);
        content[0] = JsonValue().WithString("type", "output_text").WithString("text", text);
        auto item = JsonValue().WithString("type", "message").WithString("role", "assistant").WithArray("content", std::move(content));
        auto event = JsonValue().WithString("type", "response.output_item.done").WithObject("item", std::move(item));
        evidence.consume(JsonValue().WithString("type", "response.event").WithString("delegation_id", id)
                         .WithObject("event", std::move(event)).View().WriteCompact().c_str(), now);
    };
    const auto visual_spoken = R"({"type":"session.output_transcript.delta","delta":"Landmark a copper tower. Armed no. Mode Stabilize.","start_ms":100,"end_ms":250})";
    tool(visual, "dlg"); backend_visual(visual, "other", "Landmark copper tower. Armed no. Mode Stabilize.");
    auto other_delegation = visual;
    complete(other_delegation, "gpt-6-luna"); other_delegation.consume(visual_spoken, now);
    require(!other_delegation.answer_matches(), "landmark from another delegation accepted");
    auto negated = visual;
    backend_visual(negated, "dlg", "Landmark no copper tower visible. Armed no. Mode Stabilize.");
    complete(negated, "gpt-6-luna");
    require(!negated.answer_matches(), "a negated landmark passed the visual check");
    auto wrong_visual_status = visual;
    backend_visual(wrong_visual_status, "dlg", "Landmark copper tower. Armed yes. Mode Stabilize.");
    complete(wrong_visual_status, "gpt-6-luna");
    require(wrong_visual_status.scene_matches() && !wrong_visual_status.answer_matches(), "incorrect visual status accepted");
    auto stripe = setup(LiveBackend::astra, LiveMode::video, "white stripe");
    auto diagonal_stripe = setup(LiveBackend::astra, LiveMode::video, "white diagonal stripe");
    auto wrong_color = setup(LiveBackend::astra, LiveMode::video, "blue stripe");
    constexpr char stripe_answer[] = "Landmark orange marker with a white horizontal stripe. Armed no. Mode Stabilize.";
    tool(stripe, "dlg");
    backend_visual(stripe, "dlg", stripe_answer);
    complete(stripe, "gpt-6.3-astra");
    require(stripe.answer_matches(), "extra orientation prevented a verified landmark");
    backend_visual(diagonal_stripe, "dlg", stripe_answer);
    backend_visual(wrong_color, "dlg", stripe_answer);
    require(!diagonal_stripe.scene_matches() && !wrong_color.scene_matches(), "accepted a conflicting landmark attribute");
    backend_visual(visual, "dlg", "Landmark copper tower. Armed no. Mode Stabilize.");
    complete(visual, "gpt-6-luna");
    require(!visual.discovered && !visual.transcript_received && visual.scene_matches() && visual.answer_matches(),
            "same delegation's visual and tool evidence rejected without separate discovery or speech");
    require(!visual.verified_backend_status(), "standalone visual check exposed status before Live finalized");
    auto verified_visual = visual;
    verified_visual.begin_closing(true);
    backend_visual(verified_visual, "dlg", "Landmark unknown. Armed yes. Mode Stabilize.");
    verified_visual.consume(closed, now);
    const auto verified_visual_status = verified_visual.verified_backend_status();
    require(verified_visual_status && !verified_visual_status->armed && verified_visual_status->mode == "stabilize",
            "finalized visual status did not agree with the tool result");
    visual.begin_closing(false);
    visual.consume(visual_spoken, now);
    require(!visual.answer_matches(), "accepted a visual answer after loss");

    live_poc::Evidence control(LiveBackend::luna, LiveMode::camera_withheld);
    control.asked = true;
    const auto unavailable = R"({"type":"session.output_transcript.delta","delta":"Camera unavailable.","start_ms":100,"end_ms":190})";
    auto hallucinated = control;
    hallucinated.consume(visual_spoken, now);
    require(!hallucinated.answer_matches(), "a scene claim passed the withheld-camera check");
    control.consume(unavailable, now);
    require(control.camera_unavailable() && control.answer_matches(), "withheld-camera acknowledgement rejected");

    std::ostringstream diagnostics;
    LivePoc expiry(LiveBackend::luna, "placeholder", tunnel, now, diagnostics);
    require(expiry.tick(now, false), "probe did not wait for telemetry");
    require(!expiry.tick(now + 2min, false) && !expiry.passed(), "probe exceeded its attempt budget");
    require(diagnostics.str().find("fresh_telemetry_unavailable") != std::string::npos, "missing telemetry not diagnosed");
    std::ostringstream camera_diagnostics;
    LivePoc no_camera(LiveBackend::luna, "placeholder", tunnel, now, camera_diagnostics, LiveMode::video, "copper tower");
    require(no_camera.tick(now, true), "video probe did not wait for a camera");
    require(!no_camera.tick(now + 2min, true) && camera_diagnostics.str().find("fresh_camera_unavailable") != std::string::npos,
            "video probe started without fresh encoded video");
}
}

int main() {
    try { direct_signaling(); video_sequence(); video_buffer(); evidence(); negotiation(false); negotiation(true); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
