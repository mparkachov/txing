#include "agent/controller_schedule.hpp"
#include "agent/cloud.hpp"
#include <aws/core/utils/HashingUtils.h>
#include <aws/core/utils/json/JsonSerializer.h>
#include <aws/scheduler/model/CreateScheduleRequest.h>
#include <aws/scheduler/model/DeleteScheduleRequest.h>
#include <ctime>
#include <stdexcept>

namespace txing::agent {
namespace {
constexpr std::int64_t shutdown_grace = 120;
constexpr char watch_source[] = "txing.agent.watch";

std::int64_t ceil_minute(std::int64_t seconds) {
    return ((seconds + 59) / 60) * 60;
}

std::string schedule_name(const RunFollowup& run, const char* source, std::int64_t when) {
    const auto key = run.thing + "/" + run.activation + "/" + run.run + "/" + source + "/" + std::to_string(when);
    const auto hash = Aws::Utils::HashingUtils::CalculateSHA256(key.c_str());
    if (hash.GetLength() != 32) throw std::runtime_error("could not derive agent schedule identity");
    const auto encoded = Aws::Utils::HashingUtils::HexEncode(hash);
    return "agent-" + std::string(encoded.c_str(), 48);
}
}

RunFollowup followup_for(const std::string& thing, const RunReservation& run, bool fenced) {
    return {thing, run.activation_id, run.run_id,
            saved_launch_image(run.request, run.run_id, thing, run.activation_id),
            saved_launch_lifetime_end(run.request, run.run_id), fenced};
}

ControllerTimers::ControllerTimers(const ScheduleConfig& config, std::shared_ptr<Aws::Auth::AWSCredentialsProvider> credentials,
                                   const Aws::Client::ClientConfiguration& client_config)
    : config_(config), client_(std::move(credentials), client_config) {}

std::string ControllerTimers::followup(const RunFollowup& run, std::int64_t now) {
    return arm(run, run.fenced ? fenced_source : followup_source, config_.controller_arn, ceil_minute(now + 1), true);
}

void ControllerTimers::deadline(const RunFollowup& run, std::int64_t deadline, std::int64_t now) {
    if (deadline <= now) throw std::runtime_error("agent deadline passed before recovery was armed");
    arm(run, watch_source, config_.witness_arn, ceil_minute(deadline + shutdown_grace), false);
}

void ControllerTimers::cancel_deadline(const RunFollowup& run, std::int64_t deadline) {
    cancel(schedule_name(run, watch_source, ceil_minute(deadline + shutdown_grace)));
}

void ControllerTimers::cancel(const std::string& name) {
    Aws::Scheduler::Model::DeleteScheduleRequest request;
    request.SetName(name.c_str());
    request.SetGroupName(config_.group.c_str());
    const auto result = client_.DeleteSchedule(request);
    if (!result.IsSuccess() && result.GetError().GetResponseCode() != Aws::Http::HttpResponseCode::NOT_FOUND)
        throw std::runtime_error("agent schedule cancellation failed");
}

std::string ControllerTimers::arm(const RunFollowup& run, const char* source, const std::string& target_arn,
                                  std::int64_t when, bool include_hosting) {
    if (target_arn.empty() || config_.group.empty() || config_.role.empty() || config_.failure_queue_arn.empty())
        throw std::runtime_error("agent recovery schedule target is incomplete");
    const auto scheduled = static_cast<std::time_t>(when);
    std::tm utc{};
    char expression[32]{};
    if (!gmtime_r(&scheduled, &utc) || !std::strftime(expression, sizeof(expression), "at(%Y-%m-%dT%H:%M:%S)", &utc))
        throw std::runtime_error("invalid agent recovery schedule time");

    Aws::Utils::Json::JsonValue payload;
    payload.WithString("source", source).WithString("thingName", run.thing.c_str())
        .WithString("activationId", run.activation.c_str()).WithString("runId", run.run.c_str());
    if (include_hosting)
        payload.WithString("image", run.image.c_str()).WithInt64("hostingCutoff", run.hosting_cutoff);
    namespace model = Aws::Scheduler::Model;
    model::Target target;
    target.WithArn(target_arn.c_str()).WithRoleArn(config_.role.c_str()).WithInput(payload.View().WriteCompact())
        .WithDeadLetterConfig(model::DeadLetterConfig{}.WithArn(config_.failure_queue_arn.c_str()))
        .WithRetryPolicy(model::RetryPolicy{}.WithMaximumEventAgeInSeconds(900).WithMaximumRetryAttempts(5));
    const auto name = schedule_name(run, source, when);
    model::CreateScheduleRequest request;
    request.WithName(name.c_str()).WithGroupName(config_.group.c_str()).WithScheduleExpression(expression)
        .WithActionAfterCompletion(model::ActionAfterCompletion::DELETE_)
        .WithFlexibleTimeWindow(model::FlexibleTimeWindow{}.WithMode(model::FlexibleTimeWindowMode::OFF))
        .WithTarget(std::move(target));
    const auto result = client_.CreateSchedule(request);
    if (!result.IsSuccess() && result.GetError().GetResponseCode() != Aws::Http::HttpResponseCode::CONFLICT)
        throw std::runtime_error("agent recovery schedule creation failed");
    return name;
}

}
