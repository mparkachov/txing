#pragma once

#include "agent/live_chat_status.hpp"
#include <iosfwd>
#include <unordered_set>

namespace txing::agent {
std::string live_session_activation(const std::optional<std::pair<Lifecycle, Time>>&, Time);
std::string live_camera_activation(const std::optional<std::pair<Lifecycle, Time>>&, Time);

struct MicrovmMcp {
    std::string endpoint, token, binding;
    std::int64_t expires_at;
};
using MicrovmMcpRef = std::shared_ptr<const MicrovmMcp>;

namespace live_session { class DirectProvider; }
struct LiveDirectConfig {
    TransportConfig signaling;
    TransportFactory factory;
    MicrovmMcpRef https_mcp = {};
    std::shared_ptr<live_session::DirectProvider> provider = {};
    bool verify_chat = true;
    bool simulator = false;
};

struct ChatAnswer;
struct VehicleDiscovery;
class LiveCameraChat {
public:
    LiveCameraChat(LiveDirectConfig, std::string api_key, std::ostream&, LiveBackend = LiveBackend::luna);
    ~LiveCameraChat();
    void install_key(std::string);
    std::uint64_t active_turn() const;
    std::uint64_t completed_turn() const;
    // The hosting thread owns the media session. Office's worker submits turns.
    void tick(Time, const std::string& activation, MicrovmMcpRef = {}, bool tools_available = true,
              bool video_enabled = true, const VehicleDiscovery* heartbeat = nullptr, bool service_ready = true);
    void stop(const char* reason);
    std::uint64_t streaming_connection() const;
    LiveChatStatus status() const;
    ChatAnswer turn(const std::string& question, const std::string& activation, Time deadline,
                       const std::function<bool()>& fresh, LiveTurnOptions = {});
private:
    void advance(Time, const std::string&, MicrovmMcpRef, bool, bool, const VehicleDiscovery*);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

namespace live_session {
std::string session_request(LiveBackend, const std::string& offer, const MicrovmMcpRef&);
bool valid_api_key(const std::string&);
bool accepts_h264(const std::string& answer);

enum class StatusMatch { missing, unclear, disagrees, matches };

struct VehicleStatus { bool armed; std::string mode; };

struct Evidence {
    explicit Evidence(LiveBackend model) : backend(model) {}
    void consume(const std::string& event, Time now);
    bool answer_matches() const;
    StatusMatch backend_status() const;
    bool backend_status_matches() const { return backend_status() == StatusMatch::matches; }
    std::optional<VehicleStatus> verified_backend_status() const;
    Time status_received() const { return last_tool_result; }
    std::string landmark_claim() const;
    void begin_closing();
    void set_camera_turn(std::string request_event = {}, bool await_tools = false, bool passive = false);
    std::string tools_update(const MicrovmMcpRef&, std::uint64_t turn, const std::string& question);

    LiveBackend backend;
    std::string session_id, failure;
    const char* provider_area = nullptr;
    const char* provider_error = nullptr;
    const char* mcp_error = nullptr;
    const char* close_reason = nullptr;
    bool started = false, asked = false, closing = false, closed = false, finalized = false;
    bool delegated = false, discovered = false, tool_succeeded = false, completed = false;
    bool simulator_tools = false, passive_turn = false;
    bool session_failed = false, tools_updated = false, verify_model_update = false;
    std::vector<std::pair<std::string, std::string>> simulator_results;
    Time first_delegation{}, backend_completed{};
private:
    Time last_tool_result{};
    std::unordered_set<std::string> simulator_items;
    std::optional<std::int64_t> last_simulator_index;
    std::size_t simulator_calls = 0;
    std::string delegation_id, response_id, flight_mode;
    std::string camera_request_event;
    std::string selected_read, selected_parameter;
    bool require_client_event = false;
    std::deque<std::string> recent_events;
    std::unordered_set<std::string> retired_delegations;
    std::string backend_answer;
    bool backend_answer_overflow = false;
    bool armed = false;
};
}
}
