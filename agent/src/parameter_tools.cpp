#include "agent/parameter_tools.hpp"
#include "agent/discovery.hpp"
#include <mavlink/v2.0/common/mavlink.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace txing::agent {
using namespace std::chrono_literals;
static char ascii_lower(unsigned char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c); }
static void decode_parameter(ParameterQueryResult& result, const ParameterObservation& observation,
                             std::optional<std::uint64_t> capabilities, std::uint8_t autopilot) {
    float wire; std::memcpy(&wire, &observation.value_bits, sizeof(wire));
    if (observation.type == MAV_PARAM_TYPE_REAL32) {
        result.encoding = "float32";
        if (!std::isfinite(wire)) { result.value_availability = "invalid_value"; return; }
        result.decoded_value = static_cast<double>(wire); result.value_availability = "available"; return;
    }
    const bool bytewise = capabilities && (*capabilities & MAV_PROTOCOL_CAPABILITY_PARAM_ENCODE_BYTEWISE);
    const bool advertised_cast = capabilities && (*capabilities & MAV_PROTOCOL_CAPABILITY_PARAM_ENCODE_C_CAST);
    // ArduPilot uses C casts but commonly omits the corresponding capability
    // bit. Use the live, generation-bound HEARTBEAT identity as the documented
    // compatibility fallback; conflicting advertisements remain ambiguous.
    const bool ardupilot_fallback = !bytewise && !advertised_cast && autopilot == MAV_AUTOPILOT_ARDUPILOTMEGA;
    const bool c_cast = advertised_cast || ardupilot_fallback;
    if (bytewise == c_cast) { result.encoding = "unknown"; result.value_availability = "encoding_unknown"; return; }
    result.encoding = bytewise ? "bytewise" : ardupilot_fallback ? "c_cast_ardupilot" : "c_cast";
    unsigned width = 0; bool is_signed = false;
    switch (observation.type) {
        case MAV_PARAM_TYPE_UINT8: width = 8; break;
        case MAV_PARAM_TYPE_INT8: width = 8; is_signed = true; break;
        case MAV_PARAM_TYPE_UINT16: width = 16; break;
        case MAV_PARAM_TYPE_INT16: width = 16; is_signed = true; break;
        case MAV_PARAM_TYPE_UINT32: width = 32; break;
        case MAV_PARAM_TYPE_INT32: width = 32; is_signed = true; break;
        default: result.value_availability = "unsupported_type"; return;
    }
    if (c_cast) {
        const double value = wire;
        const double min = is_signed ? -std::ldexp(1.0, width - 1) : 0;
        const double max_exclusive = std::ldexp(1.0, width - (is_signed ? 1 : 0));
        if (!std::isfinite(value) || std::trunc(value) != value || value < min || value >= max_exclusive) {
            result.value_availability = "invalid_value"; return;
        }
        if (is_signed) result.decoded_value = static_cast<std::int64_t>(value);
        else result.decoded_value = static_cast<std::uint64_t>(value);
    } else {
        const auto mask = (std::uint64_t{1} << width) - 1;
        auto bits = static_cast<std::uint64_t>(observation.value_bits) & mask;
        if (is_signed) {
            if (bits & (std::uint64_t{1} << (width - 1))) bits |= ~mask;
            std::int64_t value; std::memcpy(&value, &bits, sizeof(value)); result.decoded_value = value;
        } else result.decoded_value = bits;
    }
    result.value_availability = "available";
}
std::uint64_t ParameterTools::enable() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopped_) return 0;
    grant_ = ++next_grant_; queued_ = false; result_.reset(); return grant_;
}
void ParameterTools::disable(std::uint64_t grant) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (grant && grant == grant_) { grant_ = 0; queued_ = false; result_.reset(); }
}
void ParameterTools::cancel(std::uint64_t grant) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (grant && grant == grant_) { queued_ = false; active_grant_ = 0; result_.reset(); }
}
void ParameterTools::shutdown() {
    std::lock_guard<std::mutex> lock(mutex_);
    stopped_ = true; listening_ = false; grant_ = 0; queued_ = false; result_.reset(); inventory_.reset(0); phase_ = Phase::idle;
}
bool ParameterTools::query(std::uint64_t grant, std::string name, std::string filter) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopped_ || !grant || grant != grant_ || queued_ || phase_ != Phase::idle || name.size() > 16 || filter.size() > 64) return false;
    for (const auto c : name) if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7e) return false;
    for (const auto c : filter) if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7e) return false;
    std::transform(filter.begin(), filter.end(), filter.begin(), ascii_lower);
    name_ = std::move(name); filter_ = std::move(filter); queued_ = true; active_grant_ = grant; result_.reset(); return true;
}
std::shared_ptr<const ParameterQueryResult> ParameterTools::result(std::uint64_t grant, const Session& session) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!grant || grant != grant_ || !result_) return nullptr;
    if (result_->availability == "available" || result_->availability == "partial" || result_->availability == "not_found") {
        const auto vehicle = session.discovery_->identity(std::chrono::steady_clock::now());
        if (!vehicle.available || session.evidence_generation_.load() != result_->peer_generation ||
            vehicle.identity_generation != result_->identity_generation ||
            vehicle.system != result_->system || vehicle.component != result_->component ||
            vehicle.vehicle_type != result_->vehicle_type || vehicle.autopilot != result_->autopilot) {
            auto unavailable = std::make_shared<ParameterQueryResult>(); unavailable->availability = "telemetry_unavailable";
            return unavailable;
        }
    }
    return result_;
}
std::string ParameterTools::status(std::uint64_t grant, const Session& session) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!grant || grant != grant_) return "disabled";
    if (!session.evidence_generation_.load() || !session.discovery_->identity(std::chrono::steady_clock::now()).available)
        return "telemetry_unavailable";
    const auto redcon = session.observed_redcon_.load();
    if (redcon < 1 || redcon > session.profile_.highest_control_redcon) return "ineligible_redcon";
    if (session.manual_control_held_.load()) return "manual_busy";
    if (result_ && result_->availability == "lease_busy") return "lease_busy";
    return "ready";
}
void ParameterTools::observe(std::uint64_t generation, Bytes bytes, Time received) {
    if (!listening_ || bytes.size() < 12 || bytes[7] != MAVLINK_MSG_ID_PARAM_VALUE || bytes[8] || bytes[9]) return;
    const auto size = bytes.size(); incoming_.push({generation, std::move(bytes), received}, size + 32);
}
void ParameterTools::drive(Session& session, Time now) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto generation = session.telemetry_.discovery_generation ? session.telemetry_.discovery_generation->load() : 0;
    // The transport can receive a heartbeat after the host sampled its tick
    // time. Use the later monotonic reading when inspecting that observation.
    const auto vehicle = session.discovery_->identity(std::max(now, std::chrono::steady_clock::now()));
    const bool identity_changed = generation != peer_ || vehicle.identity_generation != identity_ || (vehicle.available &&
        (vehicle.system != system_ || vehicle.component != component_ || vehicle.vehicle_type != vehicle_type_ || vehicle.autopilot != autopilot_));
    if (identity_changed) {
        inventory_.reset(generation); peer_ = generation; identity_ = vehicle.identity_generation;
        if (result_ && (result_->availability == "available" || result_->availability == "partial" ||
                        result_->availability == "not_found")) result_.reset();
        system_ = vehicle.system; component_ = vehicle.component;
        vehicle_type_ = vehicle.vehicle_type; autopilot_ = vehicle.autopilot;
        if (phase_ != Phase::idle) session.tool_error_ = "peer_replaced";
    }
    while (auto event = incoming_.pop())
        if (phase_ == Phase::waiting_value && event->received >= sent_at_)
            inventory_.observe(event->generation, event->bytes, event->received);
    auto finish = [&](const std::string& availability) {
        listening_ = false;
        inventory_.cancel();
        if (session.tool_current_) session.lose("parameter lookup complete");
        session.tool_error_.clear(); phase_ = Phase::idle; queued_ = false;
        if (active_grant_ && active_grant_ == grant_) {
            result_ = std::make_shared<ParameterQueryResult>();
            result_->availability = availability;
            result_->peer_generation = peer_; result_->identity_generation = identity_; result_->system = system_; result_->component = component_;
            result_->vehicle_type = vehicle_type_; result_->autopilot = autopilot_;
            const auto snapshot = inventory_.snapshot();
            result_->inventory.complete = snapshot.complete; result_->inventory.inconsistent = snapshot.inconsistent;
            result_->inventory.limit_exceeded = snapshot.limit_exceeded;
            for (const auto& entry : snapshot.entries) {
                auto lowered = entry.name;
                std::transform(lowered.begin(), lowered.end(), lowered.begin(), ascii_lower);
                if (filter_.empty() || lowered.find(filter_) != std::string::npos)
                    result_->inventory.entries.push_back({entry.name, entry.index, entry.received});
            }
        }
    };
    if (phase_ != Phase::idle && (!grant_ || active_grant_ != grant_)) {
        finish("cancelled"); return;
    }
    if (phase_ != Phase::idle && !vehicle.available) session.tool_error_ = "telemetry_unavailable";
    if (phase_ != Phase::idle && !session.tool_error_.empty()) {
        const auto error = session.tool_error_;
        finish(error == "control_busy" ? "lease_busy" : error == "control request timed out" ? "timeout" :
               error == "device posture does not permit control" ? "ineligible_redcon" :
               error == "peer_replaced" || error == "telemetry_unavailable" ? error : "lease_unavailable"); return;
    }
    if (phase_ == Phase::idle && queued_) {
        if (!vehicle.available || !generation) { finish("telemetry_unavailable"); return; }
        const auto cache = inventory_.snapshot();
        if (cache.complete && name_.empty()) { finish("available"); return; }
        if (cache.complete && !name_.empty() && std::none_of(cache.entries.begin(), cache.entries.end(),
            [&](const auto& entry) { return entry.name == name_; })) { finish("not_found"); return; }
        if (!session.has_verification_ || session.lifecycle_.redcon > session.profile_.highest_control_redcon) {
            finish("ineligible_redcon"); return;
        }
        if (session.held_ || !session.pending_id_.empty()) { finish("lease_busy"); return; }
        if (!session.telemetry_.transport || session.telemetry_.transport->state() != Connection::connected) {
            finish("telemetry_unavailable"); return;
        }
        session.tool_current_ = true; session.tool_error_.clear(); session.last_client_ = now;
        phase_ = Phase::waiting_lease; queued_ = false;
        session.request("control.activate", "agent-parameter-query", now);
        return;
    }
    if (phase_ == Phase::waiting_lease && session.held_) {
        mavlink_message_t message{}; mavlink_status_t status{};
        if (name_.empty()) {
            if (!inventory_.begin_list(generation, system_, component_)) { finish("peer_replaced"); return; }
            mavlink_msg_param_request_list_pack_status(255, 190, &status, &message, system_, component_);
        } else {
            if (!inventory_.begin_read(generation, system_, component_, name_)) { finish("invalid_request"); return; }
            char id[16]{}; std::copy(name_.begin(), name_.end(), id);
            mavlink_msg_param_request_read_pack_status(255, 190, &status, &message, system_, component_, id, -1);
        }
        Bytes frame(MAVLINK_MAX_PACKET_LEN); frame.resize(mavlink_msg_to_send_buffer(frame.data(), &message));
        sent_at_ = std::chrono::steady_clock::now();
        listening_ = true;
        if (!session.telemetry_.transport || !session.telemetry_.transport->send(frame, true)) { finish("send_failed"); return; }
        phase_ = Phase::waiting_value; deadline_ = now + 10s; session.last_client_ = now; return;
    }
    if (phase_ == Phase::waiting_value) {
        session.last_client_ = now;
        const auto value = inventory_.read_result();
        if (!name_.empty() && value) {
            finish("available");
            if (result_) { result_->value = value; decode_parameter(*result_, *value, vehicle.advertised_capabilities, vehicle.autopilot); }
        } else if (name_.empty() && inventory_.complete()) finish("available");
        else if (now >= deadline_) {
            const auto snapshot = inventory_.snapshot();
            finish(name_.empty() && (!snapshot.entries.empty() || snapshot.inconsistent || snapshot.limit_exceeded) ? "partial" : "timeout");
        }
    }
}
#ifdef TXING_AGENT_TESTING
void test_parameter_encoding_fallback() {
    ParameterObservation observation{};
    const float value = 42.0f;
    std::memcpy(&observation.value_bits, &value, sizeof(value));
    observation.type = MAV_PARAM_TYPE_UINT32;
    ParameterQueryResult unknown;
    decode_parameter(unknown, observation, std::nullopt, MAV_AUTOPILOT_GENERIC);
    if (unknown.value_availability != "encoding_unknown" || unknown.decoded_value)
        throw std::runtime_error("unknown autopilot must not imply parameter encoding");
    ParameterQueryResult ardupilot;
    decode_parameter(ardupilot, observation, std::nullopt, MAV_AUTOPILOT_ARDUPILOTMEGA);
    if (ardupilot.encoding != "c_cast_ardupilot" || !ardupilot.decoded_value ||
        std::get<std::uint64_t>(*ardupilot.decoded_value) != 42)
        throw std::runtime_error("ArduPilot parameter fallback failed");
    ParameterQueryResult conflict;
    decode_parameter(conflict, observation, MAV_PROTOCOL_CAPABILITY_PARAM_ENCODE_BYTEWISE |
        MAV_PROTOCOL_CAPABILITY_PARAM_ENCODE_C_CAST, MAV_AUTOPILOT_ARDUPILOTMEGA);
    if (conflict.value_availability != "encoding_unknown" || conflict.decoded_value)
        throw std::runtime_error("conflicting encoding flags must be rejected");
}
#endif
}
