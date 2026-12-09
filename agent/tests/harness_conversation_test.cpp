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
            require(messages.find("Finish by calling submit_answer") != std::string::npos, "response format instruction");
            return {{}, "tool_use", {{0, "tool-1", "inspect_telemetry", "{}"}}};
        }
        require(messages.find("tool-1") != std::string::npos, "correlated continuation");
        return {R"({"answer":"At the observed position.","currentState":true,"evidence":["tool-1"],"currentEvidence":["tool-1"]})", "end_turn", {}};
    };
    auto tool = [](const std::string&, const std::string&) { return std::string(R"({"availability":"available","message":"GLOBAL_POSITION_INT","ageMs":1,"heartbeatAgeMs":1})"); };
    auto answer = conversation.turn("Where are we?", deadline, valid, provider, tool);
    require(answer.text == "At the observed position." && answer.evidence.size() == 1, "evidence-backed answer");
    require(fails([&] { conversation.turn(std::string("before\0after", 12), deadline, valid, provider, tool); }),
            "embedded NUL in a question must not be truncated");
    unsigned nul_answer_calls = 0;
    auto nul_answer = [&](const std::string&) -> HarnessResponse {
        if (++nul_answer_calls == 1)
            return {R"({"answer":"before\u0000after","currentState":false,"evidence":[],"currentEvidence":[]})", "end_turn", {}};
        return {R"({"answer":"Corrected.","currentState":false,"evidence":[],"currentEvidence":[]})", "end_turn", {}};
    };
    require(conversation.turn("Define it.", deadline, valid, nul_answer, tool).text == "Corrected." && nul_answer_calls == 2,
            "embedded NUL in a completion must be rejected before JSON parsing");
    unsigned submission_calls = 0;
    auto submit_answer = [&](const std::string& input) -> HarnessResponse {
        if (++submission_calls == 1) return {{}, "tool_use", {{0, "finish-1", "submit_answer",
            R"({"answer":"A definition.","currentState":false,"evidence":[],"currentEvidence":[]})"}}};
        require(input.find("finish-1") != std::string::npos && input.find("toolResult") != std::string::npos,
                "final submission receives its correlated acknowledgment");
        return {"ignored acknowledgment text", "end_turn", {}};
    };
    require(conversation.turn("Define it.", deadline, valid, submit_answer, tool).text == "A definition." && submission_calls == 2,
            "structured answer uses the submitted text and closes the handoff");
    unsigned correction_calls = 0;
    auto correct_submission = [&](const std::string& input) -> HarnessResponse {
        if (++correction_calls == 1) return {{}, "tool_use", {{0, "bad-final", "submit_answer", R"({"answer":"partial"})"}}};
        if (correction_calls == 2) {
            require(input.find("bad-final") != std::string::npos && input.find("toolResult") != std::string::npos &&
                    input.find("error") != std::string::npos, "invalid submission is acknowledged before correction");
            return {{}, "tool_use", {{0, "good-final", "submit_answer",
                R"({"answer":"Corrected.","currentState":false,"evidence":[],"currentEvidence":[]})"}}};
        }
        require(input.find("good-final") != std::string::npos, "corrected submission is acknowledged");
        return {"ignored", "end_turn", {}};
    };
    require(conversation.turn("Define it again.", deadline, valid, correct_submission, tool).text == "Corrected." && correction_calls == 3,
            "malformed final submission can be corrected in the same session");
    unsigned duplicate_submission_calls = 0;
    auto duplicate_submission = [&](const std::string&) -> HarnessResponse {
        if (++duplicate_submission_calls == 1) return {{}, "tool_use", {{0, "duplicate", "describe_vehicle", "{}"}}};
        return {{}, "tool_use", {{0, "duplicate", "submit_answer",
            R"({"answer":"Vehicle.","currentState":false,"evidence":[],"currentEvidence":[]})"}}};
    };
    require(fails([&] { conversation.turn("Vehicle?", deadline, valid, duplicate_submission,
        [](const auto&, const auto&) { return std::string(R"({"availability":"heartbeat_stale"})"); }); }),
        "final submission cannot reuse a lookup ID");
    unsigned citation_calls = 0;
    auto repair_citation = [&](const std::string& input) -> HarnessResponse {
        if (++citation_calls == 1) return {{}, "tool_use", {{0, "real", "describe_vehicle", "{}"}}};
        if (citation_calls == 2) return {{}, "tool_use", {{0, "bad-citation", "submit_answer",
            R"({"answer":"Vehicle.","currentState":true,"evidence":["invented"],"currentEvidence":["invented"]})"}}};
        if (citation_calls == 3) {
            require(input.find("bad-citation") != std::string::npos && input.find("toolResult") != std::string::npos &&
                    input.find("error") != std::string::npos, "invalid citation receives a correlated error");
            require(input.find("real") != std::string::npos && input.find("invented") == std::string::npos,
                    "citation correction contains only allowed evidence identifiers");
            return {{}, "tool_use", {{0, "good-citation", "submit_answer",
                R"({"answer":"Vehicle.","currentState":true,"evidence":["real"],"currentEvidence":["real"]})"}}};
        }
        require(input.find("good-citation") != std::string::npos, "valid corrected citation is acknowledged");
        return {"ignored", "end_turn", {}};
    };
    require(conversation.turn("Vehicle?", deadline, valid, repair_citation,
        [](const auto&, const auto&) { return std::string(R"({"availability":"available","heartbeatAgeMs":1})"); }).evidence.size() == 1 && citation_calls == 4,
        "invalid evidence reference can be corrected without weakening validation");
    unsigned empty_citation_calls = 0;
    auto repair_empty_citation = [&](const std::string& input) -> HarnessResponse {
        if (++empty_citation_calls == 1) return {{}, "tool_use", {{0, "bad-empty", "submit_answer",
            R"({"answer":"Definition.","currentState":false,"evidence":["invented"],"currentEvidence":[]})"}}};
        if (empty_citation_calls == 2) {
            require(input.find("No tools have returned evidence") != std::string::npos &&
                    input.find("empty arrays") != std::string::npos, "empty turn receives explicit correction");
            return {{}, "tool_use", {{0, "good-empty", "submit_answer",
                R"({"answer":"Definition.","currentState":false,"evidence":[],"currentEvidence":[]})"}}};
        }
        return {"ignored", "end_turn", {}};
    };
    require(conversation.turn("Definition?", deadline, valid, repair_empty_citation, tool).evidence.empty() && empty_citation_calls == 3,
        "no-evidence correction retains strict validation");
    unsigned inconsistent_calls = 0;
    auto inconsistent_flag = [&](const std::string&) -> HarnessResponse {
        if (++inconsistent_calls == 1) return {{}, "tool_use", {{0, "identity", "describe_vehicle", "{}"}}};
        return {R"({"answer":"A quadcopter.","currentState":false,"evidence":["identity"],"currentEvidence":["identity"]})", "end_turn", {}};
    };
    require(conversation.turn("Which vehicle?", deadline, valid, inconsistent_flag,
        [](const auto&, const auto&) { return std::string(R"({"availability":"available","heartbeatAgeMs":1})"); }).evidence.size() == 1,
        "non-current flag does not reject independently validated current evidence");
    inconsistent_calls = 0;
    require(fails([&] { conversation.turn("Which vehicle?", deadline, valid, inconsistent_flag,
        [](const auto&, const auto&) { return std::string(R"({"availability":"heartbeat_stale"})"); }); }),
        "non-current flag does not admit unavailable current evidence");
    auto followup = [&](const std::string& history) -> HarnessResponse {
        require(history.find("Where are we?") != std::string::npos && history.find("At the observed position.") != std::string::npos,
                "bounded local conversation history");
        return {R"({"answer":"Armed means ready to operate.","currentState":false,"evidence":[],"currentEvidence":[]})", "end_turn", {}};
    };
    require(conversation.turn("What does armed mean?", deadline, valid, followup, tool).evidence.empty(), "definition without a tool");
    auto thinking = [](const std::string&) -> HarnessResponse {
        return {" \n<thinking>private synthetic reasoning</thinking>\n<thinking>another private block</thinking>\n"
                R"({"answer":"MAVLink is a protocol.","currentState":false,"evidence":[],"currentEvidence":[]})", "end_turn", {}};
    };
    const auto thinking_answer = conversation.turn("What is MAVLink?", deadline, valid, thinking, tool);
    require(thinking_answer.text == "MAVLink is a protocol." && thinking_answer.evidence.empty(),
            "leading thinking is discarded before validating the answer");
    auto history_after_thinking = [](const std::string& history) -> HarnessResponse {
        require(history.find("private synthetic reasoning") == std::string::npos &&
                history.find("another private block") == std::string::npos,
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
    unsigned repair_calls = 0;
    auto repair_format = [&](const std::string& input) -> HarnessResponse {
        if (++repair_calls == 1) return {"<thinking>private</thinking>plain answer", "end_turn", {}};
        require(input.find("response format was invalid") != std::string::npos && input.find("private") == std::string::npos,
                "format correction does not repeat private text");
        return {R"({"answer":"Protocol.","currentState":false,"evidence":[],"currentEvidence":[]})", "end_turn", {}};
    };
    require(conversation.turn("Meaning?", deadline, valid, repair_format, tool).text == "Protocol." && repair_calls == 2,
            "one malformed answer can be corrected");
    unsigned invalid_calls = 0;
    require(fails([&] { conversation.turn("Meaning?", deadline, valid,
        [&](const std::string&) -> HarnessResponse { ++invalid_calls; return {"plain answer", "end_turn", {}}; }, tool); }) && invalid_calls == 3,
        "format corrections are bounded");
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
    auto refresh_position = [&](bool changed) {
        unsigned provider_calls = 0, tool_calls = 0;
        const auto result = conversation.turn("Where?", deadline, valid,
            [&](const std::string&) -> HarnessResponse {
                if (++provider_calls == 1) return {{}, "tool_use", {{0, "position-refresh", "inspect_telemetry", "{}"}}};
                return {R"({"answer":"Observed position.","currentState":true,"evidence":["position-refresh"],"currentEvidence":["position-refresh"]})", "end_turn", {}};
            },
            [&](const auto&, const auto&) {
                ++tool_calls;
                if (tool_calls == 1) return std::string(R"({"availability":"available","message":"GLOBAL_POSITION_INT","field":"lat","system":1,"component":1,"ageMs":2000,"heartbeatAgeMs":1,"values":[{"integer":123}]})");
                return changed
                    ? std::string(R"({"availability":"available","message":"GLOBAL_POSITION_INT","field":"lat","system":1,"component":1,"ageMs":0,"heartbeatAgeMs":0,"values":[{"integer":124}]})")
                    : std::string(R"({"availability":"available","message":"GLOBAL_POSITION_INT","field":"lat","system":1,"component":1,"ageMs":0,"heartbeatAgeMs":0,"values":[{"integer":123}]})");
            });
        require(tool_calls == 2, "expired passive evidence is checked again");
        return result;
    };
    require(refresh_position(false).evidence.size() == 1, "unchanged passive value can be revalidated with a fresh observation");
    require(fails([&] { refresh_position(true); }), "changed passive value cannot replace what the model saw");
    const auto replan_position = [&](bool structured, bool changes_again) {
        unsigned phase = 0, passive_calls = 0, active_calls = 0;
        const auto revised = conversation.turn("Where now?", deadline, valid,
            [&](const std::string& input) -> HarnessResponse {
                ++phase;
                if (phase == 1) return {{}, "tool_use", {{0, "old-position", "inspect_telemetry", "{}"}}};
                if (phase == 2) {
                    const std::string old_answer = R"({"answer":"Old position.","currentState":true,"evidence":["old-position"],"currentEvidence":["old-position"]})";
                    return structured ? HarnessResponse{{}, "tool_use", {{0, "old-final", "submit_answer", old_answer}}}
                                      : HarnessResponse{old_answer, "end_turn", {}};
                }
                if (structured && phase == 3) {
                    require(input.find("old-final") != std::string::npos && input.find("success") != std::string::npos,
                            "first submission is correlated before replan");
                    return {"ignored", "end_turn", {}};
                }
                const auto replan_phase = structured ? 4u : 3u;
                if (phase == replan_phase) {
                    require(input.find("Telemetry changed") != std::string::npos &&
                            input.find("Previous inspect_telemetry results are no longer valid") != std::string::npos,
                            "changed evidence asks the model for fresh observations");
                    return {{}, "tool_use", {{0, "active-again", "read_parameter", R"({"name":"TEST"})"},
                                             {1, "new-position", "inspect_telemetry", "{}"}}};
                }
                if (phase == replan_phase + 1) {
                    require(input.find("retry_disallowed") != std::string::npos,
                            "an active lookup cannot be repeated by the passive retry");
                    const std::string new_answer = R"({"answer":"New position.","currentState":true,"evidence":["new-position"],"currentEvidence":["new-position"]})";
                    return structured ? HarnessResponse{{}, "tool_use", {{0, "new-final", "submit_answer", new_answer}}}
                                      : HarnessResponse{new_answer, "end_turn", {}};
                }
                if (structured && phase == replan_phase + 2) {
                    require(input.find("new-final") != std::string::npos, "corrected submission is acknowledged");
                    return {"ignored", "end_turn", {}};
                }
                const auto explanation_phase = structured ? replan_phase + 3 : replan_phase + 2;
                if (changes_again && phase == explanation_phase) {
                    require(input.find("Telemetry changed again") != std::string::npos,
                            "a second change asks the model to explain the unavailable data");
                    return {{}, "tool_use", {{0, "no-new-position", "inspect_telemetry", "{}"},
                                             {1, "no-active-again", "read_parameter", R"({"name":"TEST"})"}}};
                }
                require(changes_again && phase == explanation_phase + 1 &&
                        input.find("telemetry_changing") != std::string::npos &&
                        input.find("retry_disallowed") != std::string::npos,
                        "exhausted retry must not perform more vehicle lookups");
                return {R"({"answer":"The position changed before it could be verified.","currentState":false,"evidence":["no-new-position"],"currentEvidence":[]})", "end_turn", {}};
            },
            [&](const std::string& name, const std::string&) {
                if (name == "read_parameter") { ++active_calls; return std::string(R"({"availability":"available"})"); }
                ++passive_calls;
                const auto value = passive_calls == 1 ? 123 : (changes_again && passive_calls > 3 ? 125 : 124);
                const auto sample_age = passive_calls == 1 || (changes_again && passive_calls == 3) ? 2000 : 0;
                return std::string(R"({"availability":"available","message":"GLOBAL_POSITION_INT","field":"lat","system":1,"component":1,"ageMs":)") +
                    std::to_string(sample_age) + R"(,"heartbeatAgeMs":0,"values":[{"integer":)" + std::to_string(value) + "}]}";
            });
        if (changes_again) {
            require(active_calls == 0 && passive_calls == 4 &&
                    revised.text == "The position changed before it could be verified." &&
                    revised.evidence.size() == 1 && revised.evidence[0].id == "no-new-position",
                    "a second change must produce an unavailable result without another lookup");
        } else {
            require(active_calls == 0 && passive_calls == 3 && revised.text == "New position." &&
                    revised.evidence.size() == 1 && revised.evidence[0].id == "new-position",
                    "replan must use new evidence without repeating active reads");
        }
    };
    replan_position(false, false);
    replan_position(true, false);
    replan_position(false, true);
    replan_position(true, true);
    unsigned empty_replan_phase = 0, changing_samples = 0;
    const auto empty_replan = conversation.turn("Where now?", deadline, valid,
        [&](const std::string& input) -> HarnessResponse {
            switch (++empty_replan_phase) {
            case 1: return {{}, "tool_use", {{0, "old-identity", "describe_vehicle", "{}"},
                                             {1, "expired-first", "inspect_telemetry", "{}"}}};
            case 2: return {R"({"answer":"Old.","currentState":true,"evidence":["old-identity","expired-first"],"currentEvidence":["expired-first"]})", "end_turn", {}};
            case 3: return {{}, "tool_use", {{0, "expired-second", "inspect_telemetry", "{}"}}};
            case 4: return {R"({"answer":"New.","currentState":true,"evidence":["old-identity","expired-second"],"currentEvidence":["expired-second"]})", "end_turn", {}};
            case 5:
                require(input.find("No valid evidence remains") != std::string::npos, "fallback identifies empty valid evidence");
                return {R"({"answer":"Uncertain.","currentState":false,"evidence":["expired-first"],"currentEvidence":[]})", "end_turn", {}};
            default:
                require(empty_replan_phase == 6 && input.find("No valid evidence remains") != std::string::npos &&
                        input.find("both evidence and currentEvidence as empty arrays") != std::string::npos,
                        "invalidated-only evidence receives an explicit empty-array correction");
                return {R"({"answer":"The telemetry changed before it could be verified.","currentState":false,"evidence":[],"currentEvidence":[]})", "end_turn", {}};
            }
        },
        [&](const std::string& name, const auto&) {
            if (name == "describe_vehicle")
                return std::string(R"({"availability":"available","heartbeatAgeMs":0})");
            return std::string(R"({"availability":"available","message":"GLOBAL_POSITION_INT","field":"lat","ageMs":2000,"heartbeatAgeMs":0,"values":[{"integer":)") +
                std::to_string(++changing_samples) + "}]}";
        });
    require(empty_replan.evidence.empty() && changing_samples == 4 && empty_replan_phase == 6,
            "changing data cannot be silently retained as evidence");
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
