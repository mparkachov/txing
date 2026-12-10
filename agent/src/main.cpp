#include "agent/aws.hpp"
#include "agent/kvs.hpp"
#include "agent/manual.hpp"
#include "agent/microvm.hpp"
#include "agent/attach.hpp"
#include "agent/harness_provider.hpp"
#include "agent/local_conversation.hpp"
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
    bool has_port = false, local_chat = false;
    if (const auto* value = std::getenv("TXING_AGENT_CA_PATH")) ca = value;
    try {
        for (int i = 1; i < argc; ++i) {
            const std::string argument = argv[i];
            if (argument == "--help") {
                std::cout << "txing-agent <thing-id> [udp-port] [--control] [--qgc-port <port>] [--region <region>] [--ca <verified-pem>]\n"
                             "UDP listener 127.0.0.1:14551; QGroundControl endpoint 127.0.0.1:14550.\n"
                             "Foreground observation by default; --control attempts a free lease once.\n"
                             "--local-chat enables local Office signaling on 127.0.0.1:8765.\n"
                             "Ctrl-C releases and closes both sessions.\n"
                             "txing-agent --attach <thing-id> [udp-port] [--control] [--qgc-port <port>] [--ca <verified-pem>]\n"
                             "txing-agent --harness-synthetic [--ca <verified-pem>]\n"
                             "txing-agent --microvm --ca <verified-pem> [--hook-port 8080] [--attachment-port 8081]\n";
                return 0;
            }
            if (argument == "--control") manual.control = true;
            else if (argument == "--local-chat") local_chat = true;
            else if (argument == "--qgc-port" && i + 1 < argc) manual.qgc = txing::agent::udp_port(argv[++i]);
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
        auto profile = txing::agent::profile(registered_type, thing, config.region.c_str(), ca);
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
        txing::agent::Session session(std::move(profile), [credentials] {
            return txing::agent::make_kvs_transport(credentials);
        }, *observer, std::chrono::steady_clock::now());
        std::shared_ptr<txing::agent::ConversationMaster> conversation;
        std::shared_ptr<txing::agent::LocalConversationSignaling> local_signaling;
        if (local_chat) {
            const auto configured = txing::agent::read_harness_config(config.region.c_str(), ca, credentials);
            if (!configured.privacy_confirmed) throw std::runtime_error("local chat requires confirmed harness privacy");
            const auto settings = txing::agent::read_harness_settings(config.region.c_str(), ca, credentials);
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
                }, txing::agent::ConversationMaster::ParameterGrant{
                    [&session] { return session.enable_parameter_queries(); },
                    [&session](std::uint64_t grant) { session.disable_parameter_queries(grant); },
                    [&session](std::uint64_t grant) { return session.parameter_query_status(grant); }},
                txing::agent::ConversationMaster::Harness{&session, configured.arn, {}, settings},
                [weak_signaling](const std::string& viewer, const std::string& type, const std::string& payload) {
                    if (auto active = weak_signaling.lock()) active->send(viewer, type, payload);
                });
            std::atomic_store(&conversation, std::move(local));
            std::cerr << "local Office chat signaling listening on 127.0.0.1:8765\n";
        }
        auto report_at = std::chrono::steady_clock::now();
        std::string last_error;
        while (!interrupted) {
            const auto now = std::chrono::steady_clock::now();
            if (const auto state = lifecycle.latest()) session.verified(state->first, state->second);
            const auto error = lifecycle.error();
            if (error != last_error) { if (!error.empty()) std::cerr << error << '\n'; last_error = error; }
            observer->poll(session, now);
            if (!session.tick(now)) break;
            if (now >= report_at) {
                const auto status = observer->status();
                std::cerr << "observations telemetry=" << status.telemetry << " video=" << status.video
                          << " videoDropped=" << session.video_dropped() << " udpDatagrams=" << status.datagrams
                          << " udpRejected=" << status.rejected
                          << " udpDropped=" << status.dropped << " control=" << status.held << '\n';
                report_at = now + std::chrono::seconds(5);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        std::atomic_store(&conversation, std::shared_ptr<txing::agent::ConversationMaster>{});
        local_signaling.reset();
        session.shutdown(interrupted ? "process signal" : "lifecycle shutdown");
        std::cerr << "agent stopped: " << session.stop_reason() << '\n';
        if (session.stop_reason() == "lifecycle unverified for 15 seconds") result = 1;
    } catch (const std::exception& e) { std::cerr << "txing-agent: " << e.what() << '\n'; result = 1; }
    Aws::ShutdownAPI(options);
    return result;
}
