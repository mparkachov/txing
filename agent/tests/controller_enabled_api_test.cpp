#include "agent/controller_handler.hpp"
#include "agent/controller_shadow.hpp"
#include "agent/aws.hpp"
#include <aws/core/Aws.h>
#include <aws/core/auth/AWSCredentialsProvider.h>
#include <aws/core/client/DefaultRetryStrategy.h>
#include <aws/core/http/HttpClient.h>
#include <aws/core/http/standard/StandardHttpRequest.h>
#include <aws/core/http/standard/StandardHttpResponse.h>
#include <aws/core/utils/json/JsonSerializer.h>
#include <chrono>
#include <map>
#include <sstream>
#include <stdexcept>

using namespace txing::agent;
namespace {
using Json = Aws::Utils::Json::JsonValue;
using View = Aws::Utils::Json::JsonView;
using namespace Aws::Http;
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }

// Model IoT's recursive object merge and null deletion, not a whole-document
// replacement that could accidentally conceal stale endpoint/runtime fields.
Json merge(View current, View patch) {
    if (!patch.IsObject()) return patch.Materialize();
    Aws::Map<Aws::String, Json> fields;
    if (current.IsObject()) for (const auto& item : current.GetAllObjects()) fields.emplace(item.first, item.second.Materialize());
    for (const auto& item : patch.GetAllObjects()) {
        if (item.second.IsNull()) { fields.erase(item.first); continue; }
        const auto found = fields.find(item.first);
        fields[item.first] = merge(found == fields.end() ? Json{}.View() : found->second.View(), item.second);
    }
    Json result;
    for (auto& item : fields) result.WithObject(item.first, std::move(item.second));
    return result;
}

struct Fixture {
    static std::int64_t wall_ms() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
    }
    Json shadow{R"({"version":1,"state":{"reported":{"lifecycle":{"state":"stopped"}}}})"};
    std::int64_t projection_version = 1, source_time = wall_ms() - 3600000;
    std::int64_t ingest_time = source_time;
    std::string secret;
    std::string sample_payload;
    std::string inventory;
    unsigned publishes = 0, host_reads = 0;
    bool sampling = false;
    bool active = false, agent_declared = true, agent_available = true, ambiguous = true, binding_conflict = true;
    bool reject_controller_schedule = true;
    unsigned launch_calls = 0, conflicts = 0, terminations = 0, conditional_writes = 0, schedule_calls = 0;
    std::map<std::string, std::pair<std::string, std::string>> launches;
    std::map<std::string, std::string> hosts;
    std::map<std::string, std::string> callbacks, deadlines;
    std::string failure;
    ControllerSnapshot snapshot() const { return parse_controller_shadow(shadow.View().WriteCompact().c_str()); }
    std::string projection() const {
        Json topic; topic.WithString("namespace", "spBv1.0").WithString("deviceId", "tbot-test").WithString("messageType", "DDATA");
        Json capabilities; capabilities.WithBool("agent", agent_available);
        Json metrics; metrics.WithInteger("redcon", active ? 1 : 4).WithObject("capability", std::move(capabilities));
        Json payload; payload.WithInt64("timestamp", source_time).WithObject("metrics", std::move(metrics));
        Json ingest; ingest.WithInt64("observedAt", ingest_time);
        Json reported;
        reported.WithObject("topic", std::move(topic)).WithObject("payload", std::move(payload))
                .WithObject("projection", std::move(ingest));
        Json state; state.WithObject("reported", std::move(reported));
        Json result; result.WithInt64("version", projection_version).WithObject("state", std::move(state));
        return result.View().WriteCompact().c_str();
    }
    std::string event() const {
        Json body;
        body.WithString("thingName", "tbot-test").WithObject("projection", Json(Aws::String(projection().c_str())));
        return body.View().WriteCompact().c_str();
    }
    void observe(bool value) {
        active = value;
        ++projection_version;
        ingest_time = wall_ms();
        source_time = std::max(source_time + 1, ingest_time);
    }
    Json host(const std::string& id) const {
        require(hosts.count(id), "unknown VM lookup");
        Json result; result.WithString("microvmId", id.c_str()).WithString("state", hosts.at(id).c_str());
        if (hosts.at(id) == "TERMINATED" && id == "vm-1")
            result.WithDouble("terminatedAt", 1798878240.125);
        if (sampling)
            result.WithString("endpoint", "fixture.lambda-microvm.eu-central-1.on.aws")
                .WithString("imageArn", "arn:aws:lambda:eu-central-1:123456789012:microvm-image:agent")
                .WithString("imageVersion", "1").WithString("executionRoleArn", "role");
        return result;
    }
    std::pair<HttpResponseCode, std::string> respond(const HttpRequest& request) {
        const std::string path = request.GetUri().GetPath().c_str();
        require(request.HasHeader("authorization"), ("SDK request was unsigned for " + path).c_str());
        const auto method = request.GetMethod();
        if (path == "/things/tbot-test" && method == HttpMethod::HTTP_GET)
            return {HttpResponseCode::OK, agent_declared
                ? R"({"thingName":"tbot-test","thingTypeName":"tbot","attributes":{"capabilities":"sparkplug,mavlink,video,agent"}})"
                : R"({"thingName":"tbot-test","thingTypeName":"tbot","attributes":{"capabilities":"sparkplug,mavlink,video"}})"};
        if (path == "/endpoint" && method == HttpMethod::HTTP_GET)
            return {HttpResponseCode::OK, R"({"endpointAddress":"fixture-ats.iot.eu-central-1.amazonaws.com"})"};
        std::string body;
        if (request.GetContentBody()) {
            request.GetContentBody()->clear(); request.GetContentBody()->seekg(0);
            std::ostringstream stream; stream << request.GetContentBody()->rdbuf(); body = stream.str();
        }
        if (path.rfind("/topics/", 0) == 0) {
            const auto parameters = request.GetQueryStringParameters();
            require(method == HttpMethod::HTTP_POST && path == "/topics/txing/agent/agent/sample" &&
                    parameters.count("qos") == 1 && parameters.find("qos")->second == "0" &&
                    parameters.count("messageExpiry") == 1 && parameters.find("messageExpiry")->second == "5" &&
                    !parameters.count("retain"),
                    "unexpected sample topic, QoS, retention or expiry");
            sample_payload = body;
            ++publishes;
            return {HttpResponseCode::OK, "{}"};
        }
        if (request.GetUri().GetAuthority().find("secretsmanager") != Aws::String::npos) {
            Json wire(Aws::String(body.c_str()));
            require(method == HttpMethod::HTTP_POST && wire.View().GetString("SecretId") == "tbot-test" &&
                    wire.View().GetString("VersionStage") == "AWSCURRENT", "credential lookup scope");
            if (secret.empty()) return {HttpResponseCode::FORBIDDEN, "{}"};
            return {HttpResponseCode::OK, secret};
        }
        if (path.rfind("/schedules/", 0) == 0) {
            if (method == HttpMethod::HTTP_DELETE) return {HttpResponseCode::OK, "{}"};
            require(method == HttpMethod::HTTP_POST, "unexpected scheduler action");
            ++schedule_calls;
            Json wire(Aws::String(body.c_str()));
            const auto input = wire.View().GetObject("Target").GetString("Input");
            Json callback(input);
            const auto event = callback.View();
            const std::string run = event.GetString("runId").c_str();
            const auto reserved = snapshot();
            require(reserved.state.run && reserved.state.run->run_id == run &&
                event.GetString("activationId") == reserved.state.run->activation_id.c_str() &&
                event.GetString("thingName") == "tbot-test" && wire.View().GetString("ActionAfterCompletion") == "DELETE",
                "scheduler did not use the persisted run or one-time cleanup");
            if (event.GetString("source") == "txing.agent.watch") {
                deadlines[run] = input.c_str();
            } else {
                require(event.GetString("source") == followup_source, "unexpected recovery source");
                if (reject_controller_schedule) {
                    reject_controller_schedule = false;
                    return {HttpResponseCode::INTERNAL_SERVER_ERROR, R"({"message":"scheduler unavailable"})"};
                }
                callbacks[run] = input.c_str();
            }
            return {HttpResponseCode::OK, "{}"};
        }
        if (path == "/things/tbot-test/shadow") {
            const auto parameters = request.GetQueryStringParameters();
            require(parameters.count("name"), "shadow name missing");
            const auto name = parameters.find("name")->second;
            if (method == HttpMethod::HTTP_GET)
                return {HttpResponseCode::OK, name == "sparkplug" ? projection() : std::string(shadow.View().WriteCompact().c_str())};
            require(name == "agent" && method == HttpMethod::HTTP_POST, "handler wrote a device-owned shadow");
            Json patch(Aws::String(body.c_str()));
            require(patch.WasParseSuccessful() && patch.View().ValueExists("version"), "unconditional shadow write");
            ++conditional_writes;
            if (patch.View().GetInt64("version") != shadow.View().GetInt64("version"))
                return {HttpResponseCode::CONFLICT, R"({"message":"version conflict"})"};
            const auto candidate = parse_controller_shadow(merge(shadow.View(), patch.View()).View().WriteCompact().c_str());
            if (binding_conflict && candidate.state.run && !candidate.state.run->microvm_id.empty()) {
                binding_conflict = false; ++conflicts;
                shadow.WithInt64("version", shadow.View().GetInt64("version") + 1);
                return {HttpResponseCode::CONFLICT, R"({"message":"binding conflict"})"};
            }
            const auto next_version = shadow.View().GetInt64("version") + 1;
            shadow = merge(shadow.View(), patch.View());
            shadow.WithInt64("version", next_version);
            return {HttpResponseCode::OK, shadow.View().WriteCompact().c_str()};
        }
        const std::string vms = "/2025-09-09/microvms";
        if (path == vms && method == HttpMethod::HTTP_GET && !inventory.empty())
            return {HttpResponseCode::OK, inventory};
        if (path == vms && method == HttpMethod::HTTP_POST) {
            ++launch_calls;
            Json wire(Aws::String(body.c_str())); const auto view = wire.View();
            const std::string token = view.GetString("clientToken").c_str();
            const auto reserved = snapshot();
            require(reserved.state.run && reserved.state.run->run_id == token &&
                    reserved.state.run->phase == RunPhase::reserved && deadlines.count(token) && callbacks.count(token),
                    "launch preceded its reservation or a recovery schedule");
            Json hook(view.GetString("runHookPayload"));
            require(view.GetInteger("maximumDurationInSeconds") > 0 &&
                    view.GetInteger("maximumDurationInSeconds") <= 180 &&
                    reserved.state.activation.activation->deadline - reserved.state.activation.activation->started_at == 180,
                    "configured activation budget did not reach the persisted deadline and AWS wire request");
            require(hook.View().GetString("thingId") == "tbot-test" &&
                    hook.View().GetString("activationId") == reserved.state.run->activation_id.c_str() &&
                    hook.View().GetString("deadline") == std::to_string(reserved.state.activation.activation->deadline).c_str(),
                    "launch lost the persisted assignment or deadline");
            auto existing = launches.find(token);
            if (existing == launches.end()) {
                const auto id = "vm-" + std::to_string(launches.size() + 1);
                existing = launches.emplace(token, std::make_pair(id, body)).first;
                hosts[id] = "RUNNING";
            } else require(existing->second.second == body, "ambiguous retry changed its wire request");
            if (ambiguous) {
                ambiguous = false;
                return {HttpResponseCode::INTERNAL_SERVER_ERROR, R"({"message":"ambiguous result"})"};
            }
            return {HttpResponseCode::OK, host(existing->second.first).View().WriteCompact().c_str()};
        }
        if (path.rfind(vms + "/", 0) == 0) {
            const auto id = path.substr(vms.size() + 1);
            if (method == HttpMethod::HTTP_DELETE) { ++terminations; hosts[id] = "TERMINATED"; }
            else { require(method == HttpMethod::HTTP_GET, "unexpected VM action"); ++host_reads; }
            return {HttpResponseCode::OK, host(id).View().WriteCompact().c_str()};
        }
        throw std::runtime_error("unexpected SDK API path: " + path);
    }
};

class Transport final : public HttpClient {
public:
    explicit Transport(std::shared_ptr<Fixture> fixture) : fixture_(std::move(fixture)) {}
    std::shared_ptr<HttpResponse> MakeRequest(const std::shared_ptr<HttpRequest>& request,
        Aws::Utils::RateLimits::RateLimiterInterface*, Aws::Utils::RateLimits::RateLimiterInterface*) const override {
        auto response = Aws::MakeShared<Aws::Http::Standard::StandardHttpResponse>("enabled-fixture", request);
        std::pair<HttpResponseCode, std::string> reply;
        try { reply = fixture_->respond(*request); }
        catch (const std::exception& error) {
            fixture_->failure = error.what();
            reply = {HttpResponseCode::INTERNAL_SERVER_ERROR, R"({"message":"fixture rejected request"})"};
        }
        response->SetResponseCode(reply.first); response->AddHeader("content-type", "application/json");
        response->GetResponseBody() << reply.second;
        return response;
    }
private:
    std::shared_ptr<Fixture> fixture_;
};
class Factory final : public HttpClientFactory {
public:
    explicit Factory(std::shared_ptr<Fixture> fixture) : fixture_(std::move(fixture)) {}
    std::shared_ptr<HttpClient> CreateHttpClient(const Aws::Client::ClientConfiguration&) const override {
        return Aws::MakeShared<Transport>("enabled-fixture", fixture_);
    }
    std::shared_ptr<HttpRequest> CreateHttpRequest(const Aws::String& uri, HttpMethod method,
                                                   const Aws::IOStreamFactory& stream) const override {
        return CreateHttpRequest(URI(uri), method, stream);
    }
    std::shared_ptr<HttpRequest> CreateHttpRequest(const URI& uri, HttpMethod method,
                                                   const Aws::IOStreamFactory& stream) const override {
        auto request = Aws::MakeShared<Aws::Http::Standard::StandardHttpRequest>("enabled-fixture", uri, method);
        request->SetResponseStreamFactory(stream); return request;
    }
private:
    std::shared_ptr<Fixture> fixture_;
};

void run(Fixture& fixture) {
    auto credentials = Aws::MakeShared<Aws::Auth::SimpleAWSCredentialsProvider>("enabled-fixture", "test-key", "test-secret");
    // Prevent a machine without an AWS profile from probing unsigned EC2
    // metadata before the explicit fixture region is assigned.
    Aws::Client::ClientConfiguration client(Aws::Client::ClientConfigurationInitValues{true});
    client.region = "eu-central-1";
    client.retryStrategy = Aws::MakeShared<Aws::Client::DefaultRetryStrategy>("enabled-fixture", 0);
    fixture.secret = R"({"Name":"tbot-test","SecretString":"sk-synthetic"})";
    require(read_device_key("tbot-test", credentials, client) == "sk-synthetic", "per-device key");
    for (const char* response : {"", R"({"Name":"tbot-other","SecretString":"sk-synthetic"})",
                                R"({"Name":"tbot-test","SecretString":"sk-synthetic extra"})",
                                R"({"Name":"tbot-test"})"}) {
        fixture.secret = response;
        bool rejected = false;
        try { (void)read_device_key("tbot-test", credentials, client); }
        catch (const std::runtime_error& error) {
            rejected = std::string(error.what()).find("sk-synthetic") == std::string::npos;
        }
        require(rejected, "invalid, missing or mismatched key accepted or leaked");
    }
    ControllerConfig config{{"arn:aws:lambda:eu-central-1:123456789012:microvm-image:agent", "1", "role", "logs", "eu-central-1"}, "1.0.0", 180,
        {"run-group", "schedule-role", "controller-function", "witness-function", "failure-queue"}};
    const auto invoke = [&](const char* event) {
        handle_controller_event(event, config, credentials, client);
        require(fixture.failure.empty(), fixture.failure.c_str());
    };
    const auto repair = [&] {
        const auto run = fixture.snapshot().state.run;
        if (!run) return;
        const auto callback = fixture.callbacks.at(run->run_id);
        invoke(callback.c_str());
    };
    const auto lifecycle = [&] { invoke(fixture.event().c_str()); };
    const auto inactive_event = fixture.event();
    invoke(inactive_event.c_str());
    require(fixture.launch_calls == 0, "event payload overrode current inactive projection");
    auto slept = fixture.snapshot();
    slept.state.activation.inactive_observed_at -= 3600;
    fixture.shadow = Json(Aws::String(controller_shadow_patch(slept, Fixture::wall_ms() / 1000, slept.verified_at).c_str()));
    fixture.observe(true);
    fixture.source_time += 2000;
    const auto event = fixture.event();
    const auto expected_deadline = fixture.ingest_time / 1000 + config.activation_budget_seconds;
    fixture.observe(true);
    bool unarmed = false;
    try { invoke(event.c_str()); } catch (const std::runtime_error&) { unarmed = true; }
    require(unarmed && fixture.launch_calls == 0 && fixture.failure.empty() && fixture.snapshot().state.run,
            "a launch raced a failed recovery schedule");
    bool interrupted = false;
    try { invoke(event.c_str()); } catch (const std::runtime_error&) { interrupted = true; }
    require(interrupted && fixture.failure.empty() && fixture.launches.size() == 1 &&
            fixture.snapshot().state.run->microvm_id.empty(), "ambiguous launch did not preserve its reservation");
    const auto first = *fixture.snapshot().state.run;
    const auto first_deadline = fixture.snapshot().state.activation.activation->deadline;
    require(first_deadline == expected_deadline, "wake did not use the original event time capped by Witness ingest");
    repair(); // No new lifecycle notification is delivered.
    require(fixture.launch_calls == 2 && fixture.launches.size() == 1 && fixture.conflicts == 1 &&
            fixture.snapshot().state.run->phase == RunPhase::running && fixture.snapshot().state.run->run_id == first.run_id,
            "recorded repair failed to recover ambiguous launch and binding conflict");
    const auto running = fixture.snapshot();
    const auto wall = Fixture::wall_ms() / 1000;
    {
        AwsDevice publisher(credentials, client);
        const auto now = std::chrono::steady_clock::now();
        const auto observed = parse_controller_shadow(publisher.agent_shadow("tbot-test"));
        require(publisher.request_runtime_sample("tbot-test", observed, wall, now), "missing initial sample ignored");
        require(!publisher.request_runtime_sample("tbot-test", observed, wall + 5, now + std::chrono::seconds(4)),
                "repeated hint escaped monotonic rate limit");
    }
    require(fixture.failure.empty(), fixture.failure.c_str());
    require(fixture.publishes == 1, "sample was dropped or queued twice");
    Json hint(Aws::String(fixture.sample_payload.c_str()));
    require(hint.WasParseSuccessful() && hint.View().GetAllObjects().size() == 5 &&
            hint.View().GetString("sampleThing") == "tbot-test" &&
            hint.View().GetInt64("shadowVersion") == running.shadow_version &&
            hint.View().GetString("activationId") == first.activation_id.c_str() &&
            hint.View().GetString("runId") == first.run_id.c_str() &&
            hint.View().GetString("microvmId") == running.state.run->microvm_id.c_str(), "unbounded or incorrect sample hint");
    hint.WithString("source", "txing.agent.sample"); // The rule supplies the route.
    const auto initial_reads = fixture.host_reads, initial_writes = fixture.conditional_writes;
    const auto initial_schedules = fixture.schedule_calls;
    fixture.sampling = true;
    unsigned samples = 0;
    bool outage = true, replace_during_read = false;
    const auto refresh = [&](const Json& request) {
        handle_controller_event(request.View().WriteCompact().c_str(), config, credentials, client,
            [&](CloudMicrovms&, const CloudRun& host) -> std::string {
                ++samples;
                if (outage) throw std::runtime_error("status unavailable");
                if (replace_during_read) {
                    auto replacement = fixture.snapshot();
                    replacement.state.run->run_id = "replacement";
                    ++replacement.shadow_version;
                    fixture.shadow = Json(Aws::String(controller_shadow_patch(replacement, wall, running.verified_at).c_str()));
                }
                Json status(R"({"phase":"running","thingId":"tbot-test","assignmentVerified":true,"assignmentAgeMs":100,
                    "telemetry":{"state":2,"error":""},"video":{"state":0,"error":""},"videoFrames":0,
                    "control":{"state":"observing","error":""},"lastVideo":{"receiptUnixMs":0},"mcpQualified":true,
                    "chat":{"model":"gpt-6.3-astra","available":true,"connected":true,"videoConnected":false,"reason":""}})");
                auto chat = status.View().GetObject("chat").Materialize();
                chat.WithInt64("verifiedAt", wall);
                status.WithObject("chat", std::move(chat)).WithString("microvmId", host.id.c_str())
                    .WithString("activationId", first.activation_id.c_str()).WithString("runId", first.run_id.c_str())
                    .WithInt64("deadline", first_deadline);
                return status.View().WriteCompact().c_str();
            });
        require(fixture.failure.empty(), fixture.failure.c_str());
    };
    handle_disabled_event(hint.View().WriteCompact().c_str(), config, credentials, client);
    for (const char* key : {"activationId", "runId", "microvmId"}) {
        auto stale = hint;
        stale.WithString(key, "old");
        refresh(stale);
    }
    auto injected = hint;
    injected.WithString("thingName", "tbot-test").WithBool("available", true);
    refresh(injected);
    require(fixture.host_reads == initial_reads && !samples, "invalid hint contacted compute");
    refresh(hint);
    require(samples == 1 && fixture.conditional_writes == initial_writes, "unreachable runtime renewed evidence");
    outage = false;
    fixture.agent_available = false;
    refresh(hint);
    fixture.agent_available = true;
    require(fixture.conditional_writes == initial_writes, "inactive device renewed evidence");
    const auto original = fixture.shadow;
    replace_during_read = true;
    refresh(hint);
    require(fixture.conditional_writes == initial_writes && fixture.snapshot().state.run->run_id == "replacement",
            "late sample overwrote a successor");
    fixture.shadow = original;
    replace_during_read = false;
    refresh(hint);
    const auto refreshed = fixture.snapshot();
    const auto chat = fixture.shadow.View().GetObject("state").GetObject("reported").GetObject("runtime").GetObject("chat");
    require(refreshed.sampled_at >= wall && refreshed.verified_at == running.verified_at &&
            refreshed.state.activation.activation->deadline == first_deadline && chat.GetBool("available") &&
            !chat.GetObject("live").GetBool("videoConnected") && chat.GetInt64("verifiedAt") == wall,
            "quiet run failed to publish verified telemetry-only health");
    refresh(hint);
    auto duplicate = hint;
    duplicate.WithInt64("shadowVersion", refreshed.shadow_version);
    refresh(duplicate);
    require(samples == 4 && fixture.conditional_writes == initial_writes + 1 &&
            fixture.launch_calls == 2 && !fixture.terminations && fixture.schedule_calls == initial_schedules,
            "sample request was replayed or caused lifecycle work");
    fixture.sampling = false;
    config.release = "2.0.0"; config.cloud.image_version = "2";
    invoke(event.c_str());
    require(fixture.launch_calls == 2 && fixture.terminations == 0 &&
            fixture.snapshot().state.run->release == "1.0.0" &&
            fixture.snapshot().state.activation.activation->deadline == first_deadline,
            "duplicate delivery, release change or failed runtime sample replaced the healthy VM");
    fixture.observe(false);
    repair(); repair();
    require(fixture.terminations == 1 && !fixture.snapshot().state.run, "eventless inactivity failed to drain the current VM");
    const auto reported = [&] { return fixture.shadow.View().GetObject("state").GetObject("reported"); };
    const auto receipt = reported().GetObject("lastShutdown");
    require(receipt.GetString("activationId") == first.activation_id.c_str() &&
            receipt.GetString("runId") == first.run_id.c_str() && receipt.GetString("microvmId") == "vm-1" &&
            receipt.GetString("reason") == "device_inactive" && receipt.GetString("outcome") == "terminated" &&
            receipt.GetInt64("requestedAt") > 0 && receipt.GetInt64("verifiedAt") >= receipt.GetInt64("requestedAt") &&
            receipt.GetInt64("terminatedAtMs") == 1798878240125 &&
            !reported().ValueExists("endpoint") && !reported().ValueExists("runtime"),
            "terminal evidence lost the run identity, timing or authority boundary");
    const auto drained_reads = fixture.host_reads;
    refresh(hint);
    require(fixture.host_reads == drained_reads && !fixture.snapshot().state.run, "sample revived a stopped VM");
    fixture.observe(true);
    lifecycle();
    require(reported().GetObject("lastShutdown").GetString("runId") == first.run_id.c_str() &&
            reported().GetObject("controller").GetString("lastRunId") != first.run_id.c_str(),
            "restart lost shutdown history or reused its reservation");
    require(fixture.launches.size() == 2 && fixture.snapshot().state.run->run_id != first.run_id &&
            fixture.snapshot().state.run->release == "2.0.0", "verified reactivation failed to launch a new release");
    const auto first_callback = fixture.callbacks.at(first.run_id);
    auto replaced = hint;
    replaced.WithInt64("shadowVersion", fixture.snapshot().shadow_version);
    const auto replacement_reads = fixture.host_reads;
    refresh(replaced);
    require(fixture.host_reads == replacement_reads, "replaced run sampled its successor");
    const auto scheduled = fixture.schedule_calls;
    invoke(first_callback.c_str());
    require(fixture.schedule_calls == scheduled && fixture.terminations == 1,
            "a stale callback scheduled work or stopped the new assignment");
    auto expired = fixture.snapshot();
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    expired.state.activation.activation->started_at = now - 180;
    expired.state.activation.activation->deadline = now;
    fixture.shadow = Json(Aws::String(controller_shadow_patch(expired, now, expired.verified_at).c_str()));
    repair(); repair(); invoke(event.c_str());
    require(fixture.launches.size() == 2 && fixture.terminations == 2 && !fixture.snapshot().state.run &&
            fixture.shadow.View().GetObject("state").GetObject("reported").GetObject("lifecycle").GetString("state") == "expired" &&
            fixture.conditional_writes > 0, "expiry rolled the budget over or failed to confirm termination");
    fixture.observe(false); lifecycle();
    fixture.observe(true); lifecycle();
    require(fixture.launches.size() == 3 && fixture.snapshot().state.run, "test reactivation failed");
    fixture.agent_available = false; ++fixture.projection_version; ++fixture.source_time;
    repair(); repair();
    require(fixture.launches.size() == 3 && fixture.terminations == 3 && !fixture.snapshot().state.run,
            "agent availability false did not drain while device REDCON stayed active");
    fixture.agent_available = true; ++fixture.projection_version; ++fixture.source_time;
    lifecycle();
    require(fixture.launches.size() == 4 && fixture.snapshot().state.run, "agent availability reactivation failed");
    fixture.agent_declared = false;
    repair(); repair();
    require(fixture.launches.size() == 4 && fixture.terminations == 4 && !fixture.snapshot().state.run,
            "removing the declared capability did not drain the assigned VM");
    const auto stopped_schedules = fixture.schedule_calls;
    require(!reported().GetObject("lastShutdown").ValueExists("terminatedAtMs"),
            "an older host's provider time survived merge");
    invoke(first_callback.c_str());
    require(fixture.schedule_calls == stopped_schedules && fixture.terminations == 4,
            "a drained device rearmed repair after delivery of an old callback");

    // Superseded launches have no current run. A partial response must not
    // clear the marker, and a later conclusive inventory can clear only its own.
    auto latest = fixture.snapshot();
    latest.pending_cleanup = {"older", "oldest"};
    const auto previous = reported().GetObject("lastShutdown").WriteCompact();
    const Json update(Aws::String(controller_shadow_patch(latest, Fixture::wall_ms() / 1000, latest.verified_at).c_str()));
    fixture.shadow = merge(fixture.shadow.View(), update.View());
    Json fenced;
    fenced.WithString("source", fenced_source).WithString("thingName", "tbot-test")
          .WithString("runId", "older").WithString("activationId", "previous")
          .WithString("image", config.cloud.image.c_str()).WithInt64("hostingCutoff", now - 400);
    fixture.inventory = R"({"items":[{"microvmId":"vm-unknown"}]})";
    bool unresolved = false;
    try { invoke(fenced.View().WriteCompact().c_str()); }
    catch (const std::runtime_error& error) {
        unresolved = std::string(error.what()).find("unresolved after hosting cutoff") != std::string::npos;
    }
    require(unresolved && fixture.snapshot().pending_cleanup == latest.pending_cleanup,
            "unknown inventory state confirmed an ambiguous launch");
    fixture.inventory = R"({"items":[{"microvmId":"vm-older","state":"TERMINATED"}]})";
    invoke(fenced.View().WriteCompact().c_str());
    require(fixture.snapshot().pending_cleanup == std::vector<std::string>{"oldest"} &&
            reported().GetObject("lastShutdown").WriteCompact() == previous &&
            fixture.schedule_calls == stopped_schedules, "fenced repair overwrote unrelated evidence or rearmed");
}
}

void test_controller_enabled_api() {
    auto fixture = std::make_shared<Fixture>();
    Aws::SDKOptions options;
    options.httpOptions.httpClientFactory_create_fn = [fixture] { return Aws::MakeShared<Factory>("enabled-fixture", fixture); };
    Aws::InitAPI(options);
    try { run(*fixture); } catch (...) { Aws::ShutdownAPI(options); throw; }
    Aws::ShutdownAPI(options);
}
