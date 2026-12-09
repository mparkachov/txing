#pragma once
#include <functional>
#include <memory>
#include <string>

namespace txing::agent {
// Loopback-only signaling for the native development conversation. It never
// carries the Office access token or conversation messages.
class LocalConversationSignaling {
public:
    using Receive = std::function<void(const std::string&, const std::string&, const std::string&)>;
    LocalConversationSignaling(unsigned port, std::string thing, std::string run, long long deadline_ms, Receive);
    ~LocalConversationSignaling();
    void send(const std::string& viewer, const std::string& type, const std::string& payload);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
