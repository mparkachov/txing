#include "agent/harness_conversation.hpp"
#include <cstdlib>
#include <iostream>
#include <stdexcept>

using namespace txing::agent;
using namespace std::chrono_literals;
static void require(bool value, const char* message) {
    if (!value) { std::cerr << message << '\n'; std::exit(1); }
}
template<class F> static bool fails(F operation) {
    try { operation(); return false; } catch (const std::runtime_error&) { return true; }
}
int main() {
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    const auto valid = [] { return true; };
    HarnessConversation conversation;
    unsigned calls = 0;
    auto provider = [&](const std::string& messages) -> HarnessResponse {
        if (++calls == 1) {
            require(messages.find("Where are we?") != std::string::npos, "original question");
            return {{}, "tool_use", {{0, "tool-1", "inspect_telemetry", "{}"}}};
        }
        require(messages.find("tool-1") != std::string::npos, "correlated continuation");
        return {R"({"answer":"At the observed position.","currentState":true,"evidence":["tool-1"],"currentEvidence":["tool-1"]})", "end_turn", {}};
    };
    auto tool = [](const std::string&, const std::string&) { return std::string(R"({"availability":"available","message":"GLOBAL_POSITION_INT","ageMs":1,"heartbeatAgeMs":1})"); };
    auto answer = conversation.turn("Where are we?", deadline, valid, provider, tool);
    require(answer.text == "At the observed position." && answer.evidence.size() == 1, "evidence-backed answer");
    auto followup = [&](const std::string& history) -> HarnessResponse {
        require(history.find("Where are we?") != std::string::npos && history.find("At the observed position.") != std::string::npos,
                "bounded local conversation history");
        return {R"({"answer":"Armed means ready to operate.","currentState":false,"evidence":[],"currentEvidence":[]})", "end_turn", {}};
    };
    require(conversation.turn("What does armed mean?", deadline, valid, followup, tool).evidence.empty(), "definition without a tool");
    auto thinking = [](const std::string&) -> HarnessResponse {
        return {" \n<thinking>private synthetic reasoning</thinking>\n"
                R"({"answer":"MAVLink is a protocol.","currentState":false,"evidence":[],"currentEvidence":[]})", "end_turn", {}};
    };
    const auto thinking_answer = conversation.turn("What is MAVLink?", deadline, valid, thinking, tool);
    require(thinking_answer.text == "MAVLink is a protocol." && thinking_answer.evidence.empty(),
            "leading thinking is discarded before validating the answer");
    auto history_after_thinking = [](const std::string& history) -> HarnessResponse {
        require(history.find("private synthetic reasoning") == std::string::npos,
                "thinking must not enter conversation history");
        return {R"({"answer":"Understood.","currentState":false,"evidence":[],"currentEvidence":[]})", "end_turn", {}};
    };
    conversation.turn("Thanks", deadline, valid, history_after_thinking, tool);
    auto incomplete_thinking = [](const std::string&) -> HarnessResponse {
        return {R"(<thinking>private {"answer":"no"})", "end_turn", {}};
    };
    require(fails([&] { conversation.turn("Question?", deadline, valid, incomplete_thinking, tool); }),
            "unterminated thinking is rejected");
    auto invalid_envelope = [](const std::string&) -> HarnessResponse {
        return {R"(<thinking>private</thinking>{"answer":"state","currentState":true,"evidence":[],"currentEvidence":[]})", "end_turn", {}};
    };
    require(fails([&] { conversation.turn("State?", deadline, valid, invalid_envelope, tool); }),
            "thinking wrapper does not bypass evidence checks");
    auto unsupported = [](const std::string&) -> HarnessResponse {
        return {R"({"answer":"It is armed.","currentState":true,"evidence":[],"currentEvidence":[]})", "end_turn", {}};
    };
    require(fails([&] { conversation.turn("Armed?", deadline, valid, unsupported, tool); }), "current claim requires evidence");
    auto mislabeled = [](const std::string&) -> HarnessResponse {
        return {R"({"answer":"The vehicle is armed.","currentState":false,"evidence":[],"currentEvidence":[]})", "end_turn", {}};
    };
    require(conversation.turn("Armed?", deadline, valid, mislabeled, tool).evidence.empty(),
            "PoC limitation: model can mislabel an uncited live claim");
    unsigned denied_calls = 0;
    auto denied_provider = [&](const std::string&) -> HarnessResponse {
        if (++denied_calls == 1) return {{}, "tool_use", {{0, "denied", "read_parameter", "{}"}}};
        return {R"({"answer":"It is 42.","currentState":true,"evidence":["denied"],"currentEvidence":["denied"]})", "end_turn", {}};
    };
    require(fails([&] { conversation.turn("Value?", deadline, valid, denied_provider,
        [](const auto&, const auto&) { return std::string(R"({"availability":"parameter_queries_disabled"})"); }); }), "denied data cannot support a claim");
    unsigned stale_calls = 0;
    auto stale_provider = [&](const std::string&) -> HarnessResponse {
        if (++stale_calls == 1) return {{}, "tool_use", {{0, "old", "inspect_telemetry", "{}"}}};
        return {R"({"answer":"Position.","currentState":true,"evidence":["old"],"currentEvidence":["old"]})", "end_turn", {}};
    };
    require(fails([&] { conversation.turn("Where?", deadline, valid, stale_provider,
        [](const auto&, const auto&) { return std::string(R"({"availability":"available","message":"GLOBAL_POSITION_INT","ageMs":2000,"heartbeatAgeMs":1})"); }); }), "expired sample cannot support a claim");
    unsigned mislabeled_stale_calls = 0;
    auto mislabeled_stale = [&](const std::string&) -> HarnessResponse {
        if (++mislabeled_stale_calls == 1) return {{}, "tool_use", {{0, "old", "inspect_telemetry", "{}"}}};
        return {R"({"answer":"An observation.","currentState":false,"evidence":["old"],"currentEvidence":[]})", "end_turn", {}};
    };
    require(fails([&] { conversation.turn("Where?", deadline, valid, mislabeled_stale,
        [](const auto&, const auto&) { return std::string(R"({"availability":"available","message":"GLOBAL_POSITION_INT","ageMs":2000,"heartbeatAgeMs":1})"); }); }),
        "stale cited data is rejected even when the model does not mark a current claim");
    const auto position_answer = [&](long long heartbeat_age) {
        unsigned position_calls = 0;
        return conversation.turn("Where?", deadline, valid,
            [&](const std::string&) -> HarnessResponse {
                if (++position_calls == 1) return {{}, "tool_use", {{0, "position", "inspect_telemetry", "{}"}}};
                return {R"({"answer":"Position.","currentState":true,"evidence":["position"],"currentEvidence":["position"]})", "end_turn", {}};
            },
            [&](const auto&, const auto&) {
                return std::string(R"({"availability":"available","message":"GLOBAL_POSITION_INT","ageMs":1,"heartbeatAgeMs":)") +
                    std::to_string(heartbeat_age) + "}";
            });
    };
    require(fails([&] { position_answer(2500); }), "position requires a heartbeat younger than 2.5 seconds");
    const auto before_position = std::chrono::steady_clock::now();
    const auto position_with_aging_heartbeat = position_answer(2400);
    const auto after_position = std::chrono::steady_clock::now();
    require(position_with_aging_heartbeat.evidence_expires >= before_position + 100ms &&
            position_with_aging_heartbeat.evidence_expires <= after_position + 100ms,
            "position expires when its heartbeat expires, even if its position sample is fresh");
    unsigned mixed_calls = 0;
    auto mixed_provider = [&](const std::string&) -> HarnessResponse {
        if (++mixed_calls == 1) return {{}, "tool_use", {{0, "armed", "inspect_telemetry", "{}"}, {1, "position", "inspect_telemetry", "{}"}}};
        return {R"({"answer":"Armed; position unavailable.","currentState":true,"evidence":["armed","position"],"currentEvidence":["armed"]})", "end_turn", {}};
    };
    unsigned mixed_tools = 0;
    const auto mixed = conversation.turn("Where and armed?", deadline, valid, mixed_provider,
        [&](const auto&, const auto&) { return ++mixed_tools == 1
            ? std::string(R"({"availability":"available","message":"HEARTBEAT","ageMs":1})")
            : std::string(R"({"availability":"position_unqualified"})"); });
    require(mixed.evidence.size() == 2, "mixed available and unavailable evidence");
    auto forbidden = [](const std::string&) -> HarnessResponse { return {{}, "tool_use", {{0, "id", "write_parameter", "{}"}}}; };
    require(fails([&] { conversation.turn("Change it", deadline, valid, forbidden, tool); }), "unknown tool rejected");
    require(fails([&] { conversation.turn("question", deadline, [] { return false; }, followup, tool); }), "cancelled turn rejected");
}
