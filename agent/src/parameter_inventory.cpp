#include "agent/parameter_inventory.hpp"
#include <mavlink/v2.0/common/mavlink.h>
#include <cstring>

namespace txing::agent {
void ParameterInventory::reset(std::uint64_t generation) {
    std::lock_guard<std::mutex> lock(mutex_);
    generation_ = generation; mode_ = Mode::none; expected_.reset(); entries_.clear(); names_.clear(); read_.reset(); inconsistent_ = false; limit_exceeded_ = false;
}
bool ParameterInventory::begin_list(std::uint64_t generation, std::uint8_t system, std::uint8_t component) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!generation || generation != generation_ || !system || !component) return false;
    system_ = system; component_ = component; mode_ = Mode::list;
    expected_.reset(); entries_.clear(); names_.clear(); read_.reset(); inconsistent_ = false; limit_exceeded_ = false;
    return true;
}
bool ParameterInventory::begin_read(std::uint64_t generation, std::uint8_t system, std::uint8_t component, std::string name) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!generation || generation != generation_ || !system || !component || name.empty() || name.size() > 16) return false;
    for (const auto c : name) if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7e) return false;
    if (system_ != system || component_ != component) { expected_.reset(); entries_.clear(); names_.clear(); inconsistent_ = false; limit_exceeded_ = false; }
    system_ = system; component_ = component; name_ = std::move(name); mode_ = Mode::read; read_.reset();
    return true;
}
void ParameterInventory::cancel() {
    std::lock_guard<std::mutex> lock(mutex_); mode_ = Mode::none; read_.reset();
}
void ParameterInventory::observe(std::uint64_t generation, const Bytes& bytes, Time received) {
    if (!valid_mavlink2(bytes)) return;
    if (bytes[7] != MAVLINK_MSG_ID_PARAM_VALUE || bytes[8] || bytes[9]) return;
    mavlink_message_t buffer{}, message{}; mavlink_status_t status{}, result_status{};
    std::uint8_t result = MAVLINK_FRAMING_INCOMPLETE;
    for (auto byte : bytes) result = mavlink_frame_char_buffer(&buffer, &status, byte, &message, &result_status);
    if (result != MAVLINK_FRAMING_OK || message.msgid != MAVLINK_MSG_ID_PARAM_VALUE) return;
    mavlink_param_value_t parameter{}; mavlink_msg_param_value_decode(&message, &parameter);
    std::size_t length = 0;
    while (length < sizeof(parameter.param_id) && parameter.param_id[length]) {
        const auto c = static_cast<unsigned char>(parameter.param_id[length]);
        if (c < 0x20 || c > 0x7e) return;
        ++length;
    }
    if (!length) return;
    ParameterObservation observation;
    observation.name.assign(parameter.param_id, length);
    std::memcpy(&observation.value_bits, &parameter.param_value, sizeof(observation.value_bits));
    observation.type = parameter.param_type; observation.system = message.sysid; observation.component = message.compid;
    observation.index = parameter.param_index; observation.count = parameter.param_count; observation.received = received;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!generation || generation != generation_ || message.sysid != system_ || message.compid != component_) return;
    if (mode_ == Mode::read) {
        if (observation.name == name_) read_ = observation;
        return;
    }
    if (mode_ != Mode::list || !observation.count || observation.index >= observation.count) return;
    if (observation.count > 4096) { limit_exceeded_ = true; return; }
    if (expected_ && *expected_ != observation.count) { inconsistent_ = true; return; }
    const auto named = names_.find(observation.name);
    if (named != names_.end() && named->second != observation.index) { inconsistent_ = true; return; }
    const auto existing = entries_.find(observation.index);
    if (existing != entries_.end() && existing->second.name != observation.name) { inconsistent_ = true; return; }
    expected_ = observation.count; names_[observation.name] = observation.index;
    entries_[observation.index] = std::move(observation);
}
ParameterInventorySnapshot ParameterInventory::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    ParameterInventorySnapshot result;
    result.complete = !inconsistent_ && !limit_exceeded_ && expected_ && entries_.size() == *expected_;
    result.inconsistent = inconsistent_;
    result.limit_exceeded = limit_exceeded_;
    for (const auto& entry : entries_) result.entries.push_back(entry.second);
    return result;
}
std::optional<ParameterObservation> ParameterInventory::read_result() const {
    std::lock_guard<std::mutex> lock(mutex_); return read_;
}
bool ParameterInventory::complete() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return !inconsistent_ && !limit_exceeded_ && expected_ && entries_.size() == *expected_;
}
}
