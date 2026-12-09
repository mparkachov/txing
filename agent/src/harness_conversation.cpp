#include "agent/harness_conversation.hpp"
#include "agent/json_input.hpp"
#include <aws/core/utils/json/JsonSerializer.h>
#include <algorithm>
#include <cstring>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>

namespace txing::agent {
using namespace std::chrono_literals;
using Aws::Utils::Json::JsonValue;
namespace {
std::string compact(const JsonValue& value) { const auto text = value.View().WriteCompact(false); return {text.begin(), text.end()}; }
// Some Nova responses put private thinking blocks before the JSON answer.
// Discard only recognized leading blocks; all remaining text must still
// parse as the complete evidence envelope, and thinking is never returned.
std::string completion_json(const std::string& text) {
    auto start = text.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return {};
    constexpr auto open = "<thinking>";
    constexpr auto close = "</thinking>";
    unsigned blocks = 0;
    while (text.compare(start, std::strlen(open), open) == 0) {
        if (++blocks > 16) throw std::runtime_error("invalid harness completion");
        const auto end = text.find(close, start + std::strlen(open));
        if (end == std::string::npos) throw std::runtime_error("invalid harness completion");
        start = text.find_first_not_of(" \t\r\n", end + std::strlen(close));
        if (start == std::string::npos) return {};
    }
    return text.substr(start);
}
JsonValue text_message(const std::string& role, const std::string& text) {
    JsonValue block; block.WithString("text", text.c_str());
    Aws::Utils::Array<JsonValue> content(1); content[0] = std::move(block);
    JsonValue message; message.WithString("role", role.c_str()).WithArray("content", std::move(content)); return message;
}
std::string messages(const std::vector<JsonValue>& items) {
    Aws::Utils::Array<JsonValue> array(items.size());
    for (std::size_t i = 0; i < items.size(); ++i) array[i] = items[i];
    JsonValue value; value.AsArray(std::move(array)); return compact(value);
}
std::string tool_result_message(const std::string& id, const char* status, const char* text) {
    JsonValue content; content.WithString("text", text);
    Aws::Utils::Array<JsonValue> content_array(1); content_array[0] = std::move(content);
    JsonValue result; result.WithString("toolUseId", id.c_str()).WithString("status", status)
        .WithArray("content", std::move(content_array));
    JsonValue block; block.WithObject("toolResult", std::move(result));
    Aws::Utils::Array<JsonValue> blocks(1); blocks[0] = std::move(block);
    JsonValue message; message.WithString("role", "user").WithArray("content", std::move(blocks));
    return messages({message});
}
struct Captured {
    HarnessEvidence evidence;
    std::string input;
    bool available = false;
    bool invalid = false;
    Time at{};
    std::chrono::milliseconds age{0}, limit{0};
    std::chrono::milliseconds heartbeat_age{0};
    bool position = false;
};
}
HarnessAnswer HarnessConversation::turn(const std::string& question, Time deadline, const std::function<bool()>& valid,
                                        const Provider& provider, const Tool& tool) {
    if (question.empty() || question.size() > 4096 || question.find('\0') != std::string::npos ||
        !valid() || std::chrono::steady_clock::now() >= deadline)
        throw std::runtime_error("invalid or cancelled harness turn");
    std::vector<JsonValue> initial;
    for (const auto& item : history_) initial.push_back(text_message(item.first, item.second));
    initial.push_back(text_message("user", question +
        "\n\nFinish by calling submit_answer with answer, currentState, evidence, and currentEvidence. "
        "Use only evidenceId values from "
        "tool results in this turn. Use currentEvidence only for available evidence "
        "supporting current vehicle state; for general knowledge use false and empty arrays."));
    auto next = messages(initial);
    std::map<std::string, Captured> evidence;
    std::set<std::string> ids;
    unsigned format_corrections = 0;
    unsigned citation_corrections = 0;
    unsigned passive_replans = 0;
    for (unsigned iteration = 0; iteration < 8; ++iteration) {
        if (!valid() || std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("harness turn cancelled");
        auto response = provider(next);
        if (!valid() || std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("harness turn cancelled");
        std::string submission_id;
        if (response.stop_reason == "tool_use" && response.calls.size() == 1 && response.calls[0].name == "submit_answer") {
            submission_id = response.calls[0].id;
            if (submission_id.empty() || !ids.insert(submission_id).second) throw std::runtime_error("invalid tool call");
            response.text = response.calls[0].input;
            response.stop_reason = "end_turn";
            response.calls.clear();
        }
        if (response.stop_reason == "tool_use") {
            if (response.calls.empty() || evidence.size() + response.calls.size() > 8) throw std::runtime_error("too many tool calls");
            Aws::Utils::Array<JsonValue> blocks(response.calls.size());
            for (std::size_t i = 0; i < response.calls.size(); ++i) {
                const auto& call = response.calls[i];
                if (!ids.insert(call.id).second || (call.name != "describe_vehicle" && call.name != "inspect_telemetry" &&
                    call.name != "search_parameters" && call.name != "read_parameter")) throw std::runtime_error("invalid tool call");
                const auto started = std::chrono::steady_clock::now();
                const bool active_retry = passive_replans &&
                    (call.name == "search_parameters" || call.name == "read_parameter");
                const bool changing_telemetry = passive_replans > 1 && call.name == "inspect_telemetry";
                const auto raw = active_retry ? std::string(R"({"availability":"retry_disallowed"})")
                               : changing_telemetry ? std::string(R"({"availability":"telemetry_changing"})")
                                                    : tool(call.name, call.input);
                if (!valid() || std::chrono::steady_clock::now() >= deadline || raw.size() > 65536 || json_contains_nul(raw))
                    throw std::runtime_error("tool result unavailable");
                JsonValue payload(Aws::String(raw.data(), raw.size()));
                if (!payload.WasParseSuccessful() || !payload.View().IsObject() || !payload.View().ValueExists("availability") ||
                    !payload.View().GetObject("availability").IsString()) throw std::runtime_error("invalid tool result");
                const auto availability = payload.View().GetString("availability");
                const char* status = "other";
                for (const auto* allowed : {"available", "partial", "not_found", "parameter_queries_disabled",
                                            "telemetry_unavailable", "ineligible_redcon", "lease_busy", "timeout",
                                            "query_unavailable", "cancelled", "invalid_request", "search_required", "retry_disallowed",
                                            "telemetry_changing"})
                    if (availability == allowed) { status = allowed; break; }
                std::cerr << "conversation tool=" << call.name << " availability=" << status;
                if (call.name == "search_parameters" && payload.View().ValueExists("matches") &&
                    payload.View().GetObject("matches").IsListType())
                    std::cerr << " matchCount=" << payload.View().GetArray("matches").GetLength();
                std::cerr << '\n';
                Captured capture; capture.at = std::chrono::steady_clock::now();
                capture.input = call.input;
                capture.evidence = {call.id, call.name, raw, capture.at};
                capture.available = payload.View().GetString("availability") == "available";
                if (call.name == "read_parameter" && payload.View().ValueExists("valueAvailability") &&
                    payload.View().GetString("valueAvailability") != "available") capture.available = false;
                if (call.name == "inspect_telemetry" || call.name == "read_parameter") {
                    if (!payload.View().ValueExists("ageMs") || !payload.View().GetObject("ageMs").IsIntegerType()) {
                        if (capture.available) capture.invalid = true;
                        capture.available = false;
                    }
                    else capture.age = std::chrono::milliseconds(payload.View().GetInt64("ageMs"));
                    capture.limit = call.name == "read_parameter" ? 10000ms : 2500ms;
                    if (call.name == "inspect_telemetry" && payload.View().ValueExists("message") &&
                        payload.View().GetString("message") == "GLOBAL_POSITION_INT") {
                        capture.limit = 2000ms;
                        capture.position = true;
                        // The tool measured both ages during its call; starting here is conservative
                        // even if the worker is delayed before it receives the result.
                        capture.at = started;
                        capture.evidence.captured_at = started;
                        if (!payload.View().ValueExists("heartbeatAgeMs") || !payload.View().GetObject("heartbeatAgeMs").IsIntegerType()) {
                            if (capture.available) capture.invalid = true;
                            capture.available = false;
                        } else capture.heartbeat_age = std::chrono::milliseconds(payload.View().GetInt64("heartbeatAgeMs"));
                        if (capture.heartbeat_age < 0ms) { capture.invalid = true; capture.available = false; }
                    }
                } else if (call.name == "describe_vehicle") {
                    if (!payload.View().ValueExists("heartbeatAgeMs") || !payload.View().GetObject("heartbeatAgeMs").IsIntegerType()) {
                        if (capture.available) capture.invalid = true;
                        capture.available = false;
                    }
                    else capture.age = std::chrono::milliseconds(payload.View().GetInt64("heartbeatAgeMs"));
                    capture.limit = 15000ms;
                }
                if (capture.age < 0ms) { capture.invalid = true; capture.available = false; }
                evidence.emplace(call.id, capture);
                JsonValue wrapper; wrapper.WithString("evidenceId", call.id.c_str()).WithObject("data", std::move(payload));
                JsonValue content; content.WithString("text", compact(wrapper).c_str());
                Aws::Utils::Array<JsonValue> result_content(1); result_content[0] = std::move(content);
                JsonValue result; result.WithString("toolUseId", call.id.c_str()).WithString("status", "success")
                    .WithArray("content", std::move(result_content));
                blocks[i].WithObject("toolResult", std::move(result));
            }
            JsonValue message; message.WithString("role", "user").WithArray("content", std::move(blocks));
            next = messages({message});
            continue;
        }
        if (response.stop_reason != "end_turn" || response.text.size() > 16384) {
            std::cerr << "conversation completion invalid phase=response\n";
            throw std::runtime_error("invalid harness completion");
        }
        std::string envelope;
        try { envelope = completion_json(response.text); } catch (const std::runtime_error&) {}
        if (json_contains_nul(envelope)) envelope.clear();
        const JsonValue completion(Aws::String(envelope.data(), envelope.size()));
        const auto view = completion.View();
        if (!completion.WasParseSuccessful() || !view.IsObject() || !view.ValueExists("answer") || !view.GetObject("answer").IsString() ||
            !view.ValueExists("currentState") || !view.GetObject("currentState").IsBool() || !view.ValueExists("evidence") ||
            !view.GetObject("evidence").IsListType() || !view.ValueExists("currentEvidence") ||
            !view.GetObject("currentEvidence").IsListType()) {
            // Report only structure, never the model text or evidence values.
            const bool object = completion.WasParseSuccessful() && view.IsObject();
            std::cerr << "conversation format jsonObject=" << object
                      << " answer=" << (object && view.ValueExists("answer") && view.GetObject("answer").IsString())
                      << " currentState=" << (object && view.ValueExists("currentState") && view.GetObject("currentState").IsBool())
                      << " evidence=" << (object && view.ValueExists("evidence") && view.GetObject("evidence").IsListType())
                      << " currentEvidence=" << (object && view.ValueExists("currentEvidence") && view.GetObject("currentEvidence").IsListType())
                      << " codeFence=" << (envelope.compare(0, 3, "```") == 0) << '\n';
            if (++format_corrections > 2) throw std::runtime_error("invalid harness completion");
            constexpr auto correction = "The response format was invalid. Finish by calling submit_answer with "
                "answer (string), currentState (boolean), evidence (array), and currentEvidence (array). "
                "Use only evidenceId values from tool results in this turn. Never invent evidence.";
            next = submission_id.empty() ? messages({text_message("user", correction)})
                                         : tool_result_message(submission_id, "error", correction);
            continue;
        }
        const auto answer = view.GetString("answer");
        if (answer.empty() || answer.size() > 8192) throw std::runtime_error("invalid harness answer");
        const auto cited = view.GetArray("evidence");
        const auto current = view.GetArray("currentEvidence");
        // A model can supply current evidence while incorrectly labelling its
        // answer non-current. Validate all supplied current references anyway.
        // A current-state claim still requires at least one such reference.
        if (cited.GetLength() > 8 || current.GetLength() > 8) throw std::runtime_error("invalid evidence reference");
        // Check the cited IDs before acknowledging a final submission. A model
        // can correct an invalid citation, but never gains access to extra data
        // or bypasses the later freshness and authorization checks.
        bool references_valid = !view.GetBool("currentState") || current.GetLength() != 0;
        const char* reference_problem = references_valid ? "none" : "missing_current";
        std::set<std::string> preliminary_cited, preliminary_current;
        for (std::size_t i = 0; references_valid && i < cited.GetLength(); ++i) {
            if (!cited[i].IsString()) { references_valid = false; reference_problem = "non_string"; break; }
            const auto id = std::string(cited[i].AsString().c_str());
            const auto found = evidence.find(id);
            if (found == evidence.end()) { references_valid = false; reference_problem = "unknown"; break; }
            if (!preliminary_cited.insert(id).second) { references_valid = false; reference_problem = "duplicate"; break; }
            if (found->second.invalid) { references_valid = false; reference_problem = "malformed"; break; }
        }
        for (std::size_t i = 0; references_valid && i < current.GetLength(); ++i) {
            if (!current[i].IsString()) { references_valid = false; reference_problem = "non_string"; break; }
            const auto id = std::string(current[i].AsString().c_str());
            const auto found = evidence.find(id);
            if (found == evidence.end() || !preliminary_cited.count(id)) { references_valid = false; reference_problem = "unknown"; }
            else if (!preliminary_current.insert(id).second) { references_valid = false; reference_problem = "duplicate"; }
            else if (!found->second.available || found->second.evidence.tool == "search_parameters") {
                references_valid = false; reference_problem = "unavailable";
            }
        }
        if (!references_valid) {
            std::cerr << "conversation evidence invalid reason=" << reference_problem << " toolResults=" << evidence.size() << '\n';
            if (++citation_corrections > 2) throw std::runtime_error("invalid evidence reference");
            JsonValue allowed_ids;
            unsigned allowed_count = 0, current_count = 0;
            for (const auto& [id, captured] : evidence)
                if (!captured.invalid) {
                    const bool current_allowed = captured.available && captured.evidence.tool != "search_parameters";
                    allowed_ids.WithBool(id.c_str(), current_allowed);
                    ++allowed_count;
                    if (current_allowed) ++current_count;
                }
            const auto correction = evidence.empty()
                ? std::string("No tools have returned evidence in this turn. If the answer needs current vehicle data, call a tool. ") +
                  "Otherwise call submit_answer with currentState false and both evidence and currentEvidence as empty arrays []."
                : !allowed_count
                ? std::string("No valid evidence remains from this turn. Do not cite any earlier evidence IDs. ") +
                  "Call submit_answer with currentState false and both evidence and currentEvidence as empty arrays []. "
                  "Explain that the requested data could not be verified without guessing a current value."
                : std::string("Evidence references were invalid or unavailable. Use only evidenceId values ") +
                "from tool results in this turn, and use currentEvidence only for available current observations. "
                "If evidence is unavailable, explain that without inventing a current value. The following object maps "
                "each allowed evidence ID to whether it can be used as current evidence; an empty object means both "
                "arrays must be empty: " + compact(allowed_ids) +
                (current_count ? ". Finish with submit_answer." :
                 ". No ID is eligible as current evidence; set currentState false and currentEvidence to []. Finish with submit_answer.");
            next = submission_id.empty() ? messages({text_message("user", correction)})
                                         : tool_result_message(submission_id, "error", correction.c_str());
            continue;
        }
        if (!submission_id.empty()) {
            if (iteration + 1 >= 8) throw std::runtime_error("harness iteration limit reached");
            const auto closed = provider(tool_result_message(submission_id, "success", "{\"accepted\":true}"));
            if (!valid() || std::chrono::steady_clock::now() >= deadline || closed.stop_reason != "end_turn" || !closed.calls.empty()) {
                std::cerr << "conversation completion invalid phase=submission_ack\n";
                throw std::runtime_error("invalid harness completion");
            }
        }
        HarnessAnswer result; result.text.assign(answer.begin(), answer.end());
        std::set<std::string> cited_ids;
        bool changed_passive_evidence = false;
        for (std::size_t i = 0; i < cited.GetLength(); ++i) {
            if (!cited[i].IsString()) throw std::runtime_error("invalid evidence reference");
            const auto id = std::string(cited[i].AsString().c_str());
            const auto found = evidence.find(id);
            if (found == evidence.end()) throw std::runtime_error("unknown evidence reference");
            if (!cited_ids.insert(id).second) throw std::runtime_error("duplicate evidence reference");
            if (found->second.invalid) throw std::runtime_error("malformed evidence");
            auto& captured = found->second;
            // Model generation can outlast a telemetry sample's freshness
            // window. Refresh passive evidence only if the exact same source,
            // field and value are still observed; never silently substitute a
            // changed value or repeat a parameter read/control lease.
            if (captured.available && captured.evidence.tool == "inspect_telemetry" && captured.limit > 0ms &&
                (std::chrono::steady_clock::now() + 350ms >= captured.at + captured.limit - captured.age ||
                 (captured.position && std::chrono::steady_clock::now() + 350ms >= captured.at + 2500ms - captured.heartbeat_age))) {
                const auto started = std::chrono::steady_clock::now();
                const auto refreshed = tool(captured.evidence.tool, captured.input);
                if (!valid() || std::chrono::steady_clock::now() >= deadline || refreshed.size() > 65536 || json_contains_nul(refreshed))
                    throw std::runtime_error("tool result unavailable");
                JsonValue previous(captured.evidence.json.c_str()), current(refreshed.c_str());
                const auto fresh = current.View();
                if (!previous.WasParseSuccessful() || !current.WasParseSuccessful() || !fresh.IsObject() ||
                    !fresh.ValueExists("availability") || !fresh.GetObject("availability").IsString() ||
                    fresh.GetString("availability") != "available" ||
                    !fresh.ValueExists("ageMs") || !fresh.GetObject("ageMs").IsIntegerType() || fresh.GetInt64("ageMs") < 0 ||
                    (captured.position && (!fresh.ValueExists("heartbeatAgeMs") ||
                     !fresh.GetObject("heartbeatAgeMs").IsIntegerType() || fresh.GetInt64("heartbeatAgeMs") < 0)))
                    throw std::runtime_error("stale evidence");
                const auto age = std::chrono::milliseconds(fresh.GetInt64("ageMs"));
                const auto heartbeat_age = captured.position ? std::chrono::milliseconds(fresh.GetInt64("heartbeatAgeMs")) : 0ms;
                previous.WithInt64("ageMs", 0); current.WithInt64("ageMs", 0);
                if (captured.position) { previous.WithInt64("heartbeatAgeMs", 0); current.WithInt64("heartbeatAgeMs", 0); }
                if (previous != current) { changed_passive_evidence = true; break; }
                captured.age = age; captured.heartbeat_age = heartbeat_age; captured.at = started;
                captured.evidence.json = refreshed; captured.evidence.captured_at = started;
            }
            if (captured.available && captured.limit > 0ms) {
                const auto expires = captured.at + captured.limit - captured.age;
                if (std::chrono::steady_clock::now() >= expires) throw std::runtime_error("stale evidence");
                result.evidence_expires = std::min(result.evidence_expires, expires);
                if (captured.position) {
                    const auto heartbeat_expires = captured.at + 2500ms - captured.heartbeat_age;
                    if (std::chrono::steady_clock::now() >= heartbeat_expires) throw std::runtime_error("stale heartbeat evidence");
                    result.evidence_expires = std::min(result.evidence_expires, heartbeat_expires);
                }
            }
            result.evidence.push_back(found->second.evidence);
        }
        if (changed_passive_evidence) {
            if (passive_replans >= 2 || iteration + 1 >= 8) throw std::runtime_error("telemetry changed during turn");
            ++passive_replans;
            for (auto& [id, captured] : evidence) {
                (void)id;
                if (captured.evidence.tool == "inspect_telemetry" ||
                    (passive_replans > 1 && captured.available && captured.limit > 0ms)) {
                    captured.available = false;
                    captured.invalid = true;
                }
            }
            std::cerr << "conversation evidence retry reason=changed attempt=" << passive_replans << '\n';
            auto instruction = std::string(passive_replans == 1
                ? "Telemetry changed while the answer was being prepared. Previous inspect_telemetry results are no longer valid. "
                  "Re-check the necessary fields with inspect_telemetry and compose a new answer using only valid evidence IDs. "
                  "Do not call search_parameters or read_parameter again. If fresh evidence is unavailable, explain that."
                : "Telemetry changed again before it could be verified. Previous inspect_telemetry results are no longer valid. "
                  "Further telemetry and parameter lookups are unavailable for this turn. Explain that the requested current "
                  "data could not be verified because it changed, and do not guess a current value. Use only valid evidence IDs.");
            if (passive_replans > 1 && std::none_of(evidence.begin(), evidence.end(),
                [](const auto& entry) { return !entry.second.invalid; }))
                instruction += " No valid evidence remains; set currentState false and both evidence arrays to [].";
            next = messages({text_message("user", instruction)});
            continue;
        }
        std::set<std::string> current_ids;
        for (std::size_t i = 0; i < current.GetLength(); ++i) {
            if (!current[i].IsString()) throw std::runtime_error("invalid current evidence reference");
            const auto id = std::string(current[i].AsString().c_str());
            const auto found = evidence.find(id);
            if (found == evidence.end() || !cited_ids.count(id) || !current_ids.insert(id).second || !found->second.available ||
                found->second.evidence.tool == "search_parameters" ||
                (found->second.limit > 0ms && found->second.age + (std::chrono::steady_clock::now() - found->second.at) >= found->second.limit) ||
                (found->second.position && found->second.heartbeat_age + (std::chrono::steady_clock::now() - found->second.at) >= 2500ms))
                throw std::runtime_error("stale or unavailable current evidence");
        }
        if (!valid() || std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("harness turn cancelled");
        history_.emplace_back("user", question); history_.emplace_back("assistant", result.text);
        if (history_.size() > 20) history_.erase(history_.begin(), history_.begin() + 2);
        return result;
    }
    throw std::runtime_error("harness iteration limit reached");
}
}
