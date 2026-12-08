#pragma once

#include <map>
#include <set>
#include <string>
#include <vector>

namespace txing::agent {
struct HarnessToolCall { int index = 0; std::string id, name, input; };
struct HarnessResponse {
    std::string text, stop_reason;
    std::vector<HarnessToolCall> calls;
};

// One bounded event stream. No model or tool payload is logged.
class HarnessStream {
public:
    void message_start();
    void tool_start(int index, std::string id, std::string name);
    void tool_delta(int index, const std::string& fragment);
    void text_delta(const std::string& fragment);
    void stop(std::string reason);
    HarnessResponse finish() const;
private:
    bool invalid_ = false, message_open_ = false, stopped_ = false;
    unsigned messages_ = 0;
    std::size_t text_bytes_ = 0;
    std::string text_, reason_;
    std::map<int, HarnessToolCall> calls_;
    std::set<std::string> ids_;
};
}
