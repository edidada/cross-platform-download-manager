#include "common/log.hpp"
#include "common/time.hpp"
#include "engine/engine.hpp"
#include "rpc/client.hpp"
#include "rpc/server.hpp"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

std::atomic<bool> g_interrupted{false};

void on_signal(int) { g_interrupted.store(true); }

struct Args {
    std::vector<std::string> positional;
    std::map<std::string, std::string> values;
    std::set<std::string> switches;

    bool has(const std::string &name) const {
        return switches.count(name) != 0 || values.count(name) != 0;
    }
    std::string get(const std::string &name, const std::string &fallback = {}) const {
        auto it = values.find(name);
        return it == values.end() ? fallback : it->second;
    }
};

Args parse_args(int argc, char **argv, int start) {
    Args args;
    for (int i = start; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg.rfind("--", 0) == 0) {
            auto equal = arg.find('=');
            if (equal != std::string::npos) {
                args.values[arg.substr(2, equal - 2)] = arg.substr(equal + 1);
                continue;
            }
            std::string name = arg.substr(2);
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                args.values[name] = argv[++i];
            } else {
                args.switches.insert(name);
            }
        } else {
            args.positional.push_back(arg);
        }
    }
    return args;
}

std::string default_data_dir_arg(const Args &args) {
    std::string dir = args.get("data-dir");
    if (!dir.empty()) {
        return dir;
    }
    if (const char *env = std::getenv("CPDM_DATA_DIR"); env != nullptr && *env != '\0') {
        return env;
    }
    auto path = cpdm::default_data_directory();
    auto text = path.u8string();
    std::string out;
    out.reserve(text.size());
    for (char8_t character : text) {
        out.push_back(static_cast<char>(character));
    }
    return out;
}

std::string rpc_url(const Args &args) {
    std::string url = args.get("url");
    if (!url.empty()) {
        return url;
    }
    if (const char *env = std::getenv("CPDM_RPC_URL"); env != nullptr && *env != '\0') {
        return env;
    }
    return "http://127.0.0.1:6800/jsonrpc";
}

std::string rpc_token(const Args &args) {
    std::string token = args.get("token");
    if (!token.empty()) {
        return token;
    }
    if (const char *env = std::getenv("CPDM_RPC_TOKEN"); env != nullptr && *env != '\0') {
        return env;
    }
    return {};
}

std::string random_token() {
    std::random_device device;
    std::mt19937_64 rng(device());
    std::uniform_int_distribution<int> dist(0, 15);
    static const char *digits = "0123456789abcdef";
    std::string token;
    token.reserve(48);
    for (int i = 0; i < 48; ++i) {
        token.push_back(digits[dist(rng)]);
    }
    return token;
}

std::string format_bytes(double value) {
    static const char *units[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    int unit = 0;
    while (value >= 1024.0 && unit < 4) {
        value /= 1024.0;
        ++unit;
    }
    std::ostringstream stream;
    stream << std::fixed << std::setprecision(value < 10.0 ? 2 : 1) << value << ' '
           << units[unit];
    return stream.str();
}

uint64_t parse_u64(const std::string &text) {
    try {
        return std::stoull(text);
    } catch (...) {
        return 0;
    }
}

int print_json(const nlohmann::json &value) {
    std::cout << value.dump(2) << '\n';
    return 0;
}

int run_daemon(const Args &args) {
    cpdm::EngineOptions options;
    options.data_dir = default_data_dir_arg(args);
    if (args.has("limit")) {
        options.global_limit_bps = parse_u64(args.get("limit"));
    }
    if (args.has("max-active")) {
        options.max_active_tasks = static_cast<uint32_t>(parse_u64(args.get("max-active")));
    }
    cpdm::Engine engine(options);

    std::string bind = args.get("bind", "127.0.0.1");
    uint16_t port = static_cast<uint16_t>(parse_u64(args.get("port", "6800")));
    std::string token = rpc_token(args);
    if (token.empty()) {
        token = random_token();
    }
    cpdm::RpcServer server(engine, bind, port, token);
    auto started = server.start();
    if (!started) {
        std::cerr << "error: " << started.error().message << '\n';
        return 1;
    }
    std::cout << "cpdm daemon listening on http://" << bind << ':' << started.value()
              << "/jsonrpc\n";
    std::cout << "token: " << token << '\n';
    std::cout.flush();

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    while (!g_interrupted.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    server.stop();
    engine.shutdown();
    std::cout << "daemon stopped\n";
    return 0;
}

cpdm::TaskSpec build_spec(const Args &args) {
    cpdm::TaskSpec spec;
    spec.torrent_path = args.get("torrent");
    spec.url = !args.positional.empty() ? args.positional[0] : args.get("url");
    if (spec.url.empty() && !spec.torrent_path.empty()) {
        spec.url = spec.torrent_path;
    }
    spec.output_dir = args.get("output");
    spec.filename = args.get("name");
    if (args.has("segments")) {
        spec.max_segments = static_cast<uint32_t>(parse_u64(args.get("segments")));
    }
    if (args.has("limit")) {
        spec.speed_limit_bps = parse_u64(args.get("limit"));
    }
    if (args.has("priority")) {
        spec.priority = static_cast<int>(std::stoi(args.get("priority", "0")));
    }
    spec.expected_sha256 = args.get("sha256");
    spec.overwrite = args.has("overwrite");
    return spec;
}

int run_add(const Args &args) {
    auto spec = build_spec(args);
    if (spec.url.empty()) {
        std::cerr << "error: add requires a URL or --torrent PATH\n";
        return 2;
    }
    if (args.has("rpc")) {
        nlohmann::json params;
        if (!spec.torrent_path.empty()) {
            params["torrentPath"] = spec.torrent_path;
        } else {
            params["url"] = spec.url;
        }
        nlohmann::json options;
        if (!spec.output_dir.empty()) {
            auto text = spec.output_dir.u8string();
            std::string output_dir;
            output_dir.reserve(text.size());
            for (char8_t character : text) {
                output_dir.push_back(static_cast<char>(character));
            }
            options["outputDir"] = output_dir;
        }
        if (!spec.filename.empty()) {
            options["filename"] = spec.filename;
        }
        if (spec.max_segments > 0) {
            options["maxSegments"] = spec.max_segments;
        }
        if (spec.speed_limit_bps > 0) {
            options["speedLimitBps"] = spec.speed_limit_bps;
        }
        if (spec.priority != 0) {
            options["priority"] = spec.priority;
        }
        if (!spec.expected_sha256.empty()) {
            options["sha256"] = spec.expected_sha256;
        }
        if (spec.overwrite) {
            options["overwrite"] = true;
        }
        params["options"] = options;
        auto result = cpdm::rpc_call(rpc_url(args), rpc_token(args), "cpdm.add", params);
        if (!result) {
            std::cerr << "error: " << result.error().message << '\n';
            return 1;
        }
        return print_json(result.value());
    }

    cpdm::EngineOptions options;
    options.data_dir = default_data_dir_arg(args);
    cpdm::Engine engine(options);
    auto added = engine.add(std::move(spec));
    if (!added) {
        std::cerr << "error: " << added.error().message << '\n';
        return 1;
    }
    uint64_t id = added.value();
    std::cout << "task " << id << '\n';
    while (true) {
        auto snapshot = engine.snapshot(id);
        if (!snapshot) {
            std::cerr << "error: " << snapshot.error().message << '\n';
            return 1;
        }
        const auto &json = snapshot.value();
        std::string state = json.value("state", "?");
        double progress = json.value("progress", 0.0);
        double speed = json.value("speedBps", 0.0);
        uint64_t written = json.value("writtenBytes", static_cast<uint64_t>(0));
        std::cout << '\r' << std::setw(11) << std::left << state << std::right << " "
                  << std::fixed << std::setprecision(1) << (progress * 100.0) << "%  "
                  << format_bytes(static_cast<double>(written)) << "  "
                  << format_bytes(speed) << "/s   " << std::flush;
        if (state == "COMPLETED") {
            std::cout << "\ncompleted: " << json.value("finalPath", std::string()) << '\n';
            return 0;
        }
        if (state == "FAILED" || state == "CANCELED") {
            std::string message;
            if (json.contains("error") && json["error"].is_object()) {
                message = json["error"].value("message", std::string());
            }
            std::cout << "\n" << state << ": " << message << '\n';
            return 1;
        }
        if (g_interrupted.load()) {
            std::cout << "\n";
            return 130;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
}

int run_rpc_command(const Args &args, const std::string &method,
                    nlohmann::json params) {
    auto result = cpdm::rpc_call(rpc_url(args), rpc_token(args), method, params);
    if (!result) {
        std::cerr << "error: " << result.error().message << '\n';
        return 1;
    }
    return print_json(result.value());
}

int run_simple(const Args &args, const std::string &command) {
    const auto &positional = args.positional;
    nlohmann::json params = nlohmann::json::object();
    std::string method;
    if (command == "list") {
        method = "cpdm.list";
        if (!positional.empty()) {
            params["state"] = positional[0];
        }
        if (args.has("limit")) {
            params["limit"] = parse_u64(args.get("limit"));
        }
    } else if (command == "status") {
        method = "cpdm.getStatus";
        if (positional.empty()) {
            std::cerr << "error: status requires a task id\n";
            return 2;
        }
        params["taskId"] = positional[0];
    } else if (command == "pause" || command == "resume" || command == "cancel") {
        method = "cpdm." + command;
        if (positional.empty()) {
            std::cerr << "error: " << command << " requires a task id\n";
            return 2;
        }
        params["taskId"] = positional[0];
    } else if (command == "remove") {
        method = "cpdm.remove";
        if (positional.empty()) {
            std::cerr << "error: remove requires a task id\n";
            return 2;
        }
        params["taskId"] = positional[0];
        params["deleteFiles"] = args.has("delete");
    } else if (command == "stats") {
        method = "cpdm.getGlobalStats";
    } else if (command == "config") {
        method = "cpdm.setGlobalOptions";
        if (args.has("global-limit")) {
            params["globalLimitBps"] = parse_u64(args.get("global-limit"));
        }
    } else {
        std::cerr << "error: unknown command " << command << '\n';
        return 2;
    }
    return run_rpc_command(args, method, params);
}

void print_help() {
    std::cout << R"(cpdm - cross-platform download manager

Usage:
  cpdm daemon [--bind 127.0.0.1] [--port 6800] [--token TOKEN] [--data-dir DIR]
  cpdm add URL [--output DIR] [--name NAME] [--segments N] [--limit BPS]
               [--priority N] [--sha256 HEX] [--overwrite] [--rpc]
  cpdm add --torrent FILE.torrent [--output DIR] [--limit BPS] [--rpc]
  cpdm list [STATE] [--limit N]
  cpdm status ID
  cpdm pause|resume|cancel ID
  cpdm remove ID [--delete]
  cpdm stats
  cpdm config [--global-limit BPS]
  cpdm rpc METHOD [JSON_PARAMS]
  cpdm version

Global options:
  --data-dir DIR        engine data directory (default: platform data dir)
  --url URL             daemon RPC endpoint (default: http://127.0.0.1:6800/jsonrpc)
  --token TOKEN         RPC bearer token (or CPDM_RPC_TOKEN)
  --debug               verbose logging
)";
}

} // namespace

int main(int argc, char **argv) {
    if (argc < 2) {
        print_help();
        return 2;
    }
    std::string command = argv[1];
    Args args = parse_args(argc, argv, 2);
    cpdm::init_logging(args.has("debug") || std::getenv("CPDM_DEBUG") != nullptr);

    try {
        if (command == "help" || command == "--help" || command == "-h") {
            print_help();
            return 0;
        }
        if (command == "version" || command == "--version") {
            std::cout << "cpdm 0.1.0\n";
            return 0;
        }
        if (command == "daemon" || command == "serve") {
            return run_daemon(args);
        }
        if (command == "add") {
            return run_add(args);
        }
        if (command == "rpc") {
            if (args.positional.empty()) {
                std::cerr << "error: rpc requires a method\n";
                return 2;
            }
            nlohmann::json params = nlohmann::json::object();
            if (args.positional.size() > 1) {
                params = nlohmann::json::parse(args.positional[1], nullptr, false);
                if (params.is_discarded()) {
                    std::cerr << "error: invalid JSON params\n";
                    return 2;
                }
            }
            return run_rpc_command(args, args.positional[0], params);
        }
        return run_simple(args, command);
    } catch (const std::exception &error) {
        std::cerr << "error: " << error.what() << '\n';
        return 1;
    }
}
