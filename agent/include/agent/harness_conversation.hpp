#pragma once

#include "agent/core.hpp"
#include "agent/harness_stream.hpp"

namespace txing::agent {
struct HarnessEvidence { std::string id, tool, json; Time captured_at{}; };
struct HarnessAnswer { std::string text; std::vector<HarnessEvidence> evidence; Time evidence_expires = Time::max(); };

// Per admitted viewer. Provider and tool functions run on the caller's worker,
// never on the device tick or conversation event loop.
class HarnessConversation {
public:
    using Provider = std::function<HarnessResponse(const std::string& messages_json)>;
    using Tool = std::function<std::string(const std::string&, const std::string&)>;
    HarnessAnswer turn(const std::string& question, Time deadline, const std::function<bool()>& valid,
                       const Provider&, const Tool&);
private:
    std::vector<std::pair<std::string, std::string>> history_;
};
}
