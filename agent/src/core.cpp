#include "agent/core.hpp"
#include "agent/discovery.hpp"
#include "agent/parameter_tools.hpp"
#include <aws/core/utils/json/JsonSerializer.h>
#include <algorithm>
#include <stdexcept>

namespace txing::agent {
using namespace std::chrono_literals;
using Aws::Utils::Json::JsonValue;

Profile profile(const std::string& type, const std::string& thing,
                const std::string& region, const std::string& ca) {
    const bool virtual_quad = type == "virtual-quad";
    if (type != "tbot" && !virtual_quad) throw std::runtime_error("unsupported registered Thing type: " + type);
    if (thing.empty() || region.empty() || ca.empty()) throw std::invalid_argument("Thing, region and CA path are required");
    return {{thing + "-mavlink", region, "txing.mavlink.v1", ca, Media::data, Role::viewer, virtual_quad},
            {thing + "-board-video", region, "", ca, Media::h264, Role::viewer, virtual_quad},
            true, virtual_quad ? 1 : 2, virtual_quad};
}

bool valid_mavlink2(const Bytes& b) {
    // Preserve unknown dialects, CRC bytes, IDs and signatures exactly.
    return b.size() >= 12 && b[0] == 0xfd && (b[2] & ~1u) == 0 &&
           b.size() == 12u + b[1] + ((b[2] & 1u) ? 13u : 0u);
}

Session::Session(Profile p, TransportFactory f, Operator& op, Time now, VideoObserver observe_video)
    : profile_(std::move(p)), factory_(std::move(f)), operator_(op),
      discovery_(std::make_unique<Discovery>(profile_.position_qualified)),
      parameter_tools_(std::make_unique<ParameterTools>()), last_verified_(now) {
    telemetry_.config = profile_.telemetry;
    video_.config = profile_.video;
    observation_thread_ = std::thread([this] {
        while (true) {
            auto event = events_.pop();
            if (!event) event = observations_.pop();
            if (!event) {
                if (delivery_stopped_) break;
                std::this_thread::sleep_for(1ms); continue;
            }
            try {
                switch (event->kind) {
                    case Observation::telemetry: operator_.telemetry(event->bytes); break;
                    case Observation::connection: operator_.connection(event->stream, event->state, event->detail); break;
                    case Observation::control:
                        if (event->mcp) operator_.mcp_control(event->held, event->detail);
                        else operator_.control(event->held, event->detail);
                        break;
                }
            } catch (...) { response_overflow_ = true; }
        }
    });
    try {
        video_thread_ = std::thread([this, observe = std::move(observe_video)] {
            while (auto frame = videos_.pop(true)) {
                try {
                    operator_.video(*frame);
                    if (observe) observe(std::move(*frame));
                } catch (...) { response_overflow_ = true; }
            }
        });
    } catch (...) {
        delivery_stopped_ = true; observations_.close(); events_.close(); observation_thread_.join(); throw;
    }
}

Session::~Session() {
    shutdown("process shutdown");
    // Join transport callbacks while their queues and consumers still exist.
    telemetry_.retiring.reset(); video_.retiring.reset();
    delivery_stopped_ = true; observations_.close(); events_.close(); videos_.close();
    if (observation_thread_.joinable()) observation_thread_.join();
    if (video_thread_.joinable()) video_thread_.join();
}

void Session::verified(Lifecycle state, Time now) {
    if (stopped_) return;
    lifecycle_ = state; has_verification_ = true; last_verified_ = now;
    observed_redcon_ = state.born ? state.redcon : 4;
}

bool Session::enqueue(Command command) {
    std::lock_guard<std::mutex> lock(commands_mutex_);
    if (commands_.size() == 64) return false;
    commands_.push_back(std::move(command)); return true;
}
bool Session::acquire(std::string actor) {
    if (!profile_.allows_control || actor.empty() || actor.size() > 256) return false;
    return enqueue({Command::acquire, {}, std::move(actor)});
}
bool Session::send(Bytes bytes) {
    if (!profile_.allows_control || !valid_mavlink2(bytes)) return false;
    const auto generation = authorized_generation_.load();
    if (!generation) return false;
    return enqueue({Command::send, std::move(bytes), {}, generation});
}
void Session::release() {
    if (!profile_.allows_control) return;
    if (!enqueue({Command::release, {}, {}})) response_overflow_ = true;
}
void Session::client_activity() {
    if (!profile_.allows_control) return;
    if (!enqueue({Command::activity, {}, {}})) response_overflow_ = true;
}
std::uint64_t Session::enable_parameter_queries() { return parameter_tools_->enable(); }
void Session::disable_parameter_queries(std::uint64_t grant) { parameter_tools_->disable(grant); }
void Session::cancel_parameter_query(std::uint64_t grant) { parameter_tools_->cancel(grant); }
bool Session::query_parameters(std::uint64_t grant, std::string name) { return parameter_tools_->query(grant, std::move(name)); }
bool Session::search_parameters(std::uint64_t grant, std::string filter) { return parameter_tools_->query(grant, {}, std::move(filter)); }
std::shared_ptr<const ParameterQueryResult> Session::parameter_result(std::uint64_t grant) const { return parameter_tools_->result(grant, *this); }
std::string Session::parameter_query_status(std::uint64_t grant) const { return parameter_tools_->status(grant, *this); }

void Session::emit_control(bool held, const std::string& reason, bool mcp) {
    Observation event{}; event.kind = Observation::control; event.held = held; event.detail = reason; event.mcp = mcp;
    const auto dropped = events_.dropped();
    events_.push(std::move(event), reason.size() + 64);
    if (events_.dropped() != dropped) response_overflow_ = true;
}
bool Session::text(const std::string& s) {
    return telemetry_.transport && telemetry_.transport->state() == Connection::connected &&
           telemetry_.transport->send(Bytes(s.begin(), s.end()), false);
}
bool Session::send_mavlink(const Bytes& bytes) {
    if (!telemetry_.transport || !telemetry_.transport->send(bytes, true)) return false;
    ++upstream_mavlink_frames_;
    return true;
}
void Session::request(const std::string& type, const std::string& actor, Time now) {
    pending_type_ = type; pending_id_ = "agent-" + std::to_string(++sequence_); request_at_ = now;
    JsonValue request;
    request.WithString("type", type.c_str()).WithString("requestId", pending_id_.c_str());
    if (type == "control.activate") request.WithString("actor", actor.c_str()).WithBool("takeover", false);
    else request.WithInt64("epoch", static_cast<long long>(epoch_));
    if (!text(request.View().WriteCompact().c_str())) lose("control request send failed");
}
void Session::lose(const std::string& reason, bool release_lease) {
    authorized_generation_ = 0;
    manual_control_held_ = false;
    const bool tool = tool_current_;
    if (tool) { tool_error_ = reason; tool_current_ = false; }
    const bool was_authorized = held_ || !pending_id_.empty();
    if (held_ && release_lease) {
        JsonValue release;
        release.WithString("type", "control.release_active")
               .WithString("requestId", ("release-" + std::to_string(++sequence_)).c_str())
               .WithInt64("epoch", static_cast<long long>(epoch_));
        text(release.View().WriteCompact().c_str());
    }
    held_ = false; pending_id_.clear(); pending_type_.clear(); session_id_.clear();
    if (was_authorized && !tool) emit_control(false, reason, mcp_owner_);
    mcp_owner_ = false;
}

void Session::response(const std::string& payload, Time now) {
    JsonValue json(Aws::String(payload.c_str()));
    if (!json.WasParseSuccessful()) {
        const auto first = payload.find_first_not_of(" \t\r\n");
        const auto last = payload.find_last_not_of(" \t\r\n");
        const bool object_framed = first != std::string::npos &&
            payload[first] == '{' && payload[last] == '}';
        // Report bounded structure, never peer content or parser excerpts.
        lose("invalid control JSON (bytes=" + std::to_string(payload.size()) +
             ", nul=" + std::to_string(payload.find('\0') != std::string::npos) +
             ", objectFramed=" + std::to_string(object_framed) +
             ", pending=" + (pending_type_.empty() ? "none" : pending_type_) + ")");
        return;
    }
    auto view = json.View();
    if (!view.IsObject() || !view.ValueExists("type") || !view.GetObject("type").IsString()) return;
    const auto type = view.GetString("type");
    const bool matching = view.ValueExists("requestId") && view.GetObject("requestId").IsString() &&
                          view.GetString("requestId") == pending_id_.c_str();
    if (type == "control.error") {
        if (matching) lose(view.ValueExists("code") && view.GetObject("code").IsString()
                           ? view.GetString("code").c_str() : "control error");
        return;
    }
    if (!view.ValueExists("state") || !view.GetObject("state").IsObject()) return;
    auto state = view.GetObject("state");
    if (!state.ValueExists("leaseTtlMs") || !state.GetObject("leaseTtlMs").IsIntegerType() ||
        state.GetInt64("leaseTtlMs") != 5000 || !state.ValueExists("epoch") ||
        !state.GetObject("epoch").IsIntegerType() || state.GetInt64("epoch") < 0 ||
        !state.ValueExists("activeControl")) { lose("invalid lease state"); return; }
    auto active = state.GetObject("activeControl");
    const bool valid = active.IsObject() && active.ValueExists("sessionId") &&
        active.GetObject("sessionId").IsString() && !active.GetString("sessionId").empty() &&
        active.ValueExists("epoch") && active.GetObject("epoch").IsIntegerType() &&
        active.GetInt64("epoch") >= 0 && active.GetInt64("epoch") == state.GetInt64("epoch");
    if (held_ && (!valid || active.GetString("sessionId") != session_id_.c_str() ||
                  static_cast<std::uint64_t>(active.GetInt64("epoch")) != epoch_)) {
        lose("board control ownership changed", false); return;
    }
    if (!matching) return;
    if (pending_type_ == "control.activate" && type == "control.activated" && valid) {
        session_id_ = active.GetString("sessionId").c_str();
        epoch_ = static_cast<std::uint64_t>(active.GetInt64("epoch"));
        held_ = true; last_renewed_ = now; next_renew_ = now + 1s;
        ++control_leases_acquired_;
        if (!tool_current_ && !mcp_owner_) { authorized_generation_ = ++control_generation_; manual_control_held_ = true; }
        pending_id_.clear(); pending_type_.clear();
        if (!tool_current_) emit_control(true, "acquired", mcp_owner_);
    } else if (pending_type_ == "control.renew_active" && type == "control.renewed" && held_) {
        last_renewed_ = now; next_renew_ = now + 1s; pending_id_.clear(); pending_type_.clear();
    } else lose("unexpected control response");
}

void Session::update(Link& link, Stream stream, bool wanted, Time now) {
    if (link.retiring && link.retiring->finished()) link.retiring.reset();
    if (!wanted && link.transport) {
        if (stream == Stream::telemetry) { evidence_generation_ = 0; *link.discovery_generation = 0; discovery_->end(); lose("telemetry stopped"); }
        *link.accepting = false;
        link.transport->stop(); link.retiring = std::move(link.transport); link.backoff = 1;
    }
    auto state = link.transport ? link.transport->state() : Connection::stopped;
    if (stream == Stream::telemetry && link.transport && link.previous == Connection::connected && state != Connection::connected) {
        evidence_generation_ = 0; *link.discovery_generation = 0; discovery_->end();
    }
    bool telemetry_silent = false;
    if (stream == Stream::telemetry && state == Connection::connected) {
        const auto received = link.received->load();
        if (link.previous != Connection::connected || received != link.received_count) {
            link.last_received = now;
            link.received_count = received;
        }
        // ICE/SCTP can remain nominally connected after telemetry stops. Use
        // valid MAVLink receipt, independently of lifecycle API/control traffic.
        telemetry_silent = now - link.last_received >= 15s;
    }
    if (link.transport && (state == Connection::failed ||
        telemetry_silent || (state == Connection::connecting && now - link.attempted >= 20s))) {
        link.last_error = telemetry_silent ? "no MAVLink telemetry for 15 seconds" : link.transport->error();
        if (state == Connection::connecting) {
            link.last_error = "peer negotiation exceeded 20 seconds" +
                (link.last_error.empty() ? std::string{} : ": " + link.last_error);
        } else if (link.last_error.empty()) link.last_error = "transport failed";
        if (stream == Stream::telemetry) { evidence_generation_ = 0; *link.discovery_generation = 0; discovery_->end(); lose("telemetry connection lost"); }
        *link.accepting = false;
        link.transport->stop(); link.retiring = std::move(link.transport);
        link.retry_at = now + std::chrono::seconds(link.backoff);
        link.backoff = std::min(10, link.backoff * 2); state = Connection::failed;
    }
    if (wanted && !link.transport && !link.retiring && now >= link.retry_at) {
        link.transport = factory_(); link.attempted = now;
        link.accepting = std::make_shared<std::atomic<bool>>(true);
        link.received = std::make_shared<std::atomic<std::uint64_t>>(0);
        link.discovery_generation = std::make_shared<std::atomic<std::uint64_t>>(0);
        link.received_count = 0;
        link.last_received = now;
        auto accepting = link.accepting;
        auto received = link.received;
        auto discovery_generation = link.discovery_generation;
        TransportEvents events;
        events.data = [this, accepting, received, discovery_generation](Bytes bytes, bool binary) {
            if (!*accepting) return;
            if (binary) {
                if (!valid_mavlink2(bytes)) return;
                const auto generation = discovery_generation->load();
                if (generation) {
                    const auto now = std::chrono::steady_clock::now();
                    discovery_->observe(generation, bytes, now);
                    parameter_tools_->observe(generation, bytes, now);
                }
                ++*received;
                const auto size = bytes.size();
                Observation e{}; e.kind = Observation::telemetry; e.bytes = std::move(bytes);
                observations_.push(std::move(e), size + 64);
            } else if (!profile_.allows_control && !profile_.simulator_mcp) {
                return;
            } else if (bytes.size() <= 4096) {
                const auto before = responses_.dropped();
                responses_.push(std::string(bytes.begin(), bytes.end()), bytes.size());
                if (before != responses_.dropped()) response_overflow_ = true;
            } else response_overflow_ = true;
        };
        const auto video_source = stream == Stream::video ? ++video_source_ : 0;
        events.video = [this, accepting, received, video_source](EncodedVideo frame) {
            if (!*accepting) return;
            if (frame.rtp) {
                frame.rtp->source = video_source;
                frame.rtp->sequence = ++*received;
            }
            auto size = frame.bytes.size(); videos_.push(std::move(frame), size);
        };
        try { link.transport->start(link.config, std::move(events)); state = link.transport->state(); }
        catch (const std::exception& e) {
            if (stream == Stream::telemetry) discovery_->end();
            link.last_error = e.what(); *link.accepting = false;
            link.transport->stop(); link.retiring = std::move(link.transport);
            link.retry_at = now + std::chrono::seconds(link.backoff);
            link.backoff = std::min(10, link.backoff * 2); state = Connection::failed;
        }
    }
    if (state == Connection::connected) {
        if (stream == Stream::telemetry && !link.discovery_generation->load()) {
            const auto generation = discovery_->begin();
            evidence_generation_ = generation; *link.discovery_generation = generation;
        }
        link.backoff = 1; link.last_error.clear();
    }
    if (state != link.previous) {
        Observation e{}; e.kind = Observation::connection; e.stream = stream;
        e.state = state; e.detail = link.last_error;
        const auto dropped = events_.dropped();
        events_.push(std::move(e), link.last_error.size() + 64); link.previous = state;
        if (events_.dropped() != dropped) response_overflow_ = true;
    }
}

bool Session::tick(Time now) {
    if (stopped_) return false;
    if (now - last_verified_ >= 15s) { shutdown("lifecycle unverified for 15 seconds"); return false; }
    if (now >= lifecycle_.expires_at) { shutdown("simulation readiness expired"); return false; }
    if (has_verification_ && (!lifecycle_.born || lifecycle_.redcon < 1 || lifecycle_.redcon > 2)) {
        shutdown("device inactive or dead"); return false;
    }
    update(telemetry_, Stream::telemetry, has_verification_, now);
    if (profile_.observe_video) update(video_, Stream::video, has_verification_ && lifecycle_.redcon == 1, now);
    const bool control_ready = has_verification_ && lifecycle_.redcon <= profile_.highest_control_redcon;
    if (!control_ready && (held_ || !pending_id_.empty())) lose("device posture does not permit control");
    if (response_overflow_.exchange(false)) lose("operator exception or control response overload");
    // Process current responses before queued operator actions. All authority
    // mutation is confined to this hosting thread.
    while (auto reply = responses_.pop()) response(*reply, now);
    if (held_ && (now - last_client_ >= 5s || now - last_renewed_ >= 5s)) lose("client inactivity or lease expiry");
    if (!pending_id_.empty() && now - request_at_ >= 3s) lose("control request timed out");
    std::deque<Command> commands;
    { std::lock_guard<std::mutex> lock(commands_mutex_); commands.swap(commands_); }
    for (auto& c : commands) {
        if (mcp_owner_) {
            if (c.kind == Command::acquire) emit_control(false, "control_busy");
            continue;
        }
        switch (c.kind) {
            case Command::activity: last_client_ = now; break;
            case Command::release: lose("operator released"); break;
            case Command::acquire:
                if (held_) { if (tool_current_) emit_control(false, "control_busy"); break; }
                if (control_ready && pending_id_.empty() && telemetry_.transport &&
                    telemetry_.transport->state() == Connection::connected) {
                    last_client_ = now; request("control.activate", c.actor, now);
                } else emit_control(false, "control unavailable");
                break;
            case Command::send:
                if (!held_ || c.authority_generation != authorized_generation_.load()) break;
                if (send_mavlink(c.bytes)) last_client_ = now;
                else if (held_) lose("MAVLink send failed");
                break;
        }
    }
    parameter_tools_->drive(*this, now);
    if (held_ && pending_id_.empty() && now >= next_renew_) request("control.renew_active", "", now);
    return true;
}

void Session::shutdown(const std::string& reason) {
    if (stopped_) return;
    stopped_ = true; stop_reason_ = reason; observed_redcon_ = 4; evidence_generation_ = 0; discovery_->end(); lose(reason); parameter_tools_->shutdown();
    for (auto* link : {&telemetry_, &video_}) {
        if (link->transport) {
            *link->discovery_generation = 0;
            *link->accepting = false;
            link->transport->stop(); link->retiring = std::move(link->transport);
        }
    }
}
}
