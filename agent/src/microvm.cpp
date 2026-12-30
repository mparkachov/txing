#include "agent/microvm.hpp"
#include "agent/discovery.hpp"
#include "agent/conversation_answer.hpp"
#include "agent/aws.hpp"
#include "agent/controller_shadow.hpp"
#include "agent/hosted_mcp.hpp"
#include "agent/live_session.hpp"
#include "agent/runtime_sample.hpp"
#include "agent/kvs.hpp"
#include <aws/core/Aws.h>
#include <aws/core/auth/AWSCredentialsProviderChain.h>
#include <aws/core/client/DefaultRetryStrategy.h>
#include <aws/core/utils/json/JsonSerializer.h>
#include <algorithm>
#include <csignal>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <com/amazonaws/kinesis/video/common/jsmn.h>

#ifndef TXING_AGENT_BUILD_ID
#define TXING_AGENT_BUILD_ID "development"
#endif

namespace txing::agent {
namespace {
using Json = Aws::Utils::Json::JsonValue;
using namespace std::chrono_literals;
bool identifier(const std::string& value, std::size_t limit) {
    return !value.empty() && value.size() <= limit &&
        value.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-:.") == std::string::npos;
}
std::string json(const Json& value) { return value.View().WriteCompact().c_str(); }
Json parse(const std::string& value) {
    Json result(Aws::String(value.c_str()));
    if (!result.WasParseSuccessful() || !result.View().IsObject()) throw std::invalid_argument("invalid JSON object");
    return result;
}
std::string field(Aws::Utils::Json::JsonView view, const char* name) {
    if (!view.ValueExists(name) || !view.GetObject(name).IsString()) throw std::invalid_argument("missing string field");
    return view.GetString(name).c_str();
}
// Build hooks must not initialize AWS globals (which load configuration and
// credential caches). The existing pinned SDK's small parser handles only the
// ASCII string envelope before /run; no AWS C++ API is used in that phase.
std::map<std::string, std::string> string_fields(const std::string& text) {
    jsmn_parser parser; jsmn_init(&parser);
    jsmntok_t tokens[16];
    const int count = jsmn_parse(&parser, text.data(), text.size(), tokens, 16);
    if (count < 3 || count % 2 != 1 || tokens[0].type != JSMN_OBJECT)
        throw std::invalid_argument("expected string object");
    auto delimiter = [&](int begin, int end, const char* expected) {
        if (end < begin) throw std::invalid_argument("invalid object");
        auto value = text.substr(begin, end - begin);
        value.erase(std::remove_if(value.begin(), value.end(), [](char c) {
            return c == ' ' || c == '\t' || c == '\r' || c == '\n';
        }), value.end());
        if (value != expected) throw std::invalid_argument("invalid object separator");
    };
    auto decode = [&](const jsmntok_t& token) {
        if (token.type != JSMN_STRING) throw std::invalid_argument("expected string");
        std::string value;
        for (int index = token.start; index < token.end; ++index) {
            char c = text[index];
            if (c == '\\') {
                if (++index >= token.end) throw std::invalid_argument("invalid escape");
                c = text[index];
                if (c != '"' && c != '\\' && c != '/') throw std::invalid_argument("unsupported escape");
            }
            value += c;
        }
        return value;
    };
    if (text.substr(0, tokens[0].start).find_first_not_of(" \t\r\n") != std::string::npos ||
        text.substr(tokens[0].end).find_first_not_of(" \t\r\n") != std::string::npos)
        throw std::invalid_argument("trailing JSON");
    std::map<std::string, std::string> fields;
    delimiter(tokens[0].start + 1, tokens[1].start - 1, "");
    for (int index = 1; index < count; index += 2) {
        delimiter(tokens[index].end + 1, tokens[index + 1].start - 1, ":");
        delimiter(tokens[index + 1].end + 1,
                  index + 2 < count ? tokens[index + 2].start - 1 : tokens[0].end - 1,
                  index + 2 < count ? "," : "");
        if (!fields.emplace(decode(tokens[index]), decode(tokens[index + 1])).second)
            throw std::invalid_argument("duplicate field");
    }
    return fields;
}
HookReply reply(unsigned code, const char* value) {
    // All callers supply fixed diagnostic literals, with no remote contents.
    return {code, "{\"result\":\"" + std::string(value) + "\"}"};
}
std::string safe_error(const char* error) {
    const std::string detail(error);
    for (const std::string operation : {"iot:DescribeThing", "iot:DescribeEndpoint(Data-ATS)", "iot:GetThingShadow(sparkplug)"}) {
        if (detail.rfind(operation + ": ", 0) != 0) continue;
        const auto at = detail.rfind(" HTTP ");
        if (at == std::string::npos) break;
        const auto status = detail.substr(at + 6);
        if (!status.empty() && status.size() <= 3 && status.find_first_not_of("0123456789") == std::string::npos)
            return operation + " HTTP " + status;
    }
    const std::string prefix = "initKvsWebRtc: KVS status 0x";
    if (detail.rfind(prefix, 0) == 0) {
        const auto status = detail.substr(prefix.size());
        if (!status.empty() && status.size() <= 8 && status.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos)
            return prefix + status;
    }
    if (detail.rfind("unsupported registered Thing type", 0) == 0) return "unsupported registered Thing type";
    return "runtime initialization or execution failed; inspect connection operation/status diagnostics";
}
volatile std::sig_atomic_t interrupted = 0;
void interrupt(int) { interrupted = 1; }

void device_run(const MicrovmRun& run, MicrovmApplication& application, const std::string& ca) {
    // This function is never called by /ready or /validate. In particular, the
    // provider chain reads the restored environment rather than build-role state.
    const auto started_wall = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const auto started_steady = std::chrono::steady_clock::now();
    std::optional<ExecutionDeadline> deadline;
    if (run.deadline) {
        try { deadline.emplace(run.deadline, started_wall, started_steady); }
        catch (const std::invalid_argument&) { application.stopped("activation deadline invalid or expired"); return; }
    }
    auto credentials = Aws::MakeShared<Aws::Auth::DefaultAWSCredentialsProviderChain>("microvm-run");
    Aws::Client::ClientConfiguration config;
    config.region = run.region.c_str(); config.caFile = ca.c_str();
    config.connectTimeoutMs = 2000; config.requestTimeoutMs = 2000;
    config.retryStrategy = Aws::MakeShared<Aws::Client::DefaultRetryStrategy>("microvm-run", 0);
    AwsDevice device(credentials, config);
    const auto type = device.agent_device_type(run.thing);
    if (!run.run_id.empty() && run.simulation_bound != (type == "virtual-quad"))
        throw std::runtime_error("registered profile does not match the assigned run");
    auto selected = profile(type, run.thing, run.region, ca);
    const auto make_transport = [credentials] { return make_kvs_transport(credentials); };
    KvsRuntime sdk;
    const bool https = run.assigned();
    LifecyclePoller lifecycle([&, simulator = std::string{}]() mutable {
        if (device.agent_device_type(run.thing) != type) return Lifecycle{false, 4};
        if (run.run_id.empty() && type == "tbot") return device.lifecycle(run.thing);
        const auto projection = device.projection(run.thing, type);
        if (run.run_id.empty()) return observing_simulation(projection, simulator);
        const auto shadow = device.agent_shadow(run.thing);
        const auto snapshot = parse_controller_shadow(shadow);
        const auto current = assigned_run_lifecycle(run, projection, snapshot.state);
        if (https && current.born) {
            const auto document = parse(shadow);
            const auto reported = document.View().GetObject("state").GetObject("reported");
            // Wait for the controller's authenticated runtime sample for this run.
            const bool sampled = reported.ValueExists("runtime") && reported.GetObject("runtime").IsObject() &&
                reported.GetObject("runtime").ValueExists("runId") &&
                reported.GetObject("runtime").GetString("runId") == run.run_id.c_str();
            application.mcp_endpoint(sampled && reported.ValueExists("endpoint") ?
                field(reported, "endpoint") : std::string{});
            const auto now = std::chrono::steady_clock::now();
            const auto wall = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            if (!application.stopping() && now < current.expires_at && deadline && !deadline->expired(wall, now)) {
                try { device.request_runtime_sample(run.thing, snapshot, wall, now); }
                catch (const std::exception&) {
                    // A missed advisory must not interrupt lifecycle verification.
                    std::cerr << "agent sample request unavailable\n";
                }
            }
        }
        return current;
    });
    std::unique_ptr<HostedMcp> mcp;
    std::unique_ptr<LiveCameraChat> live_camera;
    std::optional<LiveBackend> configured_model;
    if (run.assigned()) {
        selected.simulator_mcp = run.simulation_bound;
        selected.observe_video = false;
        try {
            configured_model = read_delegation_model(type, config, credentials);
            auto signaling = selected.telemetry;
            signaling.channel = run.thing + "-live-signaling";
            auto connector = std::make_unique<HostedMcp>(application, run.run_id, run.simulation_bound, std::cerr);
            LiveDirectConfig direct{std::move(signaling), make_transport};
            direct.simulator = run.simulation_bound;
            live_camera = std::make_unique<LiveCameraChat>(std::move(direct),
                std::string{}, std::cerr, *configured_model);
            mcp = std::move(connector);
        } catch (const std::exception&) {
            std::cerr << "hosted Live configuration or connector unavailable\n";
        }
    }
    if (https) application.chat_status(configured_model, {}, false);
    const bool allows_control = selected.allows_control;
    Operator& observer = mcp ? static_cast<Operator&>(*mcp) : application;
    Session session(std::move(selected), make_transport, observer, std::chrono::steady_clock::now());
    std::unique_ptr<ConversationMaster> conversation;
    if (deadline && !run.run_id.empty()) {
        ConversationMaster::Chat chat{};
        ConversationMaster::ParameterGrant parameter_grants;
        chat.session = &session;
        chat.direct_camera = true;
        chat.live_status = [&] {
            if (live_camera) return live_camera->status();
            LiveChatStatus missing;
            missing.unavailable = true;
            return missing;
        };
        chat.turn_handler = [&](const std::string& question, Time turn_deadline, const ConversationMaster::Verify& fresh,
                                   LiveTurnOptions options) {
            if (!live_camera) throw std::runtime_error("chat unavailable");
            const auto current_activation = [&] {
                const auto state = lifecycle.latest();
                return live_session_activation(state, std::chrono::steady_clock::now());
            };
            const auto activation = current_activation();
            const auto grant = application.qualified_mcp();
            if (activation != run.activation_id || !mcp->available() || !grant || !fresh())
                throw std::runtime_error("stale or unavailable current evidence");
            auto answer = live_camera->turn(question, activation, turn_deadline, [&] {
                return fresh() && mcp->available() && current_activation() == activation &&
                    grant == application.qualified_mcp();
            }, options);
            answer.recheck = [&, activation, bound = std::weak_ptr<const MicrovmMcp>(grant),
                              verify = std::move(answer.recheck)](const VehicleDiscovery& current) {
                const auto original = bound.lock();
                return live_session_activation(lifecycle.latest(), std::chrono::steady_clock::now()) == activation &&
                    mcp->available() && original && original == application.qualified_mcp() &&
                    (!verify || verify(current));
            };
            if (!answer.recheck(session.discovery().identity(std::chrono::steady_clock::now())))
                throw std::runtime_error("stale or unavailable current evidence");
            return answer;
        };
        const auto active = [](const Lifecycle& state, Time now) {
            return state.born && state.redcon <= 2 && now < state.expires_at;
        };
        auto authorized = [&, active] {
            const auto now = std::chrono::steady_clock::now();
            const auto wall = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            const auto state = lifecycle.latest();
            return !application.stopping() && !deadline->expired(wall, now) && state &&
                   now >= state->second && now - state->second < 15s && active(state->first, now);
        };
        auto verifier = std::make_shared<AwsDevice>(credentials, config);
        auto verify_assignment = [&, active, verifier = std::move(verifier)] {
            if (verifier->agent_device_type(run.thing) != type) return false;
            const auto projection = verifier->projection(run.thing, type);
            const auto state = assigned_run_lifecycle(
                run, projection, parse_controller_shadow(verifier->agent_shadow(run.thing)).state);
            return active(state, std::chrono::steady_clock::now());
        };
        try {
            conversation = std::make_unique<ConversationMaster>(
                TransportConfig{run.thing + "-agent-conversation", run.region, conversation_channel_label, ca,
                                Media::data, Role::master},
                run.thing, run.run_id, credentials, std::move(authorized), std::move(verify_assignment),
                [region = run.region, ca, credentials] {
                    return office_conversation_authenticator(region, ca, credentials);
                }, std::move(parameter_grants), std::move(chat));
        } catch (const std::exception&) {
            std::cerr << "conversation initialization failed\n";
        }
    }
    application.actions(&session, allows_control);
    try {
        auto report_at = std::chrono::steady_clock::now();
        bool expired = false;
        std::uint64_t identity = 0;
        while (!application.stopping()) {
            const auto now = std::chrono::steady_clock::now();
            const auto wall_seconds = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            if (deadline && deadline->expired(wall_seconds, now)) { expired = true; break; }
            const auto state = lifecycle.latest();
            if (state) session.verified(state->first, state->second);
            if (!run.run_id.empty()) application.authorized(state && state->first.born && state->first.redcon <= 2 &&
                now >= state->second && now - state->second < 15s && now < state->first.expires_at,
                state ? state->second : Time{});
            if (!session.tick(now)) break;
            if (live_camera) {
                const auto media_now = std::chrono::steady_clock::now();
                const auto activation = live_session_activation(state, media_now);
                const bool video_enabled = live_camera_activation(state, media_now) == run.activation_id;
                const auto vehicle = session.discovery().identity(media_now);
                const bool eligible = !activation.empty() && activation == run.activation_id && vehicle.available &&
                    media_now >= vehicle.heartbeat_received && media_now - vehicle.heartbeat_received < 2500ms;
                if (identity != vehicle.identity_generation) {
                    mcp->stop();
                    identity = vehicle.identity_generation;
                }
                const bool connector = mcp->tick(media_now, eligible);
                if (!application.mcp_binding(mcp->binding())) mcp->stop();
                const auto grant = application.qualified_mcp();
                const bool serving = conversation && conversation->serving();
                if (grant) live_camera->install_key(application.take_live_key());
                live_camera->tick(media_now, activation, grant, connector && grant, video_enabled, &vehicle, serving);
                application.chat_status(configured_model, live_camera->status(), serving);
                if (run.simulation_bound) {
                    const auto viewer = conversation ? conversation->connected_viewer() : 0;
                    mcp->lease().drive(session, media_now, eligible && video_enabled && connector && grant && viewer,
                                       live_camera->active_turn(), viewer, live_camera->completed_turn());
                }
            }
            if (now >= report_at) {
                const auto failure = lifecycle.error();
                if (!failure.empty()) std::cerr << failure << '\n';
                report_at = now + 5s;
            }
            std::this_thread::sleep_for(20ms);
        }
        if (conversation) conversation->stop();
        application.authorized(false);
        if (mcp) mcp->stop();
        if (live_camera) live_camera->stop(application.stopping() ? "operator_exit" : "simulator_lifecycle_ended");
        session.shutdown(application.stopping() ? "hosting shutdown" : expired ? "activation deadline expired" : "lifecycle or assignment shutdown");
        application.actions(nullptr);
        application.stopped(session.stop_reason());
    } catch (...) {
        if (conversation) conversation->stop();
        if (mcp) mcp->stop();
        if (live_camera) live_camera->stop("simulator_lifecycle_ended");
        application.actions(nullptr);
        throw;
    }
}
}

Lifecycle assigned_run_lifecycle(const MicrovmRun& run, const ProjectionObservation& projection,
                                 const ControllerState& assignment) {
    if (!assignment.run || assignment.run->run_id != run.run_id || !assignment.activation.activation ||
        assignment.activation.activation->id != run.activation_id ||
        assignment.activation.activation->deadline != run.deadline ||
        assignment.run->activation_id != run.activation_id || assignment.run->phase == RunPhase::stopping)
        return {false, 4};
    if (assignment.run->phase == RunPhase::reserved && (assignment.run->microvm_id.empty() ||
        assignment.run->microvm_id == run.id)) throw std::runtime_error("agent assignment pending");
    if (assignment.run->phase != RunPhase::running || assignment.run->microvm_id != run.id)
        return {false, 4};
    if (run.simulation_bound != projection.simulation_bound || projection.redcon < 1 || projection.redcon > 2)
        return {false, 4};
    if (!projection.active) throw std::runtime_error("agent readiness projection pending");
    if (!*projection.active) return {false, 4};
    if (projection.simulation && projection.simulation->session_id != run.activation_id)
        return {false, 4};
    if (!projection_matches_active(assignment.activation, projection))
        throw std::runtime_error("stale or inconsistent lifecycle projection");
    return {true, projection.redcon, projection.simulation ? projection.simulation->expires_at : Time::max(),
            run.activation_id};
}

MicrovmApplication::MicrovmApplication(Runner runner, std::function<void()> prepare, bool require_assignment)
    : runner_(std::move(runner)), prepare_(std::move(prepare)), require_assignment_(require_assignment),
      authorized_(!require_assignment) {
    if (!runner_) throw std::invalid_argument("MicroVM runner required");
}
MicrovmApplication::~MicrovmApplication() { stop(); }
HookReply MicrovmApplication::hook(const std::string& path, const std::string& body) {
    if (path == "/ready" || path == "/validate") {
        std::lock_guard<std::mutex> lock(mutex_);
        return reply(phase_ == "waiting-for-run" ? 200 : 409,
                     phase_ == "waiting-for-run" ? "no runtime identity, credentials or device sessions initialized" : "runtime already initialized");
    }
    if (path == "/terminate" || path == "/suspend") {
        stop(); return reply(200, "stopped");
    }
    if (path == "/resume") return reply(409, "this runtime requires suspension and automatic resumption to be disabled");
    if (path != "/run") return reply(404, "unknown hook");
    if (body.size() > 16384) return reply(413, "hook body too large");
    MicrovmRun next;
    try {
        auto envelope = string_fields(body);
        if (envelope.size() != 2) throw std::invalid_argument("unexpected envelope fields");
        next.id = envelope.at("microvmId");
        auto payload = string_fields(envelope.at("runHookPayload"));
        next.simulation_bound = require_assignment_ && payload.count("deviceType");
        if (payload.size() != (require_assignment_ ? (next.simulation_bound ? 6u : 5u) : 2u) ||
            (next.simulation_bound && payload.at("deviceType") != "virtual-quad"))
            throw std::invalid_argument("unexpected run fields");
        next.thing = payload.at("thingId");
        next.region = payload.at("region");
        if (require_assignment_) {
            next.run_id = payload.at("runId"); next.activation_id = payload.at("activationId");
            const auto deadline = payload.at("deadline");
            if (deadline.empty() || deadline.find_first_not_of("0123456789") != std::string::npos)
                throw std::invalid_argument("invalid deadline");
            std::size_t end = 0; next.deadline = std::stoll(deadline, &end);
            if (end != deadline.size() || next.deadline <= 0 || !identifier(next.run_id, 128) ||
                !identifier(next.activation_id, 128)) throw std::invalid_argument("invalid cloud assignment");
        }
        if (!identifier(next.id, 256) || !identifier(next.thing, 128) || next.region != "eu-central-1")
            throw std::invalid_argument("invalid runtime identity or region");
    } catch (...) { return reply(400, "invalid MicroVM identity or run payload"); }
    const auto deadline_error = [&]() -> unsigned {
        if (!require_assignment_) return 0;
        const auto now = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        if (now < 0) return 400;
        if (now >= next.deadline) return 409;
        return next.deadline - now > 3000 ? 400 : 0;
    };
    if (const auto error = deadline_error()) {
        // A late or retried launch must not report a successful run hook when
        // its persisted activation has already expired. Lambda can treat the
        // failed hook as a failed start instead of accepting an idle host.
        return reply(error, error == 409 ? "activation deadline expired" : "activation deadline invalid");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (phase_ != "waiting-for-run") {
        return reply(run_.id == next.id && run_.thing == next.thing && run_.region == next.region &&
                     run_.run_id == next.run_id && run_.activation_id == next.activation_id && run_.deadline == next.deadline &&
                     run_.simulation_bound == next.simulation_bound &&
                     phase_ == "running" ? 200 : 409, "run already initialized");
    }
    try {
        if (prepare_) prepare_();
        prepared_ = true;
        if (const auto error = deadline_error()) {
            phase_ = "failed";
            return reply(error, error == 409 ? "activation deadline expired" : "activation deadline invalid");
        }
        run_ = std::move(next); phase_ = "running";
        worker_ = std::thread([this] {
            try { runner_(run_, *this); }
            catch (const std::exception& error) { stopped(safe_error(error.what())); }
            catch (...) {
                // Do not serialize arbitrary exception payloads into ingress or
                // CloudWatch; an SDK exception can include remote secrets.
                stopped("unknown runtime failure");
            }
        });
    } catch (...) { phase_ = "failed"; return reply(503, "could not start runtime"); }
    return reply(200, "runtime initialized after restoration");
}
std::string MicrovmApplication::status(bool attachment) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!prepared_) return "{\"phase\":\"" + phase_ +
        "\",\"telemetryMessages\":0,\"videoFrames\":0,\"microvmId\":\"\"}";
    Json result;
    result.WithString("buildId", TXING_AGENT_BUILD_ID).WithString("phase", phase_.c_str())
        .WithString("microvmId", run_.id.c_str()).WithString("thingId", run_.thing.c_str())
        .WithString("region", run_.region.c_str()).WithBool("attached", attached_)
        .WithBool("controlHeld", held_ || mcp_held_).WithString("stopReason", reason_.c_str())
        .WithInt64("telemetryMessages", telemetry_).WithInt64("videoFrames", video_)
        .WithInt64("attachmentDrops", outgoing_.dropped());
    if (run_.assigned()) result.WithString("conversationProvider", "live-mcp");
    if (run_.assigned() && !mcp_endpoint_.empty() && !mcp_binding_.empty()) {
        result.WithBool("mcpQualified", bool(mcp_));
        if (attachment) result.WithString("mcpBinding", mcp_binding_.c_str());
    }
    const auto now = std::chrono::steady_clock::now();
    if (run_.assigned()) {
        const bool current = phase_ == "running" && !stopping_ && assignment_fresh(now) &&
            now >= chat_.sampled && now - chat_.sampled < std::chrono::seconds(1);
        const bool connected = current && chat_.session && chat_.sideband;
        const bool grant = current && mcp_ && now < mcp_expiration_ && chat_.mcp;
        const bool ready = configured_model_ && connected && serving_ && grant &&
            !chat_.unavailable && !chat_.proof_failed && chat_.verified_at > 0;
        Json chat;
        chat.WithBool("available", ready).WithBool("connected", connected)
            .WithBool("videoConnected", connected && std::string_view(chat_.video) == "ready")
            .WithString("model", configured_model_ ? live_backend_model(*configured_model_) : "")
            .WithInt64("verifiedAt", ready ? chat_.verified_at : 0)
            .WithString("reason", ready ? "" : !configured_model_ ? "configuration" :
                !current || !serving_ ? "service" : !grant ? "mcp" : !connected ? "live" :
                chat_.mcp_failed ? "mcp_failed" : chat_.proof_failed ? "verification_failed" : "verifying");
        result.WithObject("chat", std::move(chat));
    }
    if (!run_.run_id.empty()) result.WithString("runId", run_.run_id.c_str())
        .WithString("activationId", run_.activation_id.c_str()).WithInt64("deadline", run_.deadline)
        .WithBool("assignmentVerified", assignment_fresh(now));
    if (!run_.run_id.empty() && assignment_verified_at_ != Time{} && now >= assignment_verified_at_)
        result.WithInt64("assignmentAgeMs", std::chrono::duration_cast<std::chrono::milliseconds>(now - assignment_verified_at_).count());
    Json frame; frame.WithString("codec", codec_.c_str()).WithInt64("bytes", frame_bytes_)
        .WithInt64("receiptUnixMs", receipt_);
    result.WithObject("lastVideo", std::move(frame));
    Json control; control.WithString("state", mcp_held_ ? "held" : control_state_.c_str()).WithString("error", mcp_held_ ? "" : control_error_.c_str());
    result.WithObject("control", std::move(control));
    for (const auto index : {0, 1}) {
        const auto error = safe_connection_diagnostic(errors_[index]);
        Json link; link.WithInteger("state", static_cast<int>(connections_[index])).WithString("error", error.c_str());
        result.WithObject(index ? "video" : "telemetry", std::move(link));
    }
    return json(result);
}
void MicrovmApplication::chat_status(std::optional<LiveBackend> model, const LiveChatStatus& chat, bool serving) {
    std::lock_guard lock(mutex_);
    configured_model_ = model;
    chat_ = chat;
    serving_ = serving;
}
void MicrovmApplication::mcp_endpoint(std::string endpoint) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!run_.assigned()) return;
    if (!endpoint.empty()) endpoint = microvm_https_endpoint(endpoint);
    if (endpoint != mcp_endpoint_) { mcp_.reset(); live_key_.clear(); chat_ = {}; }
    mcp_endpoint_ = std::move(endpoint);
}
bool MicrovmApplication::mcp_binding(std::string binding) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!run_.assigned()) return false;
    if (binding != mcp_binding_) { mcp_.reset(); live_key_.clear(); chat_ = {}; }
    if (mcp_ && (std::chrono::steady_clock::now() >= mcp_expiration_ ||
        std::chrono::system_clock::now().time_since_epoch() >= std::chrono::seconds(mcp_->expires_at))) {
        mcp_.reset(); live_key_.clear();
        mcp_binding_.clear();
        return false;
    }
    mcp_binding_ = std::move(binding);
    return true;
}
std::string MicrovmApplication::take_live_key() {
    std::lock_guard lock(mutex_);
    std::string key;
    key.swap(live_key_);
    return key;
}
HookReply MicrovmApplication::install_live_grant(const std::string& body) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!run_.assigned()) return reply(404, "unknown attachment endpoint");
    const auto now = std::chrono::steady_clock::now();
    if (stopping_ || phase_ != "running" || !assignment_fresh(now) || mcp_ ||
        mcp_endpoint_.empty() || mcp_binding_.empty())
        return reply(409, "grant unavailable");
    try {
        if (body.size() > 16384) return reply(413, "body too large");
        const auto fields = string_fields(body);
        const auto& token = fields.at("token");
        const auto& expiry = fields.at("expiresAt");
        if (fields.size() != 5 || !live_session::valid_api_key(fields.at("openaiApiKey")) || token.empty() || token.size() > 8000 ||
            token.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") != std::string::npos ||
            expiry.empty() || expiry.find_first_not_of("0123456789") != std::string::npos)
            return reply(400, "invalid grant");
        const auto expires = std::stoll(expiry);
        const auto wall = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        if (fields.at("endpoint") != mcp_endpoint_ || fields.at("binding") != mcp_binding_ ||
            expires <= wall || expires > run_.deadline) return reply(409, "grant mismatch");
        live_key_ = fields.at("openaiApiKey");
        mcp_ = std::make_shared<MicrovmMcp>(MicrovmMcp{mcp_endpoint_, token, mcp_binding_, expires});
        mcp_expiration_ = now + std::chrono::seconds(expires - wall);
        return reply(200, "qualified");
    } catch (const std::exception&) { return reply(400, "invalid grant"); }
}
MicrovmMcpRef MicrovmApplication::qualified_mcp() const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto now = std::chrono::steady_clock::now();
    if (!mcp_ || stopping_ || !assignment_fresh(now) || now >= mcp_expiration_ ||
        std::chrono::system_clock::now().time_since_epoch() >= std::chrono::seconds(mcp_->expires_at)) return {};
    return mcp_;
}
bool MicrovmApplication::assignment_fresh(Time now) const {
    return authorized_ && (!require_assignment_ || (assignment_verified_at_ != Time{} &&
        now >= assignment_verified_at_ && now - assignment_verified_at_ < std::chrono::seconds(15)));
}
bool MicrovmApplication::attach() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (attached_ || phase_ != "running" || !assignment_fresh(std::chrono::steady_clock::now())) return false;
    while (outgoing_.pop()) {}
    attached_ = true; control_attempted_ = false; return true;
}
bool MicrovmApplication::attached() const { std::lock_guard<std::mutex> lock(mutex_); return attached_ && assignment_fresh(std::chrono::steady_clock::now()); }
void MicrovmApplication::detach() {
    std::lock_guard<std::mutex> lock(mutex_);
    attached_ = false;
    if (allows_control_ && actions_) actions_->release();
    while (outgoing_.pop()) {}
}
void MicrovmApplication::message(Bytes bytes, bool binary) {
    if (bytes.size() > 4096) throw std::invalid_argument("attachment message exceeds 4096 bytes");
    Json response;
    bool status_requested = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!attached_) return;
        if (!assignment_fresh(std::chrono::steady_clock::now())) {
            if (allows_control_ && actions_) actions_->release();
            attached_ = false;
            while (outgoing_.pop()) {}
            return;
        }
        if (binary) {
            const bool valid = valid_mavlink2(bytes);
            if (allows_control_ && valid && actions_) actions_->client_activity();
            const bool accepted = allows_control_ && actions_ && valid && actions_->send(std::move(bytes));
            response.WithString("type", "send.result").WithBool("accepted", accepted);
        } else {
            try {
                auto command = parse(std::string(bytes.begin(), bytes.end()));
                const auto type = field(command.View(), "type");
                if (type == "ping") response.WithString("type", "pong");
                else if (type == "status") status_requested = true;
                else if (type == "activity") {
                    if (allows_control_ && actions_) actions_->client_activity();
                    response.WithString("type", "activity.queued");
                }
                else if (type == "acquire") {
                    const auto actor = field(command.View(), "actor");
                    const bool queued = allows_control_ && actions_ && !control_attempted_ && actor.size() <= 128 && actions_->acquire(actor);
                    if (queued) { control_attempted_ = true; control_state_ = "acquiring"; control_error_.clear(); }
                    response.WithString("type", "acquire.queued").WithBool("queued", queued);
                } else if (type == "release") {
                    if (allows_control_ && actions_) actions_->release();
                    response.WithString("type", "release.queued");
                } else throw std::invalid_argument("unknown attachment command");
            } catch (...) { response.WithString("type", "error").WithString("message", "invalid attachment command"); }
        }
    }
    publish(status_requested ? status() : json(response));
}
std::optional<WireMessage> MicrovmApplication::outgoing() { return outgoing_.pop(); }
void MicrovmApplication::wake_with(std::function<void()> wake) { std::lock_guard<std::mutex> lock(mutex_); wake_ = std::move(wake); }
void MicrovmApplication::stop() {
    stopping_ = true;
    if (worker_.joinable()) worker_.join();
    std::lock_guard<std::mutex> lock(mutex_);
    phase_ = "stopped"; attached_ = false;
}
void MicrovmApplication::actions(Actions* actions, bool allows_control) {
    std::lock_guard<std::mutex> lock(mutex_);
    actions_ = actions;
    allows_control_ = actions && allows_control;
}
void MicrovmApplication::authorized(bool value, Time verified_at) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (authorized_ && !value) {
        mcp_.reset(); live_key_.clear(); mcp_binding_.clear();
        if (allows_control_ && actions_) actions_->release();
        attached_ = false;
        while (outgoing_.pop()) {}
    }
    authorized_ = value;
    assignment_verified_at_ = value ? verified_at : Time{};
}

void MicrovmApplication::stopped(std::string reason) {
    std::lock_guard<std::mutex> lock(mutex_); reason_ = std::move(reason); phase_ = "stopped";
    authorized_ = false; attached_ = false; actions_ = nullptr;
    mcp_.reset(); live_key_.clear(); mcp_binding_.clear();
    while (outgoing_.pop()) {}
}
void MicrovmApplication::publish(std::string text) { publish({Bytes(text.begin(), text.end()), false}); }
void MicrovmApplication::publish(WireMessage message) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!attached_ || !assignment_fresh(std::chrono::steady_clock::now())) return;
    const auto bytes = message.bytes.size(); outgoing_.push(std::move(message), bytes);
    if (wake_) wake_();
}
void MicrovmApplication::telemetry(const Bytes& bytes) {
    { std::lock_guard<std::mutex> lock(mutex_); ++telemetry_; }
    publish({bytes, true});
}
void MicrovmApplication::video(const EncodedVideo& frame) {
    std::lock_guard<std::mutex> lock(mutex_); ++video_;
    codec_ = frame.codec; frame_bytes_ = frame.bytes.size();
    receipt_ = std::chrono::duration_cast<std::chrono::milliseconds>(frame.received.time_since_epoch()).count();
}
void MicrovmApplication::connection(Stream stream, Connection state, const std::string& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto index = stream == Stream::video ? 1 : 0;
    connections_[index] = state; errors_[index] = error;
}
void MicrovmApplication::mcp_control(bool held, const std::string& reason) {
    // Update the controller sample without granting the manual attachment.
    std::lock_guard<std::mutex> lock(mutex_);
    mcp_held_ = held;
    if (!held && !held_) {
        control_state_ = reason == "MCP turn completed" ? "observing" : "lost";
        control_error_ = control_state_ == "lost" ? "control operation failed" : "";
    }
}
void MicrovmApplication::control(bool held, const std::string& reason) {
    {
        std::lock_guard<std::mutex> lock(mutex_); held_ = held;
        control_state_ = held ? "held" : "lost";
        // Some reason text originates at the board; expose only known codes or
        // fixed local diagnostics, never arbitrary peer-supplied content.
        control_error_.clear();
        if (!held) {
            const std::vector<std::string> safe = {"control_busy", "stale_epoch", "invalid_request",
                "control error", "control unavailable", "control request send failed", "invalid lease state",
                "board control ownership changed", "unexpected control response", "telemetry stopped",
                "telemetry connection lost", "operator exception or control response overload",
                "client inactivity or lease expiry", "control request timed out", "operator released", "MAVLink send failed"};
            control_error_ = std::find(safe.begin(), safe.end(), reason) != safe.end() ? reason : "control operation failed";
        }
    }
    Json event; event.WithString("type", "control").WithBool("held", held); publish(json(event));
}

int microvm_main(int argc, char** argv) {
    std::string ca;
    bool require_assignment = false;
    unsigned hook_port = 8080, attachment_port = 8081;
    try {
        for (int index = 1; index < argc; ++index) {
            const std::string argument = argv[index];
            if (argument == "--require-assignment") { require_assignment = true; continue; }
            if (index + 1 >= argc) throw std::invalid_argument("missing MicroVM option value");
            const std::string value = argv[++index];
            if (argument == "--ca") ca = value;
            else {
                std::size_t end = 0; const auto number = std::stoul(value, &end);
                if (end != value.size() || number < 1024 || number > 65535) throw std::invalid_argument("invalid listener port");
                if (argument == "--hook-port") hook_port = number;
                else if (argument == "--attachment-port") attachment_port = number;
                else throw std::invalid_argument("unknown MicroVM option");
            }
        }
        if (ca.empty() || !std::ifstream(ca).good() || hook_port == attachment_port)
            throw std::invalid_argument("verified CA and distinct hook/attachment ports required");
    } catch (const std::exception& error) { std::cerr << "txing-agent --microvm: " << error.what() << '\n'; return 2; }
    interrupted = 0; std::signal(SIGINT, interrupt); std::signal(SIGTERM, interrupt);
    Aws::SDKOptions options;
    bool initialized = false;
    int result = 0;
    try {
        MicrovmApplication application([ca](const MicrovmRun& run, MicrovmApplication& app) { device_run(run, app, ca); },
            [&] { Aws::InitAPI(options); initialized = true; }, require_assignment);
        result = serve_microvm(application, hook_port, attachment_port, [] { return interrupted != 0; });
    } catch (const std::exception& error) { std::cerr << "MicroVM host: " << error.what() << '\n'; result = 1; }
    if (initialized) Aws::ShutdownAPI(options);
    return result;
}
}
