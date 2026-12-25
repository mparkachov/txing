#pragma once

#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace txing::test_local_live {

inline constexpr char activation[] = "local-quad-test";
inline constexpr char request[] = "request";
inline constexpr char response[] = "response";
inline constexpr char heartbeat[] = "heartbeat";

// The operator grants only the two test processes access to a fresh directory.
// Rename publishes complete messages across the container's bind mount.
inline void write(const std::filesystem::path& path, std::string_view bytes) {
    auto pending = path;
    pending += ".pending";
    std::ofstream out(pending, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), bytes.size());
    out.close();
    if (!out) throw std::runtime_error("write local Live test data failed");
    std::filesystem::rename(pending, path);
}

inline std::optional<std::string> read(const std::filesystem::path& path, std::size_t limit) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::string bytes(limit + 1, '\0');
    in.read(bytes.data(), bytes.size());
    if (in.bad() || static_cast<std::size_t>(in.gcount()) > limit)
        throw std::runtime_error("invalid local Live test data");
    bytes.resize(in.gcount());
    return bytes;
}
}
