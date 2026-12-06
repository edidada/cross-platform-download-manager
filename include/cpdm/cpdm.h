/*
 * CPDM public C ABI.
 *
 * The interface is intentionally small: it mirrors the design draft in
 * docs/high-level-design.md section 3. All strings are UTF-8. Input strings are
 * copied before the call returns. Strings returned through the API are owned by
 * the library and must be released with cpdm_free_string().
 *
 * Commands return CPDM_OK when the request was accepted; they do not mean the
 * asynchronous download step has completed. Observable progress is reported via
 * snapshots. C++ exceptions never cross this ABI.
 */
#ifndef CPDM_CPDM_H
#define CPDM_CPDM_H

#include <stddef.h>
#include <stdint.h>

#include "cpdm/version.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
#if defined(CPDM_BUILDING_LIBRARY)
#define CPDM_API __declspec(dllexport)
#else
#define CPDM_API __declspec(dllimport)
#endif
#else
#define CPDM_API __attribute__((visibility("default")))
#endif

typedef struct cpdm_engine cpdm_engine;
typedef uint64_t cpdm_task_id;

/* Result codes. CPDM_OK == 0, all errors are non-zero. */
enum {
    CPDM_OK = 0,
    CPDM_ERR_INVALID_ARGUMENT = 1,
    CPDM_ERR_NOT_FOUND = 2,
    CPDM_ERR_CONFLICT = 3,
    CPDM_ERR_IO = 4,
    CPDM_ERR_NETWORK = 5,
    CPDM_ERR_INTERNAL = 6,
    CPDM_ERR_NOT_SUPPORTED = 7
};

typedef struct cpdm_task_spec {
    uint32_t struct_size; /* sizeof(cpdm_task_spec); enables ABI evolution */
    const char *url;
    const char *output_dir; /* NULL or empty: engine default */
    const char *filename;   /* NULL or empty: derive from URL */
    uint32_t max_segments;  /* 0: engine default */
    uint64_t speed_limit_bps; /* bytes/sec, 0 = unlimited */
} cpdm_task_spec;

/* Instantiates an engine rooted at <data_dir>. NULL/empty chooses the default
 * platform data directory. Returns CPDM_OK on success. */
CPDM_API int cpdm_create_ex(const char *data_dir, cpdm_engine **out);
CPDM_API int cpdm_create(cpdm_engine **out);

CPDM_API int cpdm_add(cpdm_engine *e, const cpdm_task_spec *spec,
                      cpdm_task_id *out);
/* Adds a BitTorrent task from a local .torrent file. */
CPDM_API int cpdm_add_torrent(cpdm_engine *e, const char *torrent_path,
                              const char *output_dir, cpdm_task_id *out);
CPDM_API int cpdm_pause(cpdm_engine *e, cpdm_task_id id);
CPDM_API int cpdm_resume(cpdm_engine *e, cpdm_task_id id);
CPDM_API int cpdm_cancel(cpdm_engine *e, cpdm_task_id id);
CPDM_API int cpdm_remove(cpdm_engine *e, cpdm_task_id id, int delete_files);

/* Writes a UTF-8 JSON snapshot into *out. */
CPDM_API int cpdm_get_snapshot_json(cpdm_engine *e, cpdm_task_id id, char **out);
/* Writes a UTF-8 JSON array of task snapshots into *out. */
CPDM_API int cpdm_list_json(cpdm_engine *e, char **out);
CPDM_API void cpdm_free_string(char *s);
CPDM_API void cpdm_destroy(cpdm_engine *e);
CPDM_API const char *cpdm_version_string(void);

#ifdef __cplusplus
}
#endif

#endif /* CPDM_CPDM_H */
