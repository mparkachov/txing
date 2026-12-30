#pragma once

#include "agent/core.hpp"

namespace txing::agent {
struct ChatEvidence { std::string id, tool, json; Time captured_at{}; };
struct VehicleDiscovery;
struct ChatAnswer {
    std::string text;
    std::vector<ChatEvidence> evidence;
    Time evidence_expires = Time::max();
    // The viewer may disconnect or the source may change while a reply is queued.
    std::function<bool(const VehicleDiscovery&)> recheck = {};
};
}
