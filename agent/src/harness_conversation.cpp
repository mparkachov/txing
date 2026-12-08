#include "agent/harness_conversation.hpp"
#include <aws/core/utils/json/JsonSerializer.h>
#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <stdexcept>

namespace txing::agent {
using namespace std::chrono_literals;
using Aws::Utils::Json::JsonValue;
namespace {
std::string compact(const JsonValue& value) { const auto text = value.View().WriteCompact(false); return {text.begin(), text.end()}; }
// Some Nova responses put a private thinking block before the JSON answer.
// Discard only that recognized leading block; all remaining text must still
// parse as the complete evidence envelope, and thinking is never returned.
std::string completion_json(const std::string& text) {
    auto start = text.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return {};
    constexpr auto open = "<thinking>";
    constexpr auto close = "</thinking>";
    if (text.compare(start, std::strlen(open), open) == 0) {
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
struct Captured {
    HarnessEvidence evidence;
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
    if (question.empty() || question.size() > 4096 || !valid() || std::chrono::steady_clock::now() >= deadline)
        throw std::runtime_error("invalid or cancelled harness turn");
    std::vector<JsonValue> initial;
    for (const auto& item : history_) initial.push_back(text_message(item.first, item.second));
    initial.push_back(text_message("user", question));
    auto next = messages(initial);
    std::map<std::string, Captured> evidence;
    std::set<std::string> ids;
    for (unsigned iteration = 0; iteration < 8; ++iteration) {
        if (!valid() || std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("harness turn cancelled");
        const auto response = provider(next);
        if (!valid() || std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("harness turn cancelled");
        if (response.stop_reason == "tool_use") {
            if (response.calls.empty() || evidence.size() + response.calls.size() > 8) throw std::runtime_error("too many tool calls");
            Aws::Utils::Array<JsonValue> blocks(response.calls.size());
            for (std::size_t i = 0; i < response.calls.size(); ++i) {
                const auto& call = response.calls[i];
                if (!ids.insert(call.id).second || (call.name != "describe_vehicle" && call.name != "inspect_telemetry" &&
                    call.name != "search_parameters" && call.name != "read_parameter")) throw std::runtime_error("invalid tool call");
                const auto started = std::chrono::steady_clock::now();
                const auto raw = tool(call.name, call.input);
                if (!valid() || std::chrono::steady_clock::now() >= deadline || raw.size() > 65536)
                    throw std::runtime_error("tool result unavailable");
                JsonValue payload(Aws::String(raw.data(), raw.size()));
                if (!payload.WasParseSuccessful() || !payload.View().IsObject() || !payload.View().ValueExists("availability") ||
                    !payload.View().GetObject("availability").IsString()) throw std::runtime_error("invalid tool result");
                Captured capture; capture.at = std::chrono::steady_clock::now();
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
        if (response.stop_reason != "end_turn" || response.text.size() > 16384) throw std::runtime_error("invalid harness completion");
        const auto envelope = completion_json(response.text);
        const JsonValue completion(Aws::String(envelope.data(), envelope.size()));
        const auto view = completion.View();
        if (!completion.WasParseSuccessful() || !view.IsObject() || !view.ValueExists("answer") || !view.GetObject("answer").IsString() ||
            !view.ValueExists("currentState") || !view.GetObject("currentState").IsBool() || !view.ValueExists("evidence") ||
            !view.GetObject("evidence").IsListType() || !view.ValueExists("currentEvidence") ||
            !view.GetObject("currentEvidence").IsListType()) throw std::runtime_error("invalid harness completion");
        const auto answer = view.GetString("answer");
        if (answer.empty() || answer.size() > 8192) throw std::runtime_error("invalid harness answer");
        const auto cited = view.GetArray("evidence");
        const auto current = view.GetArray("currentEvidence");
        if (cited.GetLength() > 8 || current.GetLength() > 8 ||
            view.GetBool("currentState") != (current.GetLength() != 0)) throw std::runtime_error("missing current evidence");
        HarnessAnswer result; result.text.assign(answer.begin(), answer.end());
        std::set<std::string> cited_ids;
        for (std::size_t i = 0; i < cited.GetLength(); ++i) {
            if (!cited[i].IsString()) throw std::runtime_error("invalid evidence reference");
            const auto id = std::string(cited[i].AsString().c_str());
            const auto found = evidence.find(id);
            if (found == evidence.end() || !cited_ids.insert(id).second || found->second.invalid) throw std::runtime_error("invalid evidence reference");
            const auto& captured = found->second;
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
