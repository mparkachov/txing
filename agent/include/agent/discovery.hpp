#pragma once

#include "agent/core.hpp"
#include <map>
#include <variant>

namespace txing::agent {
struct DiscoveryField {
    std::string name;
    unsigned type = 0, array_length = 0;
};
struct DiscoveryMessage {
    std::uint32_t id = 0;
    std::string name;
    std::uint8_t system = 0, component = 0;
    Time received{};
    std::vector<DiscoveryField> fields;
};
struct VehicleDiscovery {
    bool available = false;
    std::uint64_t identity_generation = 0;
    std::string availability = "peer_unavailable";
    std::uint8_t system = 0, component = 0, vehicle_type = 0, autopilot = 0;
    Time heartbeat_received{};
    bool armed = false;
    std::optional<std::uint32_t> custom_mode;
    std::optional<std::uint64_t> advertised_capabilities;
    Time capabilities_received{};
    std::vector<DiscoveryMessage> observed;
};
using TelemetryValue = std::variant<std::int64_t, std::uint64_t, double, std::string>;
struct TelemetryLookup {
    std::string availability;
    std::uint8_t system = 0, component = 0;
    Time received{}, heartbeat_received{};
    std::vector<TelemetryValue> values;
};

// One instance per device session. Generations fence callbacks from retired peers.
class Discovery {
public:
    explicit Discovery(bool position_qualified = false) : position_qualified_(position_qualified) {}
    std::uint64_t begin();
    void end();
    void observe(std::uint64_t generation, const Bytes&, Time received);
    VehicleDiscovery identity(Time now) const;
    VehicleDiscovery snapshot(Time now) const;
    TelemetryLookup telemetry(const std::string& message, const std::string& field,
                              Time now, std::chrono::milliseconds max_age) const;
private:
    mutable std::mutex mutex_;
    std::uint64_t generation_ = 0;
    std::uint64_t identity_generation_ = 0;
    bool active_ = false, identified_ = false;
    bool position_qualified_ = false;
    VehicleDiscovery vehicle_;
    std::map<std::uint32_t, DiscoveryMessage> observed_;
    std::map<std::uint32_t, Bytes> payloads_;
    VehicleDiscovery identity_locked(Time now) const;
};
}
