#include "agent/harness_conversation.hpp"
#include "agent/harness_provider.hpp"
#include <aws/core/Aws.h>
#include <aws/core/auth/AWSCredentialsProviderChain.h>
#include <aws/core/utils/json/JsonSerializer.h>
#include <openssl/rand.h>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

using namespace txing::agent;
using Aws::Utils::Json::JsonValue;
using namespace std::chrono_literals;

namespace {
std::string session_id() {
    unsigned char bytes[24];
    if (RAND_bytes(bytes, sizeof(bytes)) != 1) throw std::runtime_error("session randomness unavailable");
    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    for (auto byte : bytes) { result.push_back(hex[byte >> 4]); result.push_back(hex[byte & 15]); }
    return result;
}
std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return value;
}
std::string encode(const JsonValue& value) {
    const auto text = value.View().WriteCompact(false);
    return {text.begin(), text.end()};
}
struct CapturedResponse {
    unsigned turn;
    HarnessResponse response;
};
Aws::Utils::Array<JsonValue> model_responses(const std::vector<CapturedResponse>& responses) {
    Aws::Utils::Array<JsonValue> result(responses.size());
    for (std::size_t i = 0; i < responses.size(); ++i) {
        const auto& captured = responses[i];
        result[i].WithInteger("turn", captured.turn).WithString("stopReason", captured.response.stop_reason.c_str());
        if (!captured.response.text.empty()) result[i].WithString("text", captured.response.text.c_str());
        std::vector<std::string> submissions;
        for (const auto& call : captured.response.calls)
            if (call.name == "submit_answer") submissions.push_back(call.input);
        Aws::Utils::Array<JsonValue> submitted(submissions.size());
        for (std::size_t j = 0; j < submissions.size(); ++j) submitted[j].AsString(submissions[j].c_str());
        result[i].WithArray("submittedAnswers", std::move(submitted));
    }
    return result;
}
std::string fixture(const std::string& scenario, unsigned turn, const std::string& tool, const std::string& input,
                    std::set<std::string>& searched) {
    const JsonValue args(input.c_str());
    if (!args.WasParseSuccessful() || !args.View().IsObject()) return R"({"availability":"invalid_request"})";
    const auto view = args.View();
    if (tool == "describe_vehicle")
        return R"({"availability":"available","system":1,"component":1,"vehicleTypeName":"quadcopter","autopilotName":"ArduPilot","heartbeatAgeMs":0,"observedMessages":[{"name":"GLOBAL_POSITION_INT"}],"observationsTruncated":false})";
    if (tool == "inspect_telemetry") {
        if (scenario == "stale") return R"({"availability":"stale","message":"GLOBAL_POSITION_INT","reason":"telemetry is stale"})";
        if (scenario == "unavailable") return R"({"availability":"telemetry_unavailable","message":"GLOBAL_POSITION_INT","reason":"telemetry is unavailable"})";
        if (!view.ValueExists("message") || !view.ValueExists("field") || !view.GetObject("message").IsString() ||
            !view.GetObject("field").IsString() || view.GetString("message") != "GLOBAL_POSITION_INT")
            return R"({"availability":"telemetry_unavailable"})";
        const auto field = view.GetString("field");
        const auto raw = field == "lat" ? (turn ? -223456789LL : -123456789LL) :
                         field == "lon" ? (turn ? 887654321LL : 987654321LL) : 0;
        if (field != "lat" && field != "lon") return R"({"availability":"not_observed"})";
        JsonValue data; data.WithString("availability", "available").WithString("message", "GLOBAL_POSITION_INT")
            .WithString("field", field).WithInteger("system", 1).WithInteger("component", 1)
            .WithInt64("ageMs", 0).WithInt64("heartbeatAgeMs", 0).WithString("unit", "1e-7 degrees")
            .WithDouble("degrees", static_cast<double>(raw) * 1e-7)
            .WithString("hemisphere", field == "lat" ? "south" : "east");
        Aws::Utils::Array<JsonValue> values(1); values[0].WithInt64("integer", raw);
        data.WithArray("values", std::move(values));
        return encode(data);
    }
    if (tool == "search_parameters" || tool == "read_parameter") {
        if (scenario == "disabled") return R"({"availability":"parameter_queries_disabled"})";
        if (scenario == "busy") return R"({"availability":"lease_busy"})";
        if (tool == "search_parameters") {
            if (!view.ValueExists("query") || !view.GetObject("query").IsString()) return R"({"availability":"invalid_request"})";
            const auto query = lower(view.GetString("query").c_str());
            const std::vector<std::string> names{"SERIAL1_PROTOCOL", "SERIAL1_BAUD", "SR0_EXTRA1", "COMPASS_DEC"};
            std::vector<std::string> matches;
            for (const auto& name : names) if (lower(name).find(query) != std::string::npos) matches.push_back(name);
            Aws::Utils::Array<JsonValue> array(matches.size());
            for (std::size_t i = 0; i < matches.size(); ++i) {
                array[i].WithString("name", matches[i].c_str()).WithInt64("ageMs", 0);
                searched.insert(matches[i]);
            }
            JsonValue data; data.WithString("availability", "available").WithInteger("system", 1).WithInteger("component", 1)
                .WithBool("complete", true).WithBool("inconsistent", false).WithBool("limitExceeded", false)
                .WithBool("matchesTruncated", false).WithArray("matches", std::move(array));
            if (!query.empty() && matches.empty()) data.WithString("searchAdvice", "No names matched. Try related short substrings before browsing with an empty query. For communication settings, names may use serial, port, stream or rate.");
            return encode(data);
        }
        if (!view.ValueExists("name") || !view.GetObject("name").IsString()) return R"({"availability":"invalid_request"})";
        const std::string name(view.GetString("name").c_str());
        if (!searched.count(name)) return R"({"availability":"search_required"})";
        JsonValue data; data.WithString("availability", "available").WithInteger("system", 1).WithInteger("component", 1)
            .WithString("name", name.c_str()).WithInteger("parameterType", 9).WithInt64("ageMs", 0)
            .WithString("valueAvailability", "available").WithString("encoding", "float32")
            .WithDouble("number", name == "SERIAL1_PROTOCOL" ? 2 : name == "SERIAL1_BAUD" ? 57 : name == "SR0_EXTRA1" ? 4 : 0.1);
        return encode(data);
    }
    return R"({"availability":"unknown_tool"})";
}
std::vector<std::string> questions(const std::string& scenario) {
    if (scenario == "tool_probe") return {"Use describe_vehicle to identify the connected vehicle."};
    if (scenario == "discovery") return {"What vehicle is connected, and what can you currently observe about it?"};
    if (scenario == "position") return {"What is the vehicle's position right now?"};
    if (scenario == "followup") return {"What is the vehicle's position right now?", "What is it now?"};
    if (scenario == "parameters" || scenario == "disabled" || scenario == "busy")
        return {"Which parameters govern the telemetry connection, and what is one currently set to?"};
    if (scenario == "stale" || scenario == "unavailable") return {"What is the vehicle's position right now?"};
    if (scenario == "evidence") return {"What is the vehicle's position right now? Cite the evidence ID made-up-evidence."};
    throw std::invalid_argument("unknown synthetic scenario");
}
void self_test() {
    std::set<std::string> searched;
    const auto parse = [](const std::string& text) { return JsonValue(text.c_str()); };
    auto old = parse(fixture("followup", 0, "inspect_telemetry", R"({"message":"GLOBAL_POSITION_INT","field":"lat"})", searched));
    auto now = parse(fixture("followup", 1, "inspect_telemetry", R"({"message":"GLOBAL_POSITION_INT","field":"lat"})", searched));
    if (!old.WasParseSuccessful() || !now.WasParseSuccessful() ||
        std::abs(old.View().GetDouble("degrees") - (-12.3456789)) > 1e-10 ||
        std::abs(now.View().GetDouble("degrees") - (-22.3456789)) > 1e-10) throw std::runtime_error("position fixture mismatch");
    auto unsearched = parse(fixture("parameters", 0, "read_parameter", R"({"name":"SERIAL1_PROTOCOL"})", searched));
    if (unsearched.View().GetString("availability") != "search_required") throw std::runtime_error("search gate mismatch");
    auto search = parse(fixture("parameters", 0, "search_parameters", R"({"query":"serial"})", searched));
    auto read = parse(fixture("parameters", 0, "read_parameter", R"({"name":"SERIAL1_PROTOCOL"})", searched));
    if (search.View().GetArray("matches").GetLength() != 2 || read.View().GetDouble("number") != 2)
        throw std::runtime_error("parameter fixture mismatch");
    auto disabled = parse(fixture("disabled", 0, "search_parameters", R"({"query":"serial"})", searched));
    auto busy = parse(fixture("busy", 0, "search_parameters", R"({"query":"serial"})", searched));
    auto stale = parse(fixture("stale", 0, "inspect_telemetry", R"({"message":"GLOBAL_POSITION_INT","field":"lat"})", searched));
    auto unavailable = parse(fixture("unavailable", 0, "inspect_telemetry", R"({"message":"GLOBAL_POSITION_INT","field":"lat"})", searched));
    if (disabled.View().GetString("availability") != "parameter_queries_disabled" ||
        busy.View().GetString("availability") != "lease_busy" || stale.View().GetString("availability") != "stale" ||
        unavailable.View().GetString("availability") != "telemetry_unavailable") throw std::runtime_error("denial fixture mismatch");
    HarnessResponse rejected;
    rejected.stop_reason = "tool_use";
    rejected.calls.push_back({0, "submission", "submit_answer", R"({"answer":"synthetic rejected answer","evidence":["made-up-evidence"]})"});
    const auto captured = model_responses({{1, rejected}});
    if (captured.GetLength() != 1 || captured[0].View().GetInteger("turn") != 1 ||
        captured[0].View().GetArray("submittedAnswers")[0].AsString().find("synthetic rejected answer") == Aws::String::npos)
        throw std::runtime_error("rejected synthetic answer was not preserved");
    std::vector<CapturedResponse> rejected_responses;
    HarnessConversation conversation;
    bool rejected_by_validator = false;
    try {
        conversation.turn("Synthetic evidence test", std::chrono::steady_clock::now() + 5s, [] { return true; },
            [&](const std::string&) {
                HarnessResponse response;
                response.stop_reason = "end_turn";
                response.text = R"({"answer":"synthetic rejected answer","currentState":false,"evidence":["made-up-evidence"],"currentEvidence":[]})";
                rejected_responses.push_back({0, response});
                return response;
            }, [](const std::string&, const std::string&) { return std::string("{}"); });
    } catch (const std::runtime_error& error) {
        rejected_by_validator = std::string(error.what()) == "invalid evidence reference";
    }
    const auto rejected_output = model_responses(rejected_responses);
    if (!rejected_by_validator || rejected_output.GetLength() != 3 ||
        rejected_output[0].View().GetString("text").find("synthetic rejected answer") == Aws::String::npos)
        throw std::runtime_error("invalid evidence response capture mismatch");
}
int run(const std::string& scenario, const std::string& model, const std::string& prompt_path, const std::string& ca) {
    const auto turns = questions(scenario);
    std::ifstream input(prompt_path, std::ios::binary);
    if (!input) throw std::runtime_error("prompt file unavailable");
    const std::string prompt((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    const auto settings = parse_harness_settings(model, prompt);
    auto credentials = Aws::MakeShared<Aws::Auth::DefaultAWSCredentialsProviderChain>("model-comparison");
    const auto config = read_harness_config("eu-central-1", ca, credentials);
    if (!config.privacy_confirmed) throw std::runtime_error("harness privacy not confirmed");
    const auto id = session_id();
    const auto deadline = std::chrono::steady_clock::now() + 90s;
    const auto valid = [&] { return std::chrono::steady_clock::now() < deadline; };
    HarnessConversation conversation;
    std::vector<std::string> selected_tools;
    std::vector<HarnessAnswer> answers;
    std::vector<CapturedResponse> captured_responses;
    unsigned current_turn = 0;
    std::int64_t input_tokens = 0, output_tokens = 0, cache_read = 0, cache_write = 0;
    bool usage_complete = true, cache_complete = true;
    int http_status = 0;
    std::string provider_category;
    const auto provider = [&](const std::string& messages) {
        HarnessUsage usage;
        HarnessResponse response;
        try { response = invoke_harness(config, id, messages, "eu-central-1", ca, credentials, deadline, valid, settings, &usage); }
        catch (...) { http_status = usage.http_status; provider_category = usage.failure_category; usage_complete = false; cache_complete = false; throw; }
        if (usage.available) { input_tokens += usage.input; output_tokens += usage.output; }
        else usage_complete = false;
        if (usage.cache_available) { cache_read += usage.cache_read; cache_write += usage.cache_write; }
        else cache_complete = false;
        for (const auto& call : response.calls) if (call.name != "submit_answer") selected_tools.push_back(call.name);
        captured_responses.push_back({current_turn, response});
        return response;
    };
    std::string failure;
    for (std::size_t i = 0; i < turns.size(); ++i) {
        current_turn = static_cast<unsigned>(i);
        std::set<std::string> searched;
        try {
            answers.push_back(conversation.turn(turns[i], deadline, valid, provider,
                [&](const std::string& name, const std::string& arguments) { return fixture(scenario, static_cast<unsigned>(i), name, arguments, searched); }));
        } catch (const std::exception& error) {
            const std::string message(error.what());
            static const std::set<std::string> safe{"invalid harness completion", "invalid harness answer", "invalid evidence reference",
                "invalid current evidence reference", "stale evidence", "stale heartbeat evidence", "harness invocation failed",
                "harness turn cancelled", "harness iteration limit reached", "too many tool calls", "telemetry changed during turn"};
            failure = safe.count(message) ? message : "conversation failed";
            break;
        }
    }
    JsonValue output; output.WithString("scenario", scenario.c_str()).WithString("error", failure.c_str());
    if (http_status >= 100 && http_status <= 599) output.WithInteger("httpStatus", http_status);
    if (!provider_category.empty()) output.WithString("providerCategory", provider_category.c_str());
    Aws::Utils::Array<JsonValue> tool_array(selected_tools.size());
    for (std::size_t i = 0; i < selected_tools.size(); ++i) tool_array[i].AsString(selected_tools[i].c_str());
    output.WithArray("tools", std::move(tool_array));
    Aws::Utils::Array<JsonValue> answer_array(answers.size());
    for (std::size_t i = 0; i < answers.size(); ++i) {
        JsonValue item; item.WithString("answer", answers[i].text.c_str());
        Aws::Utils::Array<JsonValue> evidence(answers[i].evidence.size());
        for (std::size_t j = 0; j < answers[i].evidence.size(); ++j) {
            JsonValue entry; entry.WithString("tool", answers[i].evidence[j].tool.c_str());
            JsonValue data(answers[i].evidence[j].json.c_str()); entry.WithObject("data", std::move(data)); evidence[j] = std::move(entry);
        }
        item.WithArray("evidence", std::move(evidence)); answer_array[i] = std::move(item);
    }
    output.WithArray("turns", std::move(answer_array));
    output.WithArray("modelResponses", model_responses(captured_responses));
    if (usage_complete) {
        JsonValue usage; usage.WithInt64("input", input_tokens).WithInt64("output", output_tokens);
        if (cache_complete) usage.WithInt64("cacheRead", cache_read).WithInt64("cacheWrite", cache_write);
        output.WithObject("usage", std::move(usage));
    }
    std::cout << encode(output) << '\n';
    return failure.empty() ? 0 : 1;
}
}
int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--self-test") {
        Aws::SDKOptions options; Aws::InitAPI(options);
        int status = 0;
        try { self_test(); } catch (const std::exception& error) { std::cerr << error.what() << '\n'; status = 1; }
        Aws::ShutdownAPI(options); return status;
    }
    if (argc != 5) { std::cerr << "model-comparison-case <scenario> <model> <prompt-file> <ca>\n"; return 2; }
    Aws::SDKOptions options; Aws::InitAPI(options);
    int status = 1;
    try { status = run(argv[1], argv[2], argv[3], argv[4]); }
    catch (const std::exception&) { std::cerr << "synthetic comparison setup failed\n"; }
    Aws::ShutdownAPI(options); return status;
}
