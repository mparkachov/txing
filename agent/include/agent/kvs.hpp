#pragma once
#include "agent/core.hpp"
#include "agent/conversation_auth.hpp"
#include "agent/harness_conversation.hpp"
#include "agent/harness_provider.hpp"
#include <aws/core/auth/AWSCredentialsProvider.h>
extern "C" {
#include <com/amazonaws/kinesis/video/common/Include.h>
#include <com/amazonaws/kinesis/video/webrtcclient/Include.h>
}

namespace txing::agent {
void check_kvs(STATUS, const char* operation);
class KvsRuntime {
public:
    KvsRuntime();
    ~KvsRuntime();
    KvsRuntime(const KvsRuntime&) = delete;
    KvsRuntime& operator=(const KvsRuntime&) = delete;
};
// One adapter per signaling client. Follows the KVS provider ownership model:
// SDK requests fresh credentials before signing; borrowed result lives until
// the next refresh or adapter destruction, after signaling has been joined.
class Credentials final : public AwsCredentialProvider {
public:
    explicit Credentials(std::shared_ptr<Aws::Auth::AWSCredentialsProvider>);
    ~Credentials();
    std::string error() const;
private:
    static STATUS get(PAwsCredentialProvider, PAwsCredentials*) noexcept;
    std::shared_ptr<Aws::Auth::AWSCredentialsProvider> source_;
    PAwsCredentials current_ = nullptr;
    mutable std::mutex mutex_;
    std::string error_;
};
std::unique_ptr<Transport> make_kvs_transport(std::shared_ptr<Aws::Auth::AWSCredentialsProvider>);
RtcConfiguration kvs_ice_configuration(SIGNALING_CLIENT_HANDLE, const TransportConfig&);

inline constexpr char conversation_channel_label[] = "txing.conversation.v1";

class ConversationMaster {
public:
    using Verify = std::function<bool()>;
    using PrepareAuthentication = std::function<AuthenticateConversation()>;
    struct ParameterGrant {
        std::function<std::uint64_t()> enable;
        std::function<void(std::uint64_t)> disable;
        std::function<std::string(std::uint64_t)> status;
    };
    struct Harness {
        Session* session;
        std::string arn;
        // Optional in-process test observer. No payload is logged or sent to a client.
        std::function<void(const std::string&, const std::string&)> observe_tool;
        // Pinned at activation; privacy authorization is checked separately per invocation.
        HarnessSettings settings;
        // Optional turn handler for an authenticated local Office connection.
        std::function<HarnessAnswer(const std::string&, Time, const Verify&)> local_turn;
        bool local_camera;
    };
    using LocalSignal = std::function<void(const std::string&, const std::string&, const std::string&)>;
    ConversationMaster(TransportConfig, std::string thing, std::string run,
                       std::shared_ptr<Aws::Auth::AWSCredentialsProvider>, Verify authorized, Verify verify_assignment,
                       PrepareAuthentication, ParameterGrant = {}, Harness = {}, LocalSignal = {});
    ~ConversationMaster();
    void stop() noexcept;
    // Available only when constructed with an explicit local signaling callback.
    void local_signal(const std::string& viewer, const std::string& type, const std::string& payload);
private:
    friend void test_conversation_master();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// The production peer engine can also be connected to an in-process SDK peer
// for transport tests, without contacting AWS or substituting a fake WebRTC.
class Peer {
public:
    using Candidate = std::function<void(std::string)>;
    Peer(const TransportConfig&, const RtcConfiguration&, TransportEvents,
         Candidate, std::function<void(Connection)>, bool opus = false,
         std::optional<Role> video_role = {});
    ~Peer();
    Peer(const Peer&) = delete;
    Peer& operator=(const Peer&) = delete;
    std::string description(bool offer);
    void remote_description(const std::string&);
    void start_gathering_offer();
    std::optional<std::string> gathered_offer();
    void remote_answer(const std::string& sdp);
    void candidate(const std::string&);
    bool send(const Bytes&, bool);
    bool send_silence(std::uint64_t presentation_100ns);
    bool send_video(const EncodedVideo&, bool keyframe = true);
    // Numeric transport counters only; no addresses, labels or peer content.
    std::string diagnostics();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
