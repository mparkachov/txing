#include "agent/hosted_mcp.hpp"
#include "agent/json_input.hpp"
#include "agent/live_session.hpp"
#include <aws/core/utils/json/JsonSerializer.h>
#include <aws/ssm/SSMClient.h>
#include <aws/ssm/model/GetParameterRequest.h>
#include <mavlink/v2.0/common/mavlink.h>
#include <algorithm>
#include <arpa/inet.h>
#include <poll.h>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <ostream>
#include <openssl/rand.h>
#include <spawn.h>
#include <stdexcept>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

namespace txing::agent {
namespace {
using namespace std::chrono_literals;
constexpr std::uint16_t mavlink_port = 14550;
bool child_alive(pid_t pid) {
    if (pid <= 0) return false;
    siginfo_t status{};
    return waitid(P_PID, static_cast<id_t>(pid), &status, WEXITED | WNOHANG | WNOWAIT) == 0 && !status.si_pid;
}

bool autopilot_heartbeat(const Bytes& data) {
    if (!valid_mavlink2(data) || data[7] != MAVLINK_MSG_ID_HEARTBEAT || data[8] || data[9] ||
        data[5] == 0 || data[6] != MAV_COMP_ID_AUTOPILOT1) return false;
    mavlink_message_t buffer{}, message{};
    mavlink_status_t status{}, result{};
    auto framing = static_cast<std::uint8_t>(MAVLINK_FRAMING_INCOMPLETE);
    for (auto byte : data) framing = mavlink_frame_char_buffer(&buffer, &status, byte, &message, &result);
    return framing == MAVLINK_FRAMING_OK && mavlink_msg_heartbeat_get_autopilot(&message) == MAV_AUTOPILOT_ARDUPILOTMEGA;
}
}

LiveBackend parse_delegation_model(const std::string& value) {
    for (const auto model : {LiveBackend::astra, LiveBackend::luna})
        if (value == live_backend_model(model)) return model;
    throw std::invalid_argument("unsupported hosted delegation model");
}

const char* delegation_parameter(const std::string& type) {
    if (type == "virtual-quad") return "/txing/town/cloud/virtual-quad/agent/delegationModel";
    if (type == "tbot") return "/txing/town/raspi/tbot/agent/delegationModel";
    throw std::invalid_argument("unsupported hosted device type");
}

LiveBackend read_delegation_model(const std::string& device_type, const Aws::Client::ClientConfiguration& config,
                                  const std::shared_ptr<Aws::Auth::AWSCredentialsProvider>& credentials) {
    Aws::SSM::SSMClient ssm(credentials, config);
    Aws::SSM::Model::GetParameterRequest request;
    request.SetName(delegation_parameter(device_type));
    request.SetWithDecryption(false);
    const auto outcome = ssm.GetParameter(request);
    if (!outcome.IsSuccess()) throw std::runtime_error("hosted delegation model unavailable");
    const auto& parameter = outcome.GetResult().GetParameter();
    if (parameter.GetName() != request.GetName() || parameter.GetType() != Aws::SSM::Model::ParameterType::String)
        throw std::runtime_error("invalid delegation model parameter");
    return parse_delegation_model({parameter.GetValue().data(), parameter.GetValue().size()});
}

struct HostedMcp::Impl {
    Operator& downstream;
    std::string run_id;
    bool simulator;
    std::string binding;
    McpLease lease;
    std::ostream& log;
    int socket = -1;
    pid_t pid = -1;
    Time retry_at{}, listener_check{};
    int probe = -1;
    bool listening = false;

    // Spawn precedes the Python HTTP bind by several seconds. Check only
    // loopback TCP, without blocking media or sending an MCP request.
    bool listener_ready(Time now) {
        if (now < listener_check) return listening;
        if (probe < 0) {
            probe = ::socket(AF_INET, SOCK_STREAM, 0);
            sockaddr_in address{};
            address.sin_family = AF_INET;
            address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            address.sin_port = htons(8082);
            if (probe >= 0 && fcntl(probe, F_SETFD, FD_CLOEXEC) == 0 && fcntl(probe, F_SETFL, O_NONBLOCK) == 0 &&
                (::connect(probe, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 || errno == EINPROGRESS)) {
                listener_check = now + 100ms;
                return listening;
            }
            listening = false;
        } else {
            pollfd descriptor{probe, POLLOUT, 0};
            int error = 0;
            socklen_t size = sizeof(error);
            listening = ::poll(&descriptor, 1, 0) == 1 && (descriptor.revents & POLLOUT) &&
                getsockopt(probe, SOL_SOCKET, SO_ERROR, &error, &size) == 0 && error == 0;
        }
        if (probe >= 0) ::close(probe);
        probe = -1;
        listener_check = now + (listening ? 2s : 250ms);
        return listening;
    }
    std::atomic<bool> available{false};

    Impl(Operator& op, std::string run, bool simulator_bridge, std::ostream& diagnostics)
        : downstream(op), run_id(std::move(run)), simulator(simulator_bridge), log(diagnostics) {
        if (run_id.empty()) throw std::invalid_argument("MCP requires an assignment");
        const auto fd = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (fd < 0) throw std::runtime_error("hosted MCP loopback unavailable");
        sockaddr_in endpoint{};
        endpoint.sin_family = AF_INET;
        endpoint.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        endpoint.sin_port = htons(mavlink_port);
        if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 || fcntl(fd, F_SETFL, O_NONBLOCK) < 0 ||
            ::connect(fd, reinterpret_cast<const sockaddr*>(&endpoint), sizeof(endpoint)) < 0) {
            ::close(fd);
            throw std::runtime_error("hosted MCP loopback unavailable");
        }
        socket = fd;
    }

    bool start() {
        {
            // A token for this VM must not carry over to a restarted listener.
            unsigned char nonce[16];
            if (RAND_bytes(nonce, sizeof(nonce)) != 1) return false;
            constexpr char hex[] = "0123456789abcdef";
            binding = run_id + ".";
            for (auto byte : nonce) {
                binding += hex[byte >> 4];
                binding += hex[byte & 15];
            }
        }
        posix_spawnattr_t attributes;
        if (posix_spawnattr_init(&attributes) != 0) return false;
        constexpr short flags = POSIX_SPAWN_SETPGROUP
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
            | POSIX_SPAWN_CLOEXEC_DEFAULT
#endif
            ;
        const bool group_ready = posix_spawnattr_setpgroup(&attributes, 0) == 0 &&
                                 posix_spawnattr_setflags(&attributes, flags) == 0;
        posix_spawn_file_actions_t files;
        const bool files_initialized = posix_spawn_file_actions_init(&files) == 0;
        bool files_ready = files_initialized &&
            posix_spawn_file_actions_addopen(&files, STDIN_FILENO, "/dev/null", O_RDONLY, 0) == 0 &&
            posix_spawn_file_actions_addopen(&files, STDOUT_FILENO, "/dev/null", O_WRONLY, 0) == 0;
        int pair[2] = {-1, -1};
        if (simulator && files_ready) {
            files_ready = socketpair(AF_UNIX, SOCK_DGRAM, 0, pair) == 0 &&
                fcntl(pair[0], F_SETFD, FD_CLOEXEC) == 0 &&
                fcntl(pair[1], F_SETFD, FD_CLOEXEC) == 0 &&
                posix_spawn_file_actions_adddup2(&files, pair[1], 3) == 0;
        }
        if (files_ready) files_ready = posix_spawn_file_actions_adddup2(&files, STDOUT_FILENO, STDERR_FILENO) == 0;
#ifdef __linux__
        if (files_ready) files_ready = posix_spawn_file_actions_addclosefrom_np(&files, simulator ? 4 : 3) == 0;
#endif
        // A fixed environment excludes provider credentials and the runtime role.
        char path[] = "PATH=/opt/txing/live-mcp:/usr/bin:/bin";
        char python[] = "/opt/txing/live-mcp/python/bin/python3.12";
        char script[] = "/opt/txing/live-mcp/https_mcp.py";
        char option[] = "-B";
        char home[] = "PYTHONHOME=/opt/txing/live-mcp/python";
        char site[] = "PYTHONPATH=/opt/txing/live-mcp/site";
        char libs[] = "LD_LIBRARY_PATH=/opt/snapsafe:/opt/txing/live-mcp/lib";
        auto run = "TXING_MCP_RUN=" + binding;
        char bridge[] = "TXING_MCP_FD=3";
        char* http_environment[] = {path, home, site, libs, run.data(), simulator ? bridge : nullptr, nullptr};
        char* http_arguments[] = {python, option, script, nullptr};
        pid_t child = -1;
        const bool started = group_ready && files_ready &&
            posix_spawn(&child, python, &files, &attributes,
                        http_arguments, http_environment) == 0;
        if (files_initialized) posix_spawn_file_actions_destroy(&files);
        posix_spawnattr_destroy(&attributes);
        if (pair[1] >= 0) ::close(pair[1]);
        if (started && simulator) lease.start(pair[0]);
        else if (pair[0] >= 0) ::close(pair[0]);
        if (started) pid = child;
        return started;
    }
};

HostedMcp::HostedMcp(Operator& observer, std::string run, bool simulator, std::ostream& log)
    : impl_(std::make_unique<Impl>(observer, std::move(run), simulator, log)) {}
HostedMcp::~HostedMcp() { stop(); ::close(impl_->socket); }

std::string HostedMcp::binding() const {
    return available() ? impl_->binding : std::string{};
}
bool HostedMcp::available() const { return impl_->available; }
McpLease& HostedMcp::lease() { return impl_->lease; }
bool HostedMcp::tick(Time now, bool eligible) {
    auto& mcp = *impl_;
    if (!eligible) { stop(); mcp.retry_at = {}; return false; }
    if (child_alive(mcp.pid)) {
        const bool listening = mcp.listener_ready(now);
        if (mcp.available && !listening) {
            // Never install a replacement grant against the old binding.
            stop();
            mcp.retry_at = now + 5s;
            return false;
        }
        mcp.available = listening;
        return listening;
    }
    if (mcp.pid > 0) { stop(); mcp.log << "hosted-mcp connector exited\n"; mcp.retry_at = now + 5s; }
    if (now < mcp.retry_at) return false;
    const bool started = mcp.start();
    mcp.available = started && mcp.listener_ready(now);
    mcp.log << (started ? "hosted-mcp connector started\n" : "hosted-mcp connector unavailable\n");
    mcp.retry_at = now + 5s;
    return mcp.available;
}

void HostedMcp::stop() noexcept {
    auto& mcp = *impl_;
    mcp.available = mcp.listening = false;
    if (mcp.probe >= 0) ::close(mcp.probe);
    mcp.probe = -1;
    mcp.listener_check = {};
    mcp.lease.reset();
    if (mcp.pid <= 0) return;
    ::kill(-mcp.pid, SIGTERM);
    const auto deadline = std::chrono::steady_clock::now() + 500ms;
    while (child_alive(mcp.pid) && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(10ms);
    ::kill(-mcp.pid, SIGKILL);
    while (waitpid(mcp.pid, nullptr, 0) < 0 && errno == EINTR) {}
    mcp.pid = -1;
}

void HostedMcp::telemetry(const Bytes& bytes) {
    if (available() && autopilot_heartbeat(bytes)) (void)::send(impl_->socket, bytes.data(), bytes.size(), 0);
    if (available() && impl_->simulator) impl_->lease.observe(bytes);
    impl_->downstream.telemetry(bytes);
}
void HostedMcp::video(const EncodedVideo& frame) { impl_->downstream.video(frame); }
void HostedMcp::connection(Stream stream, Connection connection, const std::string& error) {
    impl_->downstream.connection(stream, connection, error);
}
void HostedMcp::mcp_control(bool held, const std::string& reason) { impl_->downstream.mcp_control(held, reason); }
void HostedMcp::control(bool held, const std::string& reason) { impl_->downstream.control(held, reason); }
}
