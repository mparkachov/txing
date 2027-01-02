#pragma once
#include "agent/controller.hpp"
#include <vector>

namespace txing::agent {
struct ShutdownEvidence {
    std::string activation_id, run_id, microvm_id, reason;
    std::int64_t requested_at = 0, terminated_at_ms = 0, verified_at = 0;
};

struct ControllerSnapshot {
    std::int64_t shadow_version = 0;
    std::int64_t verified_at = 0;
    std::int64_t unverified_since = 0;
    std::int64_t stop_requested_at = 0;
    std::string last_error;
    ControllerState state;
    // Read-only observation of the last sample for this run. Reconciliation
    // must never copy it into a lifecycle write.
    std::int64_t sampled_at = 0;
    // Superseded, unidentified launches have their own bounded repair work.
    std::vector<std::string> pending_cleanup;
    // Write only in the conditional update which retires this run. Subsequent
    // patches omit the receipt, so IoT retains its original verification time.
    std::optional<ShutdownEvidence> completed_shutdown;
};

std::string shutdown_event(const std::string& thing, const ShutdownEvidence&);
// Retire one superseded launch without rewriting its successor's assignment.
std::optional<std::string> fenced_cleanup_patch(const ControllerSnapshot&, const std::string& run_id);
bool runtime_sample_due(const ControllerSnapshot&, std::int64_t now);

// Read only complete, internally consistent controller records. An existing
// activation without its reconciliation metadata is an error, never a new
// activation. The version belongs to the agent shadow, not Sparkplug.
ControllerSnapshot parse_controller_shadow(const std::string& document);

// Produce a version-conditional IoT shadow update. Callers must retry from a
// fresh GET after a conflict, before performing external side effects.
std::string controller_shadow_patch(const ControllerSnapshot&, std::int64_t now,
                                    std::int64_t verified_at);
}
