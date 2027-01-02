#include "agent/controller_shadow.hpp"
#include <aws/core/utils/json/JsonSerializer.h>
#include <algorithm>
#include <limits>
#include <stdexcept>

namespace txing::agent {
namespace {
using Aws::Utils::Json::JsonValue;
using Aws::Utils::Json::JsonView;
std::string str(JsonView value, const char* name) {
    if (!value.ValueExists(name) || !value.GetObject(name).IsString() || value.GetString(name).empty())
        throw std::runtime_error(std::string("agent shadow: invalid ") + name);
    return value.GetString(name).c_str();
}
std::int64_t number(JsonView value, const char* name) {
    if (!value.ValueExists(name) || !value.GetObject(name).IsIntegerType() || value.GetInt64(name) < 0)
        throw std::runtime_error(std::string("agent shadow: invalid ") + name);
    return value.GetInt64(name);
}
JsonView object(JsonView value, const char* name) {
    if (!value.ValueExists(name) || !value.GetObject(name).IsObject())
        throw std::runtime_error(std::string("agent shadow: missing ") + name);
    return value.GetObject(name);
}
RunPhase phase(const std::string& value) {
    if (value == "reserved") return RunPhase::reserved;
    if (value == "running") return RunPhase::running;
    if (value == "stopping") return RunPhase::stopping;
    throw std::runtime_error("agent shadow: invalid run phase");
}
const char* phase_name(RunPhase value) {
    switch (value) {
    case RunPhase::reserved: return "reserved";
    case RunPhase::running: return "running";
    case RunPhase::stopping: return "stopping";
    }
    throw std::logic_error("invalid run phase");
}

JsonValue shutdown_record(const ShutdownEvidence& evidence) {
    JsonValue record;
    record.WithString("activationId", evidence.activation_id.c_str())
        .WithString("runId", evidence.run_id.c_str())
        .WithString("reason", evidence.reason.c_str())
        .WithString("outcome", evidence.microvm_id.empty() ? "absence_verified" : "terminated")
        .WithInt64("verifiedAt", evidence.verified_at);
    // IoT merges nested objects. Explicitly delete fields from the previous
    // receipt when this host disappeared without a stop request or timestamp.
    if (!evidence.microvm_id.empty()) record.WithString("microvmId", evidence.microvm_id.c_str());
    else record.WithNull("microvmId");
    if (evidence.requested_at > 0) record.WithInt64("requestedAt", evidence.requested_at);
    else record.WithNull("requestedAt");
    if (evidence.terminated_at_ms > 0) record.WithInt64("terminatedAtMs", evidence.terminated_at_ms);
    else record.WithNull("terminatedAtMs");
    return record;
}

void write_pending(JsonValue& controller, const std::vector<std::string>& runs) {
    if (runs.empty()) {
        controller.WithNull("pendingCleanup");
        return;
    }
    Aws::Utils::Array<JsonValue> pending(runs.size());
    for (std::size_t i = 0; i < runs.size(); ++i) pending[i].AsString(runs[i].c_str());
    controller.WithArray("pendingCleanup", std::move(pending));
}

std::string shadow_update(std::int64_t version, JsonValue reported) {
    JsonValue state; state.WithObject("reported", std::move(reported));
    JsonValue update; update.WithInt64("version", version).WithObject("state", std::move(state));
    return update.View().WriteCompact().c_str();
}
}

std::optional<std::string> fenced_cleanup_patch(const ControllerSnapshot& snapshot, const std::string& run_id) {
    auto pending = snapshot.pending_cleanup;
    const auto marker = std::find(pending.begin(), pending.end(), run_id);
    if (marker == pending.end()) return {};
    pending.erase(marker);
    JsonValue controller, reported;
    write_pending(controller, pending);
    reported.WithObject("controller", std::move(controller));
    return shadow_update(snapshot.shadow_version, std::move(reported));
}

std::string shutdown_event(const std::string& thing, const ShutdownEvidence& evidence) {
    auto event = shutdown_record(evidence);
    event.WithString("event", "agent_shutdown_verified").WithString("thingName", thing.c_str());
    return event.View().WriteCompact().c_str();
}

ControllerSnapshot parse_controller_shadow(const std::string& text) {
    JsonValue document(Aws::String(text.c_str()));
    if (!document.WasParseSuccessful() || !document.View().IsObject())
        throw std::runtime_error("agent shadow: invalid JSON");
    auto root = document.View();
    ControllerSnapshot snapshot;
    snapshot.shadow_version = number(root, "version");
    auto reported = object(object(root, "state"), "reported");
    const auto lifecycle = object(reported, "lifecycle");
    if (lifecycle.ValueExists("verifiedAt")) snapshot.verified_at = number(lifecycle, "verifiedAt");
    if (reported.ValueExists("lastError")) snapshot.last_error = str(reported, "lastError");
    auto& state = snapshot.state;
    const bool has_activation = reported.ValueExists("activation") && reported.GetObject("activation").IsObject();
    const bool has_run = reported.ValueExists("run") && reported.GetObject("run").IsObject();
    if (!reported.ValueExists("controller")) {
        if (has_activation || has_run) throw std::runtime_error("agent shadow: missing controller state");
        return snapshot;
    }
    auto controller = object(reported, "controller");
    if (controller.ValueExists("pendingCleanup")) {
        if (!controller.GetObject("pendingCleanup").IsListType())
            throw std::runtime_error("agent shadow: invalid pending cleanup");
        const auto pending = controller.GetArray("pendingCleanup");
        for (std::size_t i = 0; i < pending.GetLength(); ++i) {
            if (!pending[i].IsString() || pending[i].AsString().empty())
                throw std::runtime_error("agent shadow: invalid pending run");
            snapshot.pending_cleanup.emplace_back(pending[i].AsString().c_str());
        }
    }
    if (controller.ValueExists("unverifiedSince")) snapshot.unverified_since = number(controller, "unverifiedSince");
    if (controller.ValueExists("stopRequestedAt")) snapshot.stop_requested_at = number(controller, "stopRequestedAt");
    const auto version = number(controller, "projectionVersion");
    const auto source_timestamp = number(controller, "sourceTimestampMs");
    const auto inactive_observed_at = number(controller, "inactiveObservedAt");
    if (!controller.ValueExists("observed") || !controller.GetObject("observed").IsBool() ||
        !controller.ValueExists("active") || !controller.GetObject("active").IsBool())
        throw std::runtime_error("agent shadow: invalid observation flags");
    state.activation.projection_version = static_cast<std::uint64_t>(version);
    state.activation.source_timestamp_ms = source_timestamp;
    state.activation.inactive_observed_at = inactive_observed_at;
    state.activation.observed = controller.GetBool("observed");
    state.activation.active = controller.GetBool("active");
    if (state.activation.observed != (version > 0) || state.activation.observed != (source_timestamp > 0) ||
        (!state.activation.observed && (state.activation.active || inactive_observed_at)) ||
        (state.activation.observed && !state.activation.active && !inactive_observed_at))
        throw std::runtime_error("agent shadow: inconsistent observation");
    if (has_activation) {
        auto value = object(reported, "activation");
        Activation activation{str(value, "id"), number(value, "startedAt"), number(value, "deadline")};
        if (!state.activation.observed || activation.deadline <= activation.started_at ||
            activation.deadline - activation.started_at > 3000)
            throw std::runtime_error("agent shadow: invalid activation deadline");
        state.activation.activation = std::move(activation);
    }
    if (has_run) {
        if (!state.activation.activation) throw std::runtime_error("agent shadow: run without activation");
        auto value = object(reported, "run");
        RunReservation run;
        run.run_id = str(value, "id"); run.release = str(value, "release");
        if (value.ValueExists("readinessProfile")) {
            if (str(value, "readinessProfile") != "live-mcp") throw std::runtime_error("invalid readiness profile");
            run.live_mcp = true;
        }
        run.activation_id = str(controller, "runActivationId");
        run.request = str(controller, "launchRequest");
        run.phase = phase(str(controller, "runPhase"));
        if (run.request.size() > 2048) throw std::runtime_error("agent shadow: launch request too large");
        if (value.ValueExists("microvmId")) run.microvm_id = str(value, "microvmId");
        if (run.phase == RunPhase::running && run.microvm_id.empty())
            throw std::runtime_error("agent shadow: running without MicroVM identity");
        if (reported.ValueExists("runtime") && reported.GetObject("runtime").IsObject()) {
            const auto runtime = reported.GetObject("runtime");
            if (runtime.ValueExists("runId") && runtime.GetObject("runId").IsString() &&
                runtime.GetString("runId") == run.run_id.c_str() &&
                runtime.ValueExists("sampledAt") && runtime.GetObject("sampledAt").IsIntegerType())
                snapshot.sampled_at = runtime.GetInt64("sampledAt");
        }
        state.run = std::move(run);
    } else if (controller.ValueExists("runActivationId") || controller.ValueExists("runPhase") ||
               controller.ValueExists("launchRequest")) {
        throw std::runtime_error("agent shadow: orphan run metadata");
    }
    return snapshot;
}

bool runtime_sample_due(const ControllerSnapshot& snapshot, std::int64_t now) {
    const auto& state = snapshot.state;
    if (!state.run || !state.run->live_mcp || state.run->phase != RunPhase::running ||
        state.run->microvm_id.empty() || snapshot.stop_requested_at || !activation_authorized(state.activation, now) ||
        state.activation.activation->id != state.run->activation_id) return false;
    return snapshot.sampled_at <= 0 || snapshot.sampled_at > now || now - snapshot.sampled_at >= 5;
}

std::string controller_shadow_patch(const ControllerSnapshot& snapshot, std::int64_t now,
                                    std::int64_t verified_at) {
    if (snapshot.shadow_version < 0 || snapshot.unverified_since < 0 || snapshot.stop_requested_at < 0 || now < 0 || verified_at < 0 || verified_at > now ||
        snapshot.state.activation.projection_version > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        throw std::invalid_argument("invalid controller shadow times or version");
    const auto& state = snapshot.state;
    JsonValue controller;
    controller.WithInt64("projectionVersion", state.activation.projection_version)
        .WithInt64("sourceTimestampMs", state.activation.source_timestamp_ms)
        .WithInt64("inactiveObservedAt", state.activation.inactive_observed_at)
        .WithInt64("unverifiedSince", snapshot.unverified_since)
        .WithBool("observed", state.activation.observed).WithBool("active", state.activation.active);
    JsonValue reported;
    write_pending(controller, snapshot.pending_cleanup);
    // The latest reservation and last completed run may differ, even within
    // one activation. Keep this identity when clearing the current assignment.
    if (state.run) controller.WithString("lastRunId", state.run->run_id.c_str());
    if (snapshot.completed_shutdown) {
        if (state.run) throw std::logic_error("cannot retire an assigned run");
        const auto& evidence = *snapshot.completed_shutdown;
        controller.WithString("lastRunId", evidence.run_id.c_str());
        reported.WithObject("lastShutdown", shutdown_record(evidence));
    }
    if (snapshot.last_error.empty()) reported.WithNull("lastError");
    else reported.WithString("lastError", snapshot.last_error.c_str());
    if (state.activation.activation) {
        const auto& a = *state.activation.activation;
        JsonValue activation;
        activation.WithString("id", a.id.c_str()).WithInt64("startedAt", a.started_at).WithInt64("deadline", a.deadline);
        reported.WithObject("activation", std::move(activation));
    } else reported.WithNull("activation");
    JsonValue lifecycle;
    if (state.run) {
        const auto& r = *state.run;
        if (r.phase == RunPhase::stopping)
            controller.WithInt64("stopRequestedAt", snapshot.stop_requested_at ? snapshot.stop_requested_at : now);
        else controller.WithNull("stopRequestedAt");
        if (r.request.empty() || r.request.size() > 2048) throw std::invalid_argument("invalid launch request length");
        JsonValue run;
        run.WithString("id", r.run_id.c_str()).WithString("release", r.release.c_str());
        if (r.live_mcp) run.WithString("readinessProfile", "live-mcp");
        else run.WithNull("readinessProfile");
        if (r.microvm_id.empty()) run.WithNull("microvmId");
        else run.WithString("microvmId", r.microvm_id.c_str());
        controller.WithString("runActivationId", r.activation_id.c_str()).WithString("runPhase", phase_name(r.phase))
            .WithString("launchRequest", r.request.c_str());
        reported.WithObject("run", std::move(run));
        const auto life = r.phase == RunPhase::reserved ? "starting" : r.phase == RunPhase::running ? "running" : "stopping";
        lifecycle.WithString("state", life);
        if (r.phase != RunPhase::stopping) lifecycle.WithInt64("verifiedAt", verified_at);
        if (r.phase != RunPhase::running) reported.WithNull("endpoint").WithNull("runtime");
    } else {
        controller.WithNull("stopRequestedAt");
        controller.WithNull("runActivationId").WithNull("runPhase").WithNull("launchRequest");
        reported.WithNull("run").WithNull("endpoint").WithNull("runtime");
        const bool expired = state.activation.activation && now >= state.activation.activation->deadline && state.activation.active;
        lifecycle.WithString("state", expired ? "expired" : "stopped");
    }
    reported.WithObject("controller", std::move(controller)).WithObject("lifecycle", std::move(lifecycle));
    return shadow_update(snapshot.shadow_version, std::move(reported));
}
}
