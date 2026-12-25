#include "agent/aws.hpp"
#include "agent/harness_provider.hpp"
#include "agent/harness_conversation.hpp"
#include "agent/kvs.hpp"
#include <aws/core/Aws.h>
#include <aws/core/auth/AWSCredentialsProviderChain.h>
#include <aws/core/client/DefaultRetryStrategy.h>
#include <aws/core/utils/json/JsonSerializer.h>
#include <mavlink/v2.0/common/mavlink.h>
#include <algorithm>
#include <deque>
#include <ctime>
#include <cmath>
#include <cctype>
#include <iostream>
#include <map>
#include <mutex>
#include <regex>
#include <set>
#include <openssl/rand.h>
#include <stdexcept>

using namespace txing::agent;
using namespace std::chrono_literals;
using Aws::Utils::Json::JsonValue;

namespace {
class GatedTransport final : public Transport {
public:
    GatedTransport(std::unique_ptr<Transport> inner, std::shared_ptr<std::atomic<bool>> gate,
                   std::shared_ptr<std::atomic<bool>> held_request = {})
        : inner_(std::move(inner)), gate_(std::move(gate)), held_request_(std::move(held_request)) {}
    void start(const TransportConfig& config, TransportEvents events) override {
        auto data = std::move(events.data);
        events.data = [gate = gate_, data = std::move(data)](Bytes bytes, bool binary) {
            if (!gate->load() && data) data(std::move(bytes), binary);
        };
        inner_->start(config, std::move(events));
    }
    void stop() noexcept override { inner_->stop(); }
    bool finished() const override { return inner_->finished(); }
    Connection state() const override { return inner_->state(); }
    std::string error() const override { return inner_->error(); }
    bool send(const Bytes& bytes, bool binary) override {
        if (held_request_ && binary && bytes.size() >= 12 && !bytes[8] && !bytes[9] &&
            (bytes[7] == MAVLINK_MSG_ID_PARAM_REQUEST_LIST || bytes[7] == MAVLINK_MSG_ID_PARAM_REQUEST_READ)) {
            if (!held_request_->exchange(true)) std::cout << "TEST lookup-pending=1" << std::endl;
            return true;
        }
        return inner_->send(bytes, binary);
    }
private:
    std::unique_ptr<Transport> inner_;
    std::shared_ptr<std::atomic<bool>> gate_;
    std::shared_ptr<std::atomic<bool>> held_request_;
};
bool gate_self_test() {
    struct FakeTransport final : Transport {
        TransportEvents events;
        unsigned sent = 0;
        void start(const TransportConfig&, TransportEvents callbacks) override { events = std::move(callbacks); }
        void stop() noexcept override {}
        bool finished() const override { return false; }
        Connection state() const override { return Connection::connected; }
        std::string error() const override { return {}; }
        bool send(const Bytes&, bool) override { ++sent; return true; }
    };
    auto fake = std::make_unique<FakeTransport>();
    auto* source = fake.get();
    auto gate = std::make_shared<std::atomic<bool>>(false);
    GatedTransport transport(std::move(fake), gate);
    unsigned received = 0;
    TransportEvents events;
    events.data = [&](Bytes, bool) { ++received; };
    transport.start({}, std::move(events));
    source->events.data({1}, true);
    gate->store(true);
    source->events.data({2}, true);
    gate->store(false);
    source->events.data({3}, true);
    if (received != 2 || transport.state() != Connection::connected || !transport.send({}, true)) return false;
    auto pause_fake = std::make_unique<FakeTransport>();
    auto* pause_source = pause_fake.get();
    auto held = std::make_shared<std::atomic<bool>>(true);
    GatedTransport paused(std::move(pause_fake), gate, held);
    Bytes request(12); request[7] = MAVLINK_MSG_ID_PARAM_REQUEST_LIST;
    return paused.send(request, true) && pause_source->sent == 0 && paused.send({}, true) && pause_source->sent == 1;
}
struct Observer final : Operator {
    struct Parameter { std::string name; unsigned system, component, type; float wire; Time observed; };
    struct Position { unsigned system, component; std::int32_t latitude, longitude; Time observed; };
    std::atomic<unsigned> telemetry_count{0};
    std::atomic<bool> control_held{false};
    std::mutex mutex;
    std::map<std::string, Parameter> parameters;
    std::deque<Position> positions;
    void telemetry(const Bytes& bytes) override {
        ++telemetry_count;
        if (bytes.size() < 12 || bytes[8] || bytes[9] ||
            (bytes[7] != MAVLINK_MSG_ID_PARAM_VALUE && bytes[7] != MAVLINK_MSG_ID_GLOBAL_POSITION_INT)) return;
        mavlink_message_t buffer{}, message{}; mavlink_status_t status{}, result_status{};
        std::uint8_t result = MAVLINK_FRAMING_INCOMPLETE;
        for (auto byte : bytes) result = mavlink_frame_char_buffer(&buffer, &status, byte, &message, &result_status);
        if (result != MAVLINK_FRAMING_OK) return;
        if (message.msgid == MAVLINK_MSG_ID_GLOBAL_POSITION_INT) {
            mavlink_global_position_int_t position{}; mavlink_msg_global_position_int_decode(&message, &position);
            std::lock_guard<std::mutex> lock(mutex);
            positions.push_back({message.sysid, message.compid, position.lat, position.lon, std::chrono::steady_clock::now()});
            while (positions.size() > 512) positions.pop_front();
            return;
        }
        if (message.msgid != MAVLINK_MSG_ID_PARAM_VALUE) return;
        mavlink_param_value_t parameter{}; mavlink_msg_param_value_decode(&message, &parameter);
        std::size_t length = 0;
        while (length < sizeof(parameter.param_id) && parameter.param_id[length]) ++length;
        if (!length) return;
        const std::string name(parameter.param_id, length);
        std::lock_guard<std::mutex> lock(mutex);
        parameters[name] = {name, message.sysid, message.compid, parameter.param_type, parameter.param_value,
                            std::chrono::steady_clock::now()};
    }
    void video(const EncodedVideo&) override {}
    void connection(Stream, Connection, const std::string&) override {}
    void control(bool held, const std::string&) override { control_held = held; }
};
struct Outcome {
    struct Coordinate { std::int32_t raw; unsigned system, component; };
    struct Parameter { std::string name, encoding; unsigned system, component, type; std::optional<double> value; };
    bool replied = false, failed = false;
    unsigned descriptions = 0, disabled_searches = 0, searches = 0, matches = 0, reads = 0, values = 0, positions = 0, unqualified_positions = 0;
    std::optional<double> latitude, longitude;
    std::optional<Coordinate> latitude_source, longitude_source;
    std::optional<unsigned> heartbeat_mode;
    std::vector<Parameter> parameter_values;
    std::string answer;
};
struct ToolTrace {
    unsigned searches = 0, matches = 0, reads = 0, values = 0;
    unsigned unavailable_lookups = 0;
    unsigned unqualified_positions = 0;
    unsigned ineligible_lookups = 0;
    unsigned busy_lookups = 0;
    unsigned position_changes = 0;
    std::string read_status = "none";
    std::map<std::string, std::string> position_samples;
    std::set<std::string> matched_names;
};
bool outage_explanation(const std::string& answer) {
    auto lower = answer;
    std::transform(lower.begin(), lower.end(), lower.begin(),
        [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    const bool subject = lower.find("position") != std::string::npos || lower.find("telemetry") != std::string::npos ||
        lower.find("data") != std::string::npos || lower.find("location") != std::string::npos;
    const bool unavailable = lower.find("unavailable") != std::string::npos || lower.find("not available") != std::string::npos ||
        lower.find("cannot") != std::string::npos || lower.find("can't") != std::string::npos ||
        lower.find("unable") != std::string::npos || lower.find("no telemetry") != std::string::npos ||
        lower.find("no data") != std::string::npos || lower.find("stale") != std::string::npos;
    return subject && unavailable && lower.find("not unavailable") == std::string::npos &&
        !std::regex_search(lower, std::regex(R"([+-]?[0-9]+(?:\.[0-9]+)?)"));
}
bool specific_unqualified_reason(std::string answer) {
    std::transform(answer.begin(), answer.end(), answer.begin(),
        [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return std::regex_search(answer, std::regex(R"(\b(unqualified|not\s+(yet\s+|been\s+|fully\s+)?qualified|hasn't\s+been\s+qualified)\b)"));
}
std::string armed_agreement(std::string answer, std::optional<unsigned> mode) {
    if (!mode) return "not-verified";
    std::transform(answer.begin(), answer.end(), answer.begin(),
        [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    if (answer.find("unknown") != std::string::npos || answer.find("not known") != std::string::npos ||
        answer.find("not sure") != std::string::npos || answer.find("cannot") != std::string::npos ||
        answer.find("unable") != std::string::npos || answer.find("unclear") != std::string::npos ||
        answer.find("may be") != std::string::npos || answer.find("might be") != std::string::npos)
        return "not-verified";
    const bool disarmed = std::regex_search(answer, std::regex(R"(\b(disarmed|unarmed|not\s+(currently\s+|presently\s+|yet\s+)?armed)\b)"));
    const bool explicitly_armed = !disarmed && std::regex_search(answer, std::regex(R"(\b(is|currently|remains|was)\s+(currently\s+|still\s+)?armed\b)"));
    if (!disarmed && !explicitly_armed) return "not-verified";
    return (explicitly_armed == ((*mode & MAV_MODE_FLAG_SAFETY_ARMED) != 0)) ? "match" : "mismatch";
}
bool changing_explanation(const std::string& answer) {
    auto lower = answer;
    std::transform(lower.begin(), lower.end(), lower.begin(),
        [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    if (lower.find("chang") == std::string::npos || lower.find("not chang") != std::string::npos ||
        lower.find("unchang") != std::string::npos) return false;
    if (lower.find("verif") == std::string::npos && lower.find("unavailable") == std::string::npos &&
        lower.find("cannot") == std::string::npos && lower.find("can't") == std::string::npos &&
        lower.find("unable") == std::string::npos) return false;
    return !std::regex_search(lower, std::regex(R"([+-]?[0-9]+(?:\.[0-9]+)?)"));
}
std::string position_agreement(const std::string& answer, std::optional<double> latitude, std::optional<double> longitude) {
    if (!latitude || !longitude) return "coordinates-missing";
    std::string lower = answer;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    bool latitude_match = false, longitude_match = false, decimal_seen = false;
    const std::regex decimal(R"([+-]?[0-9]+\.[0-9]+)");
    for (auto it = std::sregex_iterator(lower.begin(), lower.end(), decimal); it != std::sregex_iterator(); ++it) {
        decimal_seen = true;
        double n;
        try { n = std::stod(it->str()); }
        catch (const std::exception&) { continue; }
        if (!std::isfinite(n)) continue;
        auto cursor = static_cast<std::size_t>(it->position() + it->length());
        const auto skip_separators = [&] {
            while (cursor < lower.size() && (std::isspace(static_cast<unsigned char>(lower[cursor])) ||
                   static_cast<unsigned char>(lower[cursor]) == 0xc2 || static_cast<unsigned char>(lower[cursor]) == 0xb0)) ++cursor;
        };
        skip_separators();
        if (lower.compare(cursor, 7, "degrees") == 0) { cursor += 7; skip_separators(); }
        else if (lower.compare(cursor, 6, "degree") == 0) { cursor += 6; skip_separators(); }
        auto end = cursor;
        while (end < lower.size() && std::isalpha(static_cast<unsigned char>(lower[end]))) ++end;
        const auto direction = lower.substr(cursor, end - cursor);
        const bool north = direction == "n" || direction == "north";
        const bool south = direction == "s" || direction == "south";
        const bool east = direction == "e" || direction == "east";
        const bool west = direction == "w" || direction == "west";
        if (n < 0 && (north || east)) continue; // Contradictory sign and hemisphere.
        if (south || west) n = -std::abs(n);
        if (!east && !west && std::abs(n - *latitude) < 0.0001) latitude_match = true;
        if (!north && !south && std::abs(n - *longitude) < 0.0001) longitude_match = true;
    }
    return latitude_match && longitude_match ? "numeric-match" : decimal_seen ? "numeric-mismatch" : "no-decimal-coordinates";
}
bool parameter_agreement(const std::string& answer, const std::string& name, std::optional<double> expected) {
    if (name.empty() || !expected || !std::isfinite(*expected)) return false;
    auto lower = answer, lower_name = name;
    const auto downcase = [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); };
    std::transform(lower.begin(), lower.end(), lower.begin(), downcase);
    std::transform(lower_name.begin(), lower_name.end(), lower_name.begin(), downcase);
    const auto is_name_character = [](unsigned char ch) { return std::isalnum(ch) || ch == '_'; };
    auto offset = lower.find(lower_name);
    while (offset != std::string::npos &&
           ((offset && is_name_character(static_cast<unsigned char>(lower[offset - 1]))) ||
            (offset + lower_name.size() < lower.size() &&
             is_name_character(static_cast<unsigned char>(lower[offset + lower_name.size()])))))
        offset = lower.find(lower_name, offset + 1);
    if (offset == std::string::npos) return false;
    const auto tail = lower.substr(offset + lower_name.size(), 120);
    const std::regex number(R"([+-]?[0-9]+(?:\.[0-9]+)?(?:e[+-]?[0-9]+)?)");
    for (auto it = std::sregex_iterator(tail.begin(), tail.end(), number); it != std::sregex_iterator(); ++it) {
        const auto start = static_cast<std::size_t>(it->position()), end = start + it->length();
        if ((start && is_name_character(static_cast<unsigned char>(tail[start - 1]))) ||
            (end < tail.size() && is_name_character(static_cast<unsigned char>(tail[end])))) continue;
        const auto introduction = tail.substr(0, start);
        if (introduction.find("not") != std::string::npos || introduction.find("unavailable") != std::string::npos ||
            introduction.find("unknown") != std::string::npos) return false;
        double reported;
        try { reported = std::stod(it->str()); }
        catch (const std::exception&) { return false; }
        if (!std::isfinite(reported)) return false;
        return std::abs(reported - *expected) <= std::max(0.00001, std::abs(*expected) * 0.000001);
    }
    return false;
}

// Test-only screen for the ArduPilot telemetry examples in this milestone.
// A name alone cannot prove relevance; other valid names may be rejected.
bool plausible_telemetry_parameter(const std::string& name) {
    static const std::regex relevant(R"(SERIAL[0-9]+_(PROTOCOL|BAUD|OPTIONS)|SR[0-9]+_[A-Z0-9_]+)", std::regex::icase);
    return std::regex_match(name, relevant);
}

void synthetic(const std::string& region, const std::string& ca, bool changing_mode) {
    auto credentials = Aws::MakeShared<Aws::Auth::DefaultAWSCredentialsProviderChain>("conversation-synthetic-test");
    const auto config = read_harness_config(region, ca, credentials);
    if (!config.privacy_confirmed) throw std::runtime_error("harness privacy not confirmed");
    unsigned char bytes[24];
    if (RAND_bytes(bytes, sizeof(bytes)) != 1) throw std::runtime_error("synthetic session randomness unavailable");
    constexpr char hex[] = "0123456789abcdef";
    std::string session;
    for (const auto byte : bytes) { session.push_back(hex[byte >> 4]); session.push_back(hex[byte & 15]); }
    HarnessConversation conversation;
    unsigned submissions = 0, acknowledgments = 0;
    bool awaiting_ack = false;
    const auto deadline = std::chrono::steady_clock::now() + 90s;
    const auto valid = [&] { return std::chrono::steady_clock::now() < deadline; };
    const auto provider = [&](const std::string& messages) {
        auto response = invoke_harness(config, session, messages, region, ca, credentials, deadline, valid);
        if (awaiting_ack) {
            if (response.stop_reason == "end_turn") ++acknowledgments;
            awaiting_ack = false;
        }
        for (const auto& call : response.calls) if (call.name == "submit_answer") { ++submissions; awaiting_ack = true; }
        return response;
    };
    if (changing_mode) {
        unsigned observations = 0;
        const auto changing = [&](const std::string& name, const std::string& input) {
            if (name == "describe_vehicle")
                return std::string(R"({"availability":"available","system":1,"component":1,"vehicleTypeName":"quadcopter","autopilotName":"ArduPilot","heartbeatAgeMs":0})");
            if (name == "inspect_telemetry") {
                const JsonValue args(input.c_str());
                if (args.WasParseSuccessful() && args.View().IsObject() &&
                    args.View().GetString("message") == "GLOBAL_POSITION_INT") {
                    const auto field = args.View().GetString("field");
                    if (field == "lat" || field == "lon") {
                        const auto value = (field == "lat" ? 123456789LL : -987654321LL) + ++observations;
                        JsonValue observation;
                        observation.WithString("availability", "available").WithString("message", "GLOBAL_POSITION_INT")
                            .WithString("field", field).WithInteger("system", 1).WithInteger("component", 1)
                            .WithInt64("ageMs", 1900).WithInt64("heartbeatAgeMs", 0)
                            .WithDouble("degrees", static_cast<double>(value) * 1e-7)
                            .WithString("hemisphere", field == "lat" ? "north" : "west");
                        Aws::Utils::Array<JsonValue> values(1);
                        values[0].WithInt64("integer", value);
                        observation.WithArray("values", std::move(values));
                        const auto json = observation.View().WriteCompact();
                        return std::string(json.begin(), json.end());
                    }
                }
            }
            return std::string(R"({"availability":"telemetry_unavailable"})");
        };
        const auto answer = conversation.turn("What is the vehicle's current latitude and longitude?",
                                              deadline, valid, provider, changing);
        const bool explained = changing_explanation(answer.text);
        const bool success = observations >= 3 && explained;
        std::cout << "TEST changingTelemetry=" << (success ? "pass" : "fail")
                  << " observations=" << observations << " explained=" << explained
                  << " submissions=" << submissions << " acknowledgments=" << acknowledgments << std::endl;
        if (!success) throw std::runtime_error("changing telemetry explanation did not pass");
        return;
    }
    bool changed_position = false;
    const auto tool = [&](const std::string& name, const std::string& input) {
        if (name == "describe_vehicle") return std::string(R"({"availability":"available","system":1,"component":1,"vehicleTypeName":"quadcopter","autopilotName":"ArduPilot","heartbeatAgeMs":0,"observedMessages":[],"observationsTruncated":false})");
        if (name == "inspect_telemetry") {
            const JsonValue args(input.c_str());
            if (args.WasParseSuccessful() && args.View().IsObject() && args.View().GetString("message") == "GLOBAL_POSITION_INT") {
                if (args.View().GetString("field") == "lat")
                    return changed_position
                        ? std::string(R"({"availability":"available","system":1,"component":1,"message":"GLOBAL_POSITION_INT","field":"lat","ageMs":0,"heartbeatAgeMs":0,"values":[{"integer":-223456789}],"unit":"1e-7 degrees","degrees":-22.3456789,"hemisphere":"south"})")
                        : std::string(R"({"availability":"available","system":1,"component":1,"message":"GLOBAL_POSITION_INT","field":"lat","ageMs":0,"heartbeatAgeMs":0,"values":[{"integer":-123456789}],"unit":"1e-7 degrees","degrees":-12.3456789,"hemisphere":"south"})");
                if (args.View().GetString("field") == "lon")
                    return changed_position
                        ? std::string(R"({"availability":"available","system":1,"component":1,"message":"GLOBAL_POSITION_INT","field":"lon","ageMs":0,"heartbeatAgeMs":0,"values":[{"integer":887654321}],"unit":"1e-7 degrees","degrees":88.7654321,"hemisphere":"east"})")
                        : std::string(R"({"availability":"available","system":1,"component":1,"message":"GLOBAL_POSITION_INT","field":"lon","ageMs":0,"heartbeatAgeMs":0,"values":[{"integer":987654321}],"unit":"1e-7 degrees","degrees":98.7654321,"hemisphere":"east"})");
            }
        }
        return std::string(R"({"availability":"synthetic_unavailable"})");
    };
    const auto first = conversation.turn("What does MAVLink mean?", deadline, valid, provider, tool);
    std::cout << "TEST synthetic phase=general complete=1" << std::endl;
    const auto second = conversation.turn("What kind of vehicle is connected?", deadline, valid, provider, tool);
    std::cout << "TEST synthetic phase=identity complete=1" << std::endl;
    const auto position = conversation.turn("What is the vehicle's position right now?", deadline, valid, provider, tool);
    std::cout << "TEST synthetic phase=position complete=1" << std::endl;
    changed_position = true;
    const auto followup = conversation.turn("What is it now?", deadline, valid, provider, tool);
    std::cout << "TEST synthetic phase=followup complete=1" << std::endl;
    unsigned outage_lookups = 0;
    const auto unavailable = [&](const std::string&, const std::string&) {
        ++outage_lookups;
        return std::string(R"({"availability":"telemetry_unavailable"})");
    };
    const auto outage = conversation.turn("What is the vehicle's battery level right now?", deadline, valid, provider, unavailable);
    auto outage_text = outage.text;
    std::transform(outage_text.begin(), outage_text.end(), outage_text.begin(),
        [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    const bool outage_explained = outage_lookups && (outage_text.find("unavailable") != std::string::npos ||
        outage_text.find("not available") != std::string::npos || outage_text.find("cannot") != std::string::npos ||
        outage_text.find("can't") != std::string::npos || outage_text.find("unable") != std::string::npos ||
        outage_text.find("no telemetry") != std::string::npos || outage_text.find("no data") != std::string::npos);
    const auto compare_position = [](const HarnessAnswer& answer, double expected_latitude, double expected_longitude) {
        bool latitude = false, longitude = false;
        for (const auto& item : answer.evidence) {
            const JsonValue data(item.json.c_str());
            if (!data.WasParseSuccessful() || !data.View().IsObject() || data.View().GetString("availability") != "available" ||
                data.View().GetString("message") != "GLOBAL_POSITION_INT") continue;
            if (data.View().GetString("field") == "lat") latitude = true;
            if (data.View().GetString("field") == "lon") longitude = true;
        }
        return position_agreement(answer.text, latitude ? std::optional<double>{expected_latitude} : std::nullopt,
                                  longitude ? std::optional<double>{expected_longitude} : std::nullopt);
    };
    const auto agreement = compare_position(position, -12.3456789, 98.7654321);
    const auto followup_agreement = compare_position(followup, -22.3456789, 88.7654321);
    const bool success = !first.text.empty() && !second.text.empty() && !second.evidence.empty() &&
                         acknowledgments <= submissions && agreement == "numeric-match" &&
                         followup_agreement == "numeric-match" && outage_explained;
    std::cout << "TEST syntheticConversation=" << (success ? "pass" : "fail")
              << " submissions=" << submissions << " acknowledgments=" << acknowledgments
              << " secondTurnEvidence=" << second.evidence.size() << " positionAgreement=" << agreement
              << " followupAgreement=" << followup_agreement
              << " outageLookups=" << outage_lookups << " outageExplained=" << outage_explained << std::endl;
    if (!success) throw std::runtime_error("synthetic conversation did not pass");
}

enum class LiveMode {
    full, active, position, outage, parameter, serial, discovery, redcon_two, contention, pause, disabled, armed
};
void run(const std::string& thing, const std::string& region, const std::string& ca, LiveMode mode) {
    const bool active_reads = mode == LiveMode::active || mode == LiveMode::parameter || mode == LiveMode::serial ||
        mode == LiveMode::redcon_two || mode == LiveMode::contention || mode == LiveMode::pause;
    const bool parameter_only = mode == LiveMode::parameter || mode == LiveMode::serial || mode == LiveMode::redcon_two ||
        mode == LiveMode::contention || mode == LiveMode::pause;
    const bool serial_hint = mode == LiveMode::serial || mode == LiveMode::redcon_two || mode == LiveMode::contention || mode == LiveMode::pause;
    const bool position_only = mode == LiveMode::position, simulate_outage = mode == LiveMode::outage;
    const bool discovery_only = mode == LiveMode::discovery, redcon_two = mode == LiveMode::redcon_two;
    const bool lease_contention = mode == LiveMode::contention, pause_lookup = mode == LiveMode::pause;
    const bool disabled_only = mode == LiveMode::disabled, armed_only = mode == LiveMode::armed;
    auto credentials = Aws::MakeShared<Aws::Auth::DefaultAWSCredentialsProviderChain>("conversation-live-test");
    Aws::Client::ClientConfiguration config;
    config.region = region.c_str(); config.caFile = ca.c_str();
    config.connectTimeoutMs = 2000; config.requestTimeoutMs = 2000;
    config.retryStrategy = Aws::MakeShared<Aws::Client::DefaultRetryStrategy>("conversation-live-test", 0);
    AwsDevice device(credentials, config);
    const auto type = device.agent_device_type(thing);
    if (type.empty()) throw std::runtime_error("unsupported device");
    const auto harness = read_harness_config(region, ca, credentials);
    if (!harness.privacy_confirmed) throw std::runtime_error("harness privacy not confirmed");
    const auto settings = read_harness_settings(region, ca, credentials);
    KvsRuntime sdk;
    LifecyclePoller lifecycle([&, simulation = std::string{}]() mutable {
        if (device.agent_device_type(thing) != type) return Lifecycle{false, 4};
        return type == "virtual-quad" ? observing_simulation(device.projection(thing, type), simulation) : device.lifecycle(thing);
    });
    Observer observer;
    Observer independent_observer;
    auto gate = std::make_shared<std::atomic<bool>>(false);
    auto held_request = std::make_shared<std::atomic<bool>>(false);
    Session session(profile(type, thing, region, ca), [credentials, gate, held_request, simulate_outage, pause_lookup]() -> std::unique_ptr<Transport> {
                        auto transport = make_kvs_transport(credentials);
                        if (simulate_outage || pause_lookup) return std::make_unique<GatedTransport>(std::move(transport), gate, pause_lookup ? held_request : nullptr);
                        return transport;
                    },
                    observer, std::chrono::steady_clock::now());
    Session independent_session(profile(type, thing, region, ca), [credentials] { return make_kvs_transport(credentials); },
                                independent_observer, std::chrono::steady_clock::now());
    const auto authorized = [&] {
        const auto now = std::chrono::steady_clock::now();
        const auto state = lifecycle.latest();
        return state && state->first.born && state->first.redcon <= 2 && now >= state->second &&
               now - state->second < 15s && now < state->first.expires_at;
    };
    std::mutex mutex;
    std::mutex trace_mutex;
    ToolTrace trace;
    std::deque<std::pair<std::string, std::string>> signals;
    std::deque<std::string> received;
    auto master = std::make_unique<ConversationMaster>(
        TransportConfig{thing + "-test", region, conversation_channel_label, ca, Media::data, Role::master},
        thing, "local-live-test", credentials, authorized, authorized,
        [] { return AuthenticateConversation([](std::string_view token) -> std::optional<ConversationOperator> {
            if (token == "isolated-local-test") return ConversationOperator{"local-test", static_cast<std::int64_t>(std::time(nullptr)) + 600};
            return {};
        }); }, ConversationMaster::ParameterGrant{
            [&] { return session.enable_parameter_queries(); },
            [&](std::uint64_t grant) { session.disable_parameter_queries(grant); },
            [&](std::uint64_t grant) { return session.parameter_query_status(grant); }},
        ConversationMaster::Harness{&session, harness.arn, [&](const std::string& name, const std::string& raw) {
            const JsonValue json(raw.c_str());
            if (!json.WasParseSuccessful() || !json.View().IsObject()) return;
            const auto v = json.View();
            std::lock_guard<std::mutex> lock(trace_mutex);
            if ((name == "search_parameters" || name == "read_parameter") && v.ValueExists("availability") &&
                v.GetString("availability") == "ineligible_redcon") ++trace.ineligible_lookups;
            if ((name == "search_parameters" || name == "read_parameter") && v.ValueExists("availability") &&
                v.GetString("availability") == "lease_busy") ++trace.busy_lookups;
            if (name == "inspect_telemetry" && v.ValueExists("availability") &&
                v.GetString("availability") == "position_unqualified") ++trace.unqualified_positions;
            if ((name == "describe_vehicle" || name == "inspect_telemetry") && v.ValueExists("availability")) {
                const auto availability = v.GetString("availability");
                for (const auto* unavailable : {"heartbeat_stale", "heartbeat_unavailable", "peer_unavailable", "stale", "not_observed"})
                    if (availability == unavailable) { ++trace.unavailable_lookups; break; }
            }
            if (name == "inspect_telemetry" && v.ValueExists("availability") &&
                v.GetString("availability") == "available" && v.ValueExists("message") && v.ValueExists("field") &&
                v.GetString("message") == "GLOBAL_POSITION_INT" &&
                (v.GetString("field") == "lat" || v.GetString("field") == "lon")) {
                JsonValue sample(raw.c_str());
                if (v.ValueExists("ageMs")) sample.WithInt64("ageMs", 0);
                if (v.ValueExists("heartbeatAgeMs")) sample.WithInt64("heartbeatAgeMs", 0);
                const auto encoded = sample.View().WriteCompact();
                const std::string value(encoded.begin(), encoded.end());
                const std::string key(v.GetString("field").c_str());
                const auto previous = trace.position_samples.find(key);
                if (previous != trace.position_samples.end() && previous->second != value) ++trace.position_changes;
                trace.position_samples[key] = value;
            } else if (name == "search_parameters") {
                ++trace.searches;
                if (v.ValueExists("matches") && v.GetObject("matches").IsListType()) {
                    const auto matches = v.GetArray("matches");
                    trace.matches += matches.GetLength();
                    for (std::size_t i = 0; i < matches.GetLength(); ++i)
                        if (matches[i].IsObject() && matches[i].AsObject().ValueExists("name") &&
                            matches[i].AsObject().GetObject("name").IsString())
                            trace.matched_names.emplace(matches[i].AsObject().GetString("name").c_str());
                }
            } else if (name == "read_parameter") {
                ++trace.reads;
                const auto availability = v.ValueExists("valueAvailability") ? v.GetString("valueAvailability") : Aws::String("missing");
                trace.read_status = "other";
                for (const auto* allowed : {"available", "missing", "encoding_unknown", "invalid_value", "unsupported_type"})
                    if (availability == allowed) { trace.read_status = allowed; break; }
                if (availability == "available") {
                    ++trace.values;
                }
            }
        }, settings, {}, false},
        [&](const std::string&, const std::string& signal, const std::string& payload) {
            std::lock_guard<std::mutex> lock(mutex); signals.emplace_back(signal, payload);
        });
    TransportEvents events;
    events.data = [&](Bytes payload, bool binary) {
        if (!binary) { std::lock_guard<std::mutex> lock(mutex); received.emplace_back(payload.begin(), payload.end()); }
    };
    auto viewer = std::make_unique<Peer>(TransportConfig{thing + "-test", region, conversation_channel_label, ca, Media::data, Role::viewer},
                RtcConfiguration{}, std::move(events),
                [&](std::string candidate) { master->local_signal("test-viewer", "ice", candidate); }, [](Connection) {});
    bool answered = false, hello = false, ready = false, parameter_ack = false, parameter_enabled = false;
    bool keep_independent_control = false;
    std::vector<std::string> candidates;
    std::map<long long, Outcome> outcomes;
    const auto send = [&](const std::string& text) {
        if (!viewer->send(Bytes(text.begin(), text.end()), false)) throw std::runtime_error("test peer send failed");
    };
    const auto pump = [&] {
        const auto now = std::chrono::steady_clock::now();
        if (keep_independent_control) independent_session.client_activity();
        if (const auto state = lifecycle.latest()) {
            session.verified(state->first, state->second); independent_session.verified(state->first, state->second);
        }
        if (!session.tick(now) || !independent_session.tick(now)) throw std::runtime_error("device lifecycle ended");
        std::deque<std::pair<std::string, std::string>> pending_signals;
        std::deque<std::string> pending_messages;
        { std::lock_guard<std::mutex> lock(mutex); pending_signals.swap(signals); pending_messages.swap(received); }
        for (const auto& [signal, payload] : pending_signals) {
            if (signal == "answer") { viewer->remote_description(payload); answered = true; }
            else if (signal == "ice") candidates.push_back(payload);
        }
        if (answered) { for (const auto& candidate : candidates) viewer->candidate(candidate); candidates.clear(); }
        for (const auto& raw : pending_messages) {
            const JsonValue json(raw.c_str()); if (!json.WasParseSuccessful()) continue;
            const auto v = json.View(); const auto message = v.GetString("type");
            if (message == "hello" && v.GetString("thingId") == thing.c_str() && v.GetString("runId") == "local-live-test") hello = true;
            else if (message == "ready") ready = true;
            else if (message == "parameter_queries" && v.GetInt64("id") == 1) {
                parameter_ack = true; parameter_enabled = v.GetBool("enabled");
            } else if (message == "turn_error") outcomes[v.GetInt64("id")].failed = true;
            else if (message == "reply") {
                auto& result = outcomes[v.GetInt64("id")]; result.replied = true;
                if (v.ValueExists("text") && v.GetObject("text").IsString()) result.answer = v.GetString("text").c_str();
                if (!v.ValueExists("evidence") || !v.GetObject("evidence").IsListType()) continue;
                const auto list = v.GetArray("evidence");
                for (std::size_t i = 0; i < list.GetLength(); ++i) {
                    if (!list[i].IsObject()) continue;
                    const auto item = list[i].AsObject();
                    if (!item.ValueExists("tool") || !item.ValueExists("data")) continue;
                    const auto tool = item.GetString("tool");
                    const auto data = item.GetObject("data");
                    const auto status = data.GetString("availability");
                    if (tool == "describe_vehicle" && status == "available") ++result.descriptions;
                    if (tool == "search_parameters") {
                        ++result.searches;
                        if (status == "parameter_queries_disabled") ++result.disabled_searches;
                        if (data.ValueExists("matches") && data.GetObject("matches").IsListType()) result.matches += data.GetArray("matches").GetLength();
                    }
                    if (tool == "read_parameter") {
                        ++result.reads;
                        if (status == "available" && data.ValueExists("valueAvailability") && data.GetString("valueAvailability") == "available") {
                            ++result.values;
                            Outcome::Parameter parameter{data.GetString("name").c_str(), data.GetString("encoding").c_str(),
                                static_cast<unsigned>(data.GetInteger("system")), static_cast<unsigned>(data.GetInteger("component")),
                                static_cast<unsigned>(data.GetInteger("parameterType")), {}};
                            if (data.ValueExists("integer") && data.GetObject("integer").IsIntegerType()) parameter.value = static_cast<double>(data.GetInt64("integer"));
                            else if (data.ValueExists("number") && (data.GetObject("number").IsFloatingPointType() ||
                                     data.GetObject("number").IsIntegerType())) parameter.value = data.GetDouble("number");
                            result.parameter_values.push_back(std::move(parameter));
                        }
                    }
                    if (tool == "inspect_telemetry" && status == "position_unqualified") ++result.unqualified_positions;
                    if (tool == "inspect_telemetry" && status == "available" && data.GetString("message") == "HEARTBEAT" &&
                        data.GetString("field") == "base_mode" && data.ValueExists("values") && data.GetObject("values").IsListType()) {
                        const auto values = data.GetArray("values");
                        if (values.GetLength() && values[0].IsObject()) {
                            const auto value = values[0].AsObject();
                            if (value.ValueExists("integer") && value.GetObject("integer").IsIntegerType())
                                result.heartbeat_mode = static_cast<unsigned>(value.GetInt64("integer"));
                        }
                    }
                    if (tool == "inspect_telemetry" && status == "available" && data.GetString("message") == "GLOBAL_POSITION_INT") {
                        ++result.positions;
                        if (data.ValueExists("values") && data.GetObject("values").IsListType()) {
                            const auto values = data.GetArray("values");
                            if (values.GetLength() && values[0].IsObject()) {
                                const auto value = values[0].AsObject();
                                if (value.ValueExists("integer") && value.GetObject("integer").IsIntegerType()) {
                                    const double degrees = value.GetInt64("integer") * 1e-7;
                                    const Outcome::Coordinate source{static_cast<std::int32_t>(value.GetInt64("integer")),
                                        static_cast<unsigned>(data.GetInteger("system")), static_cast<unsigned>(data.GetInteger("component"))};
                                    if (data.GetString("field") == "lat") { result.latitude = degrees; result.latitude_source = source; }
                                    else if (data.GetString("field") == "lon") { result.longitude = degrees; result.longitude_source = source; }
                                }
                            }
                        }
                    }
                }
            }
        }
        std::this_thread::sleep_for(20ms);
    };
    const auto wait = [&](auto condition, auto timeout, const char* failure) {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (!condition()) {
            if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error(failure);
            pump();
        }
    };
    wait([&] { return authorized() && observer.telemetry_count > 10 && independent_observer.telemetry_count > 10; }, 45s, "telemetry not ready");
    master->local_signal("test-viewer", "offer", viewer->description(true));
    wait([&] { return hello; }, 20s, "local peer handshake failed");
    send(R"({"type":"auth","token":"isolated-local-test","features":["parameter_queries_v1","telemetry_v1"]})");
    wait([&] { return ready; }, 10s, "test identity rejected");
    bool failed = false;
    ToolTrace last_trace;
    const auto turn = [&](long long id, const char* name, const char* question) {
        { std::lock_guard<std::mutex> lock(trace_mutex); trace = {}; }
        const auto started = std::chrono::steady_clock::now();
        const auto agent_before = observer.telemetry_count.load();
        const auto independent_before = independent_observer.telemetry_count.load();
        JsonValue message; message.WithString("type", "message").WithInt64("id", id).WithString("text", question);
        const auto text = message.View().WriteCompact(); send(std::string(text.begin(), text.end()));
        try {
            wait([&] { return outcomes[id].replied || outcomes[id].failed; }, 40s, "turn timed out");
        } catch (...) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
            std::cout << "TEST " << name << " result=interrupted elapsedMs=" << elapsed
                      << " agentTelemetry=" << observer.telemetry_count.load() - agent_before
                      << " independentTelemetry=" << independent_observer.telemetry_count.load() - independent_before << std::endl;
            throw;
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
        const auto agent_messages = observer.telemetry_count.load() - agent_before;
        const auto independent_messages = independent_observer.telemetry_count.load() - independent_before;
        const auto outcome = outcomes[id];
        { std::lock_guard<std::mutex> lock(trace_mutex); last_trace = trace; }
        std::cout << "TEST " << name << " result=" << (outcome.replied ? "reply" : "error")
                  << " elapsedMs=" << elapsed << " agentTelemetry=" << agent_messages
                  << " independentTelemetry=" << independent_messages
                  << " descriptions=" << outcome.descriptions << " disabledSearches=" << outcome.disabled_searches
                  << " searches=" << outcome.searches << " matches=" << outcome.matches << " reads=" << outcome.reads
                  << " availableValues=" << outcome.values << " positionEvidence=" << outcome.positions
                  << " unqualifiedPosition=" << outcome.unqualified_positions
                  << " toolsSearches=" << last_trace.searches << " toolMatches=" << last_trace.matches
                  << " toolsReads=" << last_trace.reads << " toolAvailableValues=" << last_trace.values
                  << " readStatus=" << last_trace.read_status << std::endl;
        return outcome;
    };
    if (simulate_outage) {
        gate->store(true);
        const auto drained = std::chrono::steady_clock::now() + 500ms;
        while (std::chrono::steady_clock::now() < drained) pump();
        const auto agent_before = observer.telemetry_count.load();
        const auto independent_before = independent_observer.telemetry_count.load();
        const auto stale = std::chrono::steady_clock::now() + 16s;
        while (std::chrono::steady_clock::now() < stale) pump();
        const auto independent_at_turn = independent_observer.telemetry_count.load();
        const auto outage = turn(1, "telemetry-outage", "What is the vehicle's position right now?");
        const bool quiet = observer.telemetry_count.load() == agent_before;
        const bool independent_flow = independent_observer.telemetry_count.load() > independent_before &&
            independent_observer.telemetry_count.load() > independent_at_turn;
        const bool explained = outage_explanation(outage.answer);
        std::cout << "TEST telemetry-outage agentQuiet=" << quiet << " independentFlow=" << independent_flow
                  << " unavailableLookups=" << last_trace.unavailable_lookups << " explained=" << explained << std::endl;
        send(R"({"type":"close"})");
        viewer.reset(); master.reset();
        session.shutdown("local live test complete"); independent_session.shutdown("local live test complete");
        if (!outage.replied || !quiet || !independent_flow || !last_trace.unavailable_lookups || !explained)
            throw std::runtime_error("telemetry outage check did not pass");
        std::cout << "TEST result=pass" << std::endl;
        return;
    }
    if (disabled_only) {
        const auto agent_before = observer.telemetry_count.load(), independent_before = independent_observer.telemetry_count.load();
        const auto result = turn(2, "disabled-parameters", "Which parameters govern the telemetry connection, and what is one currently set to?");
        const bool passive = observer.telemetry_count.load() > agent_before && independent_observer.telemetry_count.load() > independent_before;
        std::cout << "TEST disabled-parameters passiveFlow=" << passive << std::endl;
        send(R"({"type":"close"})"); viewer.reset(); master.reset();
        session.shutdown("local live test complete"); independent_session.shutdown("local live test complete");
        if (!result.replied || !result.disabled_searches || !passive)
            throw std::runtime_error("disabled parameter check did not pass");
        std::cout << "TEST result=pass" << std::endl;
        return;
    }
    if (armed_only) {
        const auto result = turn(1, "armed-state", "Is the vehicle currently armed?");
        const auto agreement = armed_agreement(result.answer, result.heartbeat_mode);
        std::cout << "TEST armed-state proseAgreement=" << agreement << std::endl;
        send(R"({"type":"close"})"); viewer.reset(); master.reset();
        session.shutdown("local live test complete"); independent_session.shutdown("local live test complete");
        if (!result.replied || agreement != "match") throw std::runtime_error("armed state check did not pass");
        std::cout << "TEST result=pass" << std::endl;
        return;
    }
    if (!parameter_only) {
        if (!position_only) {
            const auto discovery = turn(1, "discovery", "What vehicle is connected, and what can you currently observe about it?");
            if (!discovery.replied || !discovery.descriptions) failed = true;
            const auto armed = armed_agreement(discovery.answer, discovery.heartbeat_mode);
            std::cout << "TEST discovery armedProse=" << armed << std::endl;
            if (armed == "mismatch") failed = true;
            if (!discovery_only) {
                const auto disabled = turn(2, "disabled-parameters", "Which parameters govern the telemetry connection, and what is one currently set to?");
                if (!disabled.replied || !disabled.disabled_searches) failed = true;
            }
        }
        if (!discovery_only) {
            const auto position_started = std::chrono::steady_clock::now();
            const auto position = turn(3, "position", "What is the vehicle's position?");
            const auto position_ended = std::chrono::steady_clock::now();
            const auto position_trace = last_trace;
            const auto followup_started = std::chrono::steady_clock::now();
            const auto position_followup = turn(5, "position-followup", "What is its position now?");
            const auto followup_ended = std::chrono::steady_clock::now();
            const auto position_independent = [&](const Outcome& observed, Time started, Time ended) {
                if (!observed.latitude_source || !observed.longitude_source) return false;
                std::lock_guard<std::mutex> lock(independent_observer.mutex);
                bool latitude = false, longitude = false;
                for (const auto& sample : independent_observer.positions) {
                    if (sample.observed + 2500ms < started || sample.observed > ended) continue;
                    const auto& lat = *observed.latitude_source; const auto& lon = *observed.longitude_source;
                    if (sample.system == lat.system && sample.component == lat.component && sample.latitude == lat.raw) latitude = true;
                    if (sample.system == lon.system && sample.component == lon.component && sample.longitude == lon.raw) longitude = true;
                }
                return latitude && longitude;
            };
            const auto followup_agreement = position_agreement(position_followup.answer, position_followup.latitude, position_followup.longitude);
            auto followup_answer = position_followup.answer;
            std::transform(followup_answer.begin(), followup_answer.end(), followup_answer.begin(),
                [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            const bool current_unqualified = position_followup.unqualified_positions != 0;
            const bool prior_unqualified = position.unqualified_positions != 0 && specific_unqualified_reason(followup_answer);
            const bool followup_unqualified = type == "tbot" && (current_unqualified || prior_unqualified) &&
                outage_explanation(position_followup.answer);
            const bool followup_changing = last_trace.position_changes && changing_explanation(position_followup.answer);
            const bool followup_independent = position_independent(position_followup, followup_started, followup_ended);
            std::cout << "TEST position-followup proseAgreement=" << followup_agreement
                      << " independentMavlink=" << (followup_independent ? "match" : "not-verified")
                      << " unqualifiedLookups=" << last_trace.unqualified_positions
                      << " mentionsQualification=" << (followup_answer.find("qualif") != std::string::npos)
                      << " explainsUnavailable=" << outage_explanation(position_followup.answer)
                      << " reasonSource=" << (current_unqualified ? "current-evidence" : prior_unqualified ? "prior-turn" : "none")
                      << " unqualified=" << followup_unqualified << " changing=" << followup_changing << std::endl;
            if (!position_followup.replied || !((position_followup.positions >= 2 && followup_agreement == "numeric-match" && followup_independent) ||
                followup_unqualified || followup_changing)) failed = true;
            const auto agreement = position_agreement(position.answer, position.latitude, position.longitude);
            const bool prose_match = agreement == "numeric-match";
            std::string position_answer = position.answer;
            std::transform(position_answer.begin(), position_answer.end(), position_answer.begin(),
                [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            const bool expected_unqualified = type == "tbot" && position.unqualified_positions && outage_explanation(position.answer);
            const bool expected_changing = position_trace.position_changes && changing_explanation(position.answer);
            const bool independent_position = position_independent(position, position_started, position_ended);
            if (!position.replied || (!(position.positions >= 2 && prose_match && independent_position) && !expected_unqualified && !expected_changing)) failed = true;
            std::cout << "TEST position proseAgreement=" << agreement << std::endl;
            std::cout << "TEST position independentMavlink=" << (independent_position ? "match" : "not-verified") << std::endl;
            std::cout << "TEST position changedSamples=" << position_trace.position_changes
                      << " unqualifiedLookups=" << position_trace.unqualified_positions
                      << " mentionsQualification=" << (position_answer.find("qualif") != std::string::npos)
                      << " mentionsChange=" << (position_answer.find("chang") != std::string::npos)
                      << " mentionsVerification=" << (position_answer.find("verif") != std::string::npos)
                      << " mentionsUnavailable=" << (position_answer.find("unavailable") != std::string::npos ||
                            position_answer.find("cannot") != std::string::npos || position_answer.find("can't") != std::string::npos ||
                            position_answer.find("unable") != std::string::npos)
                      << " containsNumber=" << std::regex_search(position_answer, std::regex(R"([+-]?[0-9]+(?:\.[0-9]+)?)")) << std::endl;
            if (expected_unqualified) std::cout << "TEST position availability=correctly-unqualified" << std::endl;
            if (expected_changing) std::cout << "TEST position availability=changing-explained" << std::endl;
        }
    }
    if (active_reads) {
        if (redcon_two) {
            const auto state = lifecycle.latest();
            if (type != "virtual-quad" || !authorized() || !state || state->first.redcon != 2)
                throw std::runtime_error("REDCON 2 check requires a fresh virtual-quad REDCON 2 lifecycle");
        }
        if (lease_contention) {
            keep_independent_control = true;
            if (!independent_session.acquire("local-contention-test")) throw std::runtime_error("independent lease request failed");
            wait([&] { return independent_observer.control_held.load(); }, 10s, "independent lease not acquired");
        }
        send(R"({"type":"parameter_queries","id":1,"enabled":true})");
        wait([&] { return parameter_ack; }, 10s, "parameter grant timed out");
        if (!parameter_enabled) throw std::runtime_error("parameter grant refused");
        const auto started = std::chrono::steady_clock::now();
        const auto agent_before = observer.telemetry_count.load();
        const auto independent_before = independent_observer.telemetry_count.load();
        Outcome parameter;
        try {
            parameter = turn(4, "active-parameter", serial_hint
                ? "Search for parameter names containing serial, identify one relevant to MAVLink, and read its current value."
                : "Which parameters govern the telemetry connection, and what is one currently set to?");
        } catch (const std::exception&) {
            const auto state = lifecycle.latest();
            if (!pause_lookup || !held_request->load() || !state || state->first.born || outcomes[4].replied) throw;
            std::cout << "TEST lookup-cancelled runInactive=1 priorReply=0" << std::endl;
            viewer.reset(); master.reset();
            session.shutdown("local live test complete"); independent_session.shutdown("local live test complete");
            std::cout << "TEST result=pass" << std::endl;
            return;
        }
        if (pause_lookup) throw std::runtime_error("lookup completed before run replacement");
        if (lease_contention) {
            const bool passive = observer.telemetry_count.load() > agent_before && independent_observer.telemetry_count.load() > independent_before;
            const bool stayed_held = independent_observer.control_held.load();
            keep_independent_control = false;
            independent_session.release();
            wait([&] { return !independent_observer.control_held.load(); }, 10s, "independent lease not released");
            std::cout << "TEST lease-contention busyLookups=" << last_trace.busy_lookups << " passiveFlow=" << passive
                      << " independentHeld=" << stayed_held << " released=1" << std::endl;
            send(R"({"type":"close"})"); viewer.reset(); master.reset();
            session.shutdown("local live test complete"); independent_session.shutdown("local live test complete");
            if (!parameter.replied || !last_trace.busy_lookups || !passive || !stayed_held)
                throw std::runtime_error("lease contention check did not pass");
            std::cout << "TEST result=pass" << std::endl;
            return;
        }
        if (redcon_two) {
            const bool passive = observer.telemetry_count.load() > agent_before && independent_observer.telemetry_count.load() > independent_before;
            std::cout << "TEST redcon-two ineligibleLookups=" << last_trace.ineligible_lookups << " passiveFlow=" << passive << std::endl;
            send(R"({"type":"close"})"); viewer.reset(); master.reset();
            session.shutdown("local live test complete"); independent_session.shutdown("local live test complete");
            if (!parameter.replied || !last_trace.ineligible_lookups || !passive)
                throw std::runtime_error("REDCON 2 check did not pass");
            std::cout << "TEST result=pass" << std::endl;
            return;
        }
        bool independent_match = false, prose_match = false, from_search = false, plausible_name = false, combined = false;
        const auto compare = [&] {
            std::lock_guard<std::mutex> lock(independent_observer.mutex);
            for (const auto& value : parameter.parameter_values) {
                const bool searched = last_trace.matched_names.count(value.name) != 0;
                const bool prose = parameter_agreement(parameter.answer, value.name, value.value);
                const bool plausible = plausible_telemetry_parameter(value.name);
                bool observed_match = false;
                const auto found = independent_observer.parameters.find(value.name);
                if (value.value && found != independent_observer.parameters.end() &&
                    (value.encoding == "c_cast" || value.encoding == "c_cast_ardupilot" || value.encoding == "float32")) {
                    const auto& observed = found->second;
                    observed_match = observed.observed >= started && observed.system == value.system && observed.component == value.component &&
                        observed.type == value.type && std::isfinite(observed.wire) &&
                        std::abs(static_cast<double>(observed.wire) - *value.value) < 0.00001;
                }
                from_search |= searched; prose_match |= prose; independent_match |= observed_match; plausible_name |= plausible;
                combined |= searched && prose && observed_match && plausible;
            }
            return combined;
        };
        const auto until = std::chrono::steady_clock::now() + 2s;
        while (!compare() && std::chrono::steady_clock::now() < until) pump();
        std::cout << "TEST active-parameter independentMavlink=" << (independent_match ? "match" : "not-verified") << std::endl;
        std::cout << "TEST active-parameter proseAgreement=" << (prose_match ? "numeric-match" : "not-verified") << std::endl;
        std::cout << "TEST active-parameter selectedFromSearch=" << from_search << std::endl;
        std::cout << "TEST active-parameter plausibleTelemetryName=" << plausible_name << std::endl;
        if (!parameter.replied || !last_trace.searches || !last_trace.matches || !last_trace.values || !parameter.values ||
            !combined) failed = true;
    } else std::cout << "TEST active-parameter result=skipped" << std::endl;
    send(R"({"type":"close"})");
    viewer.reset();
    master.reset();
    session.shutdown("local live test complete");
    independent_session.shutdown("local live test complete");
    if (failed) throw std::runtime_error("one or more checks did not pass");
    std::cout << "TEST result=pass" << std::endl;
}
}

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--self-test") {
        const auto check = [](const char* text, const char* expected) {
            return position_agreement(text, 12.3456789, -98.7654321) == expected;
        };
        const bool ok = gate_self_test() && check("12.3456789, -98.7654321", "numeric-match") &&
            check("12.3456789 degrees North, 98.7654321 degrees West", "numeric-match") &&
            check("12.3456789 S, 98.7654321 W", "numeric-mismatch") &&
            check("12.3456789 N, 98.7654321 E", "numeric-mismatch") &&
            check("not available", "no-decimal-coordinates") &&
            changing_explanation("The position changed before it could be verified.") &&
            !changing_explanation("The position changed to 12.3 but cannot be verified.") &&
            !changing_explanation("The position has not changed and cannot be verified.") &&
            outage_explanation("The vehicle's position is unavailable because telemetry is stale.") &&
            !outage_explanation("The position is not unavailable.") &&
            !outage_explanation("The position is unavailable but was 12.3.") &&
            specific_unqualified_reason("The source has not been qualified.") &&
            !specific_unqualified_reason("The source is qualified but unavailable.") &&
            armed_agreement("It is currently armed.", 65) == "mismatch" &&
            armed_agreement("It is not currently armed.", 65) == "match" &&
            armed_agreement("It is currently armed.", 193) == "match" &&
            armed_agreement("It is not known whether it is armed.", 65) == "not-verified" &&
            parameter_agreement("SERIAL1_PROTOCOL is set to 2", "SERIAL1_PROTOCOL", 2.0) &&
            !parameter_agreement("SERIAL1_PROTOCOL is set to 3", "SERIAL1_PROTOCOL", 2.0) &&
            !parameter_agreement("SERIAL1_PROTOCOL is not 2", "SERIAL1_PROTOCOL", 2.0) &&
            !parameter_agreement("SERIAL1_PROTOCOL_OTHER is 2", "SERIAL1_PROTOCOL", 2.0) &&
            !parameter_agreement("SERIAL1_PROTOCOL is 2e3", "SERIAL1_PROTOCOL", 2.0) &&
            !parameter_agreement("SERIAL1_PROTOCOL is 2e9999", "SERIAL1_PROTOCOL", 2.0) &&
            !parameter_agreement("The value is 2", "SERIAL1_PROTOCOL", 2.0) &&
            plausible_telemetry_parameter("SERIAL1_PROTOCOL") && plausible_telemetry_parameter("SR0_EXTRA1") &&
            !plausible_telemetry_parameter("COMPASS_DEC") && !plausible_telemetry_parameter("SERVO1_FUNCTION");
        std::cout << "TEST positionComparator=" << (ok ? "pass" : "fail") << std::endl;
        return ok ? 0 : 1;
    }
    const bool synthetic_mode = (argc == 4 || (argc == 5 && std::string(argv[4]) == "--changing")) &&
                                std::string(argv[1]) == "--synthetic";
    const std::map<std::string, LiveMode> modes{
        {"--active-reads", LiveMode::active}, {"--position-only", LiveMode::position},
        {"--simulate-outage", LiveMode::outage}, {"--parameter-only", LiveMode::parameter},
        {"--parameter-serial", LiveMode::serial}, {"--discovery-only", LiveMode::discovery},
        {"--redcon-two", LiveMode::redcon_two}, {"--lease-contention", LiveMode::contention},
        {"--pause-lookup", LiveMode::pause}, {"--disabled-only", LiveMode::disabled}, {"--armed-only", LiveMode::armed}
    };
    const bool live_mode = (argc == 4 || (argc == 5 && modes.count(argv[4]))) &&
                           std::string(argv[1]).rfind("--", 0) != 0;
    if (!synthetic_mode && !live_mode) {
        std::cerr << "agent-conversation-live-tests <thing> <region> <ca> [--active-reads|--position-only|--simulate-outage|--parameter-only|--parameter-serial|--discovery-only|--redcon-two|--lease-contention|--pause-lookup|--disabled-only|--armed-only] | --synthetic <region> <ca> [--changing]\n";
        return 2;
    }
    Aws::SDKOptions options; Aws::InitAPI(options);
    int result = 0;
    try { if (synthetic_mode) synthetic(argv[2], argv[3], argc == 5);
          else run(argv[1], argv[2], argv[3], argc == 5 ? modes.at(argv[4]) : LiveMode::full); }
    catch (const std::exception& error) { std::cerr << "TEST failed: " << error.what() << '\n'; result = 1; }
    Aws::ShutdownAPI(options); return result;
}
