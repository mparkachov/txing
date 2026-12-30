#include "agent/microvm.hpp"
#include "agent/live_session.hpp"
#include <aws/core/Aws.h>
#include <aws/core/utils/json/JsonSerializer.h>
#include <csignal>
#include <iostream>
#include <stdexcept>

using namespace txing::agent;
using namespace std::chrono_literals;
namespace {
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
const std::string run = R"({"microvmId":"mvm-test-1","runHookPayload":"{\"thingId\":\"tbot-test\",\"region\":\"eu-central-1\"}"})";
Bytes frame() { return {0xfd, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0, 0}; }
volatile std::sig_atomic_t interrupted = 0;
void interrupt(int) { interrupted = 1; }
struct ActivityActions : Actions {
    unsigned activities = 0, releases = 0, acquisitions = 0, sends = 0;
    bool acquire(std::string) override { ++acquisitions; return true; }
    bool send(Bytes) override { ++sends; return false; }
    void release() override { ++releases; }
    void client_activity() override { ++activities; }
};
void tests() {
    std::atomic<unsigned> starts{0}, prepares{0};
    MicrovmApplication app([&](const MicrovmRun& selected, MicrovmApplication& host) {
        require(selected.id == "mvm-test-1", "restored identity missing");
        ++starts;
        while (!host.stopping()) std::this_thread::sleep_for(1ms);
    }, [&] { ++prepares; });
    require(app.hook("/ready", "").status == 200 && app.hook("/validate", "").status == 200 && starts == 0 && prepares == 0,
            "build hooks initialized a runtime");
    require(!app.attach(), "attached before restoration");
    require(app.hook("/run", "{}").status == 400 && app.hook("/run", std::string(16385, 'x')).status == 413,
            "invalid/oversized hook accepted");
    require(app.hook("/run", R"({"microvmId" "mvm-test-1","runHookPayload":"{}"})").status == 400 &&
            app.hook("/run", run + "{}").status == 400, "malformed separators/trailing JSON accepted");
    require(app.hook("/run", R"({"microvmId":"mvm-test-1","runHookPayload":"{\"thingId\":\"tbot-test\",\"region\":\"us-east-1\"}"})").status == 400,
            "wrong region accepted");
    require(app.hook("/run", run).status == 200 && app.hook("/run", run).status == 200,
            "valid/idempotent run rejected");
    require(app.hook("/ready", "").status == 409 && app.hook("/resume", "").status == 409,
            "runtime was eligible for image snapshot/resumption");
    require(app.attach() && !app.attach(), "manual attachment exclusivity missing");
    app.connection(Stream::video, Connection::failed, "private-secret and remote address");
    require(app.status().find("private-secret") == std::string::npos, "runtime status exposed untrusted connection text");
    ActivityActions actions;
    app.actions(&actions);
    app.message(Bytes{'{','"','t','y','p','e','"',':','"','p','i','n','g','"','}'}, false);
    require(actions.activities == 0, "transport ping extended manual client activity");
    app.outgoing();
    const std::string activity = R"({"type":"activity"})";
    app.message(Bytes(activity.begin(), activity.end()), false);
    require(actions.activities == 1, "explicit client activity was not forwarded");
    app.outgoing();
    const std::string acquire = R"({"type":"acquire","actor":"QGroundControl"})";
    app.message(Bytes(acquire.begin(), acquire.end()), false); app.outgoing();
    app.control(false, "stale_epoch"); app.outgoing();
    app.message(Bytes(acquire.begin(), acquire.end()), false); app.outgoing();
    require(actions.acquisitions == 1, "attachment automatically reacquired after control loss");
    app.message(frame(), true);
    auto response = app.outgoing();
    require(response && !response->binary && std::string(response->bytes.begin(), response->bytes.end()).find("false") != std::string::npos,
            "unauthorized action accepted");
    for (unsigned index = 0; index < 1000; ++index) app.telemetry(frame());
    require(app.status().find("attachmentDrops") != std::string::npos, "missing bounded queue diagnostics");
    unsigned queued = 0;
    while (app.outgoing()) ++queued;
    require(queued == 128, "attachment queue unbounded");
    app.detach(); require(actions.releases == 1, "detaching did not release control");
    ActivityActions read_only;
    app.actions(&read_only, false);
    require(app.attach(), "read-only attachment denied");
    app.message(Bytes(acquire.begin(), acquire.end()), false);
    response = app.outgoing();
    require(response && std::string(response->bytes.begin(), response->bytes.end()).find("false") != std::string::npos,
            "read-only attachment queued lease acquisition");
    app.message(frame(), true);
    response = app.outgoing();
    require(response && std::string(response->bytes.begin(), response->bytes.end()).find("false") != std::string::npos,
            "read-only attachment queued MAVLink");
    app.message(Bytes(activity.begin(), activity.end()), false);
    app.detach();
    require(read_only.acquisitions == 0 && read_only.sends == 0 && read_only.activities == 0 && read_only.releases == 0,
            "read-only attachment reached control actions");
    app.actions(nullptr); app.telemetry(frame());
    require(!app.outgoing(), "unattached observations retained");
    require(app.hook("/terminate", "").status == 200 && starts == 1 && prepares == 1, "termination/idempotent start failed");
    require(app.hook("/run", run).status == 409, "stopped run restarted");

    std::string cloud_run = R"({"microvmId":"mvm-test-2","runHookPayload":"{\"thingId\":\"tbot-test\",\"region\":\"eu-central-1\",\"runId\":\"run-1\",\"activationId\":\"act-1\",\"deadline\":\"1900000000\"}"})";
    const auto wall_now = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    cloud_run.replace(cloud_run.find("1900000000"), 10, std::to_string(wall_now + 60));
    const std::string expired_run = R"({"microvmId":"mvm-test-2","runHookPayload":"{\"thingId\":\"tbot-test\",\"region\":\"eu-central-1\",\"runId\":\"run-1\",\"activationId\":\"act-1\",\"deadline\":\"1\"}"})";
    std::atomic<unsigned> expired_starts{0}, expired_prepares{0};
    MicrovmApplication expired([&](const MicrovmRun&, MicrovmApplication&) { ++expired_starts; },
                               [&] { ++expired_prepares; }, true);
    require(expired.hook("/run", expired_run).status == 409 && expired_starts == 0 && expired_prepares == 0 &&
            expired.hook("/ready", "").status == 200,
            "expired cloud run initialized a runtime or succeeded at the run hook");
    std::string too_long = cloud_run;
    const auto allowed_deadline = std::to_string(wall_now + 60);
    too_long.replace(too_long.find(allowed_deadline), allowed_deadline.size(), std::to_string(wall_now + 6000));
    require(expired.hook("/run", too_long).status == 400 && expired_starts == 0 && expired_prepares == 0,
            "cloud run accepted a deadline beyond the maximum activation budget");
    std::string boundary_run = cloud_run;
    const auto future_deadline = std::to_string(wall_now + 60);
    boundary_run.replace(boundary_run.find(future_deadline), future_deadline.size(), std::to_string(wall_now + 2));
    std::atomic<unsigned> boundary_starts{0}, boundary_prepares{0};
    MicrovmApplication boundary([&](const MicrovmRun&, MicrovmApplication&) { ++boundary_starts; }, [&] {
        ++boundary_prepares;
        while (std::chrono::duration_cast<std::chrono::seconds>(
                   std::chrono::system_clock::now().time_since_epoch()).count() < wall_now + 2)
            std::this_thread::sleep_for(10ms);
    }, true);
    require(boundary.hook("/run", boundary_run).status == 409 && boundary_starts == 0 && boundary_prepares == 1,
            "deadline crossed during preparation but the hook started a runtime");
    MicrovmApplication cloud([](const MicrovmRun&, MicrovmApplication& host) {
        while (!host.stopping()) std::this_thread::sleep_for(1ms);
    }, {}, true);
    require(cloud.hook("/run", run).status == 400, "cloud host accepted probe identity");
    require(cloud.hook("/run", cloud_run).status == 200 && !cloud.attach(),
            "cloud host attached before assignment verification");
    ActivityActions cloud_actions;
    cloud.actions(&cloud_actions);
    cloud.authorized(true, std::chrono::steady_clock::now());
    require(cloud.attach(), "verified cloud assignment did not admit attachment");
    require(cloud.status().find("\"assignmentVerified\":true") != std::string::npos &&
            cloud.status().find("\"assignmentAgeMs\":") != std::string::npos,
            "fresh assignment omitted status evidence");
    cloud.authorized(true, std::chrono::steady_clock::now() - 16s);
    require(!cloud.attached() && cloud.status().find("\"assignmentVerified\":false") != std::string::npos,
            "stalled worker retained fresh assignment authority");
    cloud.message(Bytes{'x'}, false);
    require(cloud_actions.releases == 1 && !cloud.attach(), "stale assignment did not release and fence control");
    cloud.authorized(true, std::chrono::steady_clock::now());
    require(cloud.attach(), "fresh assignment could not reattach");
    cloud.authorized(false);
    require(!cloud.attached() && cloud_actions.releases == 2 && !cloud.attach(),
            "assignment loss did not release and fence attachment");
    cloud.actions(nullptr);
    cloud.stop();

    auto observer_run = cloud_run;
    observer_run.insert(observer_run.find(R"(\"thingId\")"), R"(\"deviceType\":\"virtual-quad\",)");
    std::atomic<bool> observer_profile{false};
    MicrovmApplication observer([&](const MicrovmRun& run, MicrovmApplication& host) {
        observer_profile = run.simulation_bound;
        while (!host.stopping()) std::this_thread::sleep_for(1ms);
    }, {}, true);
    require(observer.hook("/run", observer_run).status == 200 && observer.hook("/run", cloud_run).status == 409,
            "cloud run hook lost or changed the pinned device profile");
    observer.stop();
    require(observer_profile, "runtime did not receive the pinned observer profile");

    auto hosted_run = observer_run;
    hosted_run.replace(hosted_run.find("tbot-test"), std::string("tbot-test").size(), "virtual-quad-test");
    auto invalid_hosted_run = cloud_run;
    invalid_hosted_run.insert(invalid_hosted_run.find(R"(\"thingId\")"), R"(\"conversationProvider\":\"other\",)");
    MicrovmApplication hosted([](const MicrovmRun&, MicrovmApplication& host) {
        while (!host.stopping()) std::this_thread::sleep_for(1ms);
    }, {}, true);
    require(hosted.hook("/run", invalid_hosted_run).status == 400 && hosted.hook("/run", cloud_run).status == 200 &&
            hosted.hook("/run", cloud_run).status == 200 && hosted.hook("/run", observer_run).status == 409,
            "assignment accepted a provider override or changed device profile");
    require(hosted.install_live_grant("{}").status == 409, "TBot did not wait for assignment proof");
    hosted.stop();
    auto isolated_run = hosted_run;
    MicrovmApplication isolated([](const MicrovmRun&, MicrovmApplication& host) {
        while (!host.stopping()) std::this_thread::sleep_for(1ms);
    }, {}, true);
    require(isolated.hook("/run", isolated_run).status == 200, "isolated run rejected");
    isolated.mcp_control(true, "");
    isolated.mcp_control(false, "MCP turn completed");
    require(isolated.status().find("observing") != std::string::npos &&
            isolated.status().find("control operation failed") == std::string::npos,
            "completed disarmed MCP turn reported control loss");
    isolated.control(false, "stale_epoch");
    require(isolated.status().find("stale_epoch") != std::string::npos, "real lease loss was hidden");
    const std::string host = "https://fixture.lambda-microvm.eu-central-1.on.aws";
    const auto grant = [&](const std::string& binding, std::int64_t seconds) {
        return "{\"binding\":\"" + binding + "\",\"endpoint\":\"" + host +
            "\",\"openaiApiKey\":\"sk-example-key\",\"token\":\"synthetic-secret\",\"expiresAt\":\"" + std::to_string(wall_now + seconds) + "\"}";
    };
    // The controller grants access through the run deadline, even when the AWS token lasts longer.
    const auto valid = grant("run-1.nonce", 60);
    isolated.mcp_endpoint(host);
    isolated.mcp_binding("run-1.nonce");
    require(isolated.install_live_grant(valid).status == 409, "unverified assignment accepted qualification");
    isolated.authorized(true, std::chrono::steady_clock::now());
    auto wrong_endpoint = valid;
    wrong_endpoint.replace(wrong_endpoint.find("fixture"), 7, "another");
    require(isolated.install_live_grant(wrong_endpoint).status == 409 &&
            isolated.install_live_grant(grant("other.nonce", 40)).status == 409 &&
            isolated.install_live_grant(grant("run-1.nonce", -1)).status == 409 &&
            isolated.install_live_grant(grant("run-1.nonce", 61)).status == 409 &&
            isolated.install_live_grant(valid + "{}").status == 400 && !isolated.qualified_mcp(),
            "invalid qualification enabled Live");
    require(isolated.install_live_grant(valid).status == 200, "run deadline rejected as the MCP grant deadline");
    require(isolated.status(true).find("sk-example-key") == std::string::npos &&
            isolated.take_live_key() == "sk-example-key" && isolated.take_live_key().empty(),
            "device API key was exposed or retained after delivery");
    const auto accepted = isolated.qualified_mcp();
    require(accepted && accepted->expires_at == wall_now + 60 && isolated.install_live_grant(valid).status == 409,
            "qualification must be single-use and bound to the run deadline");
    require(isolated.status().find("nonce") == std::string::npos &&
            isolated.status(true).find("synthetic-secret") == std::string::npos &&
            isolated.status(true).find("run-1.nonce") != std::string::npos, "unsafe qualification diagnostics");
    for (const int redcon : {2, 1, 2, 1}) {
        const auto now = std::chrono::steady_clock::now();
        const auto state = std::make_pair(Lifecycle{true, redcon, now + 30s, "activation"}, now);
        const bool eligible = live_session_activation(state, now) == "activation";
        isolated.authorized(eligible, now);
        require(isolated.mcp_binding(eligible ? "run-1.nonce" : "") && isolated.qualified_mcp() == accepted &&
                isolated.install_live_grant(valid).status == 409, "camera transition replaced or reopened qualification");
    }
    LiveChatStatus chat;
    chat.sampled = std::chrono::steady_clock::now();
    chat.session = chat.sideband = chat.mcp = true;
    isolated.chat_status(LiveBackend::astra, chat, true);
    require(isolated.status().find("\"available\":false") != std::string::npos, "grant alone advertised readiness");
    chat.verified_at = 1;
    isolated.chat_status(LiveBackend::astra, chat, true);
    require(isolated.status().find("\"available\":true") != std::string::npos &&
            isolated.status().find("\"videoConnected\":false") != std::string::npos, "missing REDCON 2 proof");
    chat.video = "ready";
    isolated.chat_status(LiveBackend::astra, chat, true);
    require(isolated.status().find("\"videoConnected\":true") != std::string::npos, "receiver evidence missing");
    chat.sampled -= 2s;
    isolated.chat_status(LiveBackend::astra, chat, true);
    require(isolated.status().find("\"available\":false") != std::string::npos &&
            isolated.status().find("\"videoConnected\":false") != std::string::npos, "stale receiver evidence retained");
    isolated.mcp_binding("run-1.next");
    require(!isolated.qualified_mcp() && isolated.install_live_grant(valid).status == 409 &&
            isolated.install_live_grant(grant("run-1.next", 40)).status == 200, "stale listener qualification reused");
    isolated.authorized(false);
    require(!isolated.qualified_mcp(), "lost assignment retained MCP access");
    isolated.stop();

    require(isolated.status().find("credentials") == std::string::npos &&
            isolated.status().find("uptimeMs") == std::string::npos, "debug details escaped into runtime status");
    for (const std::string detail : {"private-secret: KVS status 0xdeadbeef", "iot:DescribeThing: private-secret HTTP 403"}) {
        MicrovmApplication failed([detail](const MicrovmRun&, MicrovmApplication&) { throw std::runtime_error(detail); });
        require(failed.hook("/run", run).status == 200, "failure fixture did not start");
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (failed.status().find("\"phase\":\"stopped\"") == std::string::npos) {
            require(std::chrono::steady_clock::now() < deadline, "failure fixture did not finish");
            std::this_thread::sleep_for(1ms);
        }
        require(failed.status().find("private-secret") == std::string::npos, "runtime exception exposed secret material");
    }
    std::cout << "PASS MicroVM restoration, hooks, attachment bounds and secret redaction\n";
}
}
int main(int argc, char** argv) {
    Aws::SDKOptions options; Aws::InitAPI(options);
    int result = 0;
    try {
        if (argc == 4 && (std::string(argv[1]) == "--serve" || std::string(argv[1]) == "--serve-cloud")) {
            std::signal(SIGINT, interrupt); std::signal(SIGTERM, interrupt);
            // Explicit test fixture only: never compiled into txing-agent.
            MicrovmApplication app([](const MicrovmRun&, MicrovmApplication& host) {
                while (!host.stopping()) {
                    host.telemetry(frame());
                    host.video({Bytes{1, 2, 3}, "h264", 42, std::chrono::system_clock::now()});
                    std::this_thread::sleep_for(20ms);
                }
            }, {}, std::string(argv[1]) == "--serve-cloud");
            result = serve_microvm(app, std::stoul(argv[2]), std::stoul(argv[3]), [] { return interrupted != 0; });
        } else tests();
    } catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << '\n'; result = 1; }
    Aws::ShutdownAPI(options); return result;
}
