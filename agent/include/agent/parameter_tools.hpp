#pragma once

#include "agent/parameter_inventory.hpp"

namespace txing::agent {
class ParameterTools {
public:
    std::uint64_t enable();
    void disable(std::uint64_t);
    void cancel(std::uint64_t);
    bool query(std::uint64_t, std::string, std::string filter = {});
    std::shared_ptr<const ParameterQueryResult> result(std::uint64_t, const Session&) const;
    std::string status(std::uint64_t, const Session&) const;
    void observe(std::uint64_t generation, Bytes bytes, Time received);
    void drive(Session&, Time);
    void shutdown();
private:
    struct Incoming { std::uint64_t generation; Bytes bytes; Time received; };
    mutable std::mutex mutex_;
    std::uint64_t next_grant_ = 0, grant_ = 0, active_grant_ = 0, peer_ = 0, identity_ = 0;
    std::uint8_t system_ = 0, component_ = 0, vehicle_type_ = 0, autopilot_ = 0;
    enum class Phase { idle, waiting_lease, waiting_value } phase_ = Phase::idle;
    bool queued_ = false;
    bool stopped_ = false;
    std::atomic<bool> listening_{false};
    std::string name_;
    std::string filter_;
    Time deadline_{}, sent_at_{};
    std::shared_ptr<ParameterQueryResult> result_;
    ParameterInventory inventory_;
    Queue<Incoming> incoming_{4096, 2 * 1024 * 1024};
};
}
