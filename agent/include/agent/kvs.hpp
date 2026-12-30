#pragma once
#include "agent/core.hpp"
#include "agent/conversation_auth.hpp"
#include "agent/conversation_answer.hpp"
#include "agent/live_chat_status.hpp"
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
    struct Chat {
        Session* session;
        std::function<ChatAnswer(const std::string&, Time, const Verify&, LiveTurnOptions)> turn_handler;
        bool direct_camera;
        std::function<LiveChatStatus()> live_status;
    };
    ConversationMaster(TransportConfig, std::string thing, std::string run,
                       std::shared_ptr<Aws::Auth::AWSCredentialsProvider>, Verify authorized, Verify verify_assignment,
                       PrepareAuthentication, ParameterGrant = {}, Chat = {});
    ~ConversationMaster();
    bool serving() const;
    std::uint64_t connected_viewer() const;
    void stop() noexcept;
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
         Candidate, std::function<void(Connection)>);
    ~Peer();
    Peer(const Peer&) = delete;
    Peer& operator=(const Peer&) = delete;
    std::string description(bool offer);
    void remote_description(const std::string&);
    void candidate(const std::string&);
    bool send(const Bytes&, bool);
    bool send_video(const EncodedVideo&, bool keyframe = true);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
