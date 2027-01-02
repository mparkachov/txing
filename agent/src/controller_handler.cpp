#include "agent/controller_handler.hpp"
#include "agent/aws.hpp"
#include "agent/reconcile.hpp"
#include "agent/runtime_sample.hpp"
#include <aws/core/utils/UUID.h>
#include <aws/secretsmanager/SecretsManagerClient.h>
#include <aws/secretsmanager/model/GetSecretValueRequest.h>
#include <aws/core/utils/json/JsonSerializer.h>
#include <algorithm>
#include <chrono>
#include <exception>
#include <iostream>
#include <set>
#include <stdexcept>
#include <thread>
#include <curl/curl.h>

namespace txing::agent {
// The controller alone can read device secrets. The MicroVM receives only its
// own key, after restoration and matching the assignment and listener.
std::string read_device_key(const std::string& thing,
                            const std::shared_ptr<Aws::Auth::AWSCredentialsProvider>& credentials,
                            const Aws::Client::ClientConfiguration& config) {
    Aws::SecretsManager::SecretsManagerClient secrets(credentials, config);
    Aws::SecretsManager::Model::GetSecretValueRequest request;
    request.SetSecretId(thing.c_str());
    request.SetVersionStage("AWSCURRENT");
    const auto response = secrets.GetSecretValue(request);
    if (!response.IsSuccess() || response.GetResult().GetName() != request.GetSecretId())
        throw std::runtime_error("device credential unavailable");
    const auto& value = response.GetResult().GetSecretString();
    if (value.empty() || value.size() > 4096 ||
        value.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_") != Aws::String::npos)
        throw std::runtime_error("invalid device credential");
    return {value.data(), value.size()};
}

namespace {
std::int64_t now_seconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}
class AwsBackend final : public ReconcileBackend {
public:
    AwsBackend(AwsDevice& device, CloudMicrovms& cloud, ControllerTimers& timers,
               const ControllerConfig& config, std::string thing, bool enabled)
        : device_(device), cloud_(cloud), timers_(timers), config_(config), thing_(std::move(thing)), enabled_(enabled) {}
    ControllerSnapshot read() override { return parse_controller_shadow(device_.agent_shadow(thing_)); }
    bool save(const ControllerSnapshot& snapshot, std::int64_t now, std::int64_t verified) override {
        if (!device_.update_agent_shadow(thing_, controller_shadow_patch(snapshot, now, verified))) return false;
        if (snapshot.completed_shutdown) std::cout << shutdown_event(thing_, *snapshot.completed_shutdown) << std::endl;
        return true;
    }
    std::optional<bool> supported() override {
        if (!enabled_) return false;
        try { type_ = device_.agent_device_type(thing_); return !type_.empty(); }
        catch (...) { return {}; }
    }
    std::optional<ProjectionObservation> projection() override {
        try { return device_.projection(thing_, type_); }
        catch (...) { return {}; }
    }
    std::optional<bool> runtime_verified(const ControllerSnapshot& snapshot) override {
        if (!snapshot.state.run || snapshot.state.run->microvm_id.empty()) return false;
        try {
            const auto started = std::chrono::steady_clock::now();
            const auto host = cloud_.get(snapshot.state.run->microvm_id);
            if (host.id != snapshot.state.run->microvm_id || host.state != "RUNNING") return false;
            const auto status = read_runtime_status(cloud_, host);
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - started).count() + 2;
            // Both the reported age and measured duration are rounded down;
            // two milliseconds conservatively cover both truncations.
            return runtime_verified_for(snapshot, thing_, status, elapsed);
        } catch (...) { return {}; }
    }
    std::string identity() override {
        const Aws::String id = Aws::Utils::UUID::RandomUUID(); return id.c_str();
    }
    bool requires_live_proof() const override {
        return true;
    }
    std::string request(const std::string& run_id, const Activation& activation, std::int64_t now) override {
        return make_cloud_request(config_.cloud, thing_, run_id, activation.id, activation.deadline, now,
                                  type_ == "virtual-quad");
    }
    void arm_launch(const RunReservation& run, std::int64_t deadline, std::int64_t now) override {
        const auto work = followup_for(thing_, run);
        timers_.deadline(work, deadline, now);
        timers_.followup(work, now);
    }
    void arm_fenced_cleanup(const RunReservation& run, std::int64_t now) override {
        timers_.followup(followup_for(thing_, run, true), now);
    }
    void run_finished(const RunReservation& run) override {
        try {
            timers_.cancel_deadline(followup_for(thing_, run), saved_launch_deadline(run.request, run.run_id));
        } catch (const std::exception& error) {
            std::cerr << "agent deadline cleanup: " << error.what() << '\n';
        }
    }
    CloudRun launch(const RunReservation& run) override { return cloud_.launch(run.request, run.run_id); }
    CloudRun get(const std::string& id) override { return cloud_.get(id); }
    void terminate(const std::string& id) override { cloud_.terminate(id); }
private:
    AwsDevice& device_;
    CloudMicrovms& cloud_;
    ControllerTimers& timers_;
    const ControllerConfig& config_;
    const std::string thing_;
    bool enabled_;
    std::string type_;
};
std::size_t status_body(char* data, std::size_t size, std::size_t count, void* opaque) {
    auto& body = *static_cast<std::string*>(opaque);
    const auto bytes = size * count;
    if (bytes > 16384 || body.size() > 16384 - bytes) return 0;
    body.append(data, bytes); return bytes;
}
std::string attachment_request(CloudMicrovms& cloud, const CloudRun& run, const std::string& grant) {
    const auto endpoint = microvm_https_endpoint(run.endpoint);
    auto token = cloud.token(run.id, 8081, 1);
    CURL* curl = curl_easy_init();
    if (!curl) throw std::runtime_error("could not initialize runtime status client");
    curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, ("X-aws-proxy-auth: " + token).c_str());
    if (!headers) { curl_easy_cleanup(curl); throw std::runtime_error("could not allocate status headers"); }
    auto* extended = curl_slist_append(headers, "X-aws-proxy-port: 8081");
    if (!extended) { curl_slist_free_all(headers); curl_easy_cleanup(curl); throw std::runtime_error("could not allocate status headers"); }
    headers = extended;
    std::string body;
    const auto url = endpoint + (grant.empty() ? "/status" : "/live-grant");
    if (!grant.empty()) {
        auto* json = curl_slist_append(headers, "Content-Type: application/json");
        if (!json) { curl_slist_free_all(headers); curl_easy_cleanup(curl); throw std::runtime_error("grant headers unavailable"); }
        headers = json;
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, grant.c_str());
    }
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str()); curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, status_body); curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 2000L); curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 4000L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L); curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    const auto status = curl_easy_perform(curl);
    long code = 0; curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_slist_free_all(headers); curl_easy_cleanup(curl);
    if (status != CURLE_OK || code != 200) throw std::runtime_error("authenticated runtime status request failed");
    return body;
}
using ReadKey = std::function<std::string(const std::string&)>;

bool matches_sample_request(Aws::Utils::Json::JsonView hint, const ControllerSnapshot& snapshot) {
    if (!runtime_sample_due(snapshot, now_seconds()) ||
        !hint.ValueExists("shadowVersion") || !hint.GetObject("shadowVersion").IsIntegerType() ||
        hint.GetInt64("shadowVersion") != snapshot.shadow_version) return false;
    const auto& run = *snapshot.state.run;
    const auto matches = [&](const char* key, const std::string& value) {
        return hint.ValueExists(key) && hint.GetObject(key).IsString() && hint.GetString(key) == value.c_str();
    };
    return matches("runId", run.run_id) && matches("activationId", run.activation_id) &&
           matches("microvmId", run.microvm_id);
}

void sample_thing(AwsDevice& device, CloudMicrovms& cloud, const std::string& thing,
                  const CloudConfig& config, const ReadKey& read_key, const RuntimeStatusReader& read_status,
                  bool stop_only = false,
                  const Aws::Utils::Json::JsonView* hint = nullptr) {
    auto snapshot = parse_controller_shadow(device.agent_shadow(thing));
    if (!snapshot.state.run || snapshot.state.run->phase != RunPhase::running) return;
    const auto run = *snapshot.state.run;
    if (hint && (!matches_sample_request(*hint, snapshot) ||
        saved_launch_image(run.request, run.run_id, thing, run.activation_id) != config.image)) return;
    const auto details = cloud.describe(run.microvm_id);
    const auto& host = details.run;
    if (host.id != run.microvm_id || host.state != "RUNNING") return;
    if (hint && (details.image != config.image || details.execution_role != config.execution_role)) return;
    const auto started = std::chrono::steady_clock::now();
    const auto status = read_status(cloud, host);
    const auto received_at = now_seconds();
    auto latest = parse_controller_shadow(device.agent_shadow(thing));
    if (!latest.state.run || latest.state.run->run_id != run.run_id || latest.state.run->microvm_id != run.microvm_id ||
        latest.state.run->phase != RunPhase::running) return;
    if (hint && !matches_sample_request(*hint, latest)) return;
    if (runtime_stopped_for(latest, thing, status)) {
        if (hint) return; // Only lifecycle and repair work may fence or terminate a run.
        latest.state.run->phase = RunPhase::stopping;
        if (device.update_agent_shadow(thing, controller_shadow_patch(latest, now_seconds(), latest.verified_at)))
            cloud.terminate(run.microvm_id);
        return;
    }
    if (stop_only) return;
    // Only publishing a healthy endpoint requires current type and lifecycle.
    // A stopped report above cannot grant authority or refresh the budget.
    if (!activation_authorized(latest.state.activation, now_seconds())) return;
    const auto type = device.agent_device_type(thing);
    if (type.empty()) return;
    const auto fresh = device.projection(thing, type);
    if (!projection_matches_active(latest.state.activation, fresh) ||
        fresh.version != latest.state.activation.projection_version) return;
    // The sample parser also checks both identities, the activation deadline,
    // running state and the runtime's fresh assignment verification.
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started).count() + 2;
    if (run.live_mcp && !runtime_verified_for(latest, thing, status, elapsed)) return;
    if (!activation_authorized(latest.state.activation, now_seconds())) return;
    const auto patch = runtime_sample_patch(latest, host.endpoint, status, received_at);
    if (!device.update_agent_shadow(thing, patch)) return; // A conflict discards this sample.
    if (!run.live_mcp || !read_key || details.image != config.image || details.version != config.image_version ||
        details.execution_role != config.execution_role || thing.rfind(type + "-", 0) != 0 ||
        saved_launch_image(run.request, run.run_id, thing, run.activation_id) != config.image) return;
    // The controller runs with reserved concurrency one. On ambiguous delivery
    // the next sample checks installed state before issuing another grant.
    const auto binding = pending_mcp_binding(latest, thing, status, elapsed);
    if (binding.empty()) return;
    const auto deadline = latest.state.activation.activation->deadline;
    const auto key = read_key(thing);
    const auto token = cloud.token(host.id, 8082, 60);
    if (now_seconds() >= deadline) return;
    Aws::Utils::Json::JsonValue grant;
    grant.WithString("openaiApiKey", key.c_str()).WithString("token", token.c_str()).WithString("binding", binding.c_str())
        .WithString("endpoint", microvm_https_endpoint(host.endpoint).c_str())
        .WithString("expiresAt", std::to_string(deadline).c_str());
    attachment_request(cloud, host, grant.View().WriteCompact().c_str());
}
void note_sample_error(AwsDevice& device, const std::string& thing) {
    try {
        auto snapshot = parse_controller_shadow(device.agent_shadow(thing));
        if (!snapshot.state.run || snapshot.state.run->phase != RunPhase::running) return;
        snapshot.last_error = "runtime status sampling failed; inspect controller logs";
        device.update_agent_shadow(thing, controller_shadow_patch(snapshot, now_seconds(), snapshot.verified_at));
    } catch (...) { /* Do not replace a healthy run for a diagnostic failure. */ }
}
std::optional<ControllerSnapshot> read_assignment(AwsDevice& device, const std::string& thing) {
    try { return parse_controller_shadow(device.agent_shadow(thing)); }
    catch (const ShadowNotFound&) { return {}; }
}
bool same_run(const std::optional<ControllerSnapshot>& snapshot, const RunFollowup& work) {
    return snapshot && snapshot->state.run && snapshot->state.run->run_id == work.run &&
           snapshot->state.run->activation_id == work.activation;
}
bool resolve_fenced_compute(AwsDevice& device, CloudMicrovms& cloud, const RunFollowup& target) {
    // An inventory started before the cutoff cannot establish absence, even
    // if pagination or an unrelated host lookup finishes after the cutoff.
    const bool past_cutoff = now_seconds() >= target.hosting_cutoff;
    const auto inventory = cloud.list(target.image);
    bool uncertain = std::any_of(inventory.begin(), inventory.end(), [](const auto& vm) {
        // Only running hosts can be disambiguated by runtime identity below.
        return vm.id.empty() || (vm.state != "TERMINATED" && vm.state != "RUNNING");
    });
    for (const auto& id : orphan_candidates(inventory, {})) {
        try {
            const auto vm = cloud.describe(id);
            if (vm.run.id != id || vm.image != target.image) throw std::runtime_error("fenced VM identity mismatch");
            if (vm.run.state == "TERMINATED") continue;
            if (vm.run.state != "RUNNING") { uncertain = true; continue; }
            Aws::Utils::Json::JsonValue document(Aws::String(read_runtime_status(cloud, vm.run).c_str()));
            const auto status = document.View();
            if (!document.WasParseSuccessful() || !status.IsObject() ||
                !status.ValueExists("thingId") || !status.GetObject("thingId").IsString() ||
                !status.ValueExists("runId") || !status.GetObject("runId").IsString() ||
                !status.ValueExists("microvmId") || !status.GetObject("microvmId").IsString() ||
                status.GetString("microvmId") != id.c_str()) { uncertain = true; continue; }
            if (status.GetString("thingId") != target.thing.c_str() || status.GetString("runId") != target.run.c_str())
                continue;

            uncertain = true;
            auto assignment = read_assignment(device, target.thing);
            if (same_run(assignment, target)) {
                if (assignment->state.run->phase != RunPhase::stopping ||
                    !bind_stopping_orphan(*assignment, target.run, id)) continue;
                if (!device.update_agent_shadow(target.thing, controller_shadow_patch(*assignment, now_seconds(), assignment->verified_at))) continue;
            } else if (assignment && assignment->state.run && assignment->state.run->microvm_id == id) {
                continue;
            }
            cloud.terminate(id);
        } catch (const std::exception&) {
            uncertain = true; // An unreachable candidate is not proof of ownership or terminal state.
        }
    }
    return past_cutoff && !uncertain;
}
void reconcile_thing(AwsDevice& device, CloudMicrovms& cloud, ControllerTimers& timers, const ControllerConfig& config,
                     const std::string& thing, unsigned attempts, const ProjectionObservation* trigger, bool enabled = true) {
    AwsBackend backend(device, cloud, timers, config, thing, enabled);
    try {
        for (unsigned attempt = 0; attempt < attempts; ++attempt) {
            const auto result = reconcile(backend, now_seconds(), enabled ? config.release : "disabled", now_seconds,
                                          enabled ? config.activation_budget_seconds : 3000, trigger, trigger != nullptr);
            if (result == ReconcileResult::settled) return;
            if (attempt + 1 < attempts) std::this_thread::sleep_for(std::chrono::seconds(1));
        }
    } catch (const std::exception& error) {
        try {
            auto snapshot = backend.read();
            const std::string detail(error.what());
            snapshot.last_error = "controller reconciliation failed; inspect logs";
            for (const std::string operation : {"lambda-microvms:RunMicrovm", "lambda-microvms:GetMicrovm",
                                                "lambda-microvms:TerminateMicrovm", "iot:GetThingShadow(agent)",
                                                "iot:UpdateThingShadow(agent)"}) {
                if (detail.rfind(operation + ": ", 0) != 0) continue;
                const auto at = detail.rfind(" HTTP ");
                if (at == std::string::npos) break;
                const auto status = detail.substr(at + 6);
                if (!status.empty() && status.size() <= 3 && status.find_first_not_of("0123456789") == std::string::npos)
                    snapshot.last_error = operation + " HTTP " + status;
                break;
            }
            backend.save(snapshot, now_seconds(), snapshot.verified_at);
        } catch (...) { /* Preserve the original failure for Lambda retry. */ }
        throw;
    }
}
RunFollowup parse_followup(Aws::Utils::Json::JsonView event, bool fenced, const std::string& image) {
    const auto identity = [&](const char* field) {
        if (!event.ValueExists(field) || !event.GetObject(field).IsString())
            throw std::invalid_argument("invalid agent follow-up identity");
        const std::string value = event.GetString(field).c_str();
        if (value.empty() || value.size() > 128 ||
            value.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.:-") != std::string::npos)
            throw std::invalid_argument("invalid agent follow-up identity");
        return value;
    };
    if (image.empty() || !event.ValueExists("image") || !event.GetObject("image").IsString() ||
        event.GetString("image") != image.c_str() || !event.ValueExists("hostingCutoff") ||
        !event.GetObject("hostingCutoff").IsIntegerType())
        throw std::invalid_argument("invalid agent follow-up image or cutoff");
    const auto cutoff = event.GetInt64("hostingCutoff");
    if (cutoff <= 0 || cutoff > now_seconds() + 6000)
        throw std::invalid_argument("invalid agent follow-up cutoff");
    return {identity("thingName"), identity("activationId"), identity("runId"), image, cutoff, fenced};
}
void handle_followup(Aws::Utils::Json::JsonView event, bool fenced, AwsDevice& device, CloudMicrovms& cloud,
                     ControllerTimers& timers, const ControllerConfig& config, bool enabled, const ReadKey& read_key = {},
                     const RuntimeStatusReader& read_status = read_runtime_status) {
    const auto work = parse_followup(event, fenced, config.cloud.image);
    const auto original = read_assignment(device, work.thing);
    if (!fenced && !same_run(original, work)) return;
    if (same_run(original, work)) {
        const auto saved = followup_for(work.thing, *original->state.run, fenced);
        if (saved.image != work.image || saved.hosting_cutoff != work.hosting_cutoff)
            throw std::invalid_argument("agent follow-up does not match the recorded launch");
    }

    const auto now = now_seconds();
    // Arm a successor before remote work. The saved platform lifetime and a
    // bounded cleanup window fence repeat attempts if the provider is unavailable.
    const auto next = now < work.hosting_cutoff + 300 ? timers.followup(work, now) : std::string{};
    if (fenced) {
        if (resolve_fenced_compute(device, cloud, work)) {
            // A superseded ambiguous launch may outlive its replacement.
            // Remove only its own marker, never the active run or its receipt.
            if (const auto latest = read_assignment(device, work.thing)) {
                const auto patch = fenced_cleanup_patch(*latest, work.run);
                if (patch && !device.update_agent_shadow(work.thing, *patch))
                    throw std::runtime_error("fenced cleanup shadow conflict");
            }
            if (!next.empty()) timers.cancel(next);
        } else if (next.empty()) {
            throw std::runtime_error("superseded agent compute still unresolved after hosting cutoff");
        }
        return;
    }

    const unsigned attempts = original->state.run->phase == RunPhase::running ? 1 : 12;
    reconcile_thing(device, cloud, timers, config, work.thing, attempts, nullptr, enabled);
    auto current = read_assignment(device, work.thing);
    if (same_run(current, work) && current->state.run->phase == RunPhase::stopping &&
        current->state.run->microvm_id.empty() && resolve_fenced_compute(device, cloud, work)) {
        current = read_assignment(device, work.thing);
        if (same_run(current, work) && current->state.run->phase == RunPhase::stopping && current->state.run->microvm_id.empty()) {
            current->completed_shutdown = ShutdownEvidence{work.activation, work.run, {}, "hosting_cutoff",
                current->stop_requested_at, 0, now_seconds()};
            current->state.run.reset();
            current->stop_requested_at = 0;
            if (device.update_agent_shadow(work.thing, controller_shadow_patch(*current, now_seconds(), current->verified_at))) {
                std::cout << shutdown_event(work.thing, *current->completed_shutdown) << std::endl;
                current.reset();
                timers.cancel_deadline(work, saved_launch_deadline(original->state.run->request, work.run));
            }
        }
    }
    if (!same_run(current, work)) {
        if (!next.empty()) timers.cancel(next);
        return;
    }
    if (next.empty()) throw std::runtime_error("agent compute still unresolved after hosting cutoff");
    if (enabled) {
        try { sample_thing(device, cloud, work.thing, config.cloud, read_key, read_status); }
        catch (const std::exception& error) {
            std::cerr << "controller status: " << error.what() << '\n';
            note_sample_error(device, work.thing);
        }
    }
}
class AwsDrain final : public DrainBackend {
public:
    AwsDrain(AwsDevice& device, CloudMicrovms& cloud, std::string image)
        : device_(device), cloud_(cloud), image_(std::move(image)) {}
    std::vector<std::string> things() override { return device_.registered_things(); }
    bool fence(const std::string& thing) override {
        try {
            auto snapshot = parse_controller_shadow(device_.agent_shadow(thing));
            if (!snapshot.state.run) return true;
            const auto& run = *snapshot.state.run;
            if (saved_launch_image(run.request, run.run_id, thing, run.activation_id) != image_) {
                mismatched_image_ = true;
                return false;
            }
            if (run.phase == RunPhase::stopping) return true;
            snapshot.state.run->phase = RunPhase::stopping;
            snapshot.last_error = "automation disabled";
            return device_.update_agent_shadow(thing, controller_shadow_patch(snapshot, now_seconds(), snapshot.verified_at));
        } catch (const ShadowNotFound&) { return true; }
    }
    void inventory(const std::function<void(const std::vector<CloudRun>&)>& visit) override {
        try { cloud_.for_each_page(image_, visit); }
        catch (...) { inventory_failed_ = true; throw; }
    }
    void terminate(const std::string& id) override { cloud_.terminate(id); }
    bool needs_known_fallback() const { return mismatched_image_ || inventory_failed_; }
private:
    AwsDevice& device_;
    CloudMicrovms& cloud_;
    const std::string image_;
    bool mismatched_image_ = false, inventory_failed_ = false;
};
class AwsKnownDrain final : public KnownDrainBackend {
public:
    AwsKnownDrain(AwsDevice& device, CloudMicrovms& cloud) : device_(device), cloud_(cloud) {}
    std::vector<std::string> things() override { return device_.registered_things(); }
    std::optional<ControllerSnapshot> read(const std::string& thing) override {
        try { return parse_controller_shadow(device_.agent_shadow(thing)); }
        catch (const ShadowNotFound&) { return {}; }
    }
    CloudRunDetails describe(const std::string& id) override { return cloud_.describe(id); }
    bool fence(const std::string& thing, ControllerSnapshot& snapshot) override {
        snapshot.state.run->phase = RunPhase::stopping;
        snapshot.last_error = "automation disabled; image inventory unavailable or mismatched";
        return device_.update_agent_shadow(thing, controller_shadow_patch(snapshot, now_seconds(), snapshot.verified_at));
    }
    void terminate(const std::string& id) override { cloud_.terminate(id); }
private:
    AwsDevice& device_;
    CloudMicrovms& cloud_;
};
}

std::string read_runtime_status(CloudMicrovms& cloud, const CloudRun& run) {
    return attachment_request(cloud, run, {});
}

std::int64_t controller_activation_budget(const std::string& value) {
    if (value.empty()) return 3000;
    if (value.size() > 4 || value.front() == '0' || value.find_first_not_of("0123456789") != std::string::npos) return 0;
    std::int64_t seconds = 0;
    for (const auto digit : value) seconds = seconds * 10 + (digit - '0');
    return seconds >= 1 && seconds <= 3000 ? seconds : 0;
}
bool controller_configured(const ControllerConfig& config) {
    const auto& image = config.cloud.image;
    const bool placeholder = image.size() >= 9 && image.compare(image.size() - 9, 9, ":disabled") == 0;
    return config.cloud.region == "eu-central-1" && !image.empty() && !placeholder &&
        !config.cloud.image_version.empty() && config.cloud.image_version.find_first_of(" \t\r\n") == std::string::npos &&
        !config.cloud.execution_role.empty() && !config.cloud.log_group.empty() && valid_release(config.release) &&
        config.activation_budget_seconds >= 1 && config.activation_budget_seconds <= 3000;
}
void controller_dispatch_automation(const std::string& setting, bool configured,
                                    const std::function<void()>& reconcile,
                                    const std::function<void()>& drain) {
    if (setting == "enabled" && configured) { reconcile(); return; }
    drain();
    if (setting != "disabled")
        throw std::invalid_argument(setting == "enabled" ? "controller configuration is incomplete" : "invalid automation setting");
}

void controller_event_repair(const std::function<void()>& reconcile,
                             const std::function<void(bool stop_only)>& sample) {
    std::exception_ptr failure;
    try { reconcile(); } catch (...) { failure = std::current_exception(); }
    try { sample(bool(failure)); }
    catch (...) { if (!failure) throw; }
    if (failure) std::rethrow_exception(failure);
}

void handle_disabled_event(const std::string& event, const ControllerConfig& config,
                           std::shared_ptr<Aws::Auth::AWSCredentialsProvider> credentials,
                           Aws::Client::ClientConfiguration client_config) {
    Aws::Utils::Json::JsonValue body(Aws::String(event.c_str()));
    if (!body.WasParseSuccessful() || !body.View().IsObject()) throw std::invalid_argument("invalid controller event");
    const auto view = body.View();
    if (!view.ValueExists("source") || !view.GetObject("source").IsString()) return;
    const auto source = view.GetString("source");
    if (source == followup_source || source == fenced_source) {
        AwsDevice device(credentials, client_config);
        CloudMicrovms cloud(credentials, client_config);
        ControllerTimers timers(config.schedules, credentials, client_config);
        handle_followup(view, source == fenced_source, device, cloud, timers, config, false);
        return;
    }
    if (source != drain_source) return;
    if (config.cloud.image.size() >= 9 &&
        config.cloud.image.compare(config.cloud.image.size() - 9, 9, ":disabled") == 0) return;
    if (config.cloud.region != "eu-central-1") throw std::invalid_argument("invalid drain region");
    AwsDevice device(credentials, client_config);
    CloudMicrovms cloud(credentials, client_config);
    if (config.cloud.image.empty()) {
        AwsKnownDrain drain(device, cloud);
        drain_known_assignments(drain);
        // Known assignments cannot prove that an unidentified VM is absent.
        throw std::runtime_error("image configuration missing; inspect and drain unidentified VMs manually");
    }
    AwsDrain drain(device, cloud, config.cloud.image);
    if (!drain_disabled(drain)) {
        if (drain.needs_known_fallback()) {
            AwsKnownDrain known(device, cloud);
            drain_known_assignments(known);
        }
        throw std::runtime_error("disabled agent drain incomplete; retry on next schedule");
    }
}

void handle_controller_event(const std::string& event, const ControllerConfig& config,
                             std::shared_ptr<Aws::Auth::AWSCredentialsProvider> credentials,
                             Aws::Client::ClientConfiguration client_config, const RuntimeStatusReader& read_status) {
    if (!controller_configured(config))
        throw std::invalid_argument("controller release and hosting configuration is incomplete");
    Aws::Utils::Json::JsonValue body(Aws::String(event.c_str()));
    if (!body.WasParseSuccessful() || !body.View().IsObject()) throw std::invalid_argument("invalid controller event");
    const auto view = body.View();
    AwsDevice device(credentials, client_config);
    CloudMicrovms cloud(credentials, client_config);
    const ReadKey read_key = [&](const std::string& thing) {
        return read_device_key(thing, credentials, client_config);
    };
    // A runtime hint has no lifecycle authority. In particular it cannot fall
    // through to targeted reconciliation, arm timers or write a stale error.
    const auto source = view.ValueExists("source") && view.GetObject("source").IsString() ? view.GetString("source") : Aws::String{};
    if (view.ValueExists("sampleThing") || source == "txing.agent.sample") {
        if (source != "txing.agent.sample" || view.GetAllObjects().size() != 6 ||
            !view.ValueExists("sampleThing") || !view.GetObject("sampleThing").IsString()) return;
        const auto name = view.GetString("sampleThing");
        if (name.size() > 128 || (name.find("tbot-") != 0 && name.find("virtual-quad-") != 0) ||
            name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-:") != Aws::String::npos) return;
        try { sample_thing(device, cloud, name.c_str(), config.cloud, read_key, read_status, false, &view); }
        catch (const std::exception&) { std::cerr << "controller runtime sample unavailable\n"; }
        return;
    }
    ControllerTimers timers(config.schedules, credentials, client_config);
    if (source == followup_source || source == fenced_source) {
        handle_followup(view, source == fenced_source, device, cloud, timers, config, true, read_key, read_status);
        return;
    }
    if (view.ValueExists("thingName") && view.GetObject("thingName").IsString()) {
        const std::string thing = view.GetString("thingName").c_str();
        if (thing.empty() || thing.size() > 128 || thing.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-:") != std::string::npos)
            throw std::invalid_argument("invalid Thing identity in controller event");
        std::optional<ProjectionObservation> trigger;
        if (view.ValueExists("projection")) {
            trigger = parse_projection_observation(view.GetObject("projection").WriteCompact().c_str(), thing);
            if (trigger->ready_at_ms <= 0) throw std::invalid_argument("missing committed lifecycle event time");
        }
        bool skip = false;
        controller_event_repair([&] {
            if (device.agent_device_type(thing).empty()) {
                try { device.agent_shadow(thing); }
                catch (const ShadowNotFound&) { skip = true; return; }
            }
            reconcile_thing(device, cloud, timers, config, thing, 12, trigger ? &*trigger : nullptr);
        }, [&](bool stop_only) {
            if (skip) return;
            try { sample_thing(device, cloud, thing, config.cloud, read_key, read_status, stop_only); }
            catch (const std::exception& error) {
                std::cerr << "controller status: " << error.what() << '\n';
                if (!stop_only) note_sample_error(device, thing);
            }
        });
        return;
    }
    throw std::invalid_argument("unknown controller event source");
}
}
