#include "agent/harness_stream.hpp"
#include <cstdlib>
#include <iostream>
#include <stdexcept>

using namespace txing::agent;
static void require(bool value, const char* message) {
    if (!value) { std::cerr << message << '\n'; std::exit(1); }
}
static bool invalid(const HarnessStream& stream) {
    try { stream.finish(); return false; } catch (const std::runtime_error&) { return true; }
}
int main() {
    HarnessStream stream;
    stream.message_start();
    stream.tool_start(2, "id-2", "inspect_telemetry");
    stream.tool_delta(2, "{\"message\":"); stream.tool_delta(2, "\"HEARTBEAT\"}");
    stream.tool_start(3, "id-3", "describe_vehicle"); stream.tool_delta(3, "{}");
    stream.stop("tool_use");
    const auto response = stream.finish();
    require(response.calls.size() == 2 && response.calls[0].input == "{\"message\":\"HEARTBEAT\"}" &&
            response.calls[1].id == "id-3", "fragmented and adjacent tools");
    HarnessStream duplicate; duplicate.message_start(); duplicate.tool_start(1, "same", "one"); duplicate.tool_start(2, "same", "two"); duplicate.stop("tool_use");
    require(invalid(duplicate), "duplicate tool ID");
    HarnessStream nul_id; nul_id.message_start(); nul_id.tool_start(1, std::string("id\0suffix", 9), "one"); nul_id.stop("tool_use");
    require(invalid(nul_id), "embedded NUL in tool ID");
    HarnessStream nul_name; nul_name.message_start(); nul_name.tool_start(1, "id", std::string("one\0suffix", 10)); nul_name.stop("tool_use");
    require(invalid(nul_name), "embedded NUL in tool name");
    HarnessStream incomplete; incomplete.message_start(); incomplete.tool_start(1, "id", "one");
    require(invalid(incomplete), "missing handoff");
    HarnessStream orphan; orphan.message_start(); orphan.tool_delta(1, "{}"); orphan.stop("end_turn");
    require(invalid(orphan), "orphan fragment");
    HarnessStream oversized; oversized.message_start(); oversized.text_delta(std::string(16385, 'x')); oversized.stop("end_turn");
    require(invalid(oversized), "bounded text");
    HarnessStream answer; answer.message_start(); answer.text_delta("hello"); answer.stop("end_turn");
    require(answer.finish().text == "hello", "direct answer");
    HarnessStream continuation; continuation.message_start(); continuation.text_delta("intermediate"); continuation.stop("tool_result");
    continuation.message_start(); continuation.text_delta("final"); continuation.stop("end_turn");
    require(continuation.finish().text == "final", "tool result followed by final answer");
    HarnessStream next_tool; next_tool.message_start(); next_tool.stop("tool_result");
    next_tool.message_start(); next_tool.tool_start(0, "next", "inspect_telemetry"); next_tool.tool_delta(0, "{}"); next_tool.stop("tool_use");
    require(next_tool.finish().calls.size() == 1, "tool result followed by another handoff");
    HarnessStream duplicate_stop; duplicate_stop.message_start(); duplicate_stop.stop("tool_result"); duplicate_stop.stop("end_turn");
    require(invalid(duplicate_stop), "stop without a new message rejected");
    HarnessStream cumulative; cumulative.message_start(); cumulative.text_delta(std::string(8193, 'x')); cumulative.stop("tool_result");
    cumulative.message_start(); cumulative.text_delta(std::string(8192, 'x')); cumulative.stop("end_turn");
    require(invalid(cumulative), "text limit spans intermediate messages");
    HarnessStream missing_start; missing_start.text_delta("hello"); missing_start.stop("end_turn");
    require(invalid(missing_start), "stream requires message start");
}
