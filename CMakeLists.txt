cmake_minimum_required(VERSION 3.24)

project(cpdm VERSION 0.1.0 LANGUAGES C CXX)

option(CPDM_BUILD_TESTS "Build the CPDM test suite" ON)
option(CPDM_BUILD_GUI "Build the Qt 6 desktop GUI" OFF)
option(CPDM_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 99)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

include(FetchContent)

find_package(CURL REQUIRED)
find_package(Threads REQUIRED)

if(WIN32)
    # Keep windows.h from replacing std::min/std::max with macros.
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

if(CPDM_ENABLE_SANITIZERS)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address,undefined)
    else()
        message(WARNING "CPDM_ENABLE_SANITIZERS is only supported with GCC/Clang")
    endif()
endif()

# ---------------------------------------------------------------- third party
set(SPDLOG_BUILD_EXAMPLE OFF CACHE BOOL "" FORCE)
set(SPDLOG_BUILD_EXAMPLE_HO OFF CACHE BOOL "" FORCE)
set(SPDLOG_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(SPDLOG_BUILD_TESTS_HO OFF CACHE BOOL "" FORCE)
set(SPDLOG_BUILD_BENCH OFF CACHE BOOL "" FORCE)
set(SPDLOG_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    spdlog
    URL https://github.com/gabime/spdlog/archive/refs/tags/v1.14.1.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(spdlog)

set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
set(JSON_Install OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    nlohmann_json
    URL https://github.com/nlohmann/json/archive/refs/tags/v3.11.3.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(nlohmann_json)

FetchContent_Declare(
    sqlite3
    URL https://www.sqlite.org/2024/sqlite-amalgamation-3450100.zip
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(sqlite3)

add_library(cpdm_sqlite3 STATIC "${sqlite3_SOURCE_DIR}/sqlite3.c")
target_include_directories(cpdm_sqlite3 PUBLIC "${sqlite3_SOURCE_DIR}")
target_compile_definitions(cpdm_sqlite3 PRIVATE
    SQLITE_THREADSAFE=1
    SQLITE_OMIT_LOAD_EXTENSION=1
    SQLITE_DEFAULT_MEMSTATUS=0
    SQLITE_USE_URI=1
)
add_library(SQLite::SQLite3 ALIAS cpdm_sqlite3)

# ---------------------------------------------------------------- core library
add_library(cpdm_core STATIC)
target_sources(cpdm_core PRIVATE
    src/common/log.cpp
    src/common/native_messaging.cpp
    src/common/net.cpp
    src/common/sha1.cpp
    src/common/sha256.cpp
    src/common/uri.cpp
    src/bandwidth/token_bucket.cpp
    src/engine/engine.cpp
    src/engine/task_state.cpp
    src/persistence/repository.cpp
    src/retry/retry_policy.cpp
    src/rpc/client.cpp
    src/rpc/json_rpc.cpp
    src/rpc/server.cpp
    src/segment/planner.cpp
    src/storage/disk_writer.cpp
    src/storage/writer_pool.cpp
    src/transport/bittorrent/bencode.cpp
    src/transport/bittorrent/peer.cpp
    src/transport/bittorrent/session.cpp
    src/transport/bittorrent/storage.cpp
    src/transport/bittorrent/torrent_meta.cpp
    src/transport/bittorrent/tracker.cpp
    src/transport/http/transport.cpp
)

target_include_directories(cpdm_core
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_compile_features(cpdm_core PUBLIC cxx_std_20)
target_link_libraries(cpdm_core
    PUBLIC
        CURL::libcurl
        SQLite::SQLite3
        spdlog::spdlog
        nlohmann_json::nlohmann_json
        Threads::Threads
)
if(WIN32)
    target_link_libraries(cpdm_core PUBLIC ws2_32)
    if(VCPKG_TARGET_TRIPLET MATCHES "static")
        target_compile_definitions(cpdm_core PUBLIC CURL_STATICLIB)
    endif()
endif()

if(MSVC)
    target_compile_options(cpdm_core PRIVATE /W3 /permissive- /utf-8)
else()
    target_compile_options(cpdm_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

# ---------------------------------------------------------------- shared ABI
add_library(cpdm_abi SHARED src/api/cpdm_api.cpp)
target_include_directories(cpdm_abi
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_compile_definitions(cpdm_abi PRIVATE CPDM_BUILDING_LIBRARY)
target_link_libraries(cpdm_abi PRIVATE cpdm_core)
# cpdm_core also compiles cpdm_api.cpp for the static library; the shared
# library additionally exposes the C ABI to external callers.
set_target_properties(cpdm_abi PROPERTIES OUTPUT_NAME cpdm PDB_NAME cpdm_abi)

# ---------------------------------------------------------------- CLI
add_executable(cpdm apps/cli/main.cpp)
target_include_directories(cpdm PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(cpdm PRIVATE cpdm_core Threads::Threads)
if(MSVC)
    target_compile_options(cpdm PRIVATE /W3 /permissive- /utf-8)
else()
    target_compile_options(cpdm PRIVATE -Wall -Wextra)
endif()

# ---------------------------------------------------------------- desktop GUI
if(CPDM_BUILD_GUI)
    find_package(Qt6 REQUIRED COMPONENTS Widgets Network)
    add_executable(cpdm-desktop
        apps/desktop/main.cpp
        apps/desktop/main_window.cpp
        apps/desktop/main_window.hpp
        apps/desktop/rpc_client.cpp
        apps/desktop/rpc_client.hpp
        apps/desktop/task_model.cpp
        apps/desktop/task_model.hpp
    )
    set_target_properties(cpdm-desktop PROPERTIES AUTOMOC ON)
    target_link_libraries(cpdm-desktop PRIVATE Qt6::Widgets Qt6::Network)
    if(MSVC)
        target_compile_options(cpdm-desktop PRIVATE /W3 /permissive- /utf-8)
    else()
        target_compile_options(cpdm-desktop PRIVATE -Wall -Wextra)
    endif()
endif()

# ---------------------------------------------------------------- native messaging host
add_executable(cpdm-native-host apps/native-host/main.cpp)
target_include_directories(cpdm-native-host PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(cpdm-native-host PRIVATE cpdm_core)
if(MSVC)
    target_compile_options(cpdm-native-host PRIVATE /W3 /permissive- /utf-8)
else()
    target_compile_options(cpdm-native-host PRIVATE -Wall -Wextra)
endif()

# ---------------------------------------------------------------- tests
if(CPDM_BUILD_TESTS)
    enable_testing()
    add_executable(cpdm_tests
        tests/test_main.cpp
        tests/unit/test_bencode.cpp
        tests/unit/test_native_messaging.cpp
        tests/unit/test_planner.cpp
        tests/unit/test_retry.cpp
        tests/unit/test_sha1.cpp
        tests/unit/test_sha256.cpp
        tests/unit/test_state_machine.cpp
        tests/unit/test_token_bucket.cpp
        tests/unit/test_torrent_meta.cpp
        tests/unit/test_uri.cpp
        tests/integration/test_bittorrent.cpp
        tests/integration/test_download.cpp
        tests/integration/test_ftp.cpp
        tests/integration/test_rpc.cpp
    )
    target_include_directories(cpdm_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests"
    )
    target_link_libraries(cpdm_tests PRIVATE cpdm_core Threads::Threads)
    if(MSVC)
        target_compile_options(cpdm_tests PRIVATE /W3 /utf-8)
    else()
        target_compile_options(cpdm_tests PRIVATE -Wall -Wextra)
    endif()
    add_test(NAME cpdm_tests COMMAND cpdm_tests)
    set_tests_properties(cpdm_tests PROPERTIES TIMEOUT 300)

    # The C ABI is exercised through the shared library only, so that the test
    # process does not contain two copies of the static core.
    add_executable(cpdm_abi_tests
        tests/test_main.cpp
        tests/integration/test_c_api.cpp
    )
    target_include_directories(cpdm_abi_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/tests"
    )
    target_link_libraries(cpdm_abi_tests PRIVATE cpdm_abi)
    if(MSVC)
        target_compile_options(cpdm_abi_tests PRIVATE /W3 /utf-8)
    else()
        target_compile_options(cpdm_abi_tests PRIVATE -Wall -Wextra)
    endif()
    add_test(NAME cpdm_abi_tests COMMAND cpdm_abi_tests)
    set_tests_properties(cpdm_abi_tests PROPERTIES TIMEOUT 120)
endif()
