#include "agent/hosted_mcp.hpp"
#include "agent/discovery.hpp"
#include <mavlink/v2.0/common/mavlink.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cerrno>
#include <cstring>

namespace txing::agent {
using namespace std::chrono_literals;
namespace {
// Private socketpair, never the loopback telemetry socket. One datagram per
// complete frame or control message. A new listener always gets a new pair.
bool frame_allowed(const Bytes& data) {
    if (!valid_mavlink2(data) || data[2] || data[5] != 255 || data[6] != 190) return false;
    mavlink_message_t buffer{}, msg{};
    mavlink_status_t status{}, result{};
    auto framing = static_cast<std::uint8_t>(MAVLINK_FRAMING_INCOMPLETE);
    for (auto byte : data) framing = mavlink_frame_char_buffer(&buffer, &status, byte, &msg, &result);
    if (framing != MAVLINK_FRAMING_OK) return false;
    switch (msg.msgid) {
    case MAVLINK_MSG_ID_HEARTBEAT:
        return mavlink_msg_heartbeat_get_type(&msg) == MAV_TYPE_GCS;
    case MAVLINK_MSG_ID_PARAM_REQUEST_READ:
        return mavlink_msg_param_request_read_get_target_system(&msg) == 1 &&
               mavlink_msg_param_request_read_get_target_component(&msg) == 1;
    case MAVLINK_MSG_ID_PARAM_SET:
        return mavlink_msg_param_set_get_target_system(&msg) == 1 &&
               mavlink_msg_param_set_get_target_component(&msg) == 1;
    case MAVLINK_MSG_ID_SET_POSITION_TARGET_GLOBAL_INT:
        return mavlink_msg_set_position_target_global_int_get_target_system(&msg) == 1 &&
               mavlink_msg_set_position_target_global_int_get_target_component(&msg) == 1;
    case MAVLINK_MSG_ID_COMMAND_LONG:
        if (mavlink_msg_command_long_get_target_system(&msg) != 1 ||
            mavlink_msg_command_long_get_target_component(&msg) != 1) return false;
        switch (mavlink_msg_command_long_get_command(&msg)) {
        case MAV_CMD_COMPONENT_ARM_DISARM: return mavlink_msg_command_long_get_param2(&msg) == 0;
        case MAV_CMD_DO_SET_MODE:
        case MAV_CMD_NAV_TAKEOFF:
        case MAV_CMD_GET_HOME_POSITION:
        case MAV_CMD_DO_MOUNT_CONTROL: return true;
        case MAV_CMD_REQUEST_MESSAGE:
            return mavlink_msg_command_long_get_param1(&msg) == MAVLINK_MSG_ID_AUTOPILOT_VERSION;
        default: return false;
        }
    default: return false;
    }
}
}

void McpLease::start(int fd) {
    std::lock_guard lock(mutex_);
    if (fd_ >= 0) ::close(fd_);
    fd_ = fd;
    changed_ = true;
}
void McpLease::reset() { start(-1); }

void McpLease::observe(const Bytes& data) {
    if (!valid_mavlink2(data) || data[5] != 1 || data[6] != 1) return;
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (lock && !changed_ && fd_ >= 0 && phase_ != Phase::passive)
        (void)::send(fd_, data.data(), data.size(), MSG_DONTWAIT);
}

void McpLease::finish(Session& session, bool completed_disarmed) {
    if (session.mcp_owner_ && (phase_ == Phase::held || phase_ == Phase::pending))
        session.lose(completed_disarmed ? "MCP turn completed" : "MCP turn ended");
    if (fd_ >= 0 && !changed_) (void)::send(fd_, "X", 1, MSG_DONTWAIT);
    phase_ = Phase::passive;
    retired_ = std::max(retired_, turn_);
    turn_ = viewer_ = 0;
    between_turns_ = false;
}

void McpLease::drive(Session& s, Time now, bool verified, std::uint64_t turn,
                     std::uint64_t viewer, std::uint64_t completed) {
    std::lock_guard lock(mutex_);
    if (changed_) {
        finish(s);
        phase_ = Phase::passive;
        changed_ = false;
    }
    if (fd_ < 0 || (phase_ == Phase::passive && (!turn || turn <= retired_))) return;
    if (phase_ != Phase::passive && viewer_ != viewer) return finish(s);
    // Telemetry can arrive between the hosting tick and the identity lookup.
    now = std::max(now, std::chrono::steady_clock::now());
    const auto vehicle = s.discovery().identity(now);
    const bool eligible = verified && s.profile_.simulator_mcp &&
        s.profile_.position_qualified &&
        !s.stopped_ && s.has_verification_ && s.lifecycle_.born && s.lifecycle_.redcon == 1 &&
        !s.lifecycle_.agent_activation.empty() && s.telemetry_.transport &&
        s.telemetry_.transport->state() == Connection::connected &&
        now < s.lifecycle_.expires_at && now >= s.last_verified_ && now - s.last_verified_ < 15s &&
        vehicle.available && vehicle.system == 1 && vehicle.component == 1 &&
        vehicle.autopilot == MAV_AUTOPILOT_ARDUPILOTMEGA && vehicle.vehicle_type == MAV_TYPE_QUADROTOR &&
        now >= vehicle.heartbeat_received && now - vehicle.heartbeat_received < 2500ms &&
        s.discovery().telemetry("SIM_STATE", "q1", std::max(now, std::chrono::steady_clock::now()),
                                1500ms).availability == "available";
    if (!eligible || !viewer) {
        retired_ = std::max(retired_, turn);
        return finish(s);
    }
    if (phase_ != Phase::passive && (now >= deadline_ || generation_ != vehicle.identity_generation))
        return finish(s);
    if (!turn && between_turns_ && completed != turn_) return finish(s);
    if (!turn && !between_turns_) {
        // Keep a successful flight alive for the next Office message. No
        // new uplink is accepted in the gap. A disconnect always releases.
        const auto mode = s.discovery().telemetry("HEARTBEAT", "base_mode", now, 2500ms);
        if (phase_ != Phase::held || completed != turn_ || mode.availability != "available" || mode.values.empty())
            return finish(s);
        if (!(std::get<std::uint64_t>(mode.values.front()) & MAV_MODE_FLAG_SAFETY_ARMED))
            return finish(s, true);
        if (::send(fd_, "D", 1, MSG_DONTWAIT) != 1) return finish(s);
        between_turns_ = true;
        deadline_ = now + 60s;
    }
    if (turn && turn != turn_) {
        if (phase_ != Phase::passive && !between_turns_) return finish(s);
        if (turn <= retired_) return finish(s);
        turn_ = turn;
        viewer_ = viewer;
        between_turns_ = false;
        generation_ = vehicle.identity_generation;
        deadline_ = now + 60s;
        std::uint8_t begin[9] = {static_cast<std::uint8_t>(phase_ == Phase::held ? 'H' : 'P')};
        std::memcpy(begin + 1, &turn_, sizeof(turn_));
        if (::send(fd_, begin, sizeof(begin), MSG_DONTWAIT) != sizeof(begin)) return finish(s);
        if (phase_ == Phase::passive) phase_ = Phase::observing;
    }
    if ((phase_ == Phase::pending || phase_ == Phase::held) && !s.mcp_owner_) return finish(s);
    if (phase_ == Phase::pending && s.pending_id_.empty()) {
        if (!s.held_ || ::send(fd_, "G", 1, MSG_DONTWAIT) != 1) return finish(s);
        phase_ = Phase::held;
        contact_ = now;
    }
    if (phase_ == Phase::held && (!s.held_ || now - contact_ >= 1500ms)) return finish(s);
    // Drain a bounded batch before dispatch. A cancellation queued behind
    // commands on the private socket invalidates the entire pending batch.
    std::vector<Bytes> batch;
    for (;;) {
        std::uint8_t packet[320];
        const auto size = ::recv(fd_, packet, sizeof(packet), MSG_DONTWAIT);
        if (size < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
        if (size <= 8 || batch.size() >= 16) return finish(s);
        if (std::memcmp(packet, &turn_, sizeof(turn_)) != 0) continue;
        if (size == 9 && packet[8] == 'X') return finish(s);
        batch.emplace_back(packet + 8, packet + size);
    }
    for (const auto& packet : batch) {
        const auto size = packet.size();
        if (between_turns_ && (size != 1 || packet[0] != 'K')) return finish(s);
        if (size == 1 && packet[0] == 'V' && (phase_ == Phase::observing || phase_ == Phase::held)) {
            if (::send(fd_, "V", 1, MSG_DONTWAIT) != 1) return finish(s);
            continue;
        }
        if (size == 1 && packet[0] == 'A' && phase_ == Phase::observing) {
            if (s.held_ || !s.pending_id_.empty()) return finish(s);
            phase_ = Phase::pending;
            s.mcp_owner_ = true;
            s.last_client_ = now;
            s.request("control.activate", "Agent", now);
            continue;
        }
        if (phase_ != Phase::held || !s.held_) return finish(s);
        if (size == 1 && packet[0] == 'K') {
            s.last_client_ = contact_ = now;
            continue;
        }
        if (!frame_allowed(packet) || !s.send_mavlink(packet)) return finish(s);
    }
}
}
