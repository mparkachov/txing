#include "agent/aws.hpp"
#include "agent/kvs.hpp"
#include "agent/manual.hpp"
#include "agent/microvm.hpp"
#include "agent/attach.hpp"
#include "agent/harness_provider.hpp"
#include "agent/local_conversation.hpp"
#include "agent/discovery.hpp"
#include "agent/live_poc.hpp"
#include <aws/core/Aws.h>
#include <aws/core/auth/AWSCredentialsProviderChain.h>
#include <aws/core/client/DefaultRetryStrategy.h>
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <openssl/rand.h>

namespace {
volatile std::sig_atomic_t interrupted = 0;
void interrupt(int) { interrupted = 1; }
int synthetic_harness(int argc, char** argv) {
    std::string ca;
    bool configured_model = false;
    if (const auto* value = std::getenv("TXING_AGENT_CA_PATH")) ca = value;
    for (int i = 2; i < argc; ++i) {
        const std::string argument(argv[i]);
        if (argument == "--ca" && i + 1 < argc) ca = argv[++i];
        else if (argument == "--configured-model") configured_model = true;
        else { std::cerr << "Use --harness-synthetic [--ca <verified-pem>] [--configured-model]\n"; return 2; }
    }
    if (ca.empty() || !std::ifstream(ca).good()) { std::cerr << "Readable verified CA PEM required.\n"; return 2; }
    Aws::SDKOptions options; Aws::InitAPI(options);
    int result = 0;
    txing::agent::SyntheticDiagnostic diagnostic;
    try {
        unsigned char random[24];
        if (RAND_bytes(random, sizeof(random)) != 1) throw std::runtime_error("session randomness unavailable");
        constexpr char hex[] = "0123456789abcdef";
        std::string session;
        for (auto byte : random) { session.push_back(hex[byte >> 4]); session.push_back(hex[byte & 15]); }
        auto credentials = Aws::MakeShared<Aws::Auth::DefaultAWSCredentialsProviderChain>("harness-synthetic");
        const auto started = std::chrono::steady_clock::now();
        const auto config = txing::agent::read_harness_config("eu-central-1", ca, credentials);
        const auto model = configured_model ? txing::agent::read_harness_settings("eu-central-1", ca, credentials).model : std::string{};
        const auto response = txing::agent::invoke_synthetic_harness(config, session, "eu-central-1", ca, credentials,
                                                                      started + std::chrono::seconds(60), &diagnostic, model);
        if (response.stop_reason != "end_turn") throw std::runtime_error("synthetic continuation incomplete");
        std::cout << "Synthetic harness handoff completed. Session=" << session << " elapsedMs="
                  << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count() << '\n';
    } catch (const std::exception&) {
        std::cerr << "Synthetic harness check failed: " << txing::agent::synthetic_failure_reason(diagnostic) << '\n'; result = 1;
    }
    Aws::ShutdownAPI(options); return result;
}
}
int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--harness-synthetic") return synthetic_harness(argc, argv);
    if (argc > 1 && std::string(argv[1]) == "--microvm")
        return txing::agent::microvm_main(argc - 1, argv + 1);
    if (argc > 1 && std::string(argv[1]) == "--attach")
        return txing::agent::attach_main(argc - 1, argv + 1);
    std::string thing, region, ca;
    txing::agent::ManualOptions manual;
    bool has_port = false, local_chat = false, live_chat = false, selected_live_model = false, withhold_camera = false;
    bool chat_direct_media = false;
    std::optional<bool> direct_media;
    bool interrupt_signaling = false;
    std::optional<txing::agent::LiveMode> live_mode;
    std::optional<std::string> landmark;
    auto live_backend = txing::agent::LiveBackend::luna;
    if (const auto* value = std::getenv("TXING_AGENT_CA_PATH")) ca = value;
    try {
        for (int i = 1; i < argc; ++i) {
            const std::string argument = argv[i];
            if (argument == "--help") {
                std::cout << "txing-agent <thing-id> [udp-port] [--control] [--qgc-port <port>] [--region <region>] [--ca <verified-pem>]\n"
                             "UDP listener 127.0.0.1:14551; QGroundControl endpoint 127.0.0.1:14550.\n"
                             "Foreground observation by default; --control attempts a free lease once.\n"
                             "--local-chat enables local Office signaling on 127.0.0.1:8765.\n"
                             "--local-chat --chat-provider live-luna enables read-only GPT-Live chat for a virtual quad.\n"
                             "--chat-media direct gives Live/Luna chat the simulator's direct camera.\n"
                             "--live-poc telemetry|video [--live-poc-model luna|astra] runs a read-only virtual-quad check.\n"
                             "Video accepts --live-poc-media relay|direct. Relay is the default.\n"
                             "--live-poc-interrupt-signaling drops the direct signaling peer at delegation for qualification.\n"
                             "Video requires --live-poc-landmark <locally verified phrase> or --live-poc-withhold-camera.\n"
                             "Ctrl-C releases and closes both sessions.\n"
                             "txing-agent --attach <thing-id> [udp-port] [--control] [--qgc-port <port>] [--ca <verified-pem>]\n"
                             "txing-agent --harness-synthetic [--ca <verified-pem>]\n"
                             "txing-agent --microvm --ca <verified-pem> [--hook-port 8080] [--attachment-port 8081]\n";
                return 0;
            }
            if (argument == "--control") manual.control = true;
            else if (argument == "--local-chat") local_chat = true;
            else if (argument == "--chat-provider" && i + 1 < argc) {
                if (live_chat || std::string(argv[++i]) != "live-luna")
                    throw std::invalid_argument("--chat-provider accepts live-luna once");
                live_chat = true;
            } else if (argument == "--chat-media" && i + 1 < argc) {
                if (chat_direct_media || std::string(argv[++i]) != "direct")
                    throw std::invalid_argument("--chat-media accepts direct once");
                chat_direct_media = true;
            }
            else if (argument == "--live-poc" && i + 1 < argc) {
                const std::string mode(argv[++i]);
                if (live_mode || (mode != "telemetry" && mode != "video"))
                    throw std::invalid_argument("--live-poc accepts telemetry or video once");
                live_mode = mode == "video" ? txing::agent::LiveMode::video : txing::agent::LiveMode::telemetry;
            } else if (argument == "--live-poc-media" && i + 1 < argc) {
                const std::string media(argv[++i]);
                if (direct_media || (media != "relay" && media != "direct"))
                    throw std::invalid_argument("--live-poc-media accepts relay or direct once");
                direct_media = media == "direct";
            } else if (argument == "--live-poc-interrupt-signaling") {
                if (interrupt_signaling) throw std::invalid_argument("--live-poc-interrupt-signaling may be used once");
                interrupt_signaling = true;
            } else if (argument == "--live-poc-landmark" && i + 1 < argc) {
                if (landmark) throw std::invalid_argument("--live-poc-landmark accepts one short phrase");
                landmark = argv[++i];
                if (!txing::agent::live_poc::valid_landmark(*landmark))
                    throw std::invalid_argument("--live-poc-landmark requires a short phrase with at least two words");
            } else if (argument == "--live-poc-withhold-camera") {
                if (withhold_camera) throw std::invalid_argument("--live-poc-withhold-camera may be used once");
                withhold_camera = true;
            } else if (argument == "--live-poc-model" && i + 1 < argc) {
                const std::string model(argv[++i]);
                if (selected_live_model || (model != "luna" && model != "astra"))
                    throw std::invalid_argument("--live-poc-model accepts luna or astra once");
                selected_live_model = true;
                live_backend = model == "astra" ? txing::agent::LiveBackend::astra : txing::agent::LiveBackend::luna;
            } else if (argument == "--qgc-port" && i + 1 < argc) manual.qgc = txing::agent::udp_port(argv[++i]);
            else if ((argument == "--region" || argument == "--ca") && i + 1 < argc) {
                (argument == "--region" ? region : ca) = argv[++i];
            } else if (thing.empty() && !argument.empty() && argument[0] != '-') thing = argument;
            else if (!thing.empty() && !has_port && !argument.empty() &&
                     (argument[0] != '-' || (argument.size() > 1 && argument[1] >= '0' && argument[1] <= '9'))) {
                manual.listener = txing::agent::udp_port(argument); has_port = true;
            }
            else { std::cerr << "invalid argument: " << argument << '\n'; return 2; }
        }
    } catch (const std::invalid_argument& error) { std::cerr << error.what() << '\n'; return 2; }
    if (live_chat && (!local_chat || manual.control)) {
        std::cerr << "--chat-provider live-luna requires read-only --local-chat\n"; return 2;
    }
    if (chat_direct_media && !live_chat) {
        std::cerr << "--chat-media direct requires --local-chat --chat-provider live-luna\n"; return 2;
    }
    if ((live_mode && (manual.control || local_chat)) || (selected_live_model && !live_mode)) {
        std::cerr << "Live probes require foreground --live-poc without --control or --local-chat\n"; return 2;
    }
    const bool live_camera = live_mode == txing::agent::LiveMode::video;
    if (direct_media && !live_camera) {
        std::cerr << "--live-poc-media requires --live-poc video\n"; return 2;
    }
    if (interrupt_signaling && (!direct_media.value_or(false) || withhold_camera)) {
        std::cerr << "--live-poc-interrupt-signaling requires direct video with a landmark\n"; return 2;
    }
    if (live_camera ? withhold_camera == landmark.has_value() : withhold_camera || landmark.has_value()) {
        std::cerr << "--live-poc video requires either --live-poc-landmark or --live-poc-withhold-camera\n"; return 2;
    }
    if (withhold_camera) live_mode = txing::agent::LiveMode::camera_withheld;
    std::string openai_key, tunnel_id;
    if (live_mode || live_chat) {
        if (const auto* key = std::getenv("OPENAI_API_KEY")) openai_key = key;
        if (const auto* id = std::getenv("TXING_MCP_TUNNEL_ID")) tunnel_id = id;
        if (!txing::agent::live_poc::valid_api_key(openai_key) ||
            !txing::agent::live_poc::valid_tunnel_id(tunnel_id)) {
            std::cerr << (live_chat ? "Live chat requires" : "Live probes require")
                      << " OPENAI_API_KEY and TXING_MCP_TUNNEL_ID in the environment\n";
            return 2;
        }
        unsetenv("DEBUG_LOG_SDP");
    }
    if (thing.empty() || ca.empty() || !std::ifstream(ca).good()) {
        std::cerr << "Thing ID and readable verified CA PEM required; use just agent::run <thing-id>\n"; return 2;
    }
    // Bind before credentials/API work so an occupied or invalid local port
    // fails immediately without opening device sessions.
    std::unique_ptr<txing::agent::ManualOperator> observer;
    try { observer = std::make_unique<txing::agent::ManualOperator>(manual, std::cerr); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 2; }
    std::signal(SIGINT, interrupt); std::signal(SIGTERM, interrupt);
    Aws::SDKOptions options;
    Aws::InitAPI(options);
    int result = 0;
    try {
        auto credentials = Aws::MakeShared<Aws::Auth::DefaultAWSCredentialsProviderChain>("txing-agent");
        Aws::Client::ClientConfiguration config;
        if (!region.empty()) config.region = region.c_str();
        config.caFile = ca.c_str(); config.connectTimeoutMs = 2000; config.requestTimeoutMs = 2000;
        config.retryStrategy = Aws::MakeShared<Aws::Client::DefaultRetryStrategy>("txing-agent", 0);
        txing::agent::AwsDevice device(credentials, config);
        const auto registered_type = device.agent_device_type(thing);
        if (registered_type.empty()) throw std::runtime_error("Thing does not declare a supported agent profile");
        if ((live_mode || live_chat) && registered_type != "virtual-quad")
            throw std::runtime_error(live_chat ? "Live chat requires a registered virtual quad" : "Live probes require a registered virtual quad");
        auto profile = txing::agent::profile(registered_type, thing, config.region.c_str(), ca);
        if (live_mode || live_chat) profile.allows_control = false;
        if (live_chat) profile.observe_video = false;
        const auto make_transport = [credentials] { return txing::agent::make_kvs_transport(credentials); };
        std::optional<txing::agent::LiveDirectConfig> direct;
        if (direct_media.value_or(false) || chat_direct_media) {
            profile.observe_video = false;
            auto signaling = profile.telemetry;
            signaling.channel = thing + "-live-signaling";
            direct.emplace(txing::agent::LiveDirectConfig{std::move(signaling), make_transport, interrupt_signaling});
        }
        if (manual.control && !profile.allows_control)
            throw std::runtime_error("the registered device profile supports observation only");
        std::cerr << "observing Thing=" << thing << " registeredType=" << registered_type
                  << " region=" << config.region << '\n';
        txing::agent::KvsRuntime sdk;
        txing::agent::LifecyclePoller lifecycle([&, simulator = std::string{}]() mutable {
            if (device.agent_device_type(thing) != registered_type) return txing::agent::Lifecycle{false, 4};
            if (registered_type == "virtual-quad")
                return txing::agent::observing_simulation(device.projection(thing, registered_type), simulator);
            return device.lifecycle(thing);
        });
        std::unique_ptr<txing::agent::LivePoc> live;
        const auto started = std::chrono::steady_clock::now();
        if (live_mode) live = std::make_unique<txing::agent::LivePoc>(live_backend, std::move(openai_key),
            std::move(tunnel_id), started, std::cerr, *live_mode, landmark.value_or(std::string{}), std::move(direct));
        std::unique_ptr<txing::agent::LiveCameraChat> live_camera_chat;
        if (chat_direct_media) live_camera_chat = std::make_unique<txing::agent::LiveCameraChat>(
            std::move(*direct), std::move(openai_key), std::move(tunnel_id), std::cerr);
        txing::agent::Session::VideoObserver live_video;
        if (live_camera) live_video = [&live](txing::agent::EncodedVideo frame) { live->observe_video(std::move(frame)); };
        txing::agent::Session session(std::move(profile), make_transport, *observer, started, std::move(live_video));
        std::shared_ptr<txing::agent::ConversationMaster> conversation;
        std::shared_ptr<txing::agent::LocalConversationSignaling> local_signaling;
        if (local_chat) {
            txing::agent::ConversationMaster::Harness harness{&session, {}, {}, {}, {}, chat_direct_media};
            txing::agent::ConversationMaster::ParameterGrant parameter_grants;
            if (live_camera_chat) {
                harness.local_turn = [&lifecycle, &live_camera_chat]
                        (const std::string& question, txing::agent::Time deadline, const txing::agent::ConversationMaster::Verify& fresh) {
                    const auto state = lifecycle.latest();
                    if (!state || state->first.redcon != 1 || state->first.simulation_activation.empty() || !fresh())
                        throw std::runtime_error("stale or unavailable current evidence");
                    const auto activation = state->first.simulation_activation;
                    const auto camera_ready = [&] {
                        const auto current = lifecycle.latest();
                        return fresh() && current && current->first.redcon == 1 && current->first.simulation_activation == activation;
                    };
                    return live_camera_chat->turn(question, activation, deadline, camera_ready);
                };
            } else if (live_chat) {
                harness.local_turn = [key = std::move(openai_key), tunnel = std::move(tunnel_id)]
                        (const std::string& question, txing::agent::Time deadline, const txing::agent::ConversationMaster::Verify& fresh) {
                    return txing::agent::run_live_chat_turn(question, key, tunnel, deadline, fresh, std::cerr);
                };
            } else {
                const auto configured = txing::agent::read_harness_config(config.region.c_str(), ca, credentials);
                if (!configured.privacy_confirmed) throw std::runtime_error("local chat requires confirmed harness privacy");
                harness.arn = configured.arn;
                harness.settings = txing::agent::read_harness_settings(config.region.c_str(), ca, credentials);
                parameter_grants = {
                    [&session] { return session.enable_parameter_queries(); },
                    [&session](std::uint64_t grant) { session.disable_parameter_queries(grant); },
                    [&session](std::uint64_t grant) { return session.parameter_query_status(grant); }};
            }
            unsigned char random[24];
            if (RAND_bytes(random, sizeof(random)) != 1) throw std::runtime_error("local run randomness unavailable");
            constexpr char hex[] = "0123456789abcdef";
            std::string run;
            for (auto byte : random) { run.push_back(hex[byte >> 4]); run.push_back(hex[byte & 15]); }
            const auto run_started = std::chrono::steady_clock::now();
            const auto run_deadline = run_started + std::chrono::minutes(50);
            const auto deadline_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch() + std::chrono::minutes(50)).count();
            local_signaling = std::make_shared<txing::agent::LocalConversationSignaling>(8765, thing, run, deadline_ms,
                [&](const std::string& viewer, const std::string& type, const std::string& payload) {
                    if (auto active = std::atomic_load(&conversation)) active->local_signal(viewer, type, payload);
                });
            const std::weak_ptr<txing::agent::LocalConversationSignaling> weak_signaling = local_signaling;
            const auto authorized = [&, run_deadline] {
                const auto now = std::chrono::steady_clock::now();
                const auto state = lifecycle.latest();
                return !interrupted && now < run_deadline && state && now >= state->second &&
                       now - state->second < std::chrono::seconds(15) && state->first.born &&
                       state->first.redcon <= 2 && now < state->first.expires_at;
            };
            auto local = std::make_shared<txing::agent::ConversationMaster>(
                txing::agent::TransportConfig{thing + "-local", config.region.c_str(), txing::agent::conversation_channel_label,
                                              ca, txing::agent::Media::data, txing::agent::Role::master},
                thing, run, credentials, authorized, authorized,
                [region = std::string(config.region.c_str()), ca, credentials] {
                    return txing::agent::office_conversation_authenticator(region, ca, credentials);
                }, std::move(parameter_grants), std::move(harness),
                [weak_signaling](const std::string& viewer, const std::string& type, const std::string& payload) {
                    if (auto active = weak_signaling.lock()) active->send(viewer, type, payload);
                });
            std::atomic_store(&conversation, std::move(local));
            std::cerr << "local Office chat signaling listening on 127.0.0.1:8765"
                      << (live_chat ? " provider=live-luna" : "") << (chat_direct_media ? " media=direct" : "") << '\n';
        }
        auto report_at = std::chrono::steady_clock::now();
        std::optional<std::uint64_t> live_generation;
        std::string last_error;
        while (!interrupted) {
            const auto now = std::chrono::steady_clock::now();
            const auto state = lifecycle.latest();
            if (state) session.verified(state->first, state->second);
            const auto error = lifecycle.error();
            if (error != last_error) { if (!error.empty()) std::cerr << error << '\n'; last_error = error; }
            observer->poll(session, now);
            if (!session.tick(now)) break;
            if (live_camera_chat) {
                const auto media_now = std::chrono::steady_clock::now();
                const bool video_available = state && media_now >= state->second &&
                    media_now - state->second < std::chrono::seconds(15) && state->first.born &&
                    state->first.redcon == 1 && media_now < state->first.expires_at;
                live_camera_chat->tick(media_now, video_available ? state->first.simulation_activation : std::string{});
            }
            if (live) {
                auto live_now = std::chrono::steady_clock::now();
                auto identity = session.discovery().identity(live_now);
                if (identity.heartbeat_received > live_now) {
                    live_now = std::chrono::steady_clock::now();
                    identity = session.discovery().identity(live_now);
                }
                const auto ready = identity.available && live_now - identity.heartbeat_received < std::chrono::milliseconds(2500) &&
                    state && live_now >= state->second && live_now - state->second < std::chrono::seconds(15) &&
                    state->first.born && state->first.redcon <= (direct_media.value_or(false) ? 1 : 2) && live_now < state->first.expires_at;
                if (ready && !live_generation) live_generation = identity.identity_generation;
                const auto activation = state ? state->first.simulation_activation : std::string{};
                if (!live->tick(live_now, ready && live_generation == identity.identity_generation, activation)) break;
            }
            if (now >= report_at) {
                const auto status = observer->status();
                std::cerr << "observations telemetry=" << status.telemetry << " video=" << status.video
                          << " videoDropped=" << session.video_dropped() << " udpDatagrams=" << status.datagrams
                          << " udpRejected=" << status.rejected
                          << " udpDropped=" << status.dropped << " control=" << status.held << '\n';
                report_at = now + std::chrono::seconds(5);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(live ? 10 : 20));
        }
        if (live) {
            live->stop(interrupted ? "operator_exit" : "simulator_lifecycle_ended");
            if (!live->passed()) result = 1;
        }
        if (live_camera_chat) live_camera_chat->stop(interrupted ? "operator_exit" : "simulator_lifecycle_ended");
        std::atomic_store(&conversation, std::shared_ptr<txing::agent::ConversationMaster>{});
        local_signaling.reset();
        session.shutdown(interrupted ? "process signal" : "lifecycle shutdown");
        std::cerr << "agent stopped: " << session.stop_reason() << '\n';
        if (session.stop_reason() == "lifecycle unverified for 15 seconds") result = 1;
    } catch (const std::exception& e) { std::cerr << "txing-agent: " << e.what() << '\n'; result = 1; }
    Aws::ShutdownAPI(options);
    return result;
}
