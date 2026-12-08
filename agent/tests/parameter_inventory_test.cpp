#include "agent/parameter_inventory.hpp"
#include <mavlink/v2.0/common/mavlink.h>
#include <cstdlib>
#include <iostream>

using namespace txing::agent;
static void require(bool condition, const char* message) {
    if (!condition) { std::cerr << message << '\n'; std::exit(1); }
}
static Bytes param(const char* name, unsigned index, unsigned count, unsigned system = 1, unsigned component = 1) {
    mavlink_message_t message{};
    char id[16]{}; for (unsigned i = 0; i < sizeof(id) && name[i]; ++i) id[i] = name[i];
    mavlink_msg_param_value_pack(system, component, &message, id, 42.0f, MAV_PARAM_TYPE_REAL32, count, index);
    Bytes bytes(MAVLINK_MAX_PACKET_LEN);
    bytes.resize(mavlink_msg_to_send_buffer(bytes.data(), &message)); return bytes;
}
int main() {
    ParameterInventory inventory;
    const auto now = Time{} + std::chrono::seconds(100);
    inventory.reset(1); inventory.begin_list(1, 1, 1);
    inventory.observe(1, param("ONE", 0, 2), now);
    inventory.observe(1, param("TWO", 1, 2, 2), now);
    require(!inventory.snapshot().complete && inventory.snapshot().entries.size() == 1, "partial and source correlation");
    auto corrupt = param("TWO", 1, 2); corrupt[10] ^= 0x80;
    inventory.observe(1, corrupt, now);
    require(inventory.snapshot().entries.size() == 1, "CRC rejection");
    inventory.observe(1, param("ONE", 1, 2), now);
    require(!inventory.snapshot().complete, "duplicate name rejected");
    inventory.observe(1, param("TWO", 1, 2), now);
    require(!inventory.snapshot().complete && inventory.snapshot().inconsistent, "inconsistent inventory cannot become complete");
    inventory.begin_list(1, 1, 1);
    inventory.observe(1, param("ONE", 0, 2), now);
    inventory.observe(1, param("TWO", 1, 2), now);
    require(inventory.snapshot().complete && inventory.snapshot().entries.size() == 2, "complete inventory");
    inventory.begin_read(1, 1, 1, "TWO");
    inventory.observe(1, param("ONE", 0, 2), now);
    require(!inventory.read_result(), "read matches name");
    inventory.observe(1, param("TWO", 1, 2), now);
    require(inventory.read_result() && inventory.read_result()->value_bits == 0x42280000, "read preserves value bits");
    inventory.cancel();
    require(!inventory.read_result() && inventory.snapshot().complete, "cancel retains connection cache");
    inventory.reset(2);
    inventory.begin_list(2, 1, 1);
    inventory.observe(2, param("LARGE", 0, 4097), now);
    require(inventory.snapshot().limit_exceeded && !inventory.snapshot().complete, "bounded inventory reports its limit");
    require(!inventory.begin_read(2, 1, 1, "12345678901234567"), "oversized name rejected");
    inventory.begin_list(2, 1, 1);
    inventory.observe(1, param("ONE", 0, 1), now);
    require(inventory.snapshot().entries.empty(), "old generation fenced");
}
