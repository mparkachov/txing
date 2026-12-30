#include "agent/discovery.hpp"
#include <mavlink/v2.0/common/mavlink.h>
#include <algorithm>
#include <cstdlib>
#include <iostream>

using namespace txing::agent;
using namespace std::chrono_literals;
static void require(bool condition, const char* message) {
    if (!condition) { std::cerr << message << '\n'; std::exit(1); }
}
static Bytes encode(const mavlink_message_t& message) {
    Bytes bytes(MAVLINK_MAX_PACKET_LEN);
    bytes.resize(mavlink_msg_to_send_buffer(bytes.data(), &message)); return bytes;
}
static Bytes heartbeat(unsigned type, unsigned system = 1) {
    mavlink_message_t message{};
    mavlink_msg_heartbeat_pack(system, 1, &message, type, MAV_AUTOPILOT_ARDUPILOTMEGA, 0, 0, MAV_STATE_ACTIVE);
    return encode(message);
}
static Bytes position(std::int32_t lat = 10000000, std::int32_t lon = 20000000) {
    mavlink_message_t message{};
    mavlink_msg_global_position_int_pack(1, 1, &message, 42, lat, lon, 0, 0, 0, 0, 0, 0);
    return encode(message);
}
static Bytes capabilities() {
    mavlink_message_t message{};
    mavlink_autopilot_version_t version{};
    version.capabilities = MAV_PROTOCOL_CAPABILITY_MISSION_INT;
    mavlink_msg_autopilot_version_encode(1, 1, &message, &version);
    return encode(message);
}
int main() {
    const auto now = Time{} + 100s;
    Discovery discovery(true);
    {
        const auto generation = discovery.begin();
        mavlink_message_t msg{};
        mavlink_msg_heartbeat_pack(1, 1, &msg, MAV_TYPE_QUADROTOR, MAV_AUTOPILOT_ARDUPILOTMEGA,
            MAV_MODE_FLAG_CUSTOM_MODE_ENABLED | MAV_MODE_FLAG_SAFETY_ARMED, 4, MAV_STATE_ACTIVE);
        discovery.observe(generation, encode(msg), now);
        const auto reference = discovery.identity(now);
        require(reference.armed && reference.custom_mode == 4, "armed Guided heartbeat unavailable");
        discovery.observe(generation, heartbeat(MAV_TYPE_QUADROTOR), now + 1s);
        const auto next = discovery.identity(now + 1s);
        require(!next.armed && !next.custom_mode, "heartbeat retained a previously valid custom mode");
        discovery.end();
    }
    auto old = discovery.begin();
    discovery.observe(old, heartbeat(MAV_TYPE_GROUND_ROVER), now);
    auto rover = discovery.snapshot(now + 1s);
    require(rover.available && rover.vehicle_type == MAV_TYPE_GROUND_ROVER, "rover identity");
    require(!rover.advertised_capabilities && rover.observed.size() == 1, "unknown advertised capabilities");
    require(rover.observed.front().name == "HEARTBEAT" && !rover.observed.front().fields.empty(), "dialect fields");
    auto bad = position(); bad[10] ^= 0x80;
    discovery.observe(old, bad, now + 1s);
    require(discovery.snapshot(now + 1s).observed.size() == 1, "bad CRC ignored");
    require(discovery.snapshot(now + 15s).availability == "heartbeat_stale", "silent vehicle unavailable");
    discovery.end();
    auto current = discovery.begin();
    discovery.observe(old, heartbeat(MAV_TYPE_GROUND_ROVER), now + 16s);
    require(discovery.snapshot(now + 16s).availability == "heartbeat_unavailable", "retired peer fenced");
    discovery.observe(current, heartbeat(MAV_TYPE_QUADROTOR), now + 16s);
    discovery.observe(current, position(), now + 17s);
    discovery.observe(current, capabilities(), now + 17s);
    auto copter = discovery.snapshot(now + 17s);
    require(copter.available && copter.vehicle_type == MAV_TYPE_QUADROTOR && copter.observed.size() == 3, "copter observations");
    require(copter.advertised_capabilities == MAV_PROTOCOL_CAPABILITY_MISSION_INT && copter.capabilities_received == now + 17s, "advertised capabilities remain separate");
    require(std::any_of(copter.observed.begin(), copter.observed.end(), [](const auto& m) { return m.name == "GLOBAL_POSITION_INT"; }), "position described");
    const auto lat = discovery.telemetry("GLOBAL_POSITION_INT", "lat", now + 17s, 2s);
    require(lat.availability == "available" && std::get<std::int64_t>(lat.values.at(0)) == 10000000 && lat.system == 1 &&
            lat.heartbeat_received == now + 16s, "typed position field retains the heartbeat timestamp");
    require(discovery.telemetry("GLOBAL_POSITION_INT", "lat", now + 19s, 10s).availability == "heartbeat_stale", "position requires fresh heartbeat");
    require(discovery.telemetry("GLOBAL_POSITION_INT", "missing", now + 17s, 2s).availability == "unknown_field", "unknown field");
    discovery.observe(current, heartbeat(MAV_TYPE_QUADROTOR), now + 18s);
    require(discovery.telemetry("GLOBAL_POSITION_INT", "lat", now + 19s, 10s).availability == "stale", "position expires at two seconds");
    discovery.observe(current, position(900000001), now + 18s);
    require(discovery.telemetry("GLOBAL_POSITION_INT", "lat", now + 18s, 2s).availability == "invalid_position", "invalid coordinate rejected");
    Discovery unqualified;
    const auto unqualified_peer = unqualified.begin();
    unqualified.observe(unqualified_peer, heartbeat(MAV_TYPE_GROUND_ROVER), now);
    unqualified.observe(unqualified_peer, position(), now);
    require(unqualified.telemetry("GLOBAL_POSITION_INT", "lat", now, 2s).availability == "position_unqualified", "unqualified rover position");
    discovery.observe(current, heartbeat(MAV_TYPE_GROUND_ROVER, 2), now + 18s);
    auto replacement = discovery.snapshot(now + 18s);
    require(replacement.system == 2 && replacement.observed.size() == 1 && !replacement.advertised_capabilities, "identity replacement clears evidence");
    discovery.end();
    require(discovery.snapshot(now + 18s).availability == "peer_unavailable" && discovery.snapshot(now + 18s).observed.empty(), "end clears evidence");
}
