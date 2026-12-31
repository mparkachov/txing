// Exercise the pinned SDK's real SCTP sessions without a network or AWS.
// Only the production SDK advances the SCTP clock.
#include <chrono>
#include <deque>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

extern "C" {
#include <com/amazonaws/kinesis/video/webrtcclient/Include.h>
// Match the SDK's socket layout in Include_i.h.
#define INET 1
#define INET6 1
#include <usrsctp.h>
#include "Sctp/Sctp.h"
}

namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Packet = std::vector<BYTE>;

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

class Endpoint {
public:
    Endpoint() {
        SctpSessionCallbacks callbacks{};
        callbacks.customData = reinterpret_cast<UINT64>(this);
        callbacks.outboundPacketFunc = [](UINT64 context, PBYTE data, UINT32 len) {
            auto& self = *reinterpret_cast<Endpoint*>(context);
            // Timer callbacks can run concurrently. Never reenter SCTP from one.
            std::lock_guard lock(self.mutex_);
            self.outbound_.emplace_back(data, data + len);
        };
        callbacks.dataChannelMessageFunc = [](UINT64 context, UINT32, BOOL binary, PBYTE data, UINT32 len) {
            auto& self = *reinterpret_cast<Endpoint*>(context);
            self.received.push_back(len == (binary ? 64u : 1u) ? data[0] : -1);
        };
        check(STATUS_SUCCEEDED(createSctpSession(&callbacks, 0, &session_)), "create SCTP session");
    }

    ~Endpoint() { freeSctpSession(&session_); }

    void send(BYTE value, bool binary = false) {
        BYTE bytes[64] = {value};
        check(STATUS_SUCCEEDED(sctpSessionWriteMessage(session_, 0, binary, bytes, binary ? sizeof(bytes) : 1)),
              "SDK rejected a synthetic message");
    }

    size_t transfer(Endpoint& other, bool discard = false) {
        std::deque<Packet> pending;
        {
            std::lock_guard lock(mutex_);
            pending.swap(outbound_);
        }
        if (!discard) {
            for (auto& packet : pending) {
                check(STATUS_SUCCEEDED(putSctpPacket(other.session_, packet.data(), packet.size())), "SCTP input");
            }
        }
        return pending.size();
    }

    std::vector<int> received;

private:
    PSctpSession session_ = nullptr;
    std::mutex mutex_;
    std::deque<Packet> outbound_;
};

struct Link {
    Endpoint sender, receiver;

    Link() {
        // Both endpoints actively connect, just as the WebRTC SDK does.
        exchange();
        sender.send(0);
        await(1);
        check(receiver.received.front() == 0, "SCTP initial delivery");
    }

    void exchange() {
        for (int i = 0; i < 16; ++i) {
            auto sent = sender.transfer(receiver);
            if (receiver.transfer(sender) == 0 && sent == 0) return;
        }
    }

    void await(size_t count) {
        const auto deadline = Clock::now() + 5s;
        while (receiver.received.size() < count && Clock::now() < deadline) {
            exchange();
            std::this_thread::sleep_for(5ms);
        }
        check(receiver.received.size() == count, "ordered delivery failed to recover");
    }
};

void exercise() {
    Link telemetry;
    {
        Link stalled;
        stalled.sender.send(1);
        check(stalled.sender.transfer(stalled.receiver, true) > 0, "expected packet to drop");

        // Withhold all forward traffic long enough to exhaust the initial
        // send window. A text response follows binary frames on the same stream.
        for (int i = 1; i <= 80; ++i) {
            telemetry.sender.send(static_cast<BYTE>(i), true);
            telemetry.sender.transfer(telemetry.receiver, true);
            std::this_thread::sleep_for(7ms);
        }
        telemetry.receiver.send(99);
        telemetry.receiver.transfer(telemetry.sender);
        check(telemetry.sender.received == std::vector<int>{99}, "reverse poll missing");
        telemetry.sender.send(81);
        telemetry.await(82);
        for (int i = 0; i <= 81; ++i) check(telemetry.receiver.received[i] == i, "reordered telemetry");
        check(stalled.receiver.received.size() == 1, "unexpected delivery during outage");
        // Retire one association while its data is still unacknowledged.
    }
    telemetry.exchange();
    telemetry.sender.send(82);
    check(telemetry.sender.transfer(telemetry.receiver, true) > 0, "expected sparse reply to drop");
    // No later writes to provoke fast retransmit. Only timeout recovery can work.
    telemetry.await(83);
    check(telemetry.receiver.received.back() == 82, "missing sparse reply after peer retirement");
}
} // namespace

int main() {
    if (STATUS_FAILED(initKvsWebRtc())) return 1;
    try {
        exercise();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        deinitKvsWebRtc();
        return 1;
    }
    return STATUS_FAILED(deinitKvsWebRtc()) ? 1 : 0;
}
