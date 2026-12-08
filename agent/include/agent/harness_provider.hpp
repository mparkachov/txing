#pragma once

#include "agent/core.hpp"
#include "agent/harness_stream.hpp"
#include <aws/core/auth/AWSCredentialsProvider.h>

namespace txing::agent {
struct HarnessConfig { std::string arn; bool privacy_confirmed = false; };
enum class SyntheticPhase {
    configuration, initial_request, initial_event, initial_stream, handoff,
    continuation_request, continuation_event, continuation_stream, completion
};
struct SyntheticDiagnostic {
    SyntheticPhase phase = SyntheticPhase::configuration;
    int http_status = 0;
};
// Only fixed phase names and a bounded HTTP status are exposed; provider text
// and tool payloads must never appear in status or routine logs.
std::string synthetic_failure_reason(const SyntheticDiagnostic&);
HarnessConfig parse_harness_config(const std::string&);
HarnessConfig read_harness_config(const std::string& region, const std::string& ca,
                                  const std::shared_ptr<Aws::Auth::AWSCredentialsProvider>&);

// Invoke one bounded stream. The caller owns the session ID, history and
// cancellation fence, and never forwards browser-supplied tool configuration.
HarnessResponse invoke_harness(const HarnessConfig&, const std::string& session_id,
                               const std::string& messages_json, const std::string& region,
                               const std::string& ca,
                               const std::shared_ptr<Aws::Auth::AWSCredentialsProvider>&,
                               Time deadline, const std::function<bool()>& valid);
// Only fixed synthetic input is accepted when privacy is not yet confirmed.
HarnessResponse invoke_synthetic_harness(const HarnessConfig&, const std::string& session_id,
                                         const std::string& region, const std::string& ca,
                                         const std::shared_ptr<Aws::Auth::AWSCredentialsProvider>&,
                                         Time deadline, SyntheticDiagnostic* diagnostic = nullptr);
}
