#include "agent/microvm.hpp"
#include "agent/harness_provider.hpp"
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
struct MutableCredentials : Aws::Auth::AWSCredentialsProvider {
    Aws::Auth::AWSCredentials value;
    Aws::Auth::AWSCredentials GetAWSCredentials() override { return value; }
};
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

    const std::string synthetic_run = R"({"microvmId":"mvm-test-3","runHookPayload":"{\"mode\":\"harness-synthetic\",\"region\":\"eu-central-1\"}"})";
    std::atomic<bool> synthetic_started{false};
    MicrovmApplication synthetic([&](const MicrovmRun& selected, MicrovmApplication& host) {
        synthetic_started = selected.harness_synthetic && selected.thing == "synthetic";
        while (!host.stopping()) std::this_thread::sleep_for(1ms);
    });
    require(synthetic.hook("/run", synthetic_run).status == 200, "synthetic probe run rejected");
    const auto synthetic_deadline = std::chrono::steady_clock::now() + 2s;
    while (!synthetic_started && std::chrono::steady_clock::now() < synthetic_deadline) std::this_thread::sleep_for(1ms);
    require(synthetic_started, "synthetic mode did not reach restored runner");
    synthetic.stop();
    SyntheticDiagnostic diagnostic{SyntheticPhase::initial_request, 403};
    require(synthetic_failure_reason(diagnostic) == "synthetic failure: initial_request HTTP 403", "synthetic stage and HTTP status omitted");
    diagnostic.http_status = 9999;
    require(synthetic_failure_reason(diagnostic) == "synthetic failure: initial_request", "invalid HTTP status exposed");
    MicrovmApplication synthetic_failed([&](const MicrovmRun&, MicrovmApplication& host) {
        host.stopped(synthetic_failure_reason({SyntheticPhase::continuation_event, 0}));
    });
    require(synthetic_failed.hook("/run", synthetic_run).status == 200, "synthetic failure probe rejected");
    const auto failure_deadline = std::chrono::steady_clock::now() + 2s;
    while (synthetic_failed.status().find("synthetic failure:") == std::string::npos &&
           std::chrono::steady_clock::now() < failure_deadline) std::this_thread::sleep_for(1ms);
    require(synthetic_failed.status().find("synthetic failure: continuation_event") != std::string::npos,
            "safe synthetic failure stage absent from status");
    MicrovmApplication synthetic_cloud([](const MicrovmRun&, MicrovmApplication&) {}, {}, true);
    require(synthetic_cloud.hook("/run", synthetic_run).status == 400, "production host accepted probe-only synthetic mode");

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

    auto source = Aws::MakeShared<MutableCredentials>("credential-test");
    AuditedCredentials credentials(source);
    const auto expiry = Aws::Utils::DateTime::Now() + 60s;
    source->value = {"private-key-one", "private-secret-one", "private-token-one", expiry};
    credentials.GetAWSCredentials(); credentials.GetAWSCredentials();
    require(credentials.status().find("\"generations\":1") != std::string::npos, "stable tuple counted as rotation");
    source->value = {"private-key-two", "private-secret-two", "private-token-two", expiry};
    credentials.GetAWSCredentials();
    const auto audit = credentials.status();
    require(audit.find("\"generations\":2") != std::string::npos && audit.find("private-") == std::string::npos &&
            audit.find("\"finiteExpiration\":true") != std::string::npos, "rotation/secret-free diagnostics failed");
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
    std::cout << "PASS MicroVM restoration, hooks, attachment bounds and credential audit\n";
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
