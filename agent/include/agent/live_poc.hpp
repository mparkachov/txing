#pragma once

#include "agent/core.hpp"
#include <iosfwd>
#include <unordered_set>

namespace txing::agent {
enum class LiveBackend { luna, astra };
enum class LiveMode { telemetry, video, camera_withheld, chat, chat_video };
const char* live_backend_model(LiveBackend);

struct LiveDirectConfig {
    TransportConfig signaling;
    TransportFactory factory;
    bool interrupt_signaling = false;
};

struct HarnessAnswer;
HarnessAnswer run_live_chat_turn(const std::string& question, const std::string& api_key, const std::string& tunnel_id,
                                 Time deadline, const std::function<bool()>& fresh, std::ostream& log);

class LiveCameraChat {
public:
    LiveCameraChat(LiveDirectConfig, std::string api_key, std::string tunnel_id, std::ostream&);
    ~LiveCameraChat();
    // The hosting thread owns the media session. Office's worker submits turns.
    void tick(Time, const std::string& activation);
    void stop(const char* reason);
    std::uint64_t streaming_connection() const;
    HarnessAnswer turn(const std::string& question, const std::string& activation, Time deadline,
                       const std::function<bool()>& fresh);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// One foreground telemetry attempt. Only the hosting thread calls tick/stop.
class LivePoc {
public:
    LivePoc(LiveBackend, std::string api_key, std::string tunnel_id, Time started, std::ostream&,
            LiveMode = LiveMode::telemetry, std::string landmark = {}, std::optional<LiveDirectConfig> = {});
    ~LivePoc();
    bool tick(Time now, bool fresh_telemetry, const std::string& activation = {});
    void observe_video(EncodedVideo);
    void stop(const char* reason);
    bool passed() const;
private:
    friend class LiveCameraChat;
    friend HarnessAnswer run_live_chat_turn(const std::string&, const std::string&, const std::string&,
                                            Time, const std::function<bool()>&, std::ostream&);
    LivePoc(std::string api_key, std::string tunnel_id, std::string question, Time started, Time deadline,
            std::ostream&);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

namespace live_poc {
inline constexpr auto attempt_limit = std::chrono::minutes(2);
inline constexpr char event_channel[] = "oai-events";
inline constexpr char status_question[] = "Is the virtual quad armed, and which flight mode is it in right now?";
inline bool chat_mode(LiveMode mode) { return mode == LiveMode::chat || mode == LiveMode::chat_video; }
inline bool visual_mode(LiveMode mode) { return mode == LiveMode::video || mode == LiveMode::chat_video; }
std::string session_request(LiveBackend, const std::string& tunnel_id, const std::string& offer,
                            LiveMode = LiveMode::telemetry, bool direct = false);
bool valid_tunnel_id(const std::string&);
bool valid_api_key(const std::string&);
bool valid_landmark(const std::string&);
bool accepts_h264(const std::string& answer);

enum class SpokenStatus { missing, unclear, disagrees, matches };
const char* spoken_status_name(SpokenStatus);

struct VehicleStatus { bool armed; std::string mode; };

struct Evidence {
    explicit Evidence(LiveBackend, LiveMode = LiveMode::telemetry, std::string landmark = {});
    void consume(const std::string& event, Time now);
    SpokenStatus spoken_status() const;
    SpokenStatus reported_spoken_status() const;
    bool answer_matches() const;
    bool scene_matches() const;
    bool backend_status_matches() const;
    std::optional<VehicleStatus> verified_backend_status() const;
    std::string landmark_claim() const;
    bool camera_unavailable() const;
    std::optional<std::string> speech_request() const;
    void begin_speech_request();
    void begin_closing(bool verify_answer = false);
    void set_camera_turn(std::string request_event = {});

    LiveBackend backend;
    LiveMode mode;
    std::string session_id, failure;
    const char* provider_area = nullptr;
    const char* provider_error = nullptr;
    const char* mcp_error = nullptr;
    const char* close_reason = nullptr;
    bool started = false, asked = false, closing = false, closed = false, finalized = false;
    bool delegated = false, discovered = false, tool_succeeded = false, completed = false;
    bool transcript_received = false, speech_requested = false, speech_acknowledged = false;
    bool backend_visual_answer_received = false;
    std::optional<std::int64_t> input_tokens, output_tokens;
    std::optional<double> usage_seconds;
    Time first_delegation{}, backend_completed{}, last_transcript{};
private:
    std::string delegation_id, response_id, flight_mode, transcript;
    std::string camera_request_event;
    std::unordered_set<std::string> retired_delegations;
    std::string landmark, backend_answer;
    std::optional<SpokenStatus> discarded_spoken_status;
    bool armed = false, verify_on_close = false, discarded_scene_match = false;
    bool discarded_backend_status = false, discarded_no_view = false;
};
}
}
