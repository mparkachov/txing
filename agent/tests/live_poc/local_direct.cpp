#include "agent/live_poc.hpp"
#include "agent/harness_conversation.hpp"
#include "agent/manual.hpp"
#include "live_signaling.hpp"
#include "test_local_live_io.hpp"

#include <aws/core/Aws.h>
#include <csignal>
#include <cstdlib>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace txing::agent;
using namespace std::chrono_literals;
namespace bridge = txing::test_local_live;
namespace protocol = txing::live_signaling;
using Clock = std::chrono::steady_clock;

volatile std::sig_atomic_t interrupted = 0;
void interrupt(int) { interrupted = 1; }

class LocalSignaling final : public Transport {
public:
    explicit LocalSignaling(std::filesystem::path dir) : dir_(std::move(dir)) {}
    void start(const TransportConfig&, TransportEvents events) override {
        events_ = std::move(events);
        state_ = Connection::connected;
    }
    void stop() noexcept override { state_ = Connection::stopped; }
    bool finished() const override { return state_ == Connection::stopped; }
    Connection state() const override { return state_; }
    std::string error() const override { return {}; }
    bool send(const Bytes& data, bool binary) override {
        if (binary || state_ != Connection::connected || data.size() > protocol::message_limit) return false;
        bridge::write(dir_ / bridge::request, {reinterpret_cast<const char*>(data.data()), data.size()});
        const auto expires = Clock::now() + 800ms;
        do {
            if (auto reply = bridge::read(dir_ / bridge::response, protocol::message_limit)) {
                std::filesystem::remove(dir_ / bridge::response);
                events_.data(Bytes(reply->begin(), reply->end()), false);
                return true;
            }
            std::this_thread::sleep_for(10ms);
        } while (!interrupted && Clock::now() < expires);
        state_ = Connection::failed;
        return false;
    }
private:
    std::filesystem::path dir_;
    TransportEvents events_;
    Connection state_ = Connection::stopped;
};

bool check_persistent_camera(LiveCameraChat& camera, const std::function<bool(Time)>& heartbeat) {
    const auto deadline = Clock::now() + 120s;
    std::future<HarnessAnswer> answer;
    std::uint64_t connection = 0;
    unsigned replies = 0;
    Time streaming_since{};
    try {
        while (!interrupted && Clock::now() < deadline) {
            const auto now = Clock::now();
            camera.tick(now, heartbeat(now) ? bridge::activation : "");
            const auto current = camera.streaming_connection();
            if (!connection && current) {
                connection = current;
                streaming_since = now;
            }
            if (connection && current != connection) break;
            if (answer.valid() && answer.wait_for(0s) == std::future_status::ready) {
                const auto reply = answer.get();
                if (reply.evidence.size() != 1 || reply.evidence.front().tool != "get_status") break;
                if (++replies == 2) break;
            }
            // The second question crosses the observed 30-second disconnect window.
            if (connection && !answer.valid() && now - streaming_since >= (replies ? 40s : 5s)) {
                const auto* question = replies ? "Describe the color and shape of the object in front of the quad now."
                                               : "What does the quad see right now?";
                answer = std::async(std::launch::async, [&camera, question, now] {
                    return camera.turn(question, bridge::activation, now + 20s, [] { return true; });
                });
            }
            std::this_thread::sleep_for(20ms);
        }
    } catch (const std::exception&) {
        camera.stop("local_camera_check_failed");
        return false;
    }
    camera.stop(interrupted ? "operator_exit" : "local_camera_check_finished");
    return replies == 2;
}

int run(const std::filesystem::path& dir, std::string landmark, bool persistent, std::string key, std::string tunnel) {
    if (!std::filesystem::is_directory(dir) || std::filesystem::exists(dir / bridge::request) ||
        std::filesystem::exists(dir / bridge::response))
        throw std::runtime_error("use the shared directory of a fresh local simulator");
    const std::uint16_t telemetry_port = persistent ? 14550 : 14560;
    ManualOperator udp(ManualOptions{0, telemetry_port, false}, std::cerr);
    LiveDirectConfig direct{{}, [dir] { return std::make_unique<LocalSignaling>(dir); }};
    auto previous = bridge::read(dir / bridge::heartbeat, 64);
    Time last_heartbeat{};
    const auto heartbeat = [&](Time now) {
        if (auto packet = bridge::read(dir / bridge::heartbeat, 64); packet && packet != previous) {
            const Bytes frame(packet->begin(), packet->end());
            if (!valid_mavlink2(frame) || frame[5] != 1 || frame[6] != 1 || frame[7] != 0 || frame[8] != 0 || frame[9] != 0)
                throw std::runtime_error("invalid local simulator heartbeat");
            udp.telemetry(frame);
            previous = std::move(packet);
            last_heartbeat = now;
        }
        return last_heartbeat != Time{} && now - last_heartbeat < 2s;
    };
    if (persistent) {
        LiveCameraChat camera(std::move(direct), std::move(key), std::move(tunnel), std::cerr);
        const auto passed = check_persistent_camera(camera, heartbeat);
        const auto status = udp.status();
        std::cerr << "local-persistent-camera outcome=" << (passed && !status.dropped ? "pass" : "failed")
                  << " heartbeats=" << status.telemetry << " udpDropped=" << status.dropped << '\n';
        return passed && !status.dropped ? 0 : 1;
    }
    const auto mode = landmark.empty() ? LiveMode::camera_withheld : LiveMode::video;
    LivePoc live(LiveBackend::luna, std::move(key), std::move(tunnel), Clock::now(), std::cerr,
                 mode, std::move(landmark), std::move(direct));
    try {
        while (!interrupted) {
            const auto now = Clock::now();
            if (!live.tick(now, heartbeat(now), bridge::activation)) break;
            std::this_thread::sleep_for(20ms);
        }
    } catch (const std::exception&) {
        live.stop("local_simulator_telemetry_failed");
        return 1;
    }
    if (interrupted) live.stop("operator_exit");
    const auto status = udp.status();
    std::cerr << "local-simulator heartbeats=" << status.telemetry << " udpDropped=" << status.dropped << '\n';
    return live.passed() && !status.dropped ? 0 : 1;
}
}

int main(int argc, char** argv) {
    const auto* key = std::getenv("OPENAI_API_KEY");
    const auto* tunnel = std::getenv("TXING_MCP_TUNNEL_ID");
    if (argc != 3 || !key || !*key || !tunnel || !live_poc::valid_tunnel_id(tunnel)) {
        std::cerr << "Use OPENAI_API_KEY and TXING_MCP_TUNNEL_ID with DIR and a landmark, --withhold-camera, or --persistent-camera\n";
        return 2;
    }
    const std::string mode = argv[2];
    const bool persistent = mode == "--persistent-camera";
    const std::string landmark = mode == "--withhold-camera" ? "" : mode;
    if (!persistent && mode != "--withhold-camera" && !live_poc::valid_landmark(landmark)) {
        std::cerr << "Use a locally verified landmark phrase\n";
        return 2;
    }
    unsetenv("DEBUG_LOG_SDP");
    std::signal(SIGINT, interrupt);
    std::signal(SIGTERM, interrupt);
    Aws::SDKOptions sdk;
    Aws::InitAPI(sdk);
    int result = 1;
    try { result = run(argv[1], landmark, persistent, key, tunnel); }
    catch (const std::exception&) { std::cerr << "Local simulator test transport failed\n"; }
    Aws::ShutdownAPI(sdk);
    return result;
}
