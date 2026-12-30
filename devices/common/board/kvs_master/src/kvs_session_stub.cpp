#include "kvs_master/kvs_session.hpp"

#include <memory>
#include <stdexcept>

namespace txing::board::kvs_master {
namespace {

class StubKvsSession final : public KvsSession {
  public:
    void Start() override {
        started_ = true;
    }

    SignalingStatus SignalingState() noexcept override { return SignalingStatus::offline; }

    void PushH264AccessUnit(
        const std::uint8_t* data,
        std::size_t len,
        std::uint64_t /*presentation_ts_100ns*/,
        std::uint64_t /*duration_100ns*/,
        bool /*is_keyframe*/
    ) override {
        if (!started_ || data == nullptr || len == 0) {
            throw std::runtime_error("stub KVS session is not ready");
        }
    }

    void Stop() noexcept override {
        started_ = false;
    }

    std::optional<std::string> TakeFatalError() override {
        return std::nullopt;
    }

  private:
    bool started_ = false;
};

}  // namespace

std::unique_ptr<KvsSession> CreateKvsSession(const RuntimeConfig&, const AwsCredentials&) {
    return std::make_unique<StubKvsSession>();
}

std::unique_ptr<KvsSession> CreateKvsDataSession(RuntimeConfig, const AwsCredentials&,
                                                std::string, std::size_t, DataRequest) {
    throw std::runtime_error("an application data channel requires the real KVS SDK");
}

std::unique_ptr<KvsSession> CreateKvsSessionWithMavlinkBridge(
    const RuntimeConfig&, const AwsCredentials&, std::unique_ptr<BoardMavlinkBridgeClient>
) {
    throw std::runtime_error("an in-process MAVLink bridge requires the real KVS SDK");
}

}  // namespace txing::board::kvs_master
