#include "agent/harness_provider.hpp"
#include <aws/bedrock-agentcore/BedrockAgentCoreClient.h>
#include <aws/bedrock-agentcore/model/HarnessMessage.h>
#include <aws/bedrock-agentcore/model/HarnessStopReason.h>
#include <aws/bedrock-agentcore/model/HarnessTool.h>
#include <aws/bedrock-agentcore/model/HarnessModelConfiguration.h>
#include <aws/bedrock-agentcore/model/HarnessSystemContentBlock.h>
#include <aws/bedrock-agentcore/model/InvokeHarnessRequest.h>
#include <iterator>
#include <aws/core/client/DefaultRetryStrategy.h>
#include <aws/core/utils/json/JsonSerializer.h>
#include <aws/ssm/SSMClient.h>
#include <aws/ssm/model/GetParametersRequest.h>
#include <algorithm>
#include <cctype>
#include <regex>
#include <stdexcept>

namespace txing::agent {
namespace {
using namespace Aws::BedrockAgentCore::Model;
using Aws::Utils::Json::JsonValue;
constexpr const char* config_parameter = "/txing/stack/AgentHarnessPoc";
constexpr const char* settings_parameter = "/txing/stack/AgentHarnessSettings";
constexpr const char* tool_definitions[] = {
    R"({"type":"inline_function","name":"describe_vehicle","config":{"inlineFunction":{"description":"Describe current identity, advertised capabilities and a page of observed messages. Pass nextOffset for later pages, or message to see all fields of one observed message; unknown evidence remains unknown.","inputSchema":{"type":"object","properties":{"offset":{"type":"integer","minimum":0},"message":{"type":"string"}},"additionalProperties":false}}}})",
    R"({"type":"inline_function","name":"inspect_telemetry","config":{"inlineFunction":{"description":"Read one recently observed MAVLink message field with source and age. HEARTBEAT base_mode includes an armed boolean derived from the bit with value 128: true is armed and false is disarmed. Do not infer armed from other bits. GLOBAL_POSITION_INT lat and lon include the raw 1e-7-degree integer, converted signed degrees and hemisphere. Preserve the sign and direction; never describe south as north or west as east. position_unqualified means the position source is not qualified for a usable current position; explain this without guessing.","inputSchema":{"type":"object","properties":{"message":{"type":"string"},"field":{"type":"string"}},"required":["message","field"],"additionalProperties":false}}}})",
    R"({"type":"inline_function","name":"search_parameters","config":{"inlineFunction":{"description":"Search parameter names if the operator enabled active queries. The query matches a case-insensitive substring of the parameter name, not a semantic description. If no names match, try related short fragments before browsing. For communication settings, names may use terms such as serial, port, stream or rate rather than telemetry. An empty query browses names in pages; pass nextOffset as offset with the same query to see another page. A returned name is not proof it answers the question: select a relevant name, or explain that relevance could not be determined. Do not present an unrelated setting as the answer. Read only an exact name returned by search. An incomplete or truncated list is not proof of absence.","inputSchema":{"type":"object","properties":{"query":{"type":"string"},"offset":{"type":"integer","minimum":0,"maximum":4096}},"required":["query"],"additionalProperties":false}}}})",
    R"({"type":"inline_function","name":"read_parameter","config":{"inlineFunction":{"description":"Read one exact parameter name returned by search_parameters in this turn, if authorized. Unsearched names return search_required without a device read; search first, even if the user provided a name. The name is 1 to 16 ASCII characters. Report unknown encoding or unavailable data without guessing.","inputSchema":{"type":"object","properties":{"name":{"type":"string","minLength":1,"maxLength":16}},"required":["name"],"additionalProperties":false}}}})",
    R"({"type":"inline_function","name":"submit_answer","config":{"inlineFunction":{"description":"Submit the final answer and evidence IDs after all needed lookups. Call this as the last action. Use currentEvidence only for available evidence supporting current claims; never invent evidence IDs.","inputSchema":{"type":"object","properties":{"answer":{"type":"string"},"currentState":{"type":"boolean"},"evidence":{"type":"array","items":{"type":"string"}},"currentEvidence":{"type":"array","items":{"type":"string"}}},"required":["answer","currentState","evidence","currentEvidence"],"additionalProperties":false}}}})"
};
// Configured inline functions require @ selectors; plain names select built-ins.
constexpr const char* allowed[] = {"@describe_vehicle", "@inspect_telemetry", "@search_parameters", "@read_parameter", "@submit_answer"};
Aws::Client::ClientConfiguration client_config(const std::string& region, const std::string& ca, long timeout) {
    Aws::Client::ClientConfiguration config;
    config.region = region.c_str(); config.caFile = ca.c_str(); config.connectTimeoutMs = 2000; config.requestTimeoutMs = timeout;
    config.retryStrategy = Aws::MakeShared<Aws::Client::DefaultRetryStrategy>("harness", 0); return config;
}
}
HarnessConfig parse_harness_config(const std::string& value) {
    static const std::regex pattern(R"(^arn:aws:bedrock-agentcore:eu-central-1:[0-9]{12}:harness/[A-Za-z][A-Za-z0-9_]{0,39}-[A-Za-z0-9]{10}\|(true|false)$)");
    if (!std::regex_match(value, pattern)) throw std::invalid_argument("invalid harness configuration");
    const auto separator = value.rfind('|');
    return {value.substr(0, separator), value.substr(separator + 1) == "true"};
}
HarnessConfig read_harness_config(const std::string& region, const std::string& ca,
                                  const std::shared_ptr<Aws::Auth::AWSCredentialsProvider>& credentials) {
    if (region != "eu-central-1" || !credentials) throw std::invalid_argument("invalid harness configuration context");
    Aws::SSM::SSMClient ssm(credentials, client_config(region, ca, 2000));
    Aws::SSM::Model::GetParametersRequest request; request.AddNames(config_parameter);
    const auto outcome = ssm.GetParameters(request);
    if (!outcome.IsSuccess() || outcome.GetResult().GetParameters().size() != 1 ||
        outcome.GetResult().GetParameters()[0].GetName() != config_parameter)
        throw std::runtime_error("harness configuration unavailable");
    return parse_harness_config(outcome.GetResult().GetParameters()[0].GetValue().c_str());
}
HarnessSettings parse_harness_settings(const std::string& model, const std::string& system_prompt) {
    static const std::regex model_pattern(R"(^[A-Za-z0-9][A-Za-z0-9_./:-]{0,255}$)");
    if (!std::regex_match(model, model_pattern) || system_prompt.empty() || system_prompt.size() > 3500 ||
        system_prompt.find('\0') != std::string::npos)
        throw std::invalid_argument("invalid harness settings");
    return {model, system_prompt};
}
HarnessSettings parse_harness_settings_value(const std::string& value) {
    const auto separator = value.find('|');
    if (separator == std::string::npos) throw std::invalid_argument("invalid harness settings");
    return parse_harness_settings(value.substr(0, separator), value.substr(separator + 1));
}
const HarnessSettings& authorized_harness_settings(const HarnessConfig& current, const std::string& expected_arn,
                                                   const HarnessSettings& pinned, bool authorized) {
    if (!current.privacy_confirmed || current.arn != expected_arn || !authorized)
        throw std::runtime_error("harness unavailable");
    return pinned;
}
void configure_harness_request(InvokeHarnessRequest& request, const HarnessSettings& settings) {
    if (settings.model.empty() && settings.system_prompt.empty()) return;
    const auto selected = parse_harness_settings(settings.model, settings.system_prompt);
    JsonValue bedrock; bedrock.WithString("modelId", selected.model.c_str()).WithString("apiFormat", "converse_stream");
    JsonValue model; model.WithObject("bedrockModelConfig", std::move(bedrock));
    request.SetModel(HarnessModelConfiguration(model.View()));
    JsonValue system; system.WithString("text", selected.system_prompt.c_str());
    Aws::Vector<HarnessSystemContentBlock> prompt;
    prompt.emplace_back(system.View());
    request.SetSystemPrompt(std::move(prompt));
}
HarnessSettings read_harness_settings(const std::string& region, const std::string& ca,
                                      const std::shared_ptr<Aws::Auth::AWSCredentialsProvider>& credentials) {
    if (region != "eu-central-1" || !credentials) throw std::invalid_argument("invalid harness configuration context");
    Aws::SSM::SSMClient ssm(credentials, client_config(region, ca, 2000));
    Aws::SSM::Model::GetParametersRequest request; request.AddNames(settings_parameter);
    const auto outcome = ssm.GetParameters(request);
    if (!outcome.IsSuccess() || outcome.GetResult().GetParameters().size() != 1 ||
        outcome.GetResult().GetParameters()[0].GetName() != settings_parameter)
        throw std::runtime_error("harness settings unavailable");
    const auto& raw = outcome.GetResult().GetParameters()[0].GetValue();
    const std::string value(raw.data(), raw.size());
    return parse_harness_settings_value(value);
}
std::string synthetic_failure_reason(const SyntheticDiagnostic& diagnostic) {
    const char* phase = "unknown";
    switch (diagnostic.phase) {
        case SyntheticPhase::configuration: phase = "configuration"; break;
        case SyntheticPhase::initial_request: phase = "initial_request"; break;
        case SyntheticPhase::initial_event: phase = "initial_event"; break;
        case SyntheticPhase::initial_stream: phase = "initial_stream"; break;
        case SyntheticPhase::handoff: phase = "handoff"; break;
        case SyntheticPhase::continuation_request: phase = "continuation_request"; break;
        case SyntheticPhase::continuation_event: phase = "continuation_event"; break;
        case SyntheticPhase::continuation_stream: phase = "continuation_stream"; break;
        case SyntheticPhase::completion: phase = "completion"; break;
    }
    std::string result = std::string("synthetic failure: ") + phase;
    if (diagnostic.http_status >= 100 && diagnostic.http_status <= 599)
        result += " HTTP " + std::to_string(diagnostic.http_status);
    return result;
}
static HarnessResponse invoke_impl(const HarnessConfig& config, const std::string& session_id,
                               const std::string& messages_json, const std::string& region,
                               const std::string& ca,
                               const std::shared_ptr<Aws::Auth::AWSCredentialsProvider>& credentials,
                               Time deadline, const std::function<bool()>& valid, bool synthetic,
                               SyntheticDiagnostic* diagnostic = nullptr, const HarnessSettings& settings = {},
                               HarnessUsage* usage = nullptr) {
    if ((!config.privacy_confirmed && !synthetic) || region != "eu-central-1" || !credentials || !valid() ||
        std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("harness unavailable");
    const auto checked = parse_harness_config(config.arn + "|true");
    (void) checked;
    if (session_id.size() < 33 || session_id.size() > 100 || messages_json.size() > 256 * 1024)
        throw std::invalid_argument("invalid harness request");
    const JsonValue json_messages(Aws::String(messages_json.data(), messages_json.size()));
    if (!json_messages.WasParseSuccessful() || !json_messages.View().IsListType()) throw std::invalid_argument("invalid harness messages");
    const auto messages = json_messages.View().AsArray();
    if (!messages.GetLength() || messages.GetLength() > 64) throw std::invalid_argument("invalid harness messages");
    InvokeHarnessRequest request;
    request.SetHarnessArn(config.arn.c_str()); request.SetRuntimeSessionId(session_id.c_str());
    request.SetTimeoutSeconds(30); request.SetMaxIterations(8); request.SetMaxTokens(1024);
    configure_harness_request(request, settings);
    for (std::size_t i = 0; i < messages.GetLength(); ++i) request.AddMessages(HarnessMessage(messages[i].AsObject()));
    static_assert(std::size(tool_definitions) == std::size(allowed));
    for (std::size_t i = 0; i < std::size(tool_definitions); ++i) {
        // The fixed pre-privacy probe has its own continuation contract and
        // deliberately exposes only the original four domain tools.
        if (synthetic && i + 1 == std::size(tool_definitions)) continue;
        const JsonValue tool(tool_definitions[i]); request.AddTools(HarnessTool(tool.View()));
        request.AddAllowedTools(allowed[i]);
    }
    request.SetContinueRequestHandler([deadline, valid](const Aws::Http::HttpRequest*) {
        return valid() && std::chrono::steady_clock::now() < deadline;
    });
    HarnessStream stream; bool stream_error = false;
    bool usage_seen = false, usage_valid = true, cache_valid = true;
    auto& handler = request.GetEventStreamHandler();
    handler.SetHarnessMessageStartEventCallback([&](const HarnessMessageStartEvent&) {
        stream.message_start();
    });
    handler.SetHarnessContentBlockStartEventCallback([&](const HarnessContentBlockStartEvent& event) {
        if (event.StartHasBeenSet() && event.GetStart().ToolUseHasBeenSet()) {
            const auto& tool = event.GetStart().GetToolUse();
            const auto& id = tool.GetToolUseId();
            const auto& name = tool.GetName();
            stream.tool_start(event.GetContentBlockIndex(), std::string(id.data(), id.size()),
                              std::string(name.data(), name.size()));
        }
    });
    handler.SetHarnessContentBlockDeltaEventCallback([&](const HarnessContentBlockDeltaEvent& event) {
        const auto& delta = event.GetDelta();
        if (delta.TextHasBeenSet()) {
            const auto& text = delta.GetText();
            stream.text_delta(std::string(text.data(), text.size()));
        }
        if (delta.ToolUseHasBeenSet()) {
            const auto& input = delta.GetToolUse().GetInput();
            stream.tool_delta(event.GetContentBlockIndex(), std::string(input.data(), input.size()));
        }
    });
    handler.SetHarnessMessageStopEventCallback([&](const HarnessMessageStopEvent& event) {
        stream.stop(HarnessStopReasonMapper::GetNameForHarnessStopReason(event.GetStopReason()).c_str());
    });
    handler.SetHarnessMetadataEventCallback([&](const HarnessMetadataEvent& event) {
        if (!usage) return;
        usage_seen = true;
        if (!event.UsageHasBeenSet()) { usage_valid = false; cache_valid = false; return; }
        const auto& tokens = event.GetUsage();
        if (tokens.InputTokensHasBeenSet() && tokens.OutputTokensHasBeenSet() &&
            tokens.GetInputTokens() >= 0 && tokens.GetOutputTokens() >= 0) {
            usage->input += tokens.GetInputTokens(); usage->output += tokens.GetOutputTokens();
        } else usage_valid = false;
        if (tokens.CacheReadInputTokensHasBeenSet() && tokens.CacheWriteInputTokensHasBeenSet() &&
            tokens.GetCacheReadInputTokens() >= 0 && tokens.GetCacheWriteInputTokens() >= 0) {
            usage->cache_read += tokens.GetCacheReadInputTokens(); usage->cache_write += tokens.GetCacheWriteInputTokens();
        } else cache_valid = false;
    });
    handler.SetOnErrorCallback([&](const auto& error) {
        stream_error = true;
        if (!usage) return;
        std::string detail(error.GetMessage().c_str());
        std::transform(detail.begin(), detail.end(), detail.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (detail.find("access denied") != std::string::npos || detail.find("accessdenied") != std::string::npos ||
            detail.find("not authorized") != std::string::npos || detail.find("not authorised") != std::string::npos)
            usage->failure_category = "access_denied";
        else if (detail.find("not supported") != std::string::npos || detail.find("unsupported") != std::string::npos)
            usage->failure_category = "unsupported";
        else if (detail.find("throttl") != std::string::npos)
            usage->failure_category = "throttled";
        else usage->failure_category = "provider_error";
    });
    Aws::BedrockAgentCore::BedrockAgentCoreClient client(credentials, client_config(region, ca, 30000));
    const auto result = client.InvokeHarness(request);
    if (!result.IsSuccess()) {
        if (diagnostic) diagnostic->http_status = static_cast<int>(result.GetError().GetResponseCode());
        if (usage) usage->http_status = static_cast<int>(result.GetError().GetResponseCode());
        throw std::runtime_error("harness invocation failed");
    }
    if (stream_error && diagnostic) diagnostic->phase = diagnostic->phase == SyntheticPhase::initial_request
        ? SyntheticPhase::initial_event : SyntheticPhase::continuation_event;
    if (stream_error || !valid() || std::chrono::steady_clock::now() >= deadline)
        throw std::runtime_error("harness invocation failed");
    if (usage) { usage->available = usage_seen && usage_valid; usage->cache_available = usage_seen && cache_valid; }
    if (diagnostic) diagnostic->phase = diagnostic->phase == SyntheticPhase::initial_request
        ? SyntheticPhase::initial_stream : SyntheticPhase::continuation_stream;
    return stream.finish();
}
HarnessResponse invoke_harness(const HarnessConfig& config, const std::string& session_id,
                               const std::string& messages_json, const std::string& region,
                               const std::string& ca,
                               const std::shared_ptr<Aws::Auth::AWSCredentialsProvider>& credentials,
                               Time deadline, const std::function<bool()>& valid, const HarnessSettings& settings,
                               HarnessUsage* usage) {
    return invoke_impl(config, session_id, messages_json, region, ca, credentials, deadline, valid, false, nullptr, settings, usage);
}
HarnessResponse invoke_synthetic_harness(const HarnessConfig& config, const std::string& session_id,
                                         const std::string& region, const std::string& ca,
                                         const std::shared_ptr<Aws::Auth::AWSCredentialsProvider>& credentials,
                                         Time deadline, SyntheticDiagnostic* diagnostic, const std::string& model) {
    static const std::string message = R"([{"role":"user","content":[{"text":"Synthetic privacy marker TXING_SYNTHETIC_4821. Call inspect_telemetry for HEARTBEAT base_mode, then report the synthetic result."}]}])";
    // The pre-privacy probe never sends the operator's configurable prompt.
    // It may select a model, but every text payload remains fixed synthetic data.
    const HarnessSettings settings = model.empty() ? HarnessSettings{} :
        parse_harness_settings(model, "This is a fixed synthetic test. Use the supplied tool and report only its synthetic result.");
    if (diagnostic) diagnostic->phase = SyntheticPhase::initial_request;
    const auto handoff = invoke_impl(config, session_id, message, region, ca, credentials, deadline, [] { return true; }, true, diagnostic, settings);
    if (diagnostic) diagnostic->phase = SyntheticPhase::handoff;
    if (handoff.stop_reason != "tool_use" || handoff.calls.size() != 1 || handoff.calls[0].name != "inspect_telemetry")
        throw std::runtime_error("synthetic tool handoff unavailable");
    const JsonValue arguments(handoff.calls[0].input.c_str());
    const auto view = arguments.View();
    if (!arguments.WasParseSuccessful() || !view.IsObject() || !view.ValueExists("message") || !view.ValueExists("field") ||
        !view.GetObject("message").IsString() || !view.GetObject("field").IsString() ||
        view.GetString("message") != "HEARTBEAT" || view.GetString("field") != "base_mode")
        throw std::runtime_error("unexpected synthetic tool input");
    JsonValue content; content.WithString("text", R"({"availability":"available","marker":"TXING_SYNTHETIC_TOOL_7319","base_mode":0})");
    Aws::Utils::Array<JsonValue> result_content(1); result_content[0] = std::move(content);
    JsonValue tool_result; tool_result.WithString("toolUseId", handoff.calls[0].id.c_str()).WithString("status", "success")
        .WithArray("content", std::move(result_content));
    JsonValue block; block.WithObject("toolResult", std::move(tool_result));
    Aws::Utils::Array<JsonValue> blocks(1); blocks[0] = std::move(block);
    JsonValue user; user.WithString("role", "user").WithArray("content", std::move(blocks));
    Aws::Utils::Array<JsonValue> messages(1); messages[0] = std::move(user);
    JsonValue continuation; continuation.AsArray(std::move(messages));
    if (diagnostic) diagnostic->phase = SyntheticPhase::continuation_request;
    const auto response = invoke_impl(config, session_id, continuation.View().WriteCompact(false).c_str(), region, ca, credentials, deadline, [] { return true; }, true, diagnostic, settings);
    if (diagnostic) diagnostic->phase = SyntheticPhase::completion;
    return response;
}
}
