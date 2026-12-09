#pragma once

#include "agent/core.hpp"
#include <functional>
#include <set>

namespace txing::agent {
// The dispatcher exposes only the admitted session's read operations. Its
// caller supplies the live viewer/run validity fence and one turn deadline.
class HarnessTools {
public:
    HarnessTools(Session& session, std::uint64_t grant, Time deadline, std::function<bool()> valid)
        : session_(session), grant_(grant), deadline_(deadline), valid_(std::move(valid)) {}
    std::string invoke(const std::string& name, const std::string& input);
private:
    Session& session_;
    std::uint64_t grant_;
    Time deadline_;
    std::function<bool()> valid_;
    std::set<std::string> searched_names_;
};
}
