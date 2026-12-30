#pragma once
#include "agent/cloud.hpp"
#include "agent/controller_schedule.hpp"
#include <aws/core/auth/AWSCredentialsProvider.h>
#include <aws/core/client/ClientConfiguration.h>
#include <functional>
#include <vector>

namespace txing::agent {
std::string read_device_key(const std::string& thing,
                            const std::shared_ptr<Aws::Auth::AWSCredentialsProvider>&,
                            const Aws::Client::ClientConfiguration&);
struct ControllerConfig {
    CloudConfig cloud;
    std::string release;
    std::int64_t activation_budget_seconds = 3000;
    ScheduleConfig schedules;
};
// Missing setting uses the supported maximum. Invalid settings return zero,
// making controller_configured false and preserving termination-only repair.
std::int64_t controller_activation_budget(const std::string&);
bool controller_configured(const ControllerConfig&);
// Only an explicitly enabled controller with complete configuration may
// reconcile/launch. All other states attempt termination-only repair first.
void controller_dispatch_automation(const std::string& setting, bool configured,
                                    const std::function<void()>& reconcile,
                                    const std::function<void()>& drain);
// Always check for an already-stopped runtime, even after reconciliation
// fails. In that case the sample must be stop-only and the original failure
// must still be returned to the event source for retry.
void controller_event_repair(const std::function<void()>& reconcile,
                             const std::function<void(bool stop_only)>& sample);
// Invoked only by the Lambda bootstrap. The function reads current registry and
// shadow state; it never trusts lifecycle state in an event notification.
using RuntimeStatusReader = std::function<std::string(CloudMicrovms&, const CloudRun&)>;
std::string read_runtime_status(CloudMicrovms&, const CloudRun&);
void handle_controller_event(const std::string& event, const ControllerConfig&,
                             std::shared_ptr<Aws::Auth::AWSCredentialsProvider>,
                             Aws::Client::ClientConfiguration,
                             const RuntimeStatusReader& read_status = read_runtime_status);
// Disabled callbacks and the explicit operator drain can only stop compute.
void handle_disabled_event(const std::string& event, const ControllerConfig&,
                           std::shared_ptr<Aws::Auth::AWSCredentialsProvider>,
                           Aws::Client::ClientConfiguration);
}
