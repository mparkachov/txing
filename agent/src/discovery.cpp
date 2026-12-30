#include "agent/discovery.hpp"
#define MAVLINK_USE_MESSAGE_INFO
#include <mavlink/v2.0/common/mavlink.h>
#include <algorithm>
#include <cstring>
#include <cmath>

namespace txing::agent {
using namespace std::chrono_literals;

std::uint64_t Discovery::begin() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++generation_; ++identity_generation_; active_ = true; identified_ = false;
    vehicle_ = {}; observed_.clear(); payloads_.clear(); return generation_;
}
void Discovery::end() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++generation_; ++identity_generation_; active_ = false; identified_ = false;
    vehicle_ = {}; observed_.clear(); payloads_.clear();
}
void Discovery::observe(std::uint64_t generation, const Bytes& bytes, Time received) {
    if (!valid_mavlink2(bytes)) return;
    mavlink_message_t buffer{}, message{};
    mavlink_status_t status{}, result_status{};
    std::uint8_t result = MAVLINK_FRAMING_INCOMPLETE;
    for (auto byte : bytes) result = mavlink_frame_char_buffer(&buffer, &status, byte, &message, &result_status);
    if (result != MAVLINK_FRAMING_OK || !message.sysid || !message.compid) return;
    const auto* info = mavlink_get_message_info_by_id(message.msgid);
    if (!info) return;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!active_ || generation != generation_) return;
    if (message.msgid == MAVLINK_MSG_ID_HEARTBEAT && message.compid == MAV_COMP_ID_AUTOPILOT1) {
        mavlink_heartbeat_t heartbeat{};
        mavlink_msg_heartbeat_decode(&message, &heartbeat);
        if (heartbeat.autopilot == MAV_AUTOPILOT_INVALID) return;
        if (identified_ && (vehicle_.system != message.sysid || vehicle_.component != message.compid ||
                            vehicle_.vehicle_type != heartbeat.type || vehicle_.autopilot != heartbeat.autopilot)) {
            ++identity_generation_; vehicle_ = {}; observed_.clear(); payloads_.clear();
        }
        identified_ = true;
        vehicle_.system = message.sysid; vehicle_.component = message.compid;
        vehicle_.vehicle_type = heartbeat.type; vehicle_.autopilot = heartbeat.autopilot;
        vehicle_.heartbeat_received = received;
        vehicle_.armed = heartbeat.base_mode & MAV_MODE_FLAG_SAFETY_ARMED;
        vehicle_.custom_mode.reset();
        if (heartbeat.autopilot == MAV_AUTOPILOT_ARDUPILOTMEGA &&
            (heartbeat.type == MAV_TYPE_QUADROTOR || heartbeat.type == MAV_TYPE_GROUND_ROVER) &&
            (heartbeat.base_mode & MAV_MODE_FLAG_CUSTOM_MODE_ENABLED)) vehicle_.custom_mode = heartbeat.custom_mode;
    }
    if (!identified_ || message.sysid != vehicle_.system || message.compid != vehicle_.component) return;
    if (message.msgid == MAVLINK_MSG_ID_AUTOPILOT_VERSION) {
        mavlink_autopilot_version_t version{};
        mavlink_msg_autopilot_version_decode(&message, &version);
        vehicle_.advertised_capabilities = version.capabilities;
        vehicle_.capabilities_received = received;
    }
    auto [entry, inserted] = observed_.try_emplace(message.msgid);
    auto& observation = entry->second;
    if (inserted) {
        observation.id = message.msgid; observation.name = info->name;
        observation.system = message.sysid; observation.component = message.compid;
        for (unsigned i = 0; i < info->num_fields; ++i) {
            const auto& field = info->fields[i];
            observation.fields.push_back({field.name, static_cast<unsigned>(field.type), field.array_length});
        }
    }
    observation.received = received;
    // Parameter values are accessed only through the separately authorized
    // parameter interface, never the generic passive telemetry lookup.
    if (message.msgid != MAVLINK_MSG_ID_PARAM_VALUE && message.msgid != MAVLINK_MSG_ID_PARAM_EXT_VALUE) {
        const auto* payload = reinterpret_cast<const std::uint8_t*>(_MAV_PAYLOAD(&message));
        payloads_[message.msgid].assign(payload, payload + MAVLINK_MAX_PAYLOAD_LEN);
    }
}
VehicleDiscovery Discovery::identity_locked(Time now) const {
    VehicleDiscovery result = vehicle_;
    result.identity_generation = identity_generation_;
    // A connected data channel alone does not establish a live vehicle.
    result.available = active_ && identified_ && now >= vehicle_.heartbeat_received &&
                       now - vehicle_.heartbeat_received < 15s;
    result.availability = !active_ ? "peer_unavailable" : !identified_ ? "heartbeat_unavailable" :
                          result.available ? "available" : "heartbeat_stale";
    return result;
}
VehicleDiscovery Discovery::identity(Time now) const {
    std::lock_guard<std::mutex> lock(mutex_); return identity_locked(now);
}
VehicleDiscovery Discovery::snapshot(Time now) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto result = identity_locked(now);
    for (const auto& entry : observed_) result.observed.push_back(entry.second);
    return result;
}
TelemetryLookup Discovery::telemetry(const std::string& name, const std::string& field_name,
                                      Time now, std::chrono::milliseconds max_age) const {
    std::lock_guard<std::mutex> lock(mutex_);
    TelemetryLookup result;
    if (!active_) { result.availability = "peer_unavailable"; return result; }
    if (!identified_ || now < vehicle_.heartbeat_received || now - vehicle_.heartbeat_received >= 15s) {
        result.availability = "heartbeat_unavailable"; return result;
    }
    const auto* info = mavlink_get_message_info_by_name(name.c_str());
    if (!info) { result.availability = "unknown_message"; return result; }
    const mavlink_field_info_t* field = nullptr;
    for (unsigned i = 0; i < info->num_fields; ++i)
        if (field_name == info->fields[i].name) { field = &info->fields[i]; break; }
    if (!field) { result.availability = "unknown_field"; return result; }
    const auto observation = observed_.find(info->msgid);
    const auto payload = payloads_.find(info->msgid);
    if (observation == observed_.end() || payload == payloads_.end()) {
        result.availability = "not_observed"; return result;
    }
    result.system = observation->second.system; result.component = observation->second.component;
    result.received = observation->second.received;
    result.heartbeat_received = vehicle_.heartbeat_received;
    if (info->msgid == MAVLINK_MSG_ID_GLOBAL_POSITION_INT) {
        if (!position_qualified_) { result.availability = "position_unqualified"; return result; }
        if (now - vehicle_.heartbeat_received >= 2500ms) { result.availability = "heartbeat_stale"; return result; }
        max_age = std::min(max_age, std::chrono::milliseconds(2000));
        const auto read_i32 = [&](unsigned offset) {
            std::uint32_t bits = 0;
            for (unsigned i = 0; i < 4; ++i) bits |= static_cast<std::uint32_t>(payload->second[offset + i]) << (8 * i);
            std::int32_t value; std::memcpy(&value, &bits, sizeof(value)); return value;
        };
        const auto lat = read_i32(4), lon = read_i32(8);
        if (lat < -900000000 || lat > 900000000 || lon < -1800000000 || lon > 1800000000) {
            result.availability = "invalid_position"; return result;
        }
    }
    if (max_age <= 0ms || now < result.received || now - result.received >= max_age) {
        result.availability = "stale"; return result;
    }
    unsigned size = 0;
    switch (field->type) {
        case MAVLINK_TYPE_CHAR: case MAVLINK_TYPE_UINT8_T: case MAVLINK_TYPE_INT8_T: size = 1; break;
        case MAVLINK_TYPE_UINT16_T: case MAVLINK_TYPE_INT16_T: size = 2; break;
        case MAVLINK_TYPE_UINT32_T: case MAVLINK_TYPE_INT32_T: case MAVLINK_TYPE_FLOAT: size = 4; break;
        case MAVLINK_TYPE_UINT64_T: case MAVLINK_TYPE_INT64_T: case MAVLINK_TYPE_DOUBLE: size = 8; break;
        default: result.availability = "unsupported_type"; return result;
    }
    const unsigned count = field->array_length ? field->array_length : 1;
    if (field->wire_offset + size * count > payload->second.size()) {
        result.availability = "invalid_field"; return result;
    }
    if (field->type == MAVLINK_TYPE_CHAR) {
        const auto* start = reinterpret_cast<const char*>(payload->second.data() + field->wire_offset);
        std::size_t length = 0; while (length < count && start[length]) ++length;
        result.values.emplace_back(std::string(start, length));
    } else for (unsigned i = 0; i < count; ++i) {
        std::uint64_t bits = 0;
        for (unsigned j = 0; j < size; ++j)
            bits |= static_cast<std::uint64_t>(payload->second[field->wire_offset + i * size + j]) << (j * 8);
        if (field->type == MAVLINK_TYPE_FLOAT) {
            const auto word = static_cast<std::uint32_t>(bits); float value; std::memcpy(&value, &word, sizeof(value));
            if (!std::isfinite(value)) { result.values.clear(); result.availability = "invalid_value"; return result; }
            result.values.emplace_back(static_cast<double>(value));
        } else if (field->type == MAVLINK_TYPE_DOUBLE) {
            double value; std::memcpy(&value, &bits, sizeof(value));
            if (!std::isfinite(value)) { result.values.clear(); result.availability = "invalid_value"; return result; }
            result.values.emplace_back(value);
        } else if (field->type == MAVLINK_TYPE_INT8_T || field->type == MAVLINK_TYPE_INT16_T ||
                   field->type == MAVLINK_TYPE_INT32_T || field->type == MAVLINK_TYPE_INT64_T) {
            if (size < 8 && (bits & (std::uint64_t{1} << (size * 8 - 1)))) bits |= (~std::uint64_t{0}) << (size * 8);
            std::int64_t value; std::memcpy(&value, &bits, sizeof(value)); result.values.emplace_back(value);
        } else result.values.emplace_back(bits);
    }
    result.availability = "available";
    return result;
}
}
