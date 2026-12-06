#include "cpdm/cpdm.h"

#include "common/log.hpp"
#include "engine/engine.hpp"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <cstring>
#include <exception>
#include <memory>
#include <new>
#include <string>

struct cpdm_engine {
    std::unique_ptr<cpdm::Engine> engine;
};

namespace {

char *copy_string(const std::string &text) {
    char *buffer = new (std::nothrow) char[text.size() + 1];
    if (buffer == nullptr) {
        return nullptr;
    }
    std::memcpy(buffer, text.data(), text.size());
    buffer[text.size()] = '\0';
    return buffer;
}

int map_error(const cpdm::Error &error) {
    switch (static_cast<cpdm::ErrorCode>(error.code)) {
    case cpdm::ErrorCode::InvalidArgument:
        return CPDM_ERR_INVALID_ARGUMENT;
    case cpdm::ErrorCode::NotFound:
        return CPDM_ERR_NOT_FOUND;
    case cpdm::ErrorCode::Conflict:
        return CPDM_ERR_CONFLICT;
    case cpdm::ErrorCode::Io:
        return CPDM_ERR_IO;
    case cpdm::ErrorCode::Network:
        return CPDM_ERR_NETWORK;
    case cpdm::ErrorCode::NotSupported:
        return CPDM_ERR_NOT_SUPPORTED;
    default:
        return CPDM_ERR_INTERNAL;
    }
}

int fail_exception(const char *where) {
    spdlog::error("cpdm C ABI failure in {}", where);
    return CPDM_ERR_INTERNAL;
}

} // namespace

extern "C" {

int cpdm_create_ex(const char *data_dir, cpdm_engine **out) {
    if (out == nullptr) {
        return CPDM_ERR_INVALID_ARGUMENT;
    }
    *out = nullptr;
    try {
        cpdm::init_logging(false);
        cpdm::EngineOptions options;
        if (data_dir != nullptr && *data_dir != '\0') {
            options.data_dir = std::filesystem::path(std::string(data_dir));
        }
        auto engine = std::make_unique<cpdm::Engine>(std::move(options));
        auto holder = std::make_unique<cpdm_engine>();
        holder->engine = std::move(engine);
        *out = holder.release();
        return CPDM_OK;
    } catch (const std::exception &error) {
        spdlog::error("cpdm_create failed: {}", error.what());
        return CPDM_ERR_INTERNAL;
    } catch (...) {
        return fail_exception("cpdm_create");
    }
}

int cpdm_create(cpdm_engine **out) { return cpdm_create_ex(nullptr, out); }

int cpdm_add(cpdm_engine *engine, const cpdm_task_spec *spec, cpdm_task_id *out) {
    if (engine == nullptr || spec == nullptr || out == nullptr) {
        return CPDM_ERR_INVALID_ARGUMENT;
    }
    if (spec->struct_size < sizeof(cpdm_task_spec) || spec->url == nullptr ||
        *spec->url == '\0') {
        return CPDM_ERR_INVALID_ARGUMENT;
    }
    try {
        cpdm::TaskSpec internal;
        internal.url = spec->url;
        if (spec->output_dir != nullptr) {
            internal.output_dir = std::filesystem::path(std::string(spec->output_dir));
        }
        if (spec->filename != nullptr) {
            internal.filename = spec->filename;
        }
        internal.max_segments = spec->max_segments;
        internal.speed_limit_bps = spec->speed_limit_bps;
        auto result = engine->engine->add(std::move(internal));
        if (!result) {
            return map_error(result.error());
        }
        *out = result.value();
        return CPDM_OK;
    } catch (...) {
        return fail_exception("cpdm_add");
    }
}

int cpdm_add_torrent(cpdm_engine *engine, const char *torrent_path,
                     const char *output_dir, cpdm_task_id *out) {
    if (engine == nullptr || torrent_path == nullptr || *torrent_path == '\0' ||
        out == nullptr) {
        return CPDM_ERR_INVALID_ARGUMENT;
    }
    try {
        cpdm::TaskSpec spec;
        spec.torrent_path = torrent_path;
        spec.url = torrent_path;
        if (output_dir != nullptr && *output_dir != '\0') {
            spec.output_dir = std::filesystem::path(std::string(output_dir));
        }
        auto result = engine->engine->add(std::move(spec));
        if (!result) {
            return map_error(result.error());
        }
        *out = result.value();
        return CPDM_OK;
    } catch (...) {
        return fail_exception("cpdm_add_torrent");
    }
}

int cpdm_pause(cpdm_engine *engine, cpdm_task_id id) {
    if (engine == nullptr) {
        return CPDM_ERR_INVALID_ARGUMENT;
    }
    try {
        auto result = engine->engine->pause(id);
        return result ? CPDM_OK : map_error(result.error());
    } catch (...) {
        return fail_exception("cpdm_pause");
    }
}

int cpdm_resume(cpdm_engine *engine, cpdm_task_id id) {
    if (engine == nullptr) {
        return CPDM_ERR_INVALID_ARGUMENT;
    }
    try {
        auto result = engine->engine->resume(id);
        return result ? CPDM_OK : map_error(result.error());
    } catch (...) {
        return fail_exception("cpdm_resume");
    }
}

int cpdm_cancel(cpdm_engine *engine, cpdm_task_id id) {
    if (engine == nullptr) {
        return CPDM_ERR_INVALID_ARGUMENT;
    }
    try {
        auto result = engine->engine->cancel(id);
        return result ? CPDM_OK : map_error(result.error());
    } catch (...) {
        return fail_exception("cpdm_cancel");
    }
}

int cpdm_remove(cpdm_engine *engine, cpdm_task_id id, int delete_files) {
    if (engine == nullptr) {
        return CPDM_ERR_INVALID_ARGUMENT;
    }
    try {
        auto result = engine->engine->remove(id, delete_files != 0);
        return result ? CPDM_OK : map_error(result.error());
    } catch (...) {
        return fail_exception("cpdm_remove");
    }
}

int cpdm_get_snapshot_json(cpdm_engine *engine, cpdm_task_id id, char **out) {
    if (engine == nullptr || out == nullptr) {
        return CPDM_ERR_INVALID_ARGUMENT;
    }
    *out = nullptr;
    try {
        auto result = engine->engine->snapshot(id);
        if (!result) {
            return map_error(result.error());
        }
        char *text = copy_string(result.value().dump());
        if (text == nullptr) {
            return CPDM_ERR_INTERNAL;
        }
        *out = text;
        return CPDM_OK;
    } catch (...) {
        return fail_exception("cpdm_get_snapshot_json");
    }
}

int cpdm_list_json(cpdm_engine *engine, char **out) {
    if (engine == nullptr || out == nullptr) {
        return CPDM_ERR_INVALID_ARGUMENT;
    }
    *out = nullptr;
    try {
        auto result = engine->engine->list(std::nullopt, 0);
        if (!result) {
            return map_error(result.error());
        }
        char *text = copy_string(result.value().dump());
        if (text == nullptr) {
            return CPDM_ERR_INTERNAL;
        }
        *out = text;
        return CPDM_OK;
    } catch (...) {
        return fail_exception("cpdm_list_json");
    }
}

void cpdm_free_string(char *text) { delete[] text; }

void cpdm_destroy(cpdm_engine *engine) { delete engine; }

const char *cpdm_version_string(void) { return CPDM_VERSION_STRING; }

} // extern "C"
