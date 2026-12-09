#include "agent/harness_stream.hpp"
#include <stdexcept>

namespace txing::agent {
void HarnessStream::message_start() {
    if (message_open_ || stopped_ || ++messages_ > 16) { invalid_ = true; return; }
    message_open_ = true;
}
void HarnessStream::tool_start(int index, std::string id, std::string name) {
    if (!message_open_ || stopped_ || index < 0 || index > 63 || id.empty() || id.size() > 128 || name.empty() || name.size() > 64 ||
        id.find('\0') != std::string::npos || name.find('\0') != std::string::npos ||
        calls_.size() >= 8 || calls_.count(index) || !ids_.insert(id).second) { invalid_ = true; return; }
    calls_.emplace(index, HarnessToolCall{index, std::move(id), std::move(name), {}});
}
void HarnessStream::tool_delta(int index, const std::string& fragment) {
    const auto found = calls_.find(index);
    if (!message_open_ || stopped_ || found == calls_.end() || fragment.size() > 8192 || found->second.input.size() + fragment.size() > 8192) {
        invalid_ = true; return;
    }
    found->second.input += fragment;
}
void HarnessStream::text_delta(const std::string& fragment) {
    if (!message_open_ || stopped_ || fragment.size() > 16384 || text_bytes_ + fragment.size() > 16384) { invalid_ = true; return; }
    text_bytes_ += fragment.size();
    text_ += fragment;
}
void HarnessStream::stop(std::string reason) {
    if (!message_open_ || stopped_) { invalid_ = true; return; }
    message_open_ = false;
    if (reason == "tool_result") {
        if (!calls_.empty()) invalid_ = true;
        text_.clear();
        return;
    }
    stopped_ = true; reason_ = std::move(reason);
}
HarnessResponse HarnessStream::finish() const {
    if (invalid_ || message_open_ || !stopped_ || (reason_ != "end_turn" && reason_ != "tool_use") ||
        (reason_ == "tool_use") != !calls_.empty() || (reason_ == "end_turn" && text_.empty()))
        throw std::runtime_error("invalid or incomplete harness stream");
    HarnessResponse response; response.text = text_; response.stop_reason = reason_;
    for (const auto& entry : calls_) response.calls.push_back(entry.second);
    return response;
}
}
