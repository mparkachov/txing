#include "kvs_master/kvs_session.hpp"

#include "kvs_master/board_mavlink_bridge.hpp"
#include "kvs_master/board_video_bridge.hpp"
#include "kvs_master/markers.hpp"
#include "kvs_master/mavlink_diagnostics.hpp"
#include "kvs_master/peer_negotiation.hpp"
#include "kvs_master/serialized_data_channel.hpp"
#include "kvs_master/video_peer_queue.hpp"

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cinttypes>
#include <chrono>
#include <cctype>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

extern "C" {
#include <com/amazonaws/kinesis/video/common/Include.h>
#include <com/amazonaws/kinesis/video/webrtcclient/Include.h>
}

namespace txing::board::kvs_master {
namespace {

#ifndef TXING_KVS_SYSTEM_CA_CERT_PATH
#define TXING_KVS_SYSTEM_CA_CERT_PATH "/etc/ssl/certs/Starfield_Services_Root_Certificate_Authority_-_G2.pem"
#endif

constexpr UINT32 kMaxConcurrentStreamingSessions = 10;
constexpr std::size_t kMaxPendingLocalIceCandidates = 32;
constexpr UINT64 kCleanupWaitPeriod100ns = 5 * HUNDREDS_OF_NANOS_IN_A_SECOND;
constexpr UINT64 kPendingMessageCleanupDuration100ns = 20 * HUNDREDS_OF_NANOS_IN_A_SECOND;
constexpr DOUBLE kVideoRollingBufferDurationSec = 3.0;
constexpr CHAR kControlPlaneUriEnvVar[] = "CONTROL_PLANE_URI";
constexpr CHAR kIceTransportPolicyEnvVar[] = "KVS_ICE_TRANSPORT_POLICY";
constexpr CHAR kVideoStreamId[] = "txingBoardVideo";
constexpr CHAR kVideoTrackId[] = "txingBoardVideoTrack";
constexpr CHAR kDefaultMcpDataChannelLabel[] = "txing.mcp.v1";
constexpr CHAR kDefaultMavlinkDataChannelLabel[] = "txing.mavlink.v1";
constexpr char kSystemCaCertPath[] = TXING_KVS_SYSTEM_CA_CERT_PATH;
constexpr char kSystemCaCertPathEnvVar[] = "TXING_KVS_SYSTEM_CA_CERT_PATH";
constexpr std::size_t kCandidateAddressTokenIndex = 4;
constexpr int kMcpIpcResponseTimeoutMs = 7000;

std::optional<std::string> ExtractJsonStringField(std::string_view json, std::string_view key) {
    const std::string quoted_key = std::string("\"") + std::string(key) + "\"";
    const std::size_t key_position = json.find(quoted_key);
    if (key_position == std::string_view::npos) {
        return std::nullopt;
    }

    std::size_t cursor = json.find(':', key_position + quoted_key.size());
    if (cursor == std::string_view::npos) {
        return std::nullopt;
    }

    ++cursor;
    while (cursor < json.size() && std::isspace(static_cast<unsigned char>(json[cursor])) != 0) {
        ++cursor;
    }
    if (cursor >= json.size() || json[cursor] != '"') {
        return std::nullopt;
    }

    ++cursor;
    std::string value;
    bool escaping = false;
    for (; cursor < json.size(); ++cursor) {
        const char ch = json[cursor];
        if (escaping) {
            value.push_back(ch);
            escaping = false;
            continue;
        }
        if (ch == '\\') {
            escaping = true;
            continue;
        }
        if (ch == '"') {
            return value;
        }
        value.push_back(ch);
    }

    return std::nullopt;
}

bool HasJsonField(std::string_view json, std::string_view key) {
    const std::string quoted_key = std::string("\"") + std::string(key) + "\"";
    const std::size_t key_position = json.find(quoted_key);
    if (key_position == std::string_view::npos) {
        return false;
    }

    std::size_t cursor = json.find(':', key_position + quoted_key.size());
    if (cursor == std::string_view::npos) {
        return false;
    }

    ++cursor;
    while (cursor < json.size() && std::isspace(static_cast<unsigned char>(json[cursor])) != 0) {
        ++cursor;
    }
    return cursor < json.size();
}

std::optional<std::string> ExtractJsonRawField(std::string_view json, std::string_view key) {
    const std::string quoted_key = std::string("\"") + std::string(key) + "\"";
    const std::size_t key_position = json.find(quoted_key);
    if (key_position == std::string_view::npos) {
        return std::nullopt;
    }

    std::size_t cursor = json.find(':', key_position + quoted_key.size());
    if (cursor == std::string_view::npos) {
        return std::nullopt;
    }

    ++cursor;
    while (cursor < json.size() && std::isspace(static_cast<unsigned char>(json[cursor])) != 0) {
        ++cursor;
    }
    if (cursor >= json.size()) {
        return std::nullopt;
    }

    if (json[cursor] == '"') {
        const std::size_t start = cursor;
        bool escaping = false;
        for (++cursor; cursor < json.size(); ++cursor) {
            const char ch = json[cursor];
            if (escaping) {
                escaping = false;
                continue;
            }
            if (ch == '\\') {
                escaping = true;
                continue;
            }
            if (ch == '"') {
                return std::string(json.substr(start, cursor - start + 1));
            }
        }
        return std::nullopt;
    }

    const std::size_t start = cursor;
    while (cursor < json.size() && json[cursor] != ',' && json[cursor] != '}' &&
           std::isspace(static_cast<unsigned char>(json[cursor])) == 0) {
        ++cursor;
    }
    if (cursor == start) {
        return std::nullopt;
    }
    return std::string(json.substr(start, cursor - start));
}

std::string EscapeJsonString(std::string_view value) {
    std::string escaped;
    escaped.reserve(value.size() + 8);
    for (const char ch : value) {
        switch (ch) {
            case '\\':
                escaped += "\\\\";
                break;
            case '"':
                escaped += "\\\"";
                break;
            case '\n':
                escaped += "\\n";
                break;
            case '\r':
                escaped += "\\r";
                break;
            case '\t':
                escaped += "\\t";
                break;
            default:
                escaped.push_back(ch);
                break;
        }
    }
    return escaped;
}

std::string BuildJsonRpcErrorResponse(std::string_view request, int code, std::string_view message) {
    const std::string id = ExtractJsonRawField(request, "id").value_or("null");
    return std::string("{\"jsonrpc\":\"2.0\",\"id\":") +
        id +
        ",\"error\":{\"code\":" +
        std::to_string(code) +
        ",\"message\":\"" +
        EscapeJsonString(message) +
        "\"}}";
}

bool WriteAll(int fd, std::string_view payload) {
    std::size_t offset = 0;
    while (offset < payload.size()) {
        const ssize_t written = ::write(fd, payload.data() + offset, payload.size() - offset);
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (written == 0) {
            return false;
        }
        offset += static_cast<std::size_t>(written);
    }
    return true;
}

std::optional<std::string> ReadLine(int fd, int timeout_ms) {
    std::string line;
    char ch = '\0';
    while (true) {
        if (timeout_ms > 0) {
            pollfd descriptor{};
            descriptor.fd = fd;
            descriptor.events = POLLIN;
            int poll_status = 0;
            do {
                poll_status = ::poll(&descriptor, 1, timeout_ms);
            } while (poll_status < 0 && errno == EINTR);
            if (poll_status <= 0 ||
                (descriptor.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                return std::nullopt;
            }
        }
        const ssize_t received = ::read(fd, &ch, 1);
        if (received < 0) {
            if (errno == EINTR) {
                continue;
            }
            return std::nullopt;
        }
        if (received == 0) {
            return std::nullopt;
        }
        if (ch == '\n') {
            return line;
        }
        line.push_back(ch);
        if (line.size() > MAX_SIGNALING_MESSAGE_LEN) {
            return std::nullopt;
        }
    }
}

std::vector<std::string> SplitWhitespaceSeparated(std::string_view value) {
    std::istringstream stream{std::string(value)};
    std::vector<std::string> parts;
    for (std::string part; stream >> part;) {
        parts.push_back(std::move(part));
    }
    return parts;
}

std::optional<std::string> ExtractIceCandidateAddress(std::string_view candidate_sdp) {
    const std::vector<std::string> parts = SplitWhitespaceSeparated(candidate_sdp);
    if (parts.size() <= kCandidateAddressTokenIndex || parts[0].rfind("candidate:", 0) != 0) {
        return std::nullopt;
    }
    return parts[kCandidateAddressTokenIndex];
}

bool IsMdnsHostname(std::string_view hostname) {
    return hostname.size() > 6 && hostname.substr(hostname.size() - 6) == ".local";
}

std::optional<std::string> ResolveHostnameToSingleIp(std::string_view hostname) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_flags = AI_ADDRCONFIG;

    addrinfo* results = nullptr;
    const int status = getaddrinfo(std::string(hostname).c_str(), nullptr, &hints, &results);
    if (status != 0 || results == nullptr) {
        if (results != nullptr) {
            freeaddrinfo(results);
        }
        return std::nullopt;
    }

    std::set<std::string> addresses;
    for (addrinfo* current = results; current != nullptr; current = current->ai_next) {
        char host[NI_MAXHOST];
        const int name_status = getnameinfo(
            current->ai_addr,
            static_cast<socklen_t>(current->ai_addrlen),
            host,
            sizeof(host),
            nullptr,
            0,
            NI_NUMERICHOST
        );
        if (name_status == 0) {
            addresses.emplace(host);
        }
    }

    freeaddrinfo(results);
    if (addresses.size() != 1) {
        return std::nullopt;
    }

    return *addresses.begin();
}

std::optional<std::string> RewriteIceCandidateAddress(
    std::string_view candidate_sdp,
    std::string_view replacement_address
) {
    std::vector<std::string> parts = SplitWhitespaceSeparated(candidate_sdp);
    if (parts.size() <= kCandidateAddressTokenIndex || parts[0].rfind("candidate:", 0) != 0) {
        return std::nullopt;
    }

    parts[kCandidateAddressTokenIndex] = std::string(replacement_address);
    std::string rewritten = parts[0];
    for (std::size_t index = 1; index < parts.size(); ++index) {
        rewritten.push_back(' ');
        rewritten.append(parts[index]);
    }
    return rewritten;
}

template <std::size_t N>
void CopyCString(CHAR (&destination)[N], const std::string& value, const char* field_name) {
    if (value.size() >= N) {
        throw std::runtime_error(std::string(field_name) + " exceeds AWS SDK buffer limits");
    }
    std::memcpy(destination, value.c_str(), value.size() + 1);
}

std::string FormatStatus(STATUS status) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08x", static_cast<unsigned>(status));
    return std::string(buffer);
}

void ThrowIfFailed(STATUS status, const char* context) {
    if (STATUS_FAILED(status)) {
        throw std::runtime_error(std::string(context) + " failed with status " + FormatStatus(status));
    }
}

bool EnvEnabled(const char* name) {
    const char* value = std::getenv(name);
    if (value == nullptr) {
        return false;
    }

    const std::string normalized(value);
    return normalized == "1" || normalized == "true" || normalized == "TRUE" || normalized == "yes" ||
        normalized == "YES" || normalized == "on" || normalized == "ON";
}

bool IsChinaRegion(const std::string& region) {
    return region.rfind("cn-", 0) == 0;
}

std::string BuildKinesisVideoStunUrl(const std::string& region) {
    const bool use_dual_stack = EnvEnabled(USE_DUAL_STACK_ENDPOINTS_ENV_VAR);
    const char* postfix = nullptr;
    if (use_dual_stack) {
        postfix = IsChinaRegion(region) ? KINESIS_VIDEO_DUALSTACK_STUN_URL_POSTFIX_CN
                                        : KINESIS_VIDEO_DUALSTACK_STUN_URL_POSTFIX;
    } else {
        postfix = IsChinaRegion(region) ? KINESIS_VIDEO_STUN_URL_POSTFIX_CN : KINESIS_VIDEO_STUN_URL_POSTFIX;
    }

    char buffer[MAX_ICE_CONFIG_URI_LEN + 1];
    std::snprintf(buffer, sizeof(buffer), KINESIS_VIDEO_STUN_URL, region.c_str(), postfix);
    return std::string(buffer);
}

bool IsSignalingCallFailure(STATUS status) {
    return status == STATUS_SIGNALING_GET_TOKEN_CALL_FAILED || status == STATUS_SIGNALING_DESCRIBE_CALL_FAILED ||
        status == STATUS_SIGNALING_CREATE_CALL_FAILED || status == STATUS_SIGNALING_GET_ENDPOINT_CALL_FAILED ||
        status == STATUS_SIGNALING_GET_ICE_CONFIG_CALL_FAILED || status == STATUS_SIGNALING_CONNECT_CALL_FAILED ||
        status == STATUS_SIGNALING_DESCRIBE_MEDIA_CALL_FAILED;
}

bool IsRemoteIceCandidateIgnorableFailure(STATUS status) {
    return status == STATUS_ICE_CANDIDATE_MISSING_CANDIDATE ||
        status == STATUS_ICE_CANDIDATE_STRING_MISSING_IP ||
        status == STATUS_NULL_ARG ||
        status == STATUS_INVALID_ARG ||
        status == STATUS_INVALID_OPERATION;
}

std::string ResolveSignalingCaCertPath() {
    // The KVS SDK's TLS layer verifies the signaling endpoint against a single
    // trust anchor and cannot consume a full OS CA bundle: a 140-cert
    // ca-certificates.crt fails where the one Starfield Services Root CA G2
    // anchor AWS chains to succeeds. Boards provision that anchor at a
    // dedicated path and select it here through the environment; the compiled
    // path remains a fallback.
    std::string path = kSystemCaCertPath;
    if (const char* override_path = std::getenv(kSystemCaCertPathEnvVar);
        override_path != nullptr && override_path[0] != '\0') {
        path = override_path;
    }
    std::ifstream ca_bundle(path);
    if (!ca_bundle.good()) {
        throw std::runtime_error(
            std::string("system CA certificate not found or unreadable at ") + path
        );
    }
    return path;
}

void EnsureKvsWebRtcInitialized() {
    struct SdkLifetime {
        SdkLifetime() {
            ThrowIfFailed(initKvsWebRtc(), "initKvsWebRtc");
        }
        ~SdkLifetime() {
            deinitKvsWebRtc();
        }
    };
    // The SDK owns process-wide SRTP, SCTP, and thread-pool state. Function
    // static initialization serializes the video and control constructors,
    // and cleanup runs only after all runtime sessions have stopped.
    static const SdkLifetime lifetime;
}

class RealKvsSession;

struct PendingIceMessage {
    UINT64 created_time_100ns = 0;
    ReceivedSignalingMessage message{};
};

struct StreamingSession {
    StreamingSession(RealKvsSession* owner_input, std::string peer_id_input)
        : owner(owner_input), peer_id(std::move(peer_id_input)) {}

    RealKvsSession* owner = nullptr;
    std::string peer_id;
    PRtcPeerConnection peer_connection = nullptr;
    PRtcRtpTransceiver video_transceiver = nullptr;
    PRtcDataChannel mcp_data_channel = nullptr;
    std::atomic<PRtcDataChannel> application_channel{nullptr};
    SerializedDataChannel<PRtcDataChannel> application_writes;
    SerializedDataChannel<PRtcDataChannel> mavlink_data_channel;
    MavlinkDiagnostics mavlink_diagnostics;
    RtcSessionDescriptionInit answer_description{};
    std::atomic_bool terminate_requested{false};
    std::atomic_bool first_frame{true};
    bool connected = false;
    bool remote_can_trickle = false;
    bool gathered_answer_pending = false;
    std::deque<std::string> local_ice_candidates;
    int mcp_ipc_fd = -1;
    std::mutex mcp_ipc_lock;
    std::unique_ptr<BoardMavlinkPeer> mavlink_peer;
    std::uint64_t mavlink_epoch = 0;
    std::mutex mavlink_lock;
    std::mutex peer_connection_lock;
    VideoPeerQueue video_queue;
    std::mutex video_sender_join_lock;
    std::thread video_sender;
    UINT64 frame_index = 0;
    UINT64 correlation_id_postfix = 0;
};

class RealKvsSession final : public KvsSession {
  public:
    RealKvsSession(
        const RuntimeConfig& config,
        const AwsCredentials& credentials,
        std::unique_ptr<BoardMavlinkBridgeClient> bridge = nullptr,
        std::string application_label = {},
        std::size_t application_limit = 0,
        DataRequest application_request = {}
    )
        : region_(config.region),
          channel_name_(config.channel_name),
          client_id_(config.client_id),
          access_key_id_(credentials.access_key_id),
          secret_access_key_(credentials.secret_access_key),
          session_token_(credentials.session_token),
          ca_cert_path_(ResolveSignalingCaCertPath()),
          bridge_socket_path_(config.board_video_bridge_socket_path),
          bridge_client_(bridge_socket_path_.has_value() ? CreateBoardVideoBridgeClient(*bridge_socket_path_) : nullptr),
          mcp_data_channel_label_(config.mcp_data_channel_label.empty() ? kDefaultMcpDataChannelLabel : config.mcp_data_channel_label),
          session_kind_(config.session_kind),
          mcp_data_channel_enabled_(config.mcp_data_channel_enabled),
          application_label_(std::move(application_label)),
          application_limit_(application_limit),
          application_request_(std::move(application_request)),
          mavlink_bridge_socket_path_(config.mavlink_bridge_socket_path),
          mavlink_bridge_client_(
              bridge ? std::move(bridge)
              : session_kind_ == KvsSessionKind::kMavlinkControl && mavlink_bridge_socket_path_.has_value()
                  ? CreateBoardMavlinkBridgeClient(*mavlink_bridge_socket_path_)
                  : nullptr
          ),
          mavlink_data_channel_label_(
              config.mavlink_data_channel_label.empty() ? kDefaultMavlinkDataChannelLabel : config.mavlink_data_channel_label
          ),
          video_bitrate_bps_(config.camera.bitrate),
          isolate_video_peers_(config.isolate_video_peers),
          defer_ice_candidate_signaling_(config.defer_ice_candidate_signaling),
          gather_ice_before_answer_(config.gather_ice_before_answer) {
        try {
            if (session_kind_ == KvsSessionKind::kMavlinkControl && mavlink_bridge_client_ == nullptr) {
                throw std::runtime_error("MAVLink KVS session requires a MAVLink bridge socket");
            }
            CreateCredentialProvider();
            InitializeStaticConfiguration();
            EnsureKvsWebRtcInitialized();
        } catch (...) {
            CleanupConstruction();
            throw;
        }
    }

    ~RealKvsSession() override {
        Stop();
        CleanupConstruction();
    }

    void Start() override {
        if (started_) {
            return;
        }

        ThrowIfFailed(CreateSignalingClient(), "create signaling client");
        try {
            stopping_ = false;
            started_ = true;
            cleanup_thread_ = std::thread(&RealKvsSession::CleanupLoop, this);
        } catch (...) {
            started_ = false;
            stopping_ = true;
            DisconnectAndFreeSignalingClient();
            throw;
        }
    }

    bool SignalingConnected() const noexcept override { return signaling_connected_.load(); }

    void PushH264AccessUnit(
        const std::uint8_t* data,
        std::size_t len,
        std::uint64_t presentation_ts_100ns,
        std::uint64_t duration_100ns,
        bool is_keyframe
    ) override {
        if (data == nullptr || len == 0) {
            throw std::runtime_error("KVS session is not initialized");
        }
        if (len > MAX_UINT32) {
            throw std::runtime_error("H.264 access unit exceeds AWS frame size limits");
        }

        std::vector<std::shared_ptr<StreamingSession>> sessions;
        {
            std::lock_guard<std::mutex> lock(state_lock_);
            sessions.reserve(sessions_by_peer_.size());
            for (const auto& [peer_id, session] : sessions_by_peer_) {
                UNUSED_PARAM(peer_id);
                if (session != nullptr && session->video_transceiver != nullptr && !session->terminate_requested.load()) {
                    sessions.push_back(session);
                }
            }
        }

        if (sessions.empty()) {
            return;
        }
        if (isolate_video_peers_) {
            const auto buffered = std::make_shared<const H264AccessUnit>(H264AccessUnit{
                std::vector<std::uint8_t>(data, data + len), presentation_ts_100ns, duration_100ns, is_keyframe,
            });
            for (const auto& session : sessions) session->video_queue.Push(buffered);
            return;
        }

        const auto frame = VideoFrame(data, len, presentation_ts_100ns, duration_100ns, is_keyframe);

        STATUS first_failure = STATUS_SUCCESS;
        bool wrote_frame = false;
        bool srtp_pending = false;

        for (const auto& session : sessions) {
            const auto status = WriteVideoFrame(*session, frame);
            if (!status) continue;
            if (*status == STATUS_SUCCESS) {
                wrote_frame = true;
            } else if (*status == STATUS_SRTP_NOT_READY_YET) {
                srtp_pending = true;
            } else if (first_failure == STATUS_SUCCESS) {
                first_failure = *status;
            }
        }

        if (wrote_frame || srtp_pending) {
            return;
        }

        if (STATUS_FAILED(first_failure)) {
            ReportError("writeFrame failed (status=%s)", FormatStatus(first_failure).c_str());
            throw std::runtime_error("txing_kvs_push_h264_au failed with status " + FormatStatus(first_failure));
        }
    }

    void Stop() noexcept override {
        {
            std::lock_guard<std::mutex> lock(state_lock_);
            stopping_ = true;
            started_ = false;
        }
        wake_condition_.notify_all();

        DisconnectAndFreeSignalingClient();

        if (cleanup_thread_.joinable()) {
            cleanup_thread_.join();
        }

        std::vector<std::shared_ptr<StreamingSession>> sessions_to_destroy;
        {
            std::lock_guard<std::mutex> lock(state_lock_);
            for (auto& [peer_id, session] : sessions_by_peer_) {
                UNUSED_PARAM(peer_id);
                sessions_to_destroy.push_back(std::move(session));
            }
            sessions_by_peer_.clear();
            pending_ice_by_peer_.clear();
            recreate_signaling_client_ = false;
        }

        for (auto& session : sessions_to_destroy) {
            DestroySession(session);
        }
    }

    std::optional<std::string> TakeFatalError() override {
        std::lock_guard<std::mutex> lock(error_lock_);
        auto error = fatal_error_;
        fatal_error_.reset();
        return error;
    }

  private:
    static Frame VideoFrame(const std::uint8_t* data, std::size_t size,
        std::uint64_t pts, std::uint64_t duration, bool keyframe) {
        Frame frame{};
        frame.version = FRAME_CURRENT_VERSION;
        frame.trackId = 1;
        frame.duration = duration;
        frame.decodingTs = pts;
        frame.presentationTs = pts;
        frame.size = static_cast<UINT32>(size);
        frame.frameData = const_cast<PBYTE>(data);
        frame.flags = keyframe ? FRAME_FLAG_KEY_FRAME : FRAME_FLAG_NONE;
        return frame;
    }

    static std::optional<STATUS> WriteVideoFrame(StreamingSession& session, Frame frame) {
        std::lock_guard lock(session.peer_connection_lock);
        if (session.terminate_requested.load() || session.video_transceiver == nullptr) return std::nullopt;
        frame.index = static_cast<UINT32>(++session.frame_index);
        const STATUS status = writeFrame(session.video_transceiver, &frame);
        if (status == STATUS_SUCCESS) session.first_frame.store(false);
        return status;
    }

    void SendQueuedVideo(StreamingSession& session) {
        while (const auto packet = session.video_queue.Take()) {
            const auto frame = VideoFrame(packet->bytes.data(), packet->bytes.size(),
                packet->presentation_ts_100ns, packet->duration_100ns, packet->keyframe);
            const auto status = WriteVideoFrame(session, frame);
            if (!status) return;
            if (*status == STATUS_SRTP_NOT_READY_YET) {
                session.video_queue.RequireKeyframe();
            } else if (*status != STATUS_SUCCESS) {
                std::fprintf(stderr, "video peer send failed (status=0x%08x)\n", static_cast<unsigned>(*status));
                session.terminate_requested.store(true);
                wake_condition_.notify_all();
                return;
            }
        }
    }

    void CleanupConstruction() noexcept {
        if (credential_provider_ != nullptr) {
            freeStaticCredentialProvider(&credential_provider_);
            credential_provider_ = nullptr;
        }
    }

    void CreateCredentialProvider() {
        ThrowIfFailed(
            createStaticCredentialProvider(
                const_cast<PCHAR>(access_key_id_.c_str()),
                0,
                const_cast<PCHAR>(secret_access_key_.c_str()),
                0,
                session_token_ && !session_token_->empty() ? const_cast<PCHAR>(session_token_->c_str()) : nullptr,
                0,
                MAX_UINT64,
                &credential_provider_
            ),
            "createStaticCredentialProvider"
        );
    }

    void InitializeStaticConfiguration() {
        channel_info_.version = CHANNEL_INFO_CURRENT_VERSION;
        channel_info_.pChannelName = const_cast<PCHAR>(channel_name_.c_str());
        channel_info_.pRegion = const_cast<PCHAR>(region_.c_str());
        channel_info_.channelType = SIGNALING_CHANNEL_TYPE_SINGLE_MASTER;
        channel_info_.channelRoleType = SIGNALING_CHANNEL_ROLE_TYPE_MASTER;
        // Keep signaling endpoint discovery cached for this process only.
        // Avoid the SDK default file cache, which would otherwise create
        // ./.SignalingCache_v1 in the current working directory.
        channel_info_.cachingPolicy = SIGNALING_API_CALL_CACHE_TYPE_DESCRIBE_GETENDPOINT;
        channel_info_.cachingPeriod = SIGNALING_API_CALL_CACHE_TTL_SENTINEL_VALUE;
        channel_info_.asyncIceServerConfig = TRUE;
        channel_info_.retry = TRUE;
        channel_info_.reconnect = TRUE;
        channel_info_.messageTtl = 0;
        channel_info_.pCertPath = const_cast<PCHAR>(ca_cert_path_.c_str());

        if (const char* control_plane_url = std::getenv(kControlPlaneUriEnvVar);
            control_plane_url != nullptr && *control_plane_url != '\0') {
            control_plane_url_ = control_plane_url;
            channel_info_.pControlPlaneUrl = const_cast<PCHAR>(control_plane_url_->c_str());
        }

        client_info_.version = SIGNALING_CLIENT_INFO_CURRENT_VERSION;
        CopyCString(client_info_.clientId, client_id_, "client_id");
        client_info_.loggingLevel = LOG_LEVEL_WARN;
        client_info_.cacheFilePath = nullptr;
        client_info_.signalingClientCreationMaxRetryAttempts = CREATE_SIGNALING_CLIENT_RETRY_ATTEMPTS_SENTINEL_VALUE;

        signaling_client_callbacks_.version = SIGNALING_CLIENT_CALLBACKS_CURRENT_VERSION;
        signaling_client_callbacks_.customData = reinterpret_cast<UINT64>(this);
        signaling_client_callbacks_.messageReceivedFn = SignalingMessageReceived;
        signaling_client_callbacks_.errorReportFn = SignalingClientError;
        signaling_client_callbacks_.stateChangeFn = SignalingStateChanged;
    }

    STATUS CreateSignalingClient() {
        std::lock_guard<std::mutex> lock(signaling_client_lock_);
        DisconnectAndFreeSignalingClientLocked();

        STATUS status = createSignalingClientSync(
            &client_info_,
            &channel_info_,
            &signaling_client_callbacks_,
            credential_provider_,
            &signaling_client_handle_
        );
        if (STATUS_FAILED(status)) {
            return status;
        }

        status = signalingClientFetchSync(signaling_client_handle_);
        if (STATUS_FAILED(status)) {
            freeSignalingClient(&signaling_client_handle_);
            return status;
        }

        status = signalingClientConnectSync(signaling_client_handle_);
        if (STATUS_FAILED(status)) {
            freeSignalingClient(&signaling_client_handle_);
            return status;
        }

        return STATUS_SUCCESS;
    }

    void DisconnectAndFreeSignalingClient() noexcept {
        std::lock_guard<std::mutex> lock(signaling_client_lock_);
        DisconnectAndFreeSignalingClientLocked();
    }

    void DisconnectAndFreeSignalingClientLocked() noexcept {
        if (IS_VALID_SIGNALING_CLIENT_HANDLE(signaling_client_handle_)) {
            UNUSED_PARAM(signalingClientDisconnectSync(signaling_client_handle_));
            UNUSED_PARAM(freeSignalingClient(&signaling_client_handle_));
            signaling_client_handle_ = INVALID_SIGNALING_CLIENT_HANDLE_VALUE;
        }
        signaling_connected_.store(false);
    }

    STATUS EnsureSignalingConnected() {
        std::lock_guard<std::mutex> lock(signaling_client_lock_);
        if (!IS_VALID_SIGNALING_CLIENT_HANDLE(signaling_client_handle_)) {
            return STATUS_INVALID_OPERATION;
        }

        SIGNALING_CLIENT_STATE current_state = SIGNALING_CLIENT_STATE_UNKNOWN;
        STATUS status = signalingClientGetCurrentState(signaling_client_handle_, &current_state);
        if (STATUS_FAILED(status)) {
            return status;
        }
        if (current_state == SIGNALING_CLIENT_STATE_READY) {
            return signalingClientConnectSync(signaling_client_handle_);
        }
        return STATUS_SUCCESS;
    }

    STATUS RefreshOrRecreateSignalingClient() {
        bool needs_create = false;
        {
            std::lock_guard<std::mutex> lock(signaling_client_lock_);
            if (!IS_VALID_SIGNALING_CLIENT_HANDLE(signaling_client_handle_)) {
                needs_create = true;
            } else {
                STATUS status = signalingClientFetchSync(signaling_client_handle_);
                if (STATUS_SUCCEEDED(status)) {
                    return STATUS_SUCCESS;
                }

                if (!IsSignalingCallFailure(status)) {
                    return status;
                }

                DisconnectAndFreeSignalingClientLocked();
                needs_create = true;
            }
        }

        return needs_create ? CreateSignalingClient() : STATUS_SUCCESS;
    }

    STATUS SendSignalingMessage(SignalingMessage* message) {
        if (message == nullptr) {
            return STATUS_NULL_ARG;
        }

        std::lock_guard<std::mutex> lock(signaling_client_lock_);
        if (!IS_VALID_SIGNALING_CLIENT_HANDLE(signaling_client_handle_)) {
            return STATUS_INVALID_OPERATION;
        }
        return signalingClientSendMessageSync(signaling_client_handle_, message);
    }

    STATUS BuildPeerConnectionConfiguration(RtcConfiguration* configuration) {
        if (configuration == nullptr) {
            return STATUS_NULL_ARG;
        }

        std::memset(configuration, 0, sizeof(RtcConfiguration));
        configuration->iceTransportPolicy = ICE_TRANSPORT_POLICY_ALL;
        if (gather_ice_before_answer_) {
            configuration->kvsRtcConfiguration.iceConnectionCheckTimeout = 25 * HUNDREDS_OF_NANOS_IN_A_SECOND;
        }

        if (const char* policy = std::getenv(kIceTransportPolicyEnvVar);
            policy != nullptr && std::strcmp(policy, "relay") == 0) {
            configuration->iceTransportPolicy = ICE_TRANSPORT_POLICY_RELAY;
        }

        const auto stun_url = BuildKinesisVideoStunUrl(region_);
        CopyCString(configuration->iceServers[0].urls, stun_url, "iceServers[0].urls");

        UINT32 ice_config_count = 0;
        {
            std::lock_guard<std::mutex> lock(signaling_client_lock_);
            if (!IS_VALID_SIGNALING_CLIENT_HANDLE(signaling_client_handle_)) {
                return STATUS_INVALID_OPERATION;
            }

            STATUS status = signalingClientGetIceConfigInfoCount(signaling_client_handle_, &ice_config_count);
            if (STATUS_FAILED(status)) {
                return status;
            }

            const UINT32 max_turn_servers = 1;
            UINT32 next_server_index = 1;
            for (UINT32 ice_index = 0;
                 ice_index < max_turn_servers && ice_index < ice_config_count && next_server_index < MAX_ICE_SERVERS_COUNT;
                 ++ice_index) {
                PIceConfigInfo ice_config = nullptr;
                status = signalingClientGetIceConfigInfo(signaling_client_handle_, ice_index, &ice_config);
                if (STATUS_FAILED(status)) {
                    return status;
                }
                if (ice_config == nullptr) {
                    continue;
                }

                for (UINT32 uri_index = 0;
                     uri_index < ice_config->uriCount && next_server_index < MAX_ICE_SERVERS_COUNT;
                     ++uri_index, ++next_server_index) {
                    std::snprintf(
                        configuration->iceServers[next_server_index].urls,
                        sizeof(configuration->iceServers[next_server_index].urls),
                        "%s",
                        ice_config->uris[uri_index]
                    );
                    std::snprintf(
                        configuration->iceServers[next_server_index].username,
                        sizeof(configuration->iceServers[next_server_index].username),
                        "%s",
                        ice_config->userName
                    );
                    std::snprintf(
                        configuration->iceServers[next_server_index].credential,
                        sizeof(configuration->iceServers[next_server_index].credential),
                        "%s",
                        ice_config->password
                    );
                }
            }
        }

        return STATUS_SUCCESS;
    }

    STATUS AddSendOnlyVideoTransceiver(StreamingSession* session) {
        if (session == nullptr || session->peer_connection == nullptr) {
            return STATUS_NULL_ARG;
        }

        RtcRtpTransceiverInit transceiver_init{};
        RtcMediaStreamTrack video_track{};

        video_track.kind = MEDIA_STREAM_TRACK_KIND_VIDEO;
        video_track.codec = RTC_CODEC_H264_PROFILE_42E01F_LEVEL_ASYMMETRY_ALLOWED_PACKETIZATION_MODE;
        CopyCString(video_track.streamId, kVideoStreamId, "video_track.streamId");
        CopyCString(video_track.trackId, kVideoTrackId, "video_track.trackId");
        transceiver_init.direction = RTC_RTP_TRANSCEIVER_DIRECTION_SENDONLY;

        STATUS status = addTransceiver(
            session->peer_connection,
            &video_track,
            &transceiver_init,
            &session->video_transceiver
        );
        if (STATUS_FAILED(status)) {
            return status;
        }

        return configureTransceiverRollingBuffer(
            session->video_transceiver,
            &video_track,
            kVideoRollingBufferDurationSec,
            video_bitrate_bps_
        );
    }

    STATUS AddMcpDataChannelHandler(StreamingSession* session) {
        if (session_kind_ == KvsSessionKind::kVideo && !mcp_data_channel_enabled_) {
            return STATUS_SUCCESS;
        }
        if (bridge_client_ == nullptr && mavlink_bridge_client_ == nullptr && !application_request_) {
            return STATUS_SUCCESS;
        }
        return peerConnectionOnDataChannel(
            session->peer_connection,
            reinterpret_cast<UINT64>(session),
            OnDataChannel
        );
    }

    bool EnsureMcpIpcConnected(StreamingSession* session) {
        if (session == nullptr || bridge_client_ == nullptr) {
            return false;
        }
        return true;
    }

    void CloseMcpIpc(StreamingSession* session, const char* reason) noexcept {
        if (session == nullptr) {
            return;
        }
        if (session->mcp_data_channel != nullptr) {
            EmitMarker(
                "TXING_MCP_DATACHANNEL_CLOSED",
                {
                    {"sessionId", session->peer_id},
                    {"reason", reason == nullptr ? "MCP WebRTC data channel closed" : reason},
                }
            );
            session->mcp_data_channel = nullptr;
        }
        std::lock_guard<std::mutex> lock(session->mcp_ipc_lock);
        if (bridge_client_ == nullptr) {
            return;
        }
        try {
            bridge_client_->CloseMcpSession(
                session->peer_id,
                reason == nullptr ? "MCP WebRTC data channel closed" : reason
            );
        } catch (const std::exception& error) {
            std::fprintf(
                stderr,
                "WARN kvs_session_real: failed to close MCP bridge session peer=%s error=%s\n",
                session->peer_id.c_str(),
                error.what()
            );
        }
    }

    void ReportMcpDataChannelError(StreamingSession* session, std::string_view detail) {
        EmitMarker(
            "TXING_MCP_DATACHANNEL_ERROR",
            {
                {"sessionId", session == nullptr ? "" : session->peer_id},
                {"detail", std::string(detail)},
            }
        );
    }

    void OpenMcpDataChannel(StreamingSession* session) {
        if (session == nullptr || bridge_client_ == nullptr) {
            return;
        }
        std::lock_guard<std::mutex> lock(session->mcp_ipc_lock);
        try {
            bridge_client_->OpenMcpSession(session->peer_id, "webrtc-datachannel", session->peer_id);
        } catch (const std::exception& error) {
            ReportMcpDataChannelError(session, "open MCP bridge session failed");
            std::fprintf(
                stderr,
                "WARN kvs_session_real: failed to open MCP bridge session peer=%s error=%s\n",
                session->peer_id.c_str(),
                error.what()
            );
        }
    }

    void ReportReadyViewerCount(std::uint32_t viewer_count) noexcept {
        if (bridge_client_ == nullptr) {
            return;
        }
        try {
            bridge_client_->ReportVideoState(BridgeVideoState::kReady, viewer_count, "");
        } catch (const std::exception& error) {
            std::fprintf(
                stderr,
                "WARN kvs_session_real: failed to report viewer count to board video bridge: %s\n",
                error.what()
            );
        }
    }

    std::optional<std::string> DispatchMcpDataChannelMessage(
        StreamingSession* session,
        std::string_view payload
    ) {
        if (session == nullptr) {
            return std::nullopt;
        }
        std::lock_guard<std::mutex> lock(session->mcp_ipc_lock);
        if (!EnsureMcpIpcConnected(session)) {
            ReportMcpDataChannelError(session, "MCP bridge unavailable");
            if (HasJsonField(payload, "id")) {
                return BuildJsonRpcErrorResponse(payload, -32000, "MCP bridge is unavailable");
            }
            return std::nullopt;
        }
        try {
            return bridge_client_->HandleMcp(session->peer_id, std::string(payload));
        } catch (const std::exception& error) {
            ReportMcpDataChannelError(session, "MCP bridge request failed");
            if (HasJsonField(payload, "id")) {
                return BuildJsonRpcErrorResponse(payload, -32000, std::string("MCP bridge request failed: ") + error.what());
            }
            return std::nullopt;
        }
    }

    void CloseMavlinkDataChannel(StreamingSession* session, const char* reason) noexcept {
        if (session == nullptr) {
            return;
        }
        // Do not hold the send lock while Close joins the telemetry reader.
        session->mavlink_data_channel.Close();
        std::lock_guard<std::mutex> lock(session->mavlink_lock);
        if (session->mavlink_peer != nullptr) {
            session->mavlink_peer->Close(reason == nullptr ? "MAVLink data channel closed" : reason);
            session->mavlink_peer.reset();
        }
        session->mavlink_epoch = 0;
    }

    void OpenMavlinkDataChannel(StreamingSession* session, PRtcDataChannel data_channel) {
        if (session == nullptr || mavlink_bridge_client_ == nullptr) {
            return;
        }
        std::lock_guard<std::mutex> lock(session->mavlink_lock);
        if (session->terminate_requested.load()) {
            return;
        }
        try {
            session->mavlink_peer = mavlink_bridge_client_->OpenPeer(
                session->peer_id,
                [session, data_channel](std::vector<std::uint8_t> frame) {
                    if (
                        session->terminate_requested.load() ||
                        frame.empty()
                    ) {
                        return;
                    }
                    auto send = session->mavlink_diagnostics.Track(MavlinkOperation::telemetry);
                    const bool bound = session->mavlink_data_channel.Send(data_channel, [&](PRtcDataChannel channel) {
                        auto sdk = session->mavlink_diagnostics.Track(MavlinkOperation::sdk);
                        const auto status = dataChannelSend(
                            channel,
                            TRUE,
                            frame.data(),
                            static_cast<UINT32>(frame.size())
                        );
                        session->mavlink_diagnostics.SdkStatus(status);
                        if (STATUS_FAILED(status)) { sdk.Fail(); send.Fail(); }
                    });
                    if (!bound) send.Fail();
                }
            );
            EmitMarker("TXING_MAVLINK_DATACHANNEL_OPEN", {{"peerId", session->peer_id}});
        } catch (const std::exception& error) {
            EmitMarker(
                "TXING_MAVLINK_DATACHANNEL_ERROR",
                {{"peerId", session->peer_id}, {"detail", error.what()}}
            );
            std::fprintf(
                stderr,
                "WARN kvs_session_real: failed to open MAVLink bridge peer=%s error=%s\n",
                session->peer_id.c_str(),
                error.what()
            );
        }
    }

    std::optional<std::string> DispatchMavlinkDataChannelMessage(
        StreamingSession* session,
        std::string_view payload
    ) {
        if (session == nullptr) {
            return std::nullopt;
        }
        std::lock_guard<std::mutex> lock(session->mavlink_lock);
        if (session->mavlink_peer == nullptr) {
            return std::nullopt;
        }
        auto control = session->mavlink_diagnostics.Track(MavlinkOperation::control);
        try {
            const std::string response = session->mavlink_peer->HandleControl(std::string(payload));
            if (const auto epoch = ExtractJsonRawField(response, "epoch")) {
                try {
                    std::size_t consumed = 0;
                    const auto parsed = std::stoull(*epoch, &consumed, 10);
                    if (consumed == epoch->size()) {
                        session->mavlink_epoch = parsed;
                    }
                } catch (const std::exception&) {
                    // Keep the last daemon-issued epoch when the response is a
                    // stable control.error envelope rather than a state result.
                }
            }
            return response;
        } catch (const std::exception& error) {
            control.Fail();
            EmitMarker(
                "TXING_MAVLINK_DATACHANNEL_ERROR",
                {{"peerId", session->peer_id}, {"detail", error.what()}}
            );
            return std::nullopt;
        }
    }

    void DispatchMavlinkDataChannelFrame(StreamingSession* session, const std::uint8_t* data, std::size_t len) {
        if (session == nullptr || data == nullptr || len == 0) {
            return;
        }
        std::lock_guard<std::mutex> lock(session->mavlink_lock);
        if (session->mavlink_peer == nullptr || session->mavlink_epoch == 0) {
            return;
        }
        auto uplink = session->mavlink_diagnostics.Track(MavlinkOperation::uplink);
        try {
            session->mavlink_peer->SendFrame(
                std::vector<std::uint8_t>(data, data + len),
                session->mavlink_epoch
            );
        } catch (const std::exception& error) {
            uplink.Fail();
            EmitMarker(
                "TXING_MAVLINK_DATACHANNEL_ERROR",
                {{"peerId", session->peer_id}, {"detail", error.what()}}
            );
        }
    }

    STATUS CreateStreamingSession(const std::string& peer_id, std::shared_ptr<StreamingSession>* session_out) {
        if (session_out == nullptr) {
            return STATUS_NULL_ARG;
        }

        auto session = std::make_shared<StreamingSession>(this, peer_id);
        RtcConfiguration configuration{};
        STATUS status = BuildPeerConnectionConfiguration(&configuration);
        if (STATUS_FAILED(status)) {
            return status;
        }

        status = createPeerConnection(&configuration, &session->peer_connection);
        if (STATUS_FAILED(status)) {
            return status;
        }

        status = peerConnectionOnIceCandidate(
            session->peer_connection,
            reinterpret_cast<UINT64>(session.get()),
            OnIceCandidate
        );
        if (STATUS_FAILED(status)) {
            DestroySession(session);
            return status;
        }

        status = peerConnectionOnConnectionStateChange(
            session->peer_connection,
            reinterpret_cast<UINT64>(session.get()),
            OnConnectionStateChange
        );
        if (STATUS_FAILED(status)) {
            DestroySession(session);
            return status;
        }

        status = AddMcpDataChannelHandler(session.get());
        if (STATUS_FAILED(status)) {
            DestroySession(session);
            return status;
        }

        if (session_kind_ == KvsSessionKind::kVideo) {
            status = addSupportedCodec(
                session->peer_connection,
                RTC_CODEC_H264_PROFILE_42E01F_LEVEL_ASYMMETRY_ALLOWED_PACKETIZATION_MODE
            );
            if (STATUS_FAILED(status)) {
                DestroySession(session);
                return status;
            }

            status = AddSendOnlyVideoTransceiver(session.get());
            if (STATUS_FAILED(status)) {
                DestroySession(session);
                return status;
            }
            if (isolate_video_peers_) {
                try {
                    session->video_sender = std::thread([this, peer = session.get()] { SendQueuedVideo(*peer); });
                } catch (const std::system_error&) {
                    DestroySession(session);
                    return STATUS_INVALID_OPERATION;
                }
            }
        }

        *session_out = std::move(session);
        return STATUS_SUCCESS;
    }

    STATUS HandleOffer(StreamingSession* session, PSignalingMessage signaling_message) {
        if (session == nullptr || signaling_message == nullptr) {
            return STATUS_NULL_ARG;
        }

        RtcSessionDescriptionInit offer_description{};
        std::memset(&session->answer_description, 0, sizeof(RtcSessionDescriptionInit));

        STATUS status = deserializeSessionDescriptionInit(
            signaling_message->payload,
            signaling_message->payloadLen,
            &offer_description
        );
        if (STATUS_FAILED(status)) {
            return status;
        }

        status = setRemoteDescription(session->peer_connection, &offer_description);
        if (STATUS_FAILED(status)) {
            return status;
        }

        const NullableBool can_trickle = canTrickleIceCandidates(session->peer_connection);
        if (NULLABLE_CHECK_EMPTY(can_trickle)) {
            return STATUS_INTERNAL_ERROR;
        }
        session->remote_can_trickle = can_trickle.value && !gather_ice_before_answer_;

        return PrepareMasterAnswer<STATUS>(
            session->remote_can_trickle,
            [&]() {
                return createAnswer(session->peer_connection, &session->answer_description);
            },
            [&]() {
                return setLocalDescription(session->peer_connection, &session->answer_description);
            },
            [&]() {
                return SendAnswer(session);
            },
            [](STATUS candidate_status) {
                return STATUS_FAILED(candidate_status);
            }
        );
    }

    STATUS HandleAnswer(StreamingSession* session, PSignalingMessage signaling_message) {
        if (session == nullptr || signaling_message == nullptr) {
            return STATUS_NULL_ARG;
        }

        RtcSessionDescriptionInit answer_description{};
        STATUS status = deserializeSessionDescriptionInit(
            signaling_message->payload,
            signaling_message->payloadLen,
            &answer_description
        );
        if (STATUS_FAILED(status)) {
            return status;
        }

        std::lock_guard<std::mutex> peer_lock(session->peer_connection_lock);
        if (session->terminate_requested.load() || session->peer_connection == nullptr) {
            return STATUS_SUCCESS;
        }

        return setRemoteDescription(session->peer_connection, &answer_description);
    }

    STATUS HandleRemoteCandidate(StreamingSession* session, PSignalingMessage signaling_message) {
        if (session == nullptr || signaling_message == nullptr) {
            return STATUS_NULL_ARG;
        }

        const std::string_view candidate_json(signaling_message->payload, signaling_message->payloadLen);
        auto candidate_sdp = ExtractJsonStringField(candidate_json, "candidate");
        if (!candidate_sdp.has_value() || candidate_sdp->empty()) {
            std::fprintf(
                stderr,
                "INFO kvs_session_real: skipping remote ICE candidate without candidate text for peer %s\n",
                session->peer_id.c_str()
            );
            return STATUS_SUCCESS;
        }

        if (const auto candidate_address = ExtractIceCandidateAddress(*candidate_sdp);
            candidate_address.has_value() && IsMdnsHostname(*candidate_address)) {
            const auto resolved_address = ResolveHostnameToSingleIp(*candidate_address);
            if (!resolved_address.has_value()) {
                std::fprintf(
                    stderr,
                    "INFO kvs_session_real: skipping unresolved mDNS remote ICE candidate host=%s for peer %s\n",
                    candidate_address->c_str(),
                    session->peer_id.c_str()
                );
                return STATUS_SUCCESS;
            }

            const auto rewritten_candidate = RewriteIceCandidateAddress(*candidate_sdp, *resolved_address);
            if (!rewritten_candidate.has_value()) {
                std::fprintf(
                    stderr,
                    "INFO kvs_session_real: skipping malformed mDNS remote ICE candidate for peer %s\n",
                    session->peer_id.c_str()
                );
                return STATUS_SUCCESS;
            }

            std::fprintf(
                stderr,
                "INFO kvs_session_real: resolved mDNS remote ICE candidate host=%s ip=%s for peer %s\n",
                candidate_address->c_str(),
                resolved_address->c_str(),
                session->peer_id.c_str()
            );
            candidate_sdp = std::move(*rewritten_candidate);
        }

        std::string mutable_candidate = *candidate_sdp;
        std::lock_guard<std::mutex> peer_lock(session->peer_connection_lock);
        if (session->terminate_requested.load() || session->peer_connection == nullptr) {
            std::fprintf(
                stderr,
                "INFO kvs_session_real: skipping remote ICE candidate for closing peer %s\n",
                session->peer_id.c_str()
            );
            return STATUS_SUCCESS;
        }

        STATUS status = addIceCandidate(session->peer_connection, mutable_candidate.data());
        if (IsRemoteIceCandidateIgnorableFailure(status)) {
            std::fprintf(
                stderr,
                "INFO kvs_session_real: skipping unsupported remote ICE candidate status=%s peer=%s candidate=%s\n",
                FormatStatus(status).c_str(),
                session->peer_id.c_str(),
                candidate_sdp->c_str()
            );
            return STATUS_SUCCESS;
        }

        return status;
    }

    STATUS SendAnswer(StreamingSession* session) {
        if (session == nullptr) {
            return STATUS_NULL_ARG;
        }

        SignalingMessage message{};
        UINT32 payload_length = MAX_SIGNALING_MESSAGE_LEN;
        STATUS status = serializeSessionDescriptionInit(&session->answer_description, message.payload, &payload_length);
        if (STATUS_FAILED(status)) {
            return status;
        }

        message.version = SIGNALING_MESSAGE_CURRENT_VERSION;
        message.messageType = SIGNALING_MESSAGE_TYPE_ANSWER;
        CopyCString(message.peerClientId, session->peer_id, "answer.peerClientId");
        message.payloadLen = static_cast<UINT32>(std::strlen(message.payload));
        std::snprintf(
            message.correlationId,
            sizeof(message.correlationId),
            "%" PRIu64 "_%" PRIu64,
            GETTIME(),
            ++session->correlation_id_postfix
        );
        return SendSignalingMessage(&message);
    }

    STATUS SendIceCandidate(StreamingSession* session, const char* candidate_json) {
        if (session == nullptr || candidate_json == nullptr) {
            return STATUS_NULL_ARG;
        }

        SignalingMessage message{};
        message.version = SIGNALING_MESSAGE_CURRENT_VERSION;
        message.messageType = SIGNALING_MESSAGE_TYPE_ICE_CANDIDATE;
        CopyCString(message.peerClientId, session->peer_id, "iceCandidate.peerClientId");
        std::snprintf(message.payload, sizeof(message.payload), "%s", candidate_json);
        message.payloadLen = static_cast<UINT32>(std::strlen(message.payload));
        message.correlationId[0] = '\0';
        return SendSignalingMessage(&message);
    }

    STATUS SubmitPendingIceCandidates(
        StreamingSession* session,
        const std::deque<PendingIceMessage>& pending_messages
    ) {
        if (session == nullptr) {
            return STATUS_NULL_ARG;
        }

        for (const auto& pending_message : pending_messages) {
            if (pending_message.message.signalingMessage.messageType == SIGNALING_MESSAGE_TYPE_ICE_CANDIDATE) {
                STATUS status = HandleRemoteCandidate(
                    session,
                    const_cast<PSignalingMessage>(&pending_message.message.signalingMessage)
                );
                if (STATUS_FAILED(status)) {
                    return status;
                }
            }
        }

        return STATUS_SUCCESS;
    }

    STATUS HandleSignalingMessage(PReceivedSignalingMessage received_message) {
        if (received_message == nullptr) {
            return STATUS_NULL_ARG;
        }

        const std::string peer_id(received_message->signalingMessage.peerClientId);
        if (peer_id.empty()) {
            return STATUS_INVALID_ARG;
        }

        switch (received_message->signalingMessage.messageType) {
            case SIGNALING_MESSAGE_TYPE_OFFER: {
                std::shared_ptr<StreamingSession> replaced_session;
                {
                    std::lock_guard<std::mutex> lock(state_lock_);
                    auto existing_session = sessions_by_peer_.find(peer_id);
                    if (existing_session != sessions_by_peer_.end()) {
                        replaced_session = existing_session->second;
                        sessions_by_peer_.erase(existing_session);
                    }
                    if (sessions_by_peer_.size() >= kMaxConcurrentStreamingSessions) {
                        pending_ice_by_peer_.erase(peer_id);
                        return STATUS_SUCCESS;
                    }
                }

                if (replaced_session) {
                    std::fprintf(
                        stderr,
                        "INFO kvs_session_real: replacing existing session for renewed offer peer=%s\n",
                        peer_id.c_str()
                    );
                    DestroySession(replaced_session);
                }

                std::shared_ptr<StreamingSession> session;
                STATUS status = CreateStreamingSession(peer_id, &session);
                if (STATUS_FAILED(status)) {
                    return status;
                }

                status = HandleOffer(session.get(), &received_message->signalingMessage);
                if (STATUS_FAILED(status)) {
                    DestroySession(session);
                    return status;
                }

                std::deque<PendingIceMessage> pending_messages;
                std::shared_ptr<StreamingSession> late_replaced_session;
                bool destroy_session = false;
                STATUS post_insert_status = STATUS_SUCCESS;
                {
                    std::lock_guard<std::mutex> lock(state_lock_);
                    auto existing_session = sessions_by_peer_.find(peer_id);
                    if (existing_session != sessions_by_peer_.end()) {
                        late_replaced_session = existing_session->second;
                        existing_session->second = session;
                    } else if (sessions_by_peer_.size() >= kMaxConcurrentStreamingSessions) {
                        pending_ice_by_peer_.erase(peer_id);
                        destroy_session = true;
                        post_insert_status = STATUS_SUCCESS;
                    } else {
                        auto pending_iterator = pending_ice_by_peer_.find(peer_id);
                        if (pending_iterator != pending_ice_by_peer_.end()) {
                            pending_messages = std::move(pending_iterator->second);
                            pending_ice_by_peer_.erase(pending_iterator);
                        }
                        sessions_by_peer_.emplace(peer_id, session);
                    }
                }

                if (late_replaced_session) {
                    std::fprintf(
                        stderr,
                        "INFO kvs_session_real: replacing concurrent session for renewed offer peer=%s\n",
                        peer_id.c_str()
                    );
                    DestroySession(late_replaced_session);
                }

                if (destroy_session) {
                    DestroySession(session);
                    return post_insert_status;
                }

                if (!session->remote_can_trickle || defer_ice_candidate_signaling_) wake_condition_.notify_all();
                status = SubmitPendingIceCandidates(session.get(), pending_messages);
                if (STATUS_FAILED(status)) {
                    session->terminate_requested.store(true);
                    wake_condition_.notify_all();
                }
                return status;
            }

            case SIGNALING_MESSAGE_TYPE_ANSWER: {
                std::shared_ptr<StreamingSession> session;
                {
                    std::lock_guard<std::mutex> lock(state_lock_);
                    auto iterator = sessions_by_peer_.find(peer_id);
                    if (iterator != sessions_by_peer_.end()) {
                        session = iterator->second;
                    } else if (sessions_by_peer_.size() == 1) {
                        session = sessions_by_peer_.begin()->second;
                    }
                }

                if (!session) {
                    return STATUS_SUCCESS;
                }
                return HandleAnswer(session.get(), &received_message->signalingMessage);
            }

            case SIGNALING_MESSAGE_TYPE_ICE_CANDIDATE: {
                std::shared_ptr<StreamingSession> session;
                {
                    std::lock_guard<std::mutex> lock(state_lock_);
                    auto iterator = sessions_by_peer_.find(peer_id);
                    if (iterator == sessions_by_peer_.end()) {
                        PendingIceMessage pending_message;
                        pending_message.created_time_100ns = GETTIME();
                        pending_message.message = *received_message;
                        pending_ice_by_peer_[peer_id].push_back(std::move(pending_message));
                        return STATUS_SUCCESS;
                    }
                    session = iterator->second;
                }
                return HandleRemoteCandidate(session.get(), &received_message->signalingMessage);
            }

            default:
                return STATUS_SUCCESS;
        }
    }

    void HandleLocalIceCandidate(StreamingSession* session, const char* candidate_json) {
        if (session == nullptr) {
            return;
        }

        if ((candidate_json && !session->remote_can_trickle) || (!candidate_json && session->remote_can_trickle)) return;
        if (candidate_json && !defer_ice_candidate_signaling_) {
            SendLocalIceCandidate(*session, candidate_json);
            return;
        }
        // Gathering and connectivity checks share an SDK timer queue. Keep
        // synchronous WebSocket writes off that queue.
        {
            std::lock_guard lock(state_lock_);
            if (stopping_ || session->terminate_requested.load()) return;
            if (candidate_json == nullptr) {
                session->gathered_answer_pending = true;
            } else if (session->local_ice_candidates.size() < kMaxPendingLocalIceCandidates) {
                session->local_ice_candidates.emplace_back(candidate_json);
            }
        }
        wake_condition_.notify_all();
    }

    void SendLocalIceCandidate(StreamingSession& session, const char* candidate_json) {
        const STATUS status = SendIceCandidate(&session, candidate_json);
        if (STATUS_SUCCEEDED(status)) return;
        std::fprintf(stderr, "WARN kvs_session_real: send ICE candidate failed with status %s for peer %s; keeping session alive\n",
            FormatStatus(status).c_str(), session.peer_id.c_str());
        if (!defer_ice_candidate_signaling_ || status != STATUS_OPERATION_TIMED_OUT) RequestSignalingRecreate();
    }

    auto FindPeerWithPendingIceSignal() {
        return std::find_if(sessions_by_peer_.begin(), sessions_by_peer_.end(), [](const auto& entry) {
            const auto& session = *entry.second;
            return !session.terminate_requested.load() &&
                (session.gathered_answer_pending || !session.local_ice_candidates.empty());
        });
    }

    void SendGatheredAnswer(StreamingSession& session) {
        STATUS status;
        {
            std::lock_guard lock(session.peer_connection_lock);
            if (session.terminate_requested.load() || session.peer_connection == nullptr) return;
            status = createAnswer(session.peer_connection, &session.answer_description);
        }
        if (session.terminate_requested.load()) return;
        if (STATUS_SUCCEEDED(status)) status = SendAnswer(&session);
        if (STATUS_FAILED(status)) {
            std::fprintf(stderr, "WARN kvs_session_real: send gathered answer failed with status %s for peer %s\n",
                FormatStatus(status).c_str(), session.peer_id.c_str());
            session.terminate_requested.store(true);
        }
    }

    void SendNextIceSignal() {
        std::shared_ptr<StreamingSession> session;
        std::string candidate;
        bool send_answer;
        {
            std::lock_guard lock(state_lock_);
            const auto pending = FindPeerWithPendingIceSignal();
            if (stopping_ || pending == sessions_by_peer_.end()) return;
            session = pending->second;
            send_answer = std::exchange(session->gathered_answer_pending, false);
            if (!send_answer) {
                candidate = std::move(session->local_ice_candidates.front());
                session->local_ice_candidates.pop_front();
            }
        }
        if (session->terminate_requested.load()) return;
        if (send_answer) SendGatheredAnswer(*session);
        else SendLocalIceCandidate(*session, candidate.c_str());
    }

    void SetSessionConnected(StreamingSession* session, bool connected) {
        if (session == nullptr) {
            return;
        }

        UINT32 previous_viewer_count = 0;
        UINT32 viewer_count = 0;
        bool emit_connected = false;
        bool emit_disconnected = false;
        const std::string client_id = session->peer_id;

        {
            std::lock_guard<std::mutex> lock(state_lock_);
            if (session->connected == connected) {
                return;
            }

            previous_viewer_count = viewer_count_;
            session->connected = connected;
            if (connected) {
                ++viewer_count_;
            } else if (viewer_count_ > 0) {
                --viewer_count_;
            }

            viewer_count = viewer_count_;
            emit_connected = previous_viewer_count == 0 && viewer_count > 0;
            emit_disconnected = previous_viewer_count > 0 && viewer_count == 0;
        }

        if (emit_connected) {
            EmitMarker("TXING_VIEWER_CONNECTED", {{"clientId", client_id}, {"viewers", std::to_string(viewer_count)}});
        }
        if (emit_disconnected) {
            EmitMarker("TXING_VIEWER_DISCONNECTED", {{"clientId", client_id}, {"viewers", std::to_string(viewer_count)}});
        }
        if (emit_connected || emit_disconnected) {
            ReportReadyViewerCount(viewer_count);
        }
    }

    void DestroySession(const std::shared_ptr<StreamingSession>& session) noexcept {
        if (!session) {
            return;
        }

        SetSessionConnected(session.get(), false);
        session->terminate_requested.store(true);
        session->video_queue.Close();
        {
            std::lock_guard lock(session->video_sender_join_lock);
            if (session->video_sender.joinable()) session->video_sender.join();
        }
        if (session_kind_ == KvsSessionKind::kMavlinkControl) {
            EmitMavlinkDiagnostics(*session, true);
            CloseMavlinkDataChannel(session.get(), "MAVLink WebRTC peer session destroyed");
        } else if (session_kind_ == KvsSessionKind::kDataOnly) {
            session->application_writes.Close();
        } else {
            CloseMcpIpc(session.get(), "MCP WebRTC peer session destroyed");
        }

        std::lock_guard<std::mutex> peer_lock(session->peer_connection_lock);
        if (session->peer_connection != nullptr) {
            UNUSED_PARAM(closePeerConnection(session->peer_connection));
            UNUSED_PARAM(freePeerConnection(&session->peer_connection));
            session->peer_connection = nullptr;
            session->video_transceiver = nullptr;
        }
    }

    void CollectTerminatedSessions(std::vector<std::shared_ptr<StreamingSession>>* sessions_to_destroy) {
        if (sessions_to_destroy == nullptr) {
            return;
        }

        std::lock_guard<std::mutex> lock(state_lock_);
        for (auto iterator = sessions_by_peer_.begin(); iterator != sessions_by_peer_.end();) {
            if (iterator->second != nullptr && iterator->second->terminate_requested.load()) {
                sessions_to_destroy->push_back(iterator->second);
                iterator = sessions_by_peer_.erase(iterator);
            } else {
                ++iterator;
            }
        }
    }

    void RemoveExpiredPendingMessages() {
        const UINT64 now = GETTIME();
        std::lock_guard<std::mutex> lock(state_lock_);
        for (auto iterator = pending_ice_by_peer_.begin(); iterator != pending_ice_by_peer_.end();) {
            auto& pending_messages = iterator->second;
            while (!pending_messages.empty() &&
                   pending_messages.front().created_time_100ns + kPendingMessageCleanupDuration100ns < now) {
                pending_messages.pop_front();
            }

            if (pending_messages.empty()) {
                iterator = pending_ice_by_peer_.erase(iterator);
            } else {
                ++iterator;
            }
        }
    }

    void RequestSignalingRecreate() {
        signaling_connected_.store(false);
        {
            std::lock_guard<std::mutex> lock(state_lock_);
            recreate_signaling_client_ = true;
        }
        wake_condition_.notify_all();
    }

    static void EmitMavlinkDiagnostics(const StreamingSession& session, bool final) noexcept {
        try {
            const auto line = session.mavlink_diagnostics.Line(final);
            std::fprintf(stdout, "%s\n", line.c_str());
            std::fflush(stdout);
        } catch (...) {
            // Diagnostic allocation/output failure must not change transport.
        }
    }

    void ReportMavlinkDiagnostics() noexcept {
        if (session_kind_ != KvsSessionKind::kMavlinkControl) return;
        const auto now = MavlinkDiagnostics::NowMs();
        if (now - last_mavlink_diagnostic_ms_ < 5000) return;
        last_mavlink_diagnostic_ms_ = now;
        try {
            std::vector<std::shared_ptr<StreamingSession>> sessions;
            {
                std::lock_guard<std::mutex> lock(state_lock_);
                for (const auto& item : sessions_by_peer_) {
                    if (item.second) sessions.push_back(item.second);
                }
            }
            for (const auto& session : sessions) EmitMavlinkDiagnostics(*session, false);
        } catch (...) {
            // No diagnostics are required for signaling/control to continue.
        }
    }

    void CleanupLoop() noexcept {
        while (true) {
            ReportMavlinkDiagnostics();
            std::vector<std::shared_ptr<StreamingSession>> sessions_to_destroy;
            CollectTerminatedSessions(&sessions_to_destroy);
            for (const auto& session : sessions_to_destroy) {
                DestroySession(session);
            }

            RemoveExpiredPendingMessages();

            bool stopping = false;
            bool recreate_signaling = false;
            {
                std::lock_guard<std::mutex> lock(state_lock_);
                stopping = stopping_;
                recreate_signaling = recreate_signaling_client_;
            }

            if (stopping) {
                break;
            }

            STATUS status = recreate_signaling ? RefreshOrRecreateSignalingClient() : EnsureSignalingConnected();
            if (STATUS_SUCCEEDED(status) && recreate_signaling) {
                std::lock_guard<std::mutex> lock(state_lock_);
                recreate_signaling_client_ = false;
            } else if (STATUS_FAILED(status) && !stopping_) {
                if (IsSignalingCallFailure(status)) {
                    RequestSignalingRecreate();
                } else {
                    ReportError("signaling maintenance failed (status=%s)", FormatStatus(status).c_str());
                }
            }

            SendNextIceSignal();

            std::unique_lock<std::mutex> lock(state_lock_);
            if (stopping_ || FindPeerWithPendingIceSignal() != sessions_by_peer_.end()) continue;
            wake_condition_.wait_for(
                lock,
                std::chrono::nanoseconds(kCleanupWaitPeriod100ns * 100)
            );
        }
    }

    void ReportError(const char* format, ...) {
        std::array<char, 512> buffer{};
        va_list arguments;
        va_start(arguments, format);
        std::vsnprintf(buffer.data(), buffer.size(), format, arguments);
        va_end(arguments);

        {
            std::lock_guard<std::mutex> lock(error_lock_);
            if (!fatal_error_) {
                fatal_error_ = std::string(buffer.data());
            }
        }
        EmitMarker("TXING_KVS_ERROR", {{"detail", buffer.data()}});
    }

    static STATUS SignalingStateChanged(UINT64 custom_data, SIGNALING_CLIENT_STATE state) {
        auto* self = reinterpret_cast<RealKvsSession*>(custom_data);
        if (self != nullptr) {
            self->signaling_connected_.store(state == SIGNALING_CLIENT_STATE_CONNECTED);
        }
        return STATUS_SUCCESS;
    }

    static STATUS SignalingClientError(UINT64 custom_data, STATUS status, PCHAR msg, UINT32 msg_len) {
        auto* self = reinterpret_cast<RealKvsSession*>(custom_data);
        if (self == nullptr) {
            return STATUS_SUCCESS;
        }

        if (status == STATUS_SIGNALING_ICE_CONFIG_REFRESH_FAILED || status == STATUS_SIGNALING_RECONNECT_FAILED) {
            self->RequestSignalingRecreate();
            return STATUS_SUCCESS;
        }

        self->ReportError(
            "signaling client error %s: %.*s",
            FormatStatus(status).c_str(),
            static_cast<int>(msg_len),
            msg == nullptr ? "" : msg
        );
        return STATUS_SUCCESS;
    }

    static STATUS SignalingMessageReceived(UINT64 custom_data, PReceivedSignalingMessage received_message) {
        auto* self = reinterpret_cast<RealKvsSession*>(custom_data);
        if (self == nullptr) {
            return STATUS_NULL_ARG;
        }

        STATUS status = self->HandleSignalingMessage(received_message);
        if (STATUS_FAILED(status)) {
            std::fprintf(
                stderr,
                "WARN kvs_session_real: signaling message processing failed with status %s; keeping sender alive\n",
                FormatStatus(status).c_str()
            );
            if (IsSignalingCallFailure(status)) {
                self->RequestSignalingRecreate();
            }
        }
        return STATUS_SUCCESS;
    }

    static VOID OnDataChannel(UINT64 custom_data, PRtcDataChannel data_channel) {
        auto* session = reinterpret_cast<StreamingSession*>(custom_data);
        if (session == nullptr || session->owner == nullptr || data_channel == nullptr) {
            return;
        }
        if (session->owner->session_kind_ == KvsSessionKind::kDataOnly) {
            PRtcDataChannel empty = nullptr;
            if (session->owner->application_label_ == data_channel->name &&
                session->application_channel.compare_exchange_strong(empty, data_channel) &&
                session->application_writes.Bind(data_channel)) {
                if (STATUS_FAILED(dataChannelOnMessage(data_channel, custom_data, OnDataChannelMessage))) {
                    session->application_writes.Close();
                    session->terminate_requested = true;
                }
            }
            return;
        }
        const bool is_mavlink = session->owner->session_kind_ == KvsSessionKind::kMavlinkControl;
        if (!is_mavlink && !session->owner->mcp_data_channel_enabled_) {
            return;
        }
        const std::string& expected_label = is_mavlink ? session->owner->mavlink_data_channel_label_
                                                       : session->owner->mcp_data_channel_label_;
        if (std::string(data_channel->name) != expected_label) {
            std::fprintf(
                stderr,
                "INFO kvs_session_real: ignoring unsupported data channel label=%s peer=%s\n",
                data_channel->name,
                session->peer_id.c_str()
            );
            return;
        }
        if (is_mavlink) {
            if (!session->mavlink_data_channel.Bind(data_channel)) {
                return;
            }
            session->owner->OpenMavlinkDataChannel(session, data_channel);
        } else {
            session->mcp_data_channel = data_channel;
            EmitMarker("TXING_MCP_DATACHANNEL_OPEN", {{"sessionId", session->peer_id}});
            session->owner->OpenMcpDataChannel(session);
        }
        const STATUS status = dataChannelOnMessage(data_channel, custom_data, OnDataChannelMessage);
        if (STATUS_FAILED(status)) {
            EmitMarker(
                is_mavlink ? "TXING_MAVLINK_DATACHANNEL_ERROR" : "TXING_MCP_DATACHANNEL_ERROR",
                {{"sessionId", session->peer_id}, {"detail", "failed to register data channel message handler"}}
            );
            std::fprintf(
                stderr,
                "WARN kvs_session_real: failed to register MCP data channel message handler status=%s peer=%s\n",
                FormatStatus(status).c_str(),
                session->peer_id.c_str()
            );
        }
    }

    static VOID OnDataChannelMessage(
        UINT64 custom_data,
        PRtcDataChannel data_channel,
        BOOL is_binary,
        PBYTE message,
        UINT32 message_len
    ) {
        auto* session = reinterpret_cast<StreamingSession*>(custom_data);
        if (
            session == nullptr ||
            session->owner == nullptr ||
            data_channel == nullptr ||
            message == nullptr
        ) {
            return;
        }
        if (session->owner->session_kind_ == KvsSessionKind::kDataOnly) {
            auto& owner = *session->owner;
            if (is_binary || !message_len || message_len > owner.application_limit_ ||
                session->application_channel != data_channel || session->terminate_requested) return;
            try {
                const std::string_view request(reinterpret_cast<const char*>(message), message_len);
                const auto response = owner.application_request_(session->peer_id, request);
                if (!response || response->size() > owner.application_limit_) return;
                session->application_writes.Send(data_channel, [&](PRtcDataChannel channel) {
                    if (STATUS_FAILED(dataChannelSend(channel, FALSE,
                            reinterpret_cast<PBYTE>(const_cast<char*>(response->data())), response->size()))) {
                        session->terminate_requested = true;
                    }
                });
            } catch (...) {
                session->terminate_requested = true;
            }
            return;
        }
        if (session->owner->session_kind_ == KvsSessionKind::kMavlinkControl) {
            auto callback = session->mavlink_diagnostics.Track(MavlinkOperation::callback);
            if (is_binary) {
                session->owner->DispatchMavlinkDataChannelFrame(session, message, message_len);
                return;
            }
            const std::string_view payload(reinterpret_cast<const char*>(message), message_len);
            const auto response = session->owner->DispatchMavlinkDataChannelMessage(session, payload);
            if (!response.has_value()) {
                return;
            }
            auto send = session->mavlink_diagnostics.Track(MavlinkOperation::reply);
            const bool bound = session->mavlink_data_channel.Send(data_channel, [&](PRtcDataChannel channel) {
                auto sdk = session->mavlink_diagnostics.Track(MavlinkOperation::sdk);
                const auto status = dataChannelSend(
                    channel,
                    FALSE,
                    reinterpret_cast<PBYTE>(const_cast<char*>(response->data())),
                    static_cast<UINT32>(response->size())
                );
                session->mavlink_diagnostics.SdkStatus(status);
                if (STATUS_FAILED(status)) { sdk.Fail(); send.Fail(); }
            });
            if (!bound) send.Fail();
            return;
        }
        if (is_binary) {
            return;
        }
        const std::string_view payload(reinterpret_cast<const char*>(message), message_len);
        const auto response = session->owner->DispatchMcpDataChannelMessage(session, payload);
        if (!response.has_value()) {
            return;
        }
        const STATUS status = dataChannelSend(
            data_channel,
            FALSE,
            reinterpret_cast<PBYTE>(const_cast<char*>(response->data())),
            static_cast<UINT32>(response->size())
        );
        if (STATUS_FAILED(status)) {
            std::fprintf(
                stderr,
                "WARN kvs_session_real: MCP data channel send failed status=%s peer=%s\n",
                FormatStatus(status).c_str(),
                session->peer_id.c_str()
            );
        }
    }

    static VOID OnIceCandidate(UINT64 custom_data, PCHAR candidate_json) {
        auto* session = reinterpret_cast<StreamingSession*>(custom_data);
        if (session == nullptr || session->owner == nullptr) {
            return;
        }

        session->owner->HandleLocalIceCandidate(session, candidate_json);
    }

    static VOID OnConnectionStateChange(UINT64 custom_data, RTC_PEER_CONNECTION_STATE new_state) {
        auto* session = reinterpret_cast<StreamingSession*>(custom_data);
        if (session == nullptr || session->owner == nullptr) {
            return;
        }

        switch (new_state) {
            case RTC_PEER_CONNECTION_STATE_CONNECTED:
                session->owner->SetSessionConnected(session, true);
                break;
            case RTC_PEER_CONNECTION_STATE_FAILED:
            case RTC_PEER_CONNECTION_STATE_CLOSED:
            case RTC_PEER_CONNECTION_STATE_DISCONNECTED:
                session->terminate_requested.store(true);
                session->owner->SetSessionConnected(session, false);
                session->owner->wake_condition_.notify_all();
                break;
            default:
                break;
        }
    }

    std::string region_;
    std::string channel_name_;
    std::string client_id_;
    std::string access_key_id_;
    std::string secret_access_key_;
    std::optional<std::string> session_token_;
    std::string ca_cert_path_;
    std::optional<std::string> bridge_socket_path_;
    std::unique_ptr<BoardVideoBridgeClient> bridge_client_;
    std::string mcp_data_channel_label_;
    KvsSessionKind session_kind_ = KvsSessionKind::kVideo;
    bool mcp_data_channel_enabled_ = false;
    const std::string application_label_;
    const std::size_t application_limit_;
    const DataRequest application_request_;
    std::optional<std::string> mavlink_bridge_socket_path_;
    std::unique_ptr<BoardMavlinkBridgeClient> mavlink_bridge_client_;
    std::string mavlink_data_channel_label_;
    UINT32 video_bitrate_bps_ = 0;
    bool isolate_video_peers_ = false;
    bool defer_ice_candidate_signaling_ = false;
    bool gather_ice_before_answer_ = false;

    std::optional<std::string> control_plane_url_;

    PAwsCredentialProvider credential_provider_ = nullptr;
    SIGNALING_CLIENT_HANDLE signaling_client_handle_ = INVALID_SIGNALING_CLIENT_HANDLE_VALUE;
    std::atomic_bool signaling_connected_{false};
    ChannelInfo channel_info_{};
    SignalingClientInfo client_info_{};
    SignalingClientCallbacks signaling_client_callbacks_{};

    bool started_ = false;
    bool stopping_ = true;
    bool recreate_signaling_client_ = false;

    std::thread cleanup_thread_;
    std::uint64_t last_mavlink_diagnostic_ms_ = 0;
    std::mutex state_lock_;
    std::condition_variable wake_condition_;
    std::mutex signaling_client_lock_;
    std::mutex error_lock_;
    std::optional<std::string> fatal_error_;
    UINT32 viewer_count_ = 0;
    std::unordered_map<std::string, std::shared_ptr<StreamingSession>> sessions_by_peer_;
    std::unordered_map<std::string, std::deque<PendingIceMessage>> pending_ice_by_peer_;
};

}  // namespace

std::unique_ptr<KvsSession> CreateKvsSession(const RuntimeConfig& config, const AwsCredentials& credentials) {
    return std::make_unique<RealKvsSession>(config, credentials);
}

std::unique_ptr<KvsSession> CreateKvsDataSession(RuntimeConfig config, const AwsCredentials& credentials,
                                                std::string label, std::size_t message_limit, DataRequest request) {
    if (label.empty() || !message_limit || message_limit > MAX_UINT32 || !request ||
        config.board_video_bridge_socket_path || config.mavlink_bridge_socket_path || config.mcp_data_channel_enabled) {
        throw std::invalid_argument("invalid data-only KVS session configuration");
    }
    config.session_kind = KvsSessionKind::kDataOnly;
    return std::make_unique<RealKvsSession>(config, credentials, nullptr, std::move(label), message_limit, std::move(request));
}

std::unique_ptr<KvsSession> CreateKvsSessionWithMavlinkBridge(
    const RuntimeConfig& config,
    const AwsCredentials& credentials,
    std::unique_ptr<BoardMavlinkBridgeClient> bridge
) {
    if (!bridge || config.session_kind != KvsSessionKind::kMavlinkControl || config.mavlink_bridge_socket_path) {
        throw std::invalid_argument("an in-process bridge requires a MAVLink session without a bridge socket");
    }
    return std::make_unique<RealKvsSession>(config, credentials, std::move(bridge));
}

}  // namespace txing::board::kvs_master
