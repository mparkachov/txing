#pragma once

#include <cstdint>
#include <chrono>
#include <functional>
#include <optional>
#include <string>

namespace txing::agent {

// Persist this record using a conditional write before taking launch actions.
// A projection version is the IoT shadow version returned by the current GET,
// never the version or payload of the event which triggered reconciliation.
struct Activation {
    std::string id;
    std::int64_t started_at = 0;
    std::int64_t deadline = 0;
};
struct ActivationState {
    std::uint64_t projection_version = 0;
    std::int64_t source_timestamp_ms = 0;
    std::int64_t inactive_observed_at = 0;
    bool observed = false;
    bool active = false;
    std::optional<Activation> activation;
};
struct SimulationActivation {
    std::string session_id;
    std::int64_t session_deadline = 0;
    std::chrono::steady_clock::time_point expires_at = std::chrono::steady_clock::time_point::max();
    std::optional<std::int64_t> flight_deadline = {};
};
struct ProjectionObservation {
    std::uint64_t version = 0;
    // Missing means that the current projection could not be verified. In
    // particular, missing metrics must not be interpreted as inactivity.
    std::optional<bool> active;
    // Original Sparkplug payload timestamp for projection ordering.
    std::int64_t source_timestamp_ms = 0;
    // Runtime stream selection uses this same verified shadow read. This is
    // transient device state, not part of the persisted activation record.
    int redcon = 4;
    std::optional<SimulationActivation> simulation = {};
    bool simulation_bound = false;
    std::int64_t ready_at_ms = 0;
    std::string reported_session_id = {};
};
enum class ActivationChange { unverified, stale, unchanged, inactive, activated };

// Physical devices require a verified inactive->active edge. A simulation's
// independently verified session ID and cutoff supply its activation boundary.
// Replayed projections cannot allocate an activation. Simulation readiness can
// expire even while the Sparkplug shadow version stays the same.
ActivationChange observe_activation(ActivationState&, const ProjectionObservation&,
                                    std::int64_t now, std::int64_t budget_seconds,
                                    const std::function<std::string()>& new_id);
bool activation_authorized(const ActivationState&, std::int64_t now);
// Check a current active projection against the persisted assignment without
// creating a transition or changing the activation's budget.
bool projection_matches_active(const ActivationState&, const ProjectionObservation&);

// Enforce the persisted wall-clock limit even if the local wall clock later
// moves backwards. The steady-clock limit can only shorten execution.
class ExecutionDeadline {
public:
    ExecutionDeadline(std::int64_t absolute, std::int64_t now,
                      std::chrono::steady_clock::time_point steady_now);
    bool expired(std::int64_t now, std::chrono::steady_clock::time_point steady_now) const;
private:
    std::int64_t absolute_;
    std::chrono::steady_clock::time_point steady_deadline_;
};

}
