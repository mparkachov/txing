#include "agent/aws.hpp"
#include "agent/cloud.hpp"
#include "agent/controller_shadow.hpp"
#include <aws/core/utils/json/JsonSerializer.h>
#include <aws/iot/model/DescribeThingRequest.h>
#include <aws/iot/model/DescribeEndpointRequest.h>
#include <aws/iot/model/ListThingsRequest.h>
#include <aws/iot-data/model/GetThingShadowRequest.h>
#include <aws/iot-data/model/PublishRequest.h>
#include <aws/iot-data/model/UpdateThingShadowRequest.h>
#include <algorithm>
#include <iostream>
#include <sstream>
#include <set>
#include <stdexcept>

namespace txing::agent {
Lifecycle parse_lifecycle(const std::string& json, const std::string& thing) {
    Aws::Utils::Json::JsonValue document(Aws::String(json.c_str()));
    if (!document.WasParseSuccessful()) throw std::runtime_error("sparkplug shadow: invalid JSON");
    auto view = document.View();
    for (const auto* field : {"state", "reported"}) {
        if (!view.ValueExists(field) || !view.GetObject(field).IsObject())
            throw std::runtime_error("sparkplug shadow: missing reported state");
        view = view.GetObject(field);
    }
    if (!view.ValueExists("topic") || !view.GetObject("topic").IsObject())
        throw std::runtime_error("sparkplug shadow: missing topic");
    auto topic = view.GetObject("topic");
    if (!topic.ValueExists("deviceId") || !topic.GetObject("deviceId").IsString() ||
        topic.GetString("deviceId") != thing.c_str() || !topic.ValueExists("namespace") ||
        !topic.GetObject("namespace").IsString() || topic.GetString("namespace") != "spBv1.0" ||
        !topic.ValueExists("messageType") || !topic.GetObject("messageType").IsString())
        throw std::runtime_error("sparkplug shadow: invalid device topic");
    const auto type = topic.GetString("messageType");
    if (type == "DDEATH") return {false, 4};
    if (type != "DBIRTH" && type != "DDATA") throw std::runtime_error("sparkplug shadow: unexpected message type");
    for (const auto* field : {"payload", "metrics"}) {
        if (!view.ValueExists(field) || !view.GetObject(field).IsObject())
            throw std::runtime_error("sparkplug shadow: missing metrics");
        view = view.GetObject(field);
    }
    if (!view.ValueExists("redcon") || !view.GetObject("redcon").IsIntegerType())
        throw std::runtime_error("sparkplug shadow: invalid redcon");
    const auto redcon = view.GetInt64("redcon");
    if (redcon < 1 || redcon > 4) throw std::runtime_error("sparkplug shadow: redcon outside 1..4");
    if (redcon <= 2) {
        if (!view.ValueExists("capability") || !view.GetObject("capability").IsObject() ||
            !view.GetObject("capability").ValueExists("agent") ||
            !view.GetObject("capability").GetObject("agent").IsBool())
            throw std::runtime_error("sparkplug shadow: missing agent capability availability");
        if (!view.GetObject("capability").GetBool("agent")) return {false, 4};
    }
    return {true, static_cast<int>(redcon)};
}

ProjectionObservation parse_projection_observation(const std::string& json, const std::string& thing) {
    Aws::Utils::Json::JsonValue document(Aws::String(json.c_str()));
    if (!document.WasParseSuccessful()) throw std::runtime_error("sparkplug shadow: invalid JSON");
    const auto root = document.View();
    if (!root.ValueExists("version") || !root.GetObject("version").IsIntegerType() || root.GetInt64("version") <= 0)
        throw std::runtime_error("sparkplug shadow: missing version");
    auto view = root;
    for (const auto* field : {"state", "reported", "payload"}) {
        if (!view.ValueExists(field) || !view.GetObject(field).IsObject())
            throw std::runtime_error("sparkplug shadow: incomplete projection");
        view = view.GetObject(field);
    }
    if (!view.ValueExists("metrics") || !view.GetObject("metrics").IsObject() ||
        !view.ValueExists("timestamp") || !view.GetObject("timestamp").IsIntegerType() || view.GetInt64("timestamp") <= 0)
        throw std::runtime_error("sparkplug shadow: incomplete projection or missing source timestamp");
    const auto lifecycle = parse_lifecycle(json, thing);
    ProjectionObservation result{static_cast<std::uint64_t>(root.GetInt64("version")),
                                 lifecycle.born && lifecycle.redcon <= 2, view.GetInt64("timestamp"), lifecycle.redcon};
    const auto reported = root.GetObject("state").GetObject("reported");
    if (reported.ValueExists("projection") && reported.GetObject("projection").IsObject()) {
        const auto ingest = reported.GetObject("projection");
        if (ingest.ValueExists("observedAt") && ingest.GetObject("observedAt").IsIntegerType())
            result.ready_at_ms = std::min(result.source_timestamp_ms, ingest.GetInt64("observedAt"));
    }
    const auto metrics = view.GetObject("metrics");
    if (metrics.ValueExists("virtualQuad") && metrics.GetObject("virtualQuad").IsObject()) {
        const auto quad = metrics.GetObject("virtualQuad");
        if (quad.ValueExists("sessionId") && quad.GetObject("sessionId").IsString())
            result.reported_session_id = quad.GetString("sessionId").c_str();
    }
    return result;
}

ProjectionObservation parse_simulation_projection(const std::string& sparkplug, const std::string& simulation,
                                                  const std::string& thing, std::int64_t now_ms) {
    auto observation = parse_projection_observation(sparkplug, thing);
    observation.simulation_bound = true;
    const bool ready = observation.active.value_or(false);
    observation.active = false;
    if (!ready) return observation;

    using Aws::Utils::Json::JsonValue;
    const JsonValue document(Aws::String(simulation.c_str()));
    if (!document.WasParseSuccessful()) throw std::runtime_error("simulation shadow: invalid JSON");
    auto reported = document.View();
    for (const auto* field : {"state", "reported"}) {
        if (!reported.ValueExists(field) || !reported.GetObject(field).IsObject())
            throw std::runtime_error("simulation shadow: missing reported state");
        reported = reported.GetObject(field);
    }
    if (!reported.ValueExists("phase") || !reported.GetObject("phase").IsString())
        throw std::runtime_error("simulation shadow: missing phase");
    const auto phase = reported.GetString("phase");
    if (phase == "stopping" || phase == "stopped" || phase == "failed") return observation;
    const bool starting = phase == "starting";
    if (starting && observation.redcon != 2) return observation;
    if ((!starting && phase != "operational") ||
        !reported.ValueExists("sessionId") || !reported.GetObject("sessionId").IsString())
        throw std::runtime_error("simulation shadow: invalid active session");
    const std::string session_id = reported.GetString("sessionId").c_str();
    if (session_id.empty() || session_id.size() > 128 ||
        session_id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-:.") != std::string::npos)
        throw std::runtime_error("simulation shadow: invalid session ID");
    const auto positive_time = [&](const char* field) {
        if (!reported.ValueExists(field) || !reported.GetObject(field).IsIntegerType() || reported.GetInt64(field) <= 0)
            throw std::runtime_error(std::string("simulation shadow: invalid ") + field);
        return reported.GetInt64(field);
    };
    const auto phase_deadline = positive_time(starting ? "startupDeadlineMs" : "flightDeadlineMs");
    const auto session_deadline = starting || reported.ValueExists("shutdownDeadlineMs")
        ? positive_time("shutdownDeadlineMs") : phase_deadline;
    if (phase_deadline > session_deadline) throw std::runtime_error("simulation shadow: phase exceeds session deadline");
    const auto watermark = positive_time("availabilityWatermarkMs");
    if (now_ms <= 0) throw std::runtime_error("simulation lifecycle clock unavailable");
    if (!reported.ValueExists("availabilityExpiresAtMs")) return observation;
    const auto expires_ms = std::min(positive_time("availabilityExpiresAtMs"), (phase_deadline / 1000) * 1000);
    if (now_ms >= expires_ms) return observation;

    if (observation.reported_session_id != session_id) return observation;
    if (observation.source_timestamp_ms < watermark) {
        // The simulation shadow advances before the matching Sparkplug report.
        observation.active.reset();
        return observation;
    }
    observation.active = true;
    const auto remaining = std::min<std::int64_t>(expires_ms - now_ms, 15000);
    observation.simulation = SimulationActivation{
        session_id, session_deadline / 1000, std::chrono::steady_clock::now() + std::chrono::milliseconds(remaining),
        starting ? std::nullopt : std::optional{phase_deadline / 1000}};
    return observation;
}

Lifecycle observing_simulation(const ProjectionObservation& projection, std::string& session_id) {
    if (!projection.active) throw std::runtime_error("simulation readiness projection pending");
    if (!*projection.active || !projection.simulation) return {false, 4};
    const auto& simulation = *projection.simulation;
    if (session_id.empty()) session_id = simulation.session_id;
    if (session_id != simulation.session_id) return {false, 4};
    return {true, projection.redcon, simulation.expires_at, simulation.session_id};
}

AwsDevice::AwsDevice(std::shared_ptr<Aws::Auth::AWSCredentialsProvider> credentials,
                     Aws::Client::ClientConfiguration config)
    : registry_(credentials, config), shadows_(credentials, config) {}
AwsDevice::~AwsDevice() {
    if (pending_sample_.valid()) pending_sample_.wait();
}

namespace {
Aws::IoT::Model::DescribeThingResult describe_thing(Aws::IoT::IoTClient& registry, const std::string& thing) {
    Aws::IoT::Model::DescribeThingRequest request;
    request.SetThingName(thing.c_str());
    auto result = registry.DescribeThing(request);
    if (!result.IsSuccess()) {
        const auto message = "iot:DescribeThing: " + std::string(result.GetError().GetExceptionName().c_str()) + " HTTP " +
            std::to_string(static_cast<int>(result.GetError().GetResponseCode()));
        if (static_cast<int>(result.GetError().GetResponseCode()) == 404) throw ThingNotFound(message);
        throw std::runtime_error(message);
    }
    return result.GetResult();
}
bool declares_capability(const Aws::IoT::Model::DescribeThingResult& result, const std::string& capability) {
    const auto& attributes = result.GetAttributes();
    const auto entry = attributes.find("capabilities");
    if (entry == attributes.end()) return false;
    std::istringstream values(entry->second.c_str());
    std::set<std::string> declared;
    std::string value;
    while (std::getline(values, value, ',')) {
        if (value.empty() || value.find_first_of(" \t\r\n") != std::string::npos || !declared.insert(value).second)
            throw std::runtime_error("iot:DescribeThing: malformed capabilities");
    }
    if (declared.empty() || entry->second.back() == ',' || !declared.count("sparkplug"))
        throw std::runtime_error("iot:DescribeThing: malformed capabilities");
    return declared.count(capability) != 0;
}
}
std::string AwsDevice::registered_type(const std::string& thing) {
    return describe_thing(registry_, thing).GetThingTypeName().c_str();
}
bool AwsDevice::has_capability(const std::string& thing, const std::string& capability) {
    return declares_capability(describe_thing(registry_, thing), capability);
}
std::string AwsDevice::agent_device_type(const std::string& thing) {
    const auto result = describe_thing(registry_, thing);
    const auto& type = result.GetThingTypeName();
    if ((type == "tbot" || type == "virtual-quad") && declares_capability(result, "agent")) return type.c_str();
    return {};
}
std::vector<std::string> AwsDevice::registered_things() {
    Aws::IoT::Model::ListThingsRequest request;
    std::vector<std::string> things;
    unsigned pages = 0;
    std::set<Aws::String> seen_tokens;
    do {
        if (++pages > 1000) throw std::runtime_error("iot:ListThings: pagination limit exceeded");
        const auto result = registry_.ListThings(request);
        if (!result.IsSuccess()) throw std::runtime_error("iot:ListThings: " +
            std::string(result.GetError().GetExceptionName().c_str()) + " HTTP " +
            std::to_string(static_cast<int>(result.GetError().GetResponseCode())));
        for (const auto& thing : result.GetResult().GetThings()) things.emplace_back(thing.GetThingName().c_str());
        const auto next = result.GetResult().GetNextToken();
        if (!next.empty() && !seen_tokens.insert(next).second)
            throw std::runtime_error("iot:ListThings: pagination did not advance");
        request.SetNextToken(next);
    } while (!request.GetNextToken().empty());
    return things;
}
void AwsDevice::resolve_shadow_endpoint() {
    if (!shadow_endpoint_resolved_) {
        Aws::IoT::Model::DescribeEndpointRequest endpoint;
        endpoint.SetEndpointType("iot:Data-ATS");
        const auto result = registry_.DescribeEndpoint(endpoint);
        if (!result.IsSuccess()) throw std::runtime_error("iot:DescribeEndpoint(Data-ATS): " +
            std::string(result.GetError().GetExceptionName().c_str()) + " HTTP " +
            std::to_string(static_cast<int>(result.GetError().GetResponseCode())));
        const auto address = result.GetResult().GetEndpointAddress();
        if (address.empty() || address.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789.-") != Aws::String::npos)
            throw std::runtime_error("iot:DescribeEndpoint returned an invalid hostname");
        shadows_.OverrideEndpoint("https://" + address);
        shadow_endpoint_resolved_ = true;
    }
}
std::string AwsDevice::shadow(const std::string& thing, const char* name) {
    resolve_shadow_endpoint();
    Aws::IoTDataPlane::Model::GetThingShadowRequest request;
    request.SetThingName(thing.c_str()); request.SetShadowName(name);
    auto result = shadows_.GetThingShadow(request);
    if (!result.IsSuccess()) {
        const auto message = std::string("iot:GetThingShadow(") + name + "): " +
            std::string(result.GetError().GetExceptionName().c_str()) + " HTTP " +
            std::to_string(static_cast<int>(result.GetError().GetResponseCode()));
        if (static_cast<int>(result.GetError().GetResponseCode()) == 404) throw ShadowNotFound(message);
        throw std::runtime_error(message);
    }
    std::ostringstream payload; payload << result.GetResult().GetPayload().rdbuf();
    return payload.str();
}
Lifecycle AwsDevice::lifecycle(const std::string& thing) { return parse_lifecycle(shadow(thing, "sparkplug"), thing); }
ProjectionObservation AwsDevice::projection(const std::string& thing, const std::string& type) {
    const auto sparkplug = shadow(thing, "sparkplug");
    if (type == "tbot") return parse_projection_observation(sparkplug, thing);
    if (type != "virtual-quad") throw std::invalid_argument("unsupported agent projection type");
    const auto simulation = shadow(thing, "simulation");
    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    return parse_simulation_projection(sparkplug, simulation, thing, now_ms);
}
std::string AwsDevice::agent_shadow(const std::string& thing) { return shadow(thing, "agent"); }
bool AwsDevice::request_runtime_sample(const std::string& thing, const ControllerSnapshot& snapshot,
                                       std::int64_t wall, Time now) {
    using namespace std::chrono_literals;
    if (now < next_sample_request_ || !runtime_sample_due(snapshot, wall)) return false;
    if (pending_sample_.valid()) {
        if (pending_sample_.wait_for(0s) != std::future_status::ready) return false;
        if (!pending_sample_.get().IsSuccess()) std::cerr << "agent sample request failed\n";
    }
    next_sample_request_ = now + 5s;
    const auto& run = *snapshot.state.run;
    const auto image = saved_launch_image(run.request, run.run_id, thing, run.activation_id);
    const auto topic = "txing/agent/" + image.substr(image.rfind(':') + 1) + "/sample";
    Aws::Utils::Json::JsonValue hint;
    hint.WithString("sampleThing", thing.c_str()).WithString("runId", run.run_id.c_str())
        .WithString("activationId", run.activation_id.c_str()).WithString("microvmId", run.microvm_id.c_str())
        .WithInt64("shadowVersion", snapshot.shadow_version);
    auto body = Aws::MakeShared<Aws::StringStream>("agent-sample-request");
    *body << hint.View().WriteCompact();
    Aws::IoTDataPlane::Model::PublishRequest request;
    request.WithTopic(topic.c_str()).WithQos(0).WithMessageExpiry(5); // Non-retained by default.
    request.SetBody(body);
    // The preceding assignment GET has already resolved the Data-ATS endpoint.
    resolve_shadow_endpoint();
    pending_sample_ = shadows_.PublishCallable(request);
    return true;
}

bool AwsDevice::update_agent_shadow(const std::string& thing, const std::string& patch) {
    Aws::Utils::Json::JsonValue document(Aws::String(patch.c_str()));
    auto root = document.View();
    if (!document.WasParseSuccessful() || !root.IsObject() || !root.ValueExists("version") ||
        !root.GetObject("version").IsIntegerType() || root.GetInt64("version") < 0)
        throw std::invalid_argument("agent shadow update requires an expected version");
    resolve_shadow_endpoint();
    Aws::IoTDataPlane::Model::UpdateThingShadowRequest request;
    request.SetThingName(thing.c_str()); request.SetShadowName("agent");
    auto body = Aws::MakeShared<Aws::StringStream>("agent-shadow-update");
    *body << patch;
    request.SetBody(body);
    const auto result = shadows_.UpdateThingShadow(request);
    if (result.IsSuccess()) return true;
    if (static_cast<int>(result.GetError().GetResponseCode()) == 409) return false;
    throw std::runtime_error("iot:UpdateThingShadow(agent): " +
        std::string(result.GetError().GetExceptionName().c_str()) + " HTTP " +
        std::to_string(static_cast<int>(result.GetError().GetResponseCode())));
}

LifecyclePoller::LifecyclePoller(std::function<Lifecycle()> source) {
    worker_ = std::thread([this, source = std::move(source)] {
        std::unique_lock<std::mutex> lock(mutex_);
        while (!stop_) {
            const auto started = std::chrono::steady_clock::now();
            lock.unlock();
            std::optional<std::pair<Lifecycle, Time>> next;
            std::string failure;
            try { auto state = source(); next = std::make_pair(state, std::chrono::steady_clock::now()); }
            catch (const std::exception& e) { failure = e.what(); }
            lock.lock();
            if (next) latest_ = next;
            error_ = std::move(failure);
            wake_.wait_until(lock, started + std::chrono::seconds(2), [this] { return stop_; });
        }
    });
}
LifecyclePoller::~LifecyclePoller() {
    { std::lock_guard<std::mutex> lock(mutex_); stop_ = true; wake_.notify_all(); }
    worker_.join();
}
std::optional<std::pair<Lifecycle, Time>> LifecyclePoller::latest() {
    std::lock_guard<std::mutex> lock(mutex_); return latest_;
}
std::string LifecyclePoller::error() { std::lock_guard<std::mutex> lock(mutex_); return error_; }
}
