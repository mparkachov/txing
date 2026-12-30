#pragma once

#include "agent/live_chat_status.hpp"
#include <aws/core/auth/AWSCredentialsProvider.h>
#include <aws/core/client/ClientConfiguration.h>
#include <iosfwd>

namespace txing::agent {
LiveBackend parse_delegation_model(const std::string&);
LiveBackend read_delegation_model(const std::string& device_type, const Aws::Client::ClientConfiguration&,
                                  const std::shared_ptr<Aws::Auth::AWSCredentialsProvider>&);
const char* delegation_parameter(const std::string& device_type);

// One private datagram channel per isolated listener. Only the hosting thread
// drives authority. The observation thread can supply simulator telemetry.
class McpLease {
public:
    void start(int fd);
    void reset();
    void observe(const Bytes&);
    void drive(Session&, Time, bool verified, std::uint64_t turn, std::uint64_t viewer, std::uint64_t completed);
private:
    enum class Phase { passive, observing, pending, held };
    void finish(Session&, bool completed_disarmed = false);
    std::mutex mutex_;
    int fd_ = -1;
    bool changed_ = false;
    Phase phase_ = Phase::passive;
    Time deadline_{}, contact_{};
    std::uint64_t generation_ = 0, turn_ = 0, viewer_ = 0, retired_ = 0;
    bool between_turns_ = false;
};

// One supervised connector for the restored assignment.
class HostedMcp final : public Operator {
public:
    HostedMcp(Operator&, std::string run, bool simulator, std::ostream&);
    ~HostedMcp();
    bool tick(Time, bool eligible);
    bool available() const;
    std::string binding() const;
    McpLease& lease();
    void stop() noexcept;
    void telemetry(const Bytes&) override;
    void video(const EncodedVideo&) override;
    void connection(Stream, Connection, const std::string&) override;
    void control(bool, const std::string&) override;
    void mcp_control(bool, const std::string&) override;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
