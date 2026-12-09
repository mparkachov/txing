#include "agent/harness_tools.hpp"
#include "agent/discovery.hpp"
#include "agent/json_input.hpp"
#include "agent/parameter_inventory.hpp"
#include <aws/core/utils/json/JsonSerializer.h>
#include <mavlink/v2.0/common/mavlink.h>
#include <algorithm>
#include <limits>
#include <thread>
#include <type_traits>

namespace txing::agent {
using namespace std::chrono_literals;
using Aws::Utils::Json::JsonValue;
namespace {
std::string json(const JsonValue& value) { const auto text = value.View().WriteCompact(); return {text.begin(), text.end()}; }
JsonValue state(const char* availability) { return JsonValue{}.WithString("availability", availability); }
long long age(Time now, Time received) {
    return now >= received ? std::chrono::ceil<std::chrono::milliseconds>(now - received).count() : -1;
}
bool keys(Aws::Utils::Json::JsonView input, std::initializer_list<const char*> allowed) {
    for (const auto& entry : input.GetAllObjects()) {
        bool found = false;
        for (const auto* key : allowed) if (entry.first == key) found = true;
        if (!found) return false;
    }
    return true;
}
void add_value(JsonValue& json, const TelemetryValue& value) {
    std::visit([&](const auto& item) {
        using T = std::decay_t<decltype(item)>;
        if constexpr (std::is_same_v<T, std::string>) json.WithString("text", item.c_str());
        else if constexpr (std::is_same_v<T, double>) json.WithDouble("number", item);
        else if constexpr (std::is_same_v<T, std::uint64_t>) {
            if (item > static_cast<std::uint64_t>(std::numeric_limits<long long>::max())) json.WithString("integer", std::to_string(item).c_str());
            else json.WithInt64("integer", static_cast<long long>(item));
        } else json.WithInt64("integer", static_cast<long long>(item));
    }, value);
}
}
std::string HarnessTools::invoke(const std::string& name, const std::string& input) {
    if (!valid_() || std::chrono::steady_clock::now() >= deadline_) return json(state("cancelled"));
    if (input.size() > 8192 || json_contains_nul(input)) return json(state("invalid_request"));
    const JsonValue parsed(Aws::String(input.data(), input.size()));
    const auto request = parsed.View();
    if (!parsed.WasParseSuccessful() || !request.IsObject()) return json(state("invalid_request"));
    if (name == "describe_vehicle") {
        if (!keys(request, {"offset", "message"}) || (request.ValueExists("offset") &&
            (!request.GetObject("offset").IsIntegerType() || request.GetInt64("offset") < 0 || request.GetInt64("offset") > 4096)) ||
            (request.ValueExists("message") && (!request.GetObject("message").IsString() || request.GetString("message").size() > 64)))
            return json(state("invalid_request"));
        const auto offset = request.ValueExists("offset") ? static_cast<std::size_t>(request.GetInt64("offset")) : 0;
        const auto now = std::chrono::steady_clock::now();
        const auto vehicle = session_.discovery().snapshot(now);
        auto result = state(vehicle.availability.c_str());
        if (!vehicle.available) return json(result);
        result.WithInteger("system", vehicle.system).WithInteger("component", vehicle.component)
            .WithInteger("vehicleType", vehicle.vehicle_type).WithInteger("autopilot", vehicle.autopilot)
            .WithInt64("heartbeatAgeMs", age(now, vehicle.heartbeat_received));
        if (vehicle.vehicle_type == MAV_TYPE_GROUND_ROVER) result.WithString("vehicleTypeName", "ground rover");
        else if (vehicle.vehicle_type == MAV_TYPE_QUADROTOR) result.WithString("vehicleTypeName", "quadcopter");
        if (vehicle.autopilot == MAV_AUTOPILOT_ARDUPILOTMEGA) result.WithString("autopilotName", "ArduPilot");
        if (vehicle.advertised_capabilities) {
            result.WithString("advertisedCapabilityBits", std::to_string(*vehicle.advertised_capabilities).c_str())
                  .WithInt64("capabilitiesAgeMs", age(now, vehicle.capabilities_received));
        } else result.WithNull("advertisedCapabilityBits");
        std::vector<const DiscoveryMessage*> selected;
        for (const auto& observed : vehicle.observed)
            if (!request.ValueExists("message") || request.GetString("message") == observed.name.c_str()) selected.push_back(&observed);
        const auto start = std::min(offset, selected.size());
        const auto count = std::min<std::size_t>(selected.size() - start, 16);
        Aws::Utils::Array<JsonValue> messages(count);
        for (std::size_t i = 0; i < count; ++i) {
            const auto& observed = *selected[start + i];
            JsonValue item; item.WithString("name", observed.name.c_str()).WithInt64("id", observed.id)
                .WithInteger("system", observed.system).WithInteger("component", observed.component)
                .WithInt64("ageMs", age(now, observed.received));
            const auto field_count = std::min<std::size_t>(observed.fields.size(), request.ValueExists("message") ? 64 : 16);
            Aws::Utils::Array<Aws::String> fields(field_count);
            for (std::size_t j = 0; j < field_count; ++j) fields[j] = observed.fields[j].name.c_str();
            item.WithArray("dialectFields", fields).WithBool("fieldsTruncated", field_count < observed.fields.size());
            messages[i] = std::move(item);
        }
        result.WithArray("observedMessages", std::move(messages)).WithBool("observationsTruncated", start + count < selected.size());
        if (start + count < selected.size()) result.WithInt64("nextOffset", static_cast<long long>(start + count));
        return json(result);
    }
    if (name == "inspect_telemetry") {
        if (!keys(request, {"message", "field"}) || !request.ValueExists("message") || !request.GetObject("message").IsString() ||
            !request.ValueExists("field") || !request.GetObject("field").IsString()) return json(state("invalid_request"));
        const auto message = request.GetString("message"), field = request.GetString("field");
        if (message.size() > 64 || field.size() > 64) return json(state("invalid_request"));
        const auto now = std::chrono::steady_clock::now();
        const auto sample = session_.discovery().telemetry(message.c_str(), field.c_str(), now, 2500ms);
        auto result = state(sample.availability.c_str());
        if (sample.availability != "available") {
            if (sample.availability == "position_unqualified")
                result.WithString("reason", "This position source has not been qualified for current-position answers.");
            return json(result);
        }
        result.WithString("message", message).WithString("field", field).WithInteger("system", sample.system)
            .WithInteger("component", sample.component).WithInt64("ageMs", age(now, sample.received));
        if (message == "GLOBAL_POSITION_INT") result.WithInt64("heartbeatAgeMs", age(now, sample.heartbeat_received));
        Aws::Utils::Array<JsonValue> values(sample.values.size());
        for (std::size_t i = 0; i < sample.values.size(); ++i) { JsonValue value; add_value(value, sample.values[i]); values[i] = std::move(value); }
        result.WithArray("values", std::move(values));
        if (message == "GLOBAL_POSITION_INT" && (field == "lat" || field == "lon")) {
            result.WithString("unit", "1e-7 degrees");
            if (sample.values.size() == 1) {
                if (const auto* raw = std::get_if<std::int64_t>(&sample.values[0])) {
                    result.WithDouble("degrees", static_cast<double>(*raw) * 1e-7);
                    result.WithString("hemisphere", *raw == 0 ? (field == "lat" ? "equator" : "prime meridian") :
                        field == "lat" ? (*raw < 0 ? "south" : "north") : (*raw < 0 ? "west" : "east"));
                }
            }
        }
        if (message == "HEARTBEAT" && field == "base_mode") {
            result.WithString("interpretation", "bit 128 indicates armed");
            if (sample.values.size() == 1) {
                if (const auto* raw = std::get_if<std::uint64_t>(&sample.values[0]))
                    result.WithBool("armed", (*raw & MAV_MODE_FLAG_SAFETY_ARMED) != 0);
            }
        }
        return json(result);
    }
    if (name != "search_parameters" && name != "read_parameter") return json(state("unknown_tool"));
    const bool search = name == "search_parameters";
    const char* key = search ? "query" : "name";
    if (!(search ? keys(request, {key, "offset"}) : keys(request, {key})) ||
        !request.ValueExists(key) || !request.GetObject(key).IsString() ||
        (request.ValueExists("offset") && (!request.GetObject("offset").IsIntegerType() ||
         request.GetInt64("offset") < 0 || request.GetInt64("offset") > 4096))) return json(state("invalid_request"));
    const auto argument = request.GetString(key);
    const auto offset = request.ValueExists("offset") ? static_cast<std::size_t>(request.GetInt64("offset")) : 0;
    if ((!search && argument.empty()) || argument.size() > (search ? 64u : 16u)) return json(state("invalid_request"));
    const auto status = grant_ ? session_.parameter_query_status(grant_) : "disabled";
    if (status == "disabled") return json(state("parameter_queries_disabled"));
    if (!search && !searched_names_.count(argument.c_str())) {
        if (status != "ready") return json(state(status.c_str()));
        return json(state("search_required").WithString("reason", "Search for this name and select an exact returned match before reading it."));
    }
    const bool queued = search ? session_.search_parameters(grant_, argument.c_str()) : session_.query_parameters(grant_, argument.c_str());
    if (!queued) return json(state("query_unavailable"));
    while (valid_() && std::chrono::steady_clock::now() < deadline_) {
        if (session_.parameter_query_status(grant_) == "disabled") return json(state("parameter_queries_disabled"));
        if (const auto value = session_.parameter_result(grant_)) {
            auto result = state(value->availability.c_str());
            result.WithInteger("system", value->system).WithInteger("component", value->component);
            if (search) {
                result.WithBool("complete", value->inventory.complete).WithBool("inconsistent", value->inventory.inconsistent)
                      .WithBool("limitExceeded", value->inventory.limit_exceeded);
                const auto start = std::min(offset, value->inventory.entries.size());
                const auto count = std::min<std::size_t>(value->inventory.entries.size() - start, 64);
                Aws::Utils::Array<JsonValue> entries(count);
                const auto now = std::chrono::steady_clock::now();
                for (std::size_t i = 0; i < count; ++i) {
                    const auto& entry = value->inventory.entries[start + i]; JsonValue item;
                    item.WithString("name", entry.name.c_str()).WithInt64("ageMs", age(now, entry.received)); entries[i] = std::move(item);
                    if (value->availability == "available" || value->availability == "partial") searched_names_.insert(entry.name);
                }
                const bool more = start + count < value->inventory.entries.size();
                result.WithArray("matches", std::move(entries)).WithBool("matchesTruncated", more);
                if (more) result.WithInt64("nextOffset", static_cast<long long>(start + count));
                if (!argument.empty() && offset == 0 && count == 0 && (value->availability == "available" || value->availability == "partial"))
                    result.WithString("searchAdvice", "No names matched. Try related short substrings before browsing with an empty query. For communication settings, names may use serial, port, stream or rate.");
            } else if (value->value) {
                result.WithString("name", value->value->name.c_str()).WithInteger("parameterType", value->value->type)
                    .WithInt64("ageMs", age(std::chrono::steady_clock::now(), value->value->received))
                    .WithString("valueAvailability", value->value_availability.c_str()).WithString("encoding", value->encoding.c_str());
                if (value->decoded_value) {
                    std::visit([&](const auto& item) { add_value(result, TelemetryValue(item)); }, *value->decoded_value);
                }
            }
            return json(result);
        }
        std::this_thread::sleep_for(20ms);
    }
    session_.cancel_parameter_query(grant_);
    return json(state("cancelled"));
}
}
