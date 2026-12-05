#include "cpdm/cpdm.h"
#include "test_framework.hpp"

#include <chrono>
#include <cstring>
#include <filesystem>
#include <string>

using namespace std::chrono;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        auto base = std::filesystem::temp_directory_path();
        path = base / ("cpdm-abi-test-" + std::to_string(
                                             steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

} // namespace

TEST(c_api_create_list_and_destroy) {
    TempDir dir;
    cpdm_engine *engine = nullptr;
    std::string data_dir = dir.path.string();
    CHECK_EQ(cpdm_create_ex(data_dir.c_str(), &engine), CPDM_OK);
    CHECK(engine != nullptr);
    CHECK_EQ(std::string(cpdm_version_string()), std::string("0.1.0"));

    char *json = nullptr;
    CHECK_EQ(cpdm_list_json(engine, &json), CPDM_OK);
    CHECK(json != nullptr);
    CHECK(std::string(json).find("items") != std::string::npos);
    cpdm_free_string(json);

    cpdm_task_spec spec{};
    spec.struct_size = sizeof(cpdm_task_spec);
    spec.url = nullptr;
    cpdm_task_id id = 0;
    CHECK_EQ(cpdm_add(engine, &spec, &id), CPDM_ERR_INVALID_ARGUMENT);
    CHECK_EQ(cpdm_pause(engine, 12345), CPDM_ERR_NOT_FOUND);
    CHECK_EQ(cpdm_pause(nullptr, 1), CPDM_ERR_INVALID_ARGUMENT);

    cpdm_destroy(engine);
}

TEST(c_api_create_requires_output_pointer) {
    CHECK_EQ(cpdm_create(nullptr), CPDM_ERR_INVALID_ARGUMENT);
}
