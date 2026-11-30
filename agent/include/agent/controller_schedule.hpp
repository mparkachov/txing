#pragma once

#include "agent/controller.hpp"
#include <aws/core/auth/AWSCredentialsProvider.h>
#include <aws/core/client/ClientConfiguration.h>
#include <aws/scheduler/SchedulerClient.h>

namespace txing::agent {

struct ScheduleConfig {
    std::string group, role, controller_arn, witness_arn, failure_queue_arn;
};

struct RunFollowup {
    std::string thing, activation, run, image;
    std::int64_t hosting_cutoff = 0;
    bool fenced = false;
};

inline constexpr char followup_source[] = "txing.agent.followup";
inline constexpr char fenced_source[] = "txing.agent.fenced-launch";
inline constexpr char drain_source[] = "txing.agent.drain";

RunFollowup followup_for(const std::string& thing, const RunReservation&, bool fenced = false);

class ControllerTimers {
public:
    ControllerTimers(const ScheduleConfig&, std::shared_ptr<Aws::Auth::AWSCredentialsProvider>,
                     const Aws::Client::ClientConfiguration&);
    std::string followup(const RunFollowup&, std::int64_t now);
    void deadline(const RunFollowup&, std::int64_t deadline, std::int64_t now);
    void cancel(const std::string& name);
    void cancel_deadline(const RunFollowup&, std::int64_t deadline);
private:
    std::string arm(const RunFollowup&, const char* source, const std::string& target,
                    std::int64_t when, bool include_hosting);
    ScheduleConfig config_;
    Aws::Scheduler::SchedulerClient client_;
};

}
