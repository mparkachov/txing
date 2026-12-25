#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace txing::virtual_quad {
class LiveOutput {
public:
    LiveOutput(std::string activation, std::string region);
    ~LiveOutput();
    LiveOutput(const LiveOutput&) = delete;
    LiveOutput& operator=(const LiveOutput&) = delete;
    std::optional<std::string> Signal(std::string_view peer, std::string_view message);
    void Observe(const std::uint8_t*, std::size_t, std::uint64_t pts, std::uint64_t duration, bool keyframe);
    void Retire() noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
