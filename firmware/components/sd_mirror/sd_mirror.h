/**
 * @file sd_mirror.h
 * @brief Fault-tolerant mirrored storage abstraction over two SD cards (active-active with failover & CRC32)
 *
 * Keeps user files plain and PC-readable on FAT32 while storing a compact,
 * CRC-protected `.mirror.idx` manifest at the root of each card.
 *
 * Design guarantees:
 *  - Sequential atomic writes (primary first, then secondary) via .tmp -> fsync -> .bak swap.
 *  - Optional read-back CRC32 verification after every write.
 *  - Automatic CRC32 verification and failover on read (detects silent bit-rot).
 *  - Explicit health, slot fault states, and PRIMARY/REPLICA roles.
 *  - Live progress events for boot console / UI during mismatch, sync, and rescan.
 *  - Filesystem rescan helper (`sd_mirror_rescan_slot`) to ingest manual USB MSC writes cleanly.
 */

#ifndef SD_MIRROR_H
#define SD_MIRROR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sdcard.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SD_MIRROR_SLOTS            2U
#define SD_MIRROR_MAX_FILES        64U
#define SD_MIRROR_MAX_PATH         64U
#define SD_MIRROR_DEFAULT_RETRY_MS 10000U

typedef enum {
    SD_SLOT_OFFLINE  = 0, ///< Not inserted or failed initial mount
    SD_SLOT_HEALTHY  = 1, ///< Mounted, synchronized, last I/O OK
    SD_SLOT_DEGRADED = 2, ///< Mounted, behind primary or corrupt manifest (needs sync)
    SD_SLOT_FAILED   = 3, ///< I/O or CRC error detected; unmounted for safety
} sd_slot_state_t;

typedef enum {
    SD_ROLE_NONE    = 0, ///< Slot not mounted or failed
    SD_ROLE_PRIMARY = 1, ///< Authoritative source slot (highest valid seq)
    SD_ROLE_REPLICA = 2, ///< Mirror replica slot
} sd_slot_role_t;

typedef enum {
    SD_MIRROR_OK       = 0, ///< Both slots healthy and synchronized
    SD_MIRROR_DEGRADED = 1, ///< One slot healthy (data safe), the other missing/stale/failed
    SD_MIRROR_CRITICAL = 2, ///< No healthy slot available
} sd_mirror_health_t;

typedef enum {
    SD_MIRROR_EVT_MISMATCH     = 0, ///< Manifest mismatch detected before sync begins
    SD_MIRROR_EVT_SYNC_START   = 1, ///< Sync started (`total` files to copy, 0 if delete/meta only)
    SD_MIRROR_EVT_SYNC_FILE    = 2, ///< Copying file `current` / `total` (`path`)
    SD_MIRROR_EVT_SYNC_DONE    = 3, ///< Sync completed (`total` files copied, `src_seq` active)
    SD_MIRROR_EVT_RESCAN_START = 4, ///< Filesystem rescan started on `src_slot`
    SD_MIRROR_EVT_RESCAN_FILE  = 5, ///< Indexing file `current` (`path`)
    SD_MIRROR_EVT_RESCAN_DONE  = 6, ///< Rescan finished (`total` files indexed, `src_seq` new seq)
} sd_mirror_evt_type_t;

typedef struct {
    sd_mirror_evt_type_t type;
    int8_t src_slot;            ///< Source/primary slot index (0 or 1, or -1)
    int8_t dst_slot;            ///< Destination/replica slot index (0 or 1, or -1)
    uint64_t src_seq;           ///< Source (or new) manifest sequence number
    uint64_t dst_seq;           ///< Destination manifest sequence number before sync
    uint32_t current;           ///< 1-based current file index
    uint32_t total;             ///< Total files for current operation
    const char *path;           ///< Relative file path (for *_FILE events, may be NULL)
} sd_mirror_event_t;

typedef struct {
    char label[16];
    sd_slot_state_t state;
    sd_slot_role_t role;
    esp_err_t last_err;
    uint64_t seq;
    uint32_t total_mb;
    uint32_t free_mb;
    uint16_t file_count;
} sd_slot_status_t;

typedef struct {
    sd_mirror_health_t health;
    int8_t primary_slot; ///< 0, 1, or -1 if no healthy slot exists
    sd_slot_status_t slots[SD_MIRROR_SLOTS];
    char last_reason[64];
} sd_mirror_status_t;

/**
 * @brief Optional callback invoked (without holding internal lock) when mirror health or slot state changes.
 */
typedef void (*sd_mirror_status_cb_t)(const sd_mirror_status_t *status, void *user_ctx);

/**
 * @brief Optional callback for real-time sync/rescan progress (logs / boot console).
 * @note Invoked synchronously during mount/sync/rescan while the mirror mutex is held;
 *       do NOT call back into sd_mirror_*() from this callback.
 */
typedef void (*sd_mirror_progress_cb_t)(const sd_mirror_event_t *evt, void *user_ctx);

typedef struct {
    bool verify_after_write;            ///< Read back written files and verify CRC32
    uint32_t retry_interval_ms;         ///< Backoff interval for sd_mirror_poll() (0 = default 10s)
    sd_mirror_status_cb_t status_cb;
    sd_mirror_progress_cb_t progress_cb;
    void *user_ctx;
} sd_mirror_cfg_t;

struct sd_mirror_idx;

typedef struct {
    sdcard_t sd[SD_MIRROR_SLOTS];
    sd_mirror_cfg_t cfg;
    sd_mirror_status_t status;
    uint32_t last_probe_ms[SD_MIRROR_SLOTS];
    struct sd_mirror_idx *idx[SD_MIRROR_SLOTS];
    SemaphoreHandle_t lock;
    bool initialized;
} sd_mirror_t;

esp_err_t sd_mirror_init(sd_mirror_t *m,
                         const sdcard_t *sd1,
                         const sdcard_t *sd2,
                         const sd_mirror_cfg_t *cfg);

void sd_mirror_deinit(sd_mirror_t *m);

/**
 * @brief Mount both cards, validate manifests, pick primary by highest seq, and sync if needed.
 *        Returns ESP_OK if at least one card mounted cleanly (check status for OK vs DEGRADED).
 */
esp_err_t sd_mirror_mount(sd_mirror_t *m);

esp_err_t sd_mirror_unmount(sd_mirror_t *m);

/**
 * @brief Periodically probe OFFLINE/FAILED slots (respecting retry_interval_ms) and resync on recovery.
 */
esp_err_t sd_mirror_poll(sd_mirror_t *m);

/**
 * @brief Synchronize the degraded/empty mounted slot from the primary slot.
 */
esp_err_t sd_mirror_sync(sd_mirror_t *m);

/**
 * @brief Rebuild manifest `.mirror.idx` by scanning real files on `slot` (0 or 1),
 *        ignoring `.mirror.idx`, `*.tmp`, `*.bak`, and OS metadata clutter.
 *        Bumps seq to max(seq0, seq1) + 1 so `slot` becomes PRIMARY (used after read-write USB MSC).
 * @param auto_sync If true and the other slot is also mounted, immediately synchronize it.
 */
esp_err_t sd_mirror_rescan_slot(sd_mirror_t *m, int slot, bool auto_sync);

/**
 * @brief Atomically write a complete file to both cards (primary first, then secondary).
 *        Succeeds with ESP_OK as long as at least one card commits safely (health updates to DEGRADED on single failure).
 */
esp_err_t sd_mirror_write_file(sd_mirror_t *m, const char *rel_path, const void *data, size_t len);

/**
 * @brief Read a complete file with CRC32 verification and automatic failover to the second card.
 */
esp_err_t sd_mirror_read_file(sd_mirror_t *m, const char *rel_path, void *buf, size_t max_len, size_t *out_len);

/**
 * @brief Append bytes to a file on surviving slot(s), fsyncing primary before secondary.
 *        Clears per-file CRC flag for the appended file (size is still tracked in manifest).
 */
esp_err_t sd_mirror_append_file(sd_mirror_t *m, const char *rel_path, const void *data, size_t len);

/**
 * @brief Remove a file from both cards and update manifest sequence number.
 */
esp_err_t sd_mirror_remove_file(sd_mirror_t *m, const char *rel_path);

esp_err_t sd_mirror_get_status(sd_mirror_t *m, sd_mirror_status_t *out_status);

const char *sd_mirror_health_str(sd_mirror_health_t health);
const char *sd_mirror_slot_state_str(sd_slot_state_t state);
const char *sd_mirror_role_str(sd_slot_role_t role);

#ifdef __cplusplus
}
#endif

#endif // SD_MIRROR_H
