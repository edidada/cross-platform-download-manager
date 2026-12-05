#include "engine/engine.hpp"
#include "rpc/client.hpp"
#include "rpc/server.hpp"
#include "test_framework.hpp"
#include "test_http_server.hpp"

#include "common/sha256.hpp"

#include <chrono>
#include <filesystem>
#include <thread>

using namespace cpdm;
using namespace std::chrono;
using cpdm::test::TestHttpServer;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        auto base = std::filesystem::temp_directory_path();
        path = base / ("cpdm-rpc-test-" + std::to_string(
                                             steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

} // namespace

TEST(rpc_round_trip_and_authentication) {
    auto payload = std::vector<char>(256u * 1024u, 'x');
    TestHttpServer http_server({payload, true, false, true, 0, 0});
    auto http_started = http_server.start();
    CHECK(http_started.ok());

    TempDir dir;
    EngineOptions options;
    options.data_dir = dir.path / "data";
    options.default_output_dir = dir.path / "downloads";
    options.checkpoint_interval_ms = 100;
    Engine engine(options);
    RpcServer rpc(engine, "127.0.0.1", 0, "secret-token");
    auto started = rpc.start();
    CHECK(started.ok());
    std::string url = "http://127.0.0.1:" + std::to_string(started.value()) + "/jsonrpc";

    auto stats = rpc_call(url, "secret-token", "cpdm.getGlobalStats", nlohmann::json::object());
    CHECK(stats.ok());
    CHECK(stats.value().contains("tasks"));

    auto unauthorized =
        rpc_call(url, "wrong-token", "cpdm.getGlobalStats", nlohmann::json::object());
    CHECK(!unauthorized.ok());

    nlohmann::json json_options;
    json_options["filename"] = "rpc.bin";
    json_options["maxSegments"] = 2;
    json_options["overwrite"] = true;
    nlohmann::json params;
    params["url"] = http_server.url();
    params["options"] = json_options;
    auto added = rpc_call(url, "secret-token", "cpdm.add", params);
    CHECK(added.ok());
    CHECK(added.value().contains("taskId"));
    std::string id = added.value()["taskId"].get<std::string>();

    nlohmann::json status_params;
    status_params["taskId"] = id;
    auto deadline = steady_clock::now() + seconds(30);
    bool completed = false;
    while (steady_clock::now() < deadline) {
        auto status =
            rpc_call(url, "secret-token", "cpdm.getStatus", status_params);
        CHECK(status.ok());
        const auto &state = status.value()["state"].get_ref<const std::string &>();
        if (state == "COMPLETED") {
            completed = true;
            break;
        }
        if (state == "FAILED") {
            break;
        }
        std::this_thread::sleep_for(milliseconds(50));
    }
    CHECK(completed);

    auto list = rpc_call(url, "secret-token", "cpdm.list", nlohmann::json::object());
    CHECK(list.ok());
    CHECK(list.value().contains("items"));
    CHECK_EQ(list.value()["items"].size(), size_t(1));

    auto removed = rpc_call(url, "secret-token", "cpdm.remove",
                            nlohmann::json{{"taskId", id}, {"deleteFiles", true}});
    CHECK(removed.ok());

    rpc.stop();
    engine.shutdown();
}
