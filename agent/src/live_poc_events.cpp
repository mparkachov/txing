#include "agent/live_poc.hpp"
#include "agent/json_input.hpp"
#include <aws/core/utils/json/JsonSerializer.h>
#include <algorithm>
#include <cmath>
#include <regex>

namespace txing::agent {
const char* live_backend_model(LiveBackend backend) {
    return backend == LiveBackend::luna ? "gpt-6-luna" : "gpt-6.3-astra";
}

namespace live_poc {
using Aws::Utils::Json::JsonValue;
using Aws::Utils::Json::JsonView;
namespace {
constexpr char server[] = "virtual_quad_telemetry";
constexpr char tool[] = "get_status";
constexpr char speech_event[] = "quad_status_speech";

JsonView member(JsonView json, const char* key) {
    return json.IsObject() && json.ValueExists(key) ? json.GetObject(key) : JsonView{};
}
std::string string(JsonView json, const char* key) {
    const auto value = member(json, key);
    return value.IsString() ? value.AsString().c_str() : "";
}
std::optional<std::int64_t> count(JsonView json, const char* key) {
    const auto value = member(json, key);
    if (!value.IsIntegerType() || value.AsInt64() < 0) return {};
    return value.AsInt64();
}
std::string words(const std::string& value) {
    std::string result;
    for (unsigned char ch : value) {
        if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
        if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')) result += static_cast<char>(ch);
        else if (!result.empty() && result.back() != ' ') result += ' ';
    }
    if (!result.empty() && result.back() == ' ') result.pop_back();
    return result;
}
std::pair<std::string, std::string> visual_parts(const std::string& normalized) {
    if (normalized.rfind("landmark ", 0) != 0) return {};
    const auto status = normalized.find(" armed ", 9);
    if (status == std::string::npos || status <= 9 || status > 169) return {};
    return {normalized.substr(9, status - 9), normalized.substr(status + 1)};
}
bool descriptive_scene(std::string_view detail) {
    if (detail.empty()) return false;
    const auto phrase = " " + std::string(detail) + " ";
    for (const auto* qualifier : {" no ", " not ", " none ", " cannot ", " can t ",
                                  " unknown ", " unavailable ", " maybe ", " might "}) {
        if (phrase.find(qualifier) != std::string::npos) return false;
    }
    return true;
}
bool describes(std::string_view detail, std::string_view expected) {
    if (expected.empty() || !descriptive_scene(detail)) return false;
    const auto claim = " " + std::string(detail) + " ";
    const auto reference = " " + std::string(expected) + " ";
    if (claim.find(reference) != std::string::npos) return true;
    // An extra orientation does not change the landmark unless the reference specifies one.
    static const std::regex orientation(R"(\b(horizontal|vertical|diagonal) )");
    return !std::regex_search(reference, orientation) &&
        std::regex_replace(claim, orientation, "").find(reference) != std::string::npos;
}
std::optional<VehicleStatus> status_value(JsonView value, unsigned depth) {
    if (depth > 4) return {};
    if (value.IsListType()) {
        const auto parts = value.AsArray();
        if (parts.GetLength() == 1 && string(parts[0], "type") == "text")
            return status_value(member(parts[0], "text"), depth + 1);
        return {};
    }
    if (value.IsObject()) {
        if (value.ValueExists("error") || (member(value, "isError").IsBool() && value.GetBool("isError"))) return {};
        if (value.ValueExists("structuredContent")) return status_value(member(value, "structuredContent"), depth + 1);
        if (value.ValueExists("content")) return status_value(member(value, "content"), depth + 1);
        const auto armed = member(value, "armed");
        if (armed.IsBool()) return VehicleStatus{armed.AsBool(), string(value, "mode")};
        return {};
    }
    if (!value.IsString()) return {};
    const std::string text = value.AsString().c_str();
    if (text.empty() || text.size() > 8192 || json_contains_nul(text)) return {};
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first != std::string::npos && (text[first] == '{' || text[first] == '[')) {
        const JsonValue json(text.c_str());
        return json.WasParseSuccessful() ? status_value(json.View(), depth + 1) : std::nullopt;
    }
    // The pinned server also returns a text status with explicit named fields.
    static const std::regex mode(R"((?:^|[\s,])mode[ \t]*[=:][ \t]*([a-z][\w-]*)(?=$|[\s,]))", std::regex::icase);
    static const std::regex armed(R"((?:^|[\s,])armed[ \t]*[=:][ \t]*(true|false|yes|no)(?=$|[\s,]))", std::regex::icase);
    const auto one = [&](const std::regex& pattern) -> std::string {
        auto current = std::sregex_iterator(text.begin(), text.end(), pattern);
        if (current == std::sregex_iterator{}) return {};
        const auto matched = (*current)[1].str();
        return ++current == std::sregex_iterator{} ? matched : "";
    };
    const auto state = words(one(armed));
    if (state.empty()) return {};
    return VehicleStatus{state == "yes" || state == "true", one(mode)};
}
std::optional<VehicleStatus> tool_status(JsonView item) {
    auto result = status_value(member(item, "output"), 0);
    static const std::regex mode(R"([a-zA-Z][a-zA-Z0-9_-]{0,30})");
    if (!result || !std::regex_match(result->mode, mode)) return {};
    const auto normalized = words(result->mode);
    if (normalized == "na" || normalized == "n a" || normalized == "null" ||
        normalized == "none" || normalized.rfind("mode ", 0) == 0 ||
        normalized.rfind("unavailable", 0) == 0 || normalized.rfind("unknown", 0) == 0) return {};
    return result;
}
bool expected_model(LiveBackend backend, const std::string& actual) {
    const std::string alias = live_backend_model(backend);
    static const std::regex date(R"(-[0-9]{4}-[0-9]{2}-[0-9]{2})");
    return actual == alias || (actual.rfind(alias, 0) == 0 && std::regex_match(actual.substr(alias.size()), date));
}

void classify_provider_error(Evidence& evidence, JsonView error, const char* fallback) {
    const auto parameter = words(string(error, "param"));
    const auto message = words(string(error, "message"));
    const auto code = words(string(error, "code"));
    const auto contains = [](const std::string& text, const char* phrase) {
        return (" " + text + " ").find(std::string(" ") + phrase + " ") != std::string::npos;
    };
    // Provider messages can contain request data. Report fixed diagnostic labels only.
    if (contains(parameter, "tools") || contains(message, "mcp") || contains(message, "tunnel"))
        evidence.provider_area = "mcp";
    else if (contains(parameter, "model") || contains(message, "model"))
        evidence.provider_area = "model";
    else if (contains(code, "audio") || contains(code, "speech") || contains(message, "speech generation"))
        evidence.provider_area = "speech";
    else if (contains(code, "video") || contains(message, "video input")) evidence.provider_area = "video";
    else evidence.provider_area = fallback;

    if (contains(message, "timed out") || contains(message, "timeout") || contains(message, "deadline exceeded"))
        evidence.provider_error = "timeout";
    else if (contains(message, "insufficient quota") || contains(message, "credit balance") || contains(message, "billing"))
        evidence.provider_error = "billing_or_quota";
    else if (contains(message, "rate limit")) evidence.provider_error = "rate_limit";
    else if (contains(message, "permission") ||
             contains(message, "forbidden") || contains(message, "unauthorized") || contains(message, "access denied") ||
             contains(message, "does not have access")) evidence.provider_error = "access_denied";
    else if (contains(message, "unreachable") || contains(message, "offline") || contains(message, "connection refused"))
        evidence.provider_error = "unavailable";
    else if (contains(message, "unsupported") || contains(message, "not supported")) evidence.provider_error = "unsupported";
    else if (contains(message, "invalid")) evidence.provider_error = "invalid_configuration";
    else evidence.provider_error = "unclassified";
}
}

bool valid_tunnel_id(const std::string& value) {
    static const std::regex id("tunnel_[a-z0-9]{32}");
    return std::regex_match(value, id);
}

bool valid_api_key(const std::string& value) {
    return !value.empty() && value.size() <= 4096 && value.find_first_not_of(
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_") == std::string::npos;
}

bool valid_landmark(const std::string& landmark) {
    const auto normalized = words(landmark);
    return landmark.size() <= 80 && normalized.find(' ') != std::string::npos;
}

std::string session_request(LiveBackend backend, const std::string& tunnel_id, const std::string& offer, LiveMode mode,
                            bool direct) {
    JsonValue session(R"({
        "model":"gpt-live-1.2",
        "store":false,
        "instructions":"This is a read-only status check. Stay silent until a tool-backed result arrives. Speak the answer once in the form Armed yes or Armed no, followed by Mode and the exact flight mode. If the result is unavailable, say status unavailable. Never guess.",
        "delegation":{"type":"responses","responses":{
            "include_input_audio":false,
            "instructions":"For the typed status question call get_status exactly once. Use only its explicit armed state and mode. Give Live the result as Armed yes or Armed no, followed by Mode and the exact mode. Report status unavailable if either field is missing.",
            "tool_choice":"required",
            "parallel_tool_calls":false
        }}
    })");
    if (direct) {
        // The simulator carries media only. Control and evidence stay on the agent's trusted sideband.
        session.WithObject("client", JsonValue(R"({"data_channel":{"allowed_client_events":[],"allowed_server_events":[]}})"));
    }
    JsonValue responses(session.View().GetObject("delegation").GetObject("responses").Materialize());
    if (mode == LiveMode::chat_video) {
        session.WithString("instructions", "Observe the simulator camera continuously. Stay silent and do not initiate delegation. "
            "The application explicitly requests Responses work for typed Office questions. "
            "Supply current sampled camera frames for each request. Never take action.");
        responses.WithString("instructions", "Answer the latest typed Office question from the current sampled video frames. "
            "Use the images supplied for this request. Earlier descriptions or images cannot establish a current view. "
            "Describe a specific visible object or landmark using one short phrase with a concrete visible attribute. "
            "Call get_status exactly once and use its explicit armed state and mode. Return one line: Landmark followed by the description, "
            "then Armed yes or Armed no, then Mode and the exact flight mode. Report unavailable inputs and never guess.");
    } else if (mode == LiveMode::chat) {
        session.WithString("instructions", "This is a typed read-only virtual quad status interface. Stay silent. "
            "The application displays the verified Responses result in chat.");
        responses.WithString("instructions", "Use get_status once to answer the caller's typed request about the current virtual quad. "
            "Return the explicit armed state and exact flight mode in one line in the form Armed yes. Mode <mode>. or Armed no. Mode <mode>. "
            "If either field is unavailable, report status unavailable. Never guess or take action.");
    } else if (mode == LiveMode::video || mode == LiveMode::camera_withheld) {
        session.WithString("instructions", "This is a read-only check of the virtual quad's live camera. "
            "When you see a stable current camera view, initiate exactly one Responses delegation, even if the caller is silent. "
            "Ask it to use sampled camera frames to describe the prominent stationary landmark nearest the center of the view, "
            "including a distinguishing visible attribute, "
            "and to call get_status for the armed state and flight mode. The application reads the delegated result. "
            "Stay silent during the visual check. If asked without a current camera view, say exactly Camera unavailable. "
            "Do not delegate or describe a scene without a current camera view. Do not guess missing information.");
        responses.WithString("instructions", "Use the supplied sampled video frames to describe the prominent stationary "
            "landmark nearest the center of the view in a short phrase including a distinguishing visible attribute. "
            "Call get_status exactly once and use its explicit "
            "armed state and flight mode. Return one line: Landmark followed by the description, then Armed yes or Armed no, "
            "then Mode followed by the exact flight mode. Report unavailable inputs and never guess.");
    }
    responses.WithString("model", live_backend_model(backend));
    Aws::Utils::Array<JsonValue> tools(1);
    tools[0] = JsonValue(R"({"type":"mcp","server_label":"virtual_quad_telemetry","allowed_tools":["get_status"],"require_approval":"never"})")
        .WithString("tunnel_id", tunnel_id.c_str());
    responses.WithArray("tools", std::move(tools));
    session.WithObject("delegation", JsonValue().WithString("type", "responses").WithObject("responses", std::move(responses)));
    return JsonValue().WithObject("session", std::move(session))
        .WithObject("transport", JsonValue().WithString("type", "webrtc").WithString("sdp", offer.c_str()))
        .View().WriteCompact().c_str();
}

const char* spoken_status_name(SpokenStatus status) {
    switch (status) {
        case SpokenStatus::missing: return "missing";
        case SpokenStatus::unclear: return "unclear";
        case SpokenStatus::disagrees: return "disagrees";
        case SpokenStatus::matches: return "matches";
    }
    return "unclear";
}

namespace {
SpokenStatus check_status(const std::string& spoken, bool armed, const std::string& flight_mode) {
    if (spoken.empty()) return SpokenStatus::missing;
    // Match a whole status statement so an extra qualifier or contradiction cannot be ignored.
    static const std::regex armed_clause(
        R"(^(?:(?:the (?:virtual )?quad|the vehicle|it) (?:is |s )?)?(?:currently )?(armed (?:yes|no|true|false)|not armed|disarmed|unarmed|armed) (.+)$)");
    static const std::regex named_mode(R"(^(?:and )?(?:(?:its|the) )?(?:current )?(?:flight )?mode (?:is )?(.+)$)");
    static const std::regex in_mode(
        R"(^(?:and )?(?:(?:it is|it s|the (?:virtual )?quad is) )?(?:currently )?in (?:the )?(.+?) (?:flight )?mode$)");
    std::smatch state, mode;
    if (!std::regex_match(spoken, state, armed_clause)) return SpokenStatus::unclear;
    const auto mode_clause = state[2].str();
    if (!std::regex_match(mode_clause, mode, named_mode) && !std::regex_match(mode_clause, mode, in_mode))
        return SpokenStatus::unclear;
    const auto said = state[1].str();
    const bool spoken_armed = said == "armed" || said == "armed yes" || said == "armed true";
    auto spoken_mode = mode[1].str();
    if (spoken_mode == "stabilise") spoken_mode = "stabilize";
    return spoken_armed == armed && spoken_mode == flight_mode ? SpokenStatus::matches : SpokenStatus::disagrees;
}
}

Evidence::Evidence(LiveBackend model, LiveMode run_mode, std::string expected)
    : backend(model), mode(run_mode), landmark(words(expected)) {}

SpokenStatus Evidence::spoken_status() const {
    const auto spoken = words(transcript);
    if (mode == LiveMode::video && !spoken.empty()) {
        const auto parts = visual_parts(spoken);
        if (parts.first.empty()) return SpokenStatus::unclear;
        return check_status(parts.second, armed, flight_mode);
    }
    return check_status(spoken, armed, flight_mode);
}

bool Evidence::scene_matches() const {
    return mode == LiveMode::video && (discarded_scene_match || describes(landmark_claim(), landmark));
}

std::string Evidence::landmark_claim() const {
    return visual_mode(mode) ? visual_parts(words(backend_answer)).first : std::string{};
}

bool Evidence::backend_status_matches() const {
    if (mode == LiveMode::chat)
        return discarded_backend_status || check_status(words(backend_answer), armed, words(flight_mode)) == SpokenStatus::matches;
    return visual_mode(mode) && (discarded_backend_status ||
        check_status(visual_parts(words(backend_answer)).second, armed, words(flight_mode)) == SpokenStatus::matches);
}

std::optional<VehicleStatus> Evidence::verified_backend_status() const {
    if ((chat_mode(mode) || mode == LiveMode::video) && (mode == LiveMode::chat_video || finalized) && answer_matches())
        return VehicleStatus{armed, flight_mode};
    return {};
}

bool Evidence::camera_unavailable() const {
    return mode == LiveMode::camera_withheld && (discarded_no_view || words(transcript) == "camera unavailable");
}

bool Evidence::answer_matches() const {
    if (closing && !verify_on_close) return false;
    if (mode == LiveMode::camera_withheld) return asked && !delegated && failure.empty() && camera_unavailable();
    if (!asked || !delegated || !tool_succeeded || !completed || !failure.empty()) return false;
    if (mode == LiveMode::video) return scene_matches() && backend_status_matches();
    if (mode == LiveMode::chat_video) return descriptive_scene(landmark_claim()) && backend_status_matches();
    if (mode == LiveMode::chat) return backend_status_matches();
    return spoken_status() == SpokenStatus::matches;
}

SpokenStatus Evidence::reported_spoken_status() const {
    return discarded_spoken_status ? *discarded_spoken_status : spoken_status();
}

std::optional<std::string> Evidence::speech_request() const {
    if (mode != LiveMode::telemetry || !asked || !delegated || !tool_succeeded || !completed || !failure.empty() ||
        closing || closed || speech_requested) return {};
    const auto state = spoken_status();
    if (state != SpokenStatus::missing && state != SpokenStatus::unclear) return {};
    const auto status = std::string(armed ? "Armed yes. Mode " : "Armed no. Mode ") + flight_mode + '.';
    return JsonValue(R"({"type":"session.commentary.append","delegation_id":null})")
        .WithString("event_id", speech_event).WithString("content", status.c_str()).View().WriteCompact().c_str();
}

void Evidence::begin_speech_request() {
    speech_requested = true;
    transcript.clear();
    last_transcript = {};
}

void Evidence::begin_closing(bool verify_answer) {
    closing = true;
    verify_on_close = verify_answer;
    if (!verify_answer) {
        discarded_spoken_status = spoken_status();
        discarded_scene_match = scene_matches();
        discarded_backend_status = backend_status_matches();
        discarded_no_view = camera_unavailable();
        transcript.clear();
        backend_answer.clear();
    }
}

void Evidence::set_camera_turn(std::string request_event) {
    if (!delegation_id.empty()) retired_delegations.insert(delegation_id);
    auto next = Evidence(backend, mode);
    next.retired_delegations = std::move(retired_delegations);
    next.session_id = std::move(session_id);
    next.started = started;
    next.asked = !request_event.empty();
    next.camera_request_event = std::move(request_event);
    *this = std::move(next);
}

void Evidence::consume(const std::string& raw, Time now) {
    if (closed) return;
    const JsonValue event(json_contains_nul(raw) ? "" : raw.c_str());
    const auto json = event.View();
    if (!event.WasParseSuccessful() || !json.IsObject()) {
        if (!closing || verify_on_close) failure = "invalid_live_event";
        return;
    }
    const auto type = string(json, "type");
    if (type == "session.closed") {
        closed = true;
        const auto session = member(json, "session");
        const auto reason = string(json, "reason");
        if (reason == "close_requested") close_reason = "close_requested";
        else if (reason == "expired") close_reason = "expired";
        else if (reason == "content") close_reason = "content";
        else if (reason == "remote_hangup") close_reason = "remote_hangup";
        else if (reason == "connection_lost") close_reason = "connection_lost";
        else close_reason = "unclassified";
        finalized = !session_id.empty() && string(session, "id") == session_id &&
                    reason == "close_requested";
        const auto seconds = member(member(json, "usage"), "seconds");
        if (seconds.IsIntegerType() || seconds.IsFloatingPointType()) {
            const auto used = seconds.AsDouble();
            if (std::isfinite(used) && used >= 0) usage_seconds = used;
        }
        if (!closing) failure = "live_closed_early";
        return;
    }
    if ((closing && (!verify_on_close || visual_mode(mode))) || !failure.empty()) return;
    if (type == "error" || type == "transport.failed") {
        const auto error = member(json, "error");
        const auto client_event = string(error, "client_event_id");
        if (mode == LiveMode::chat_video && type == "error" &&
            string(error, "code") != "responses_validation_failed" &&
            (!asked || (!client_event.empty() && client_event != camera_request_event &&
                         client_event != camera_request_event + "_input"))) return;
        if (string(error, "code") == "responses_validation_failed") {
            failure = "responses_configuration_failed";
            classify_provider_error(*this, error, "responses_configuration");
        } else {
            failure = "live_provider_error";
            classify_provider_error(*this, error, "live");
        }
        return;
    }
    if (type == "session.started") {
        const auto session = member(json, "session");
        started = !session_id.empty() && string(session, "id") == session_id;
        if (!started) failure = "unexpected_live_session";
        return;
    }
    if (mode == LiveMode::chat_video && type == "session.delegation.created") {
        const auto id = string(member(json, "delegation"), "id");
        if (retired_delegations.count(id)) return;
        const auto client_event = string(json, "client_event_id");
        if (!asked || (!client_event.empty() && client_event != camera_request_event)) {
            if (!id.empty()) retired_delegations.insert(id);
            return;
        }
    }
    if (!asked) {
        if (type == "session.delegation.created" && (visual_mode(mode) || mode == LiveMode::camera_withheld))
            failure = "delegation_before_visual_input";
        else if (type == "session.delegation.created" && mode == LiveMode::chat) failure = "delegation_before_question";
        return;
    }
    if (type == "session.commentary.appended") {
        if (speech_requested && string(json, "client_event_id") == speech_event) speech_acknowledged = true;
    } else if (type == "session.delegation.created") {
        const auto work = member(json, "delegation");
        if (mode == LiveMode::camera_withheld || delegated || string(work, "target") != "responses") {
            failure = "unexpected_delegation";
            return;
        }
        delegation_id = string(work, "id"); response_id = string(work, "response_id");
        delegated = !delegation_id.empty();
        if (!delegated || ((visual_mode(mode) || chat_mode(mode)) && response_id.empty())) failure = "invalid_delegation";
        else first_delegation = now;
    } else if (type == "session.output_transcript.delta" && (tool_succeeded || mode == LiveMode::camera_withheld)) {
        const auto start = count(json, "start_ms"), end = count(json, "end_ms");
        // The provider can report appended context with a zero-length audio range.
        if (!start || !end || *end <= *start) return;
        const auto delta = string(json, "delta");
        if (transcript.size() + delta.size() > 2048) failure = "live_answer_too_long";
        else if (!delta.empty()) { transcript += delta; last_transcript = now; transcript_received = true; }
    } else if (type == "response.event") {
        const bool same_delegation = delegated && string(json, "delegation_id") == delegation_id;
        if (mode == LiveMode::chat_video && !same_delegation) return;
        const auto nested = member(json, "event");
        const auto name = string(nested, "type");
        if (name == "response.failed" || name == "response.incomplete" || name == "error" || name == "response.mcp_call.failed") {
            failure = "responses_or_mcp_failed";
            return;
        }
        if (!same_delegation) return;
        if (name == "response.output_item.done") {
            const auto item = member(nested, "item");
            const auto item_type = string(item, "type");
            if (item_type == "mcp_list_tools") {
                const auto list = member(item, "tools");
                if (!list.IsListType() || string(item, "server_label") != server || item.ValueExists("error")) {
                    failure = "mcp_discovery_failed";
                    return;
                }
                const auto tools = list.AsArray();
                discovered = tools.GetLength() == 1 && string(tools[0], "name") == tool;
                if (!discovered) failure = "unexpected_mcp_tools";
            } else if (item_type == "mcp_call") {
                const auto status = tool_status(item);
                const auto call_status = string(item, "status");
                if (tool_succeeded) mcp_error = "duplicate_call";
                else if (string(item, "server_label") != server || string(item, "name") != tool) mcp_error = "unexpected_tool";
                else if (item.ValueExists("error")) mcp_error = "tool_error";
                else if (!string(item, "approval_request_id").empty()) mcp_error = "approval_required";
                else if (!call_status.empty() && call_status != "completed") mcp_error = "call_incomplete";
                else if (!status) mcp_error = "status_fields_unavailable";
                // Managed visual delegation can use a server list obtained
                // before this delegation. The call itself is still mandatory.
                else if (mode == LiveMode::telemetry && !discovered) mcp_error = "discovery_missing";
                if (mcp_error) failure = "mcp_status_unavailable";
                else { tool_succeeded = true; armed = status->armed; flight_mode = chat_mode(mode) ? status->mode : words(status->mode); }
            } else if (item_type == "mcp_approval_request" || item_type == "function_call") {
                failure = "unexpected_tool_request";
            } else if ((visual_mode(mode) || chat_mode(mode)) && item_type == "message" &&
                       string(item, "role") == "assistant") {
                const auto content = member(item, "content");
                if (!content.IsListType()) return;
                const auto parts = content.AsArray();
                for (std::size_t index = 0; index < parts.GetLength(); ++index) {
                    const auto part = parts[index];
                    if (string(part, "type") != "output_text") continue;
                    const auto text = string(part, "text");
                    if (backend_answer.size() + text.size() > 1024) { failure = "visual_answer_too_long"; return; }
                    backend_answer += text;
                    if (visual_mode(mode)) backend_visual_answer_received |= !text.empty();
                }
            }
        } else if (name == "response.completed") {
            const auto response = member(nested, "response");
            if ((!response_id.empty() && string(response, "id") != response_id) ||
                !expected_model(backend, string(response, "model")) || string(response, "status") != "completed" || !tool_succeeded) {
                failure = "responses_evidence_incomplete";
                return;
            }
            completed = true;
            backend_completed = now;
            const auto usage = member(response, "usage");
            input_tokens = count(usage, "input_tokens"); output_tokens = count(usage, "output_tokens");
        }
    }
}
}
}
