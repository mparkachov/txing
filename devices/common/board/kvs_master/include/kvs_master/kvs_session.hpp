#ifndef TXING_BOARD_KVS_MASTER_KVS_SESSION_HPP
#define TXING_BOARD_KVS_MASTER_KVS_SESSION_HPP

#include "kvs_master/aws_env.hpp"
#include "kvs_master/board_mavlink_bridge.hpp"
#include "kvs_master/config.hpp"
#include "kvs_master/signaling_health.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>

namespace txing::board::kvs_master {

using DataRequest = std::function<std::optional<std::string>(std::string_view peer, std::string_view request)>;

class KvsSession {
  public:
    virtual ~KvsSession() = default;

    virtual void Start() = 0;
    virtual SignalingStatus SignalingState() noexcept = 0;
    virtual void PushH264AccessUnit(
        const std::uint8_t* data,
        std::size_t len,
        std::uint64_t presentation_ts_100ns,
        std::uint64_t duration_100ns,
        bool is_keyframe
    ) = 0;
    virtual void Stop() noexcept = 0;
    virtual std::optional<std::string> TakeFatalError() = 0;
};

std::unique_ptr<KvsSession> CreateKvsSession(const RuntimeConfig& config, const AwsCredentials& credentials);

std::unique_ptr<KvsSession> CreateKvsDataSession(RuntimeConfig config, const AwsCredentials& credentials,
                                                std::string label, std::size_t message_limit, DataRequest request);
std::unique_ptr<KvsSession> CreateKvsSessionWithMavlinkBridge(
    const RuntimeConfig& config,
    const AwsCredentials& credentials,
    std::unique_ptr<BoardMavlinkBridgeClient> bridge
);

}  // namespace txing::board::kvs_master

#endif
