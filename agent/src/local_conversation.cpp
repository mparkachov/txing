#include "agent/local_conversation.hpp"
#include <aws/core/utils/json/JsonSerializer.h>
#include <libwebsockets.h>
#include <atomic>
#include <cstring>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace txing::agent {
using Aws::Utils::Json::JsonValue;
struct LocalConversationSignaling::Impl {
    struct Request { char body[32769]; std::size_t size; };
    unsigned port;
    std::string thing, run, viewer;
    long long deadline;
    Receive receive;
    lws_context* context = nullptr;
    lws* socket = nullptr;
    std::mutex mutex;
    std::deque<std::pair<std::string, std::string>> pending;
    std::atomic<bool> stopping{false};
    std::thread worker;
    unsigned generation = 0;

    Impl(unsigned port, std::string thing, std::string run, long long deadline, Receive receive)
        : port(port), thing(std::move(thing)), run(std::move(run)), deadline(deadline), receive(std::move(receive)) {
        static const lws_protocols protocols[] = {
            {"http", callback, sizeof(Request), 32768, 0, nullptr, 0},
            {"txing.agent.local.v1", callback, sizeof(Request), 32768, 0, nullptr, 0},
            {nullptr, nullptr, 0, 0, 0, nullptr, 0}
        };
        lws_context_creation_info info{};
        info.port = static_cast<int>(port); info.iface = "127.0.0.1";
        info.protocols = protocols; info.user = this; info.gid = -1; info.uid = -1;
        info.fd_limit_per_thread = 32;
        context = lws_create_context(&info);
        if (!context) throw std::runtime_error("could not bind local agent signaling");
        worker = std::thread([this] { while (!stopping && lws_service(context, 100) >= 0) {} });
    }
    ~Impl() {
        stopping = true; lws_cancel_service(context);
        if (worker.joinable()) worker.join();
        lws_context_destroy(context);
    }
    void send(const std::string& target, const std::string& type, const std::string& payload) {
        JsonValue message; message.WithString("type", type.c_str()).WithString("payload", payload.c_str());
        auto value = message.View().WriteCompact();
        { std::lock_guard<std::mutex> lock(mutex);
          if (pending.size() >= 128) return;
          pending.emplace_back(target, std::string(value.begin(), value.end())); }
        lws_cancel_service(context);
    }
    static int callback(lws* socket, lws_callback_reasons reason, void* user, void* data, std::size_t size) noexcept {
        if (reason == LWS_CALLBACK_PROTOCOL_INIT || reason == LWS_CALLBACK_PROTOCOL_DESTROY ||
            reason == LWS_CALLBACK_WSI_CREATE || reason == LWS_CALLBACK_WSI_DESTROY) return 0;
        try {
            auto& server = *static_cast<Impl*>(lws_context_user(lws_get_context(socket)));
            auto* request = static_cast<Request*>(user);
            switch (reason) {
            case LWS_CALLBACK_FILTER_PROTOCOL_CONNECTION: {
                char path[64]{}, origin[128]{}, host[128]{};
                if (lws_hdr_copy(socket, path, sizeof(path), WSI_TOKEN_GET_URI) <= 0 ||
                    lws_hdr_copy(socket, origin, sizeof(origin), WSI_TOKEN_ORIGIN) <= 0 ||
                    lws_hdr_copy(socket, host, sizeof(host), WSI_TOKEN_HOST) <= 0) return 1;
                const std::string expected_host = "127.0.0.1:" + std::to_string(server.port);
                return server.socket || std::strcmp(path, "/conversation") || host != expected_host ||
                    (std::strcmp(origin, "http://localhost:5173") && std::strcmp(origin, "http://127.0.0.1:5173"));
            }
            case LWS_CALLBACK_ESTABLISHED: {
                server.socket = socket; server.viewer = "local-" + std::to_string(++server.generation); request->size = 0;
                JsonValue identity; identity.WithString("type", "identity").WithString("thingId", server.thing.c_str())
                    .WithString("runId", server.run.c_str()).WithInt64("deadlineMs", server.deadline);
                const auto value = identity.View().WriteCompact();
                { std::lock_guard<std::mutex> lock(server.mutex);
                  server.pending.emplace_back(server.viewer, std::string(value.begin(), value.end())); }
                lws_callback_on_writable(socket); return 0;
            }
            case LWS_CALLBACK_CLOSED:
                if (server.socket == socket) {
                    const auto previous = server.viewer; server.socket = nullptr; server.viewer.clear();
                    server.receive(previous, "close", {});
                }
                return 0;
            case LWS_CALLBACK_EVENT_WAIT_CANCELLED:
                if (server.socket) lws_callback_on_writable(server.socket);
                return 0;
            case LWS_CALLBACK_RECEIVE:
                if (lws_frame_is_binary(socket) || request->size + size > 32768) return -1;
                std::memcpy(request->body + request->size, data, size); request->size += size;
                if (lws_is_final_fragment(socket) && !lws_remaining_packet_payload(socket)) {
                    JsonValue message(Aws::String(request->body, request->size)); request->size = 0;
                    const auto view = message.View();
                    if (!message.WasParseSuccessful() || !view.IsObject() || !view.ValueExists("type") ||
                        !view.GetObject("type").IsString() || !view.ValueExists("payload") ||
                        !view.GetObject("payload").IsString()) return -1;
                    const auto type = view.GetString("type"), payload = view.GetString("payload");
                    if (type != "offer" && type != "ice") return -1;
                    server.receive(server.viewer, type.c_str(), payload.c_str());
                }
                return 0;
            case LWS_CALLBACK_SERVER_WRITEABLE: {
                std::string message;
                { std::lock_guard<std::mutex> lock(server.mutex);
                  while (!server.pending.empty()) {
                      auto item = std::move(server.pending.front()); server.pending.pop_front();
                      if (item.first == server.viewer) { message = std::move(item.second); break; }
                  } }
                if (message.empty()) return 0;
                std::vector<unsigned char> buffer(LWS_PRE + message.size());
                std::memcpy(buffer.data() + LWS_PRE, message.data(), message.size());
                if (lws_write(socket, buffer.data() + LWS_PRE, message.size(), LWS_WRITE_TEXT) != static_cast<int>(message.size())) return -1;
                lws_callback_on_writable(socket); return 0;
            }
            default: return 0;
            }
        } catch (...) { return -1; }
    }
};
LocalConversationSignaling::LocalConversationSignaling(unsigned port, std::string thing, std::string run,
    long long deadline_ms, Receive receive)
    : impl_(std::make_unique<Impl>(port, std::move(thing), std::move(run), deadline_ms, std::move(receive))) {}
LocalConversationSignaling::~LocalConversationSignaling() = default;
void LocalConversationSignaling::send(const std::string& viewer, const std::string& type, const std::string& payload) {
    impl_->send(viewer, type, payload);
}
}
