#pragma once

#include "agent/core.hpp"
#include <map>
#include <unordered_map>
#include <variant>

namespace txing::agent {
struct ParameterObservation {
    std::string name;
    std::uint32_t value_bits = 0;
    std::uint8_t type = 0, system = 0, component = 0;
    std::uint16_t index = 0, count = 0;
    Time received{};
};
struct ParameterInventorySnapshot {
    bool complete = false;
    bool inconsistent = false;
    bool limit_exceeded = false;
    std::vector<ParameterObservation> entries;
};
struct ParameterQueryResult {
    std::string availability;
    std::uint64_t peer_generation = 0;
    std::uint64_t identity_generation = 0;
    std::uint8_t system = 0, component = 0, vehicle_type = 0, autopilot = 0;
    struct Name { std::string name; std::uint16_t index = 0; Time received{}; };
    struct Search { bool complete = false, inconsistent = false, limit_exceeded = false; std::vector<Name> entries; } inventory;
    std::optional<ParameterObservation> value;
    std::string value_availability;
    std::string encoding;
    std::optional<std::variant<std::int64_t, std::uint64_t, double>> decoded_value;
};

// Correlates only replies to an already-authorized query. This class never
// acquires control, sends traffic, or infers the device's value encoding.
class ParameterInventory {
public:
    void reset(std::uint64_t peer_generation);
    bool begin_list(std::uint64_t peer_generation, std::uint8_t system, std::uint8_t component);
    bool begin_read(std::uint64_t peer_generation, std::uint8_t system, std::uint8_t component, std::string name);
    void cancel();
    void observe(std::uint64_t peer_generation, const Bytes&, Time received);
    ParameterInventorySnapshot snapshot() const;
    bool complete() const;
    std::optional<ParameterObservation> read_result() const;
private:
    mutable std::mutex mutex_;
    std::uint64_t generation_ = 0;
    std::uint8_t system_ = 0, component_ = 0;
    enum class Mode { none, list, read } mode_ = Mode::none;
    std::string name_;
    std::optional<std::uint16_t> expected_;
    bool inconsistent_ = false;
    bool limit_exceeded_ = false;
    std::map<std::uint16_t, ParameterObservation> entries_;
    std::unordered_map<std::string, std::uint16_t> names_;
    std::optional<ParameterObservation> read_;
};
}
