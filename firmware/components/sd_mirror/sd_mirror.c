/**
 * @file sd_mirror.c
 * @brief Fault-tolerant mirrored SD storage implementation (atomic replace, CRC32, failover, resync, rescan)
 */

#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_log.h"
#include "sd_mirror.h"

#define SD_MIRROR_META_FILE   ".mirror.idx"
#define SD_MIRROR_IDX_MAGIC   0x53444D31U /* "SDM1" */
#define SD_MIRROR_IDX_VERSION 1U
#define SD_MIRROR_COPY_BUF_SZ 4096U
#define SD_MIRROR_PATH_BUF_SZ 128U
#define SD_MIRROR_MAX_DEPTH   4U

#define SD_ENTRY_FLAG_HAS_CRC (1U << 0)

static const char *TAG = "sd_mirror";

typedef struct {
    char path[SD_MIRROR_MAX_PATH];
    uint32_t size;
    uint32_t crc32;
    uint32_t flags;
} sd_mirror_entry_t;

typedef struct sd_mirror_idx {
    uint32_t magic;
    uint16_t version;
    uint16_t count;
    uint64_t seq;
    uint32_t idx_crc;
    sd_mirror_entry_t entries[SD_MIRROR_MAX_FILES];
} sd_mirror_idx_t;

/* --- Compact IEEE 802.3 CRC32 (4-bit nibble table, 64 B Flash) --- */
static uint32_t crc32_update(uint32_t crc, const void *data, size_t len)
{
    static const uint32_t tbl[16] = {
        0x00000000U, 0x1DB71064U, 0x3B6E20C8U, 0x26D930ACU,
        0x76DC4190U, 0x6B6B51F4U, 0x4DB26158U, 0x5005713CU,
        0xEDB88320U, 0xF00F9344U, 0xD6D6A3E8U, 0xCB61B38CU,
        0x9B64C2B0U, 0x86D3D2D4U, 0xA00AE278U, 0xBDBDF21CU,
    };
    const uint8_t *p = (const uint8_t *)data;
    crc = ~crc;
    for (size_t i = 0; i < len; ++i) {
        crc = tbl[(crc ^ p[i]) & 0x0FU] ^ (crc >> 4);
        crc = tbl[(crc ^ (p[i] >> 4)) & 0x0FU] ^ (crc >> 4);
    }
    return ~crc;
}

static uint32_t idx_compute_crc(const sd_mirror_idx_t *idx)
{
    uint32_t crc = 0;
    crc = crc32_update(crc, &idx->magic, sizeof(idx->magic));
    crc = crc32_update(crc, &idx->version, sizeof(idx->version));
    crc = crc32_update(crc, &idx->count, sizeof(idx->count));
    crc = crc32_update(crc, &idx->seq, sizeof(idx->seq));
    if (idx->count > 0) {
        crc = crc32_update(crc, idx->entries, (size_t)idx->count * sizeof(sd_mirror_entry_t));
    }
    return crc;
}

static uint32_t now_ms(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

static void emit_progress(const sd_mirror_t *m, const sd_mirror_event_t *evt)
{
    if (m->cfg.progress_cb && evt) {
        m->cfg.progress_cb(evt, m->cfg.user_ctx);
    }
}

static bool has_suffix_ci(const char *name, const char *suffix)
{
    size_t nlen = strlen(name);
    size_t slen = strlen(suffix);
    if (nlen < slen) {
        return false;
    }
    return strcasecmp(name + (nlen - slen), suffix) == 0;
}

static bool is_ignored_name(const char *name)
{
    if (!name || name[0] == '\0') {
        return true;
    }
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        return true;
    }
    if (strcasecmp(name, SD_MIRROR_META_FILE) == 0 ||
        strcasecmp(name, "System Volume Information") == 0 ||
        strcasecmp(name, "$RECYCLE.BIN") == 0 ||
        strcasecmp(name, ".Spotlight-V100") == 0 ||
        strcasecmp(name, ".fseventsd") == 0 ||
        strcasecmp(name, ".Trashes") == 0 ||
        strcasecmp(name, ".DS_Store") == 0 ||
        strcasecmp(name, "Thumbs.db") == 0) {
        return true;
    }
    if (name[0] == '.' && name[1] == '_') {
        return true; // macOS AppleDouble resource fork
    }
    if (has_suffix_ci(name, ".tmp") || has_suffix_ci(name, ".bak")) {
        return true;
    }
    return false;
}

static bool normalize_rel_path(const char *in, char *out, size_t out_sz)
{
    if (!in || !out || out_sz == 0) {
        return false;
    }
    while (*in == '/') {
        in++;
    }
    if (*in == '\0') {
        return false;
    }
    size_t len = strlen(in);
    if (len >= out_sz || len >= SD_MIRROR_MAX_PATH) {
        return false;
    }
    if (strcasecmp(in, SD_MIRROR_META_FILE) == 0) {
        return false;
    }

    // Reject ".." path traversal segments
    const char *p = in;
    while (*p) {
        if (p[0] == '.' && p[1] == '.' && (p[2] == '\0' || p[2] == '/')) {
            return false;
        }
        const char *slash = strchr(p, '/');
        if (!slash) {
            break;
        }
        p = slash + 1;
    }

    memcpy(out, in, len + 1);
    return true;
}

static bool build_path(const sdcard_t *sd, const char *rel, const char *suffix, char *out, size_t out_sz)
{
    int n = snprintf(out, out_sz, "%s/%s%s", sd->mount_point, rel, suffix ? suffix : "");
    return (n > 0) && ((size_t)n < out_sz);
}

static void ensure_parent_dirs(const sdcard_t *sd, const char *full_path)
{
    char tmp[SD_MIRROR_PATH_BUF_SZ];
    size_t mp_len = strlen(sd->mount_point);
    size_t len = strlen(full_path);
    if (len >= sizeof(tmp) || len <= mp_len + 1) {
        return;
    }
    memcpy(tmp, full_path, len + 1);

    for (char *p = tmp + mp_len + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            (void)mkdir(tmp, 0775);
            *p = '/';
        }
    }
}

static int idx_find(const sd_mirror_idx_t *idx, const char *rel_path)
{
    for (uint16_t i = 0; i < idx->count; ++i) {
        if (strcmp(idx->entries[i].path, rel_path) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static esp_err_t idx_upsert(sd_mirror_idx_t *idx, const char *rel_path,
                            uint32_t size, uint32_t crc32, uint32_t flags)
{
    int pos = idx_find(idx, rel_path);
    if (pos < 0) {
        if (idx->count >= SD_MIRROR_MAX_FILES) {
            return ESP_ERR_NO_MEM;
        }
        pos = (int)idx->count++;
        strlcpy(idx->entries[pos].path, rel_path, sizeof(idx->entries[pos].path));
    }
    idx->entries[pos].size = size;
    idx->entries[pos].crc32 = crc32;
    idx->entries[pos].flags = flags;
    return ESP_OK;
}

static void idx_remove(sd_mirror_idx_t *idx, const char *rel_path)
{
    int pos = idx_find(idx, rel_path);
    if (pos < 0) {
        return;
    }
    uint16_t last = (uint16_t)(idx->count - 1U);
    if ((uint16_t)pos != last) {
        idx->entries[pos] = idx->entries[last];
    }
    memset(&idx->entries[last], 0, sizeof(idx->entries[last]));
    idx->count = last;
}

/* FatFs f_rename() fails if target exists, so safely stage via .bak */
static esp_err_t fat_atomic_replace(const char *tmp_path, const char *dst_path, const char *bak_path)
{
    struct stat st;
    bool had_dst = (stat(dst_path, &st) == 0);

    if (had_dst) {
        (void)unlink(bak_path);
        if (rename(dst_path, bak_path) != 0) {
            (void)unlink(tmp_path);
            return ESP_FAIL;
        }
    }

    if (rename(tmp_path, dst_path) != 0) {
        if (had_dst) {
            (void)rename(bak_path, dst_path);
        }
        (void)unlink(tmp_path);
        return ESP_FAIL;
    }

    if (had_dst) {
        (void)unlink(bak_path);
    }
    return ESP_OK;
}

static esp_err_t flush_and_sync(FILE *f)
{
    if (fflush(f) != 0 || ferror(f)) {
        return ESP_FAIL;
    }
    int fd = fileno(f);
    if (fd >= 0 && fsync(fd) != 0) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t write_file_atomic_slot(const sdcard_t *sd, const char *rel_path,
                                        const void *data, size_t len,
                                        bool verify_crc, uint32_t expected_crc)
{
    char dst[SD_MIRROR_PATH_BUF_SZ];
    char tmp[SD_MIRROR_PATH_BUF_SZ];
    char bak[SD_MIRROR_PATH_BUF_SZ];
    if (!build_path(sd, rel_path, "", dst, sizeof(dst)) ||
        !build_path(sd, rel_path, ".tmp", tmp, sizeof(tmp)) ||
        !build_path(sd, rel_path, ".bak", bak, sizeof(bak))) {
        return ESP_ERR_INVALID_SIZE;
    }

    ensure_parent_dirs(sd, dst);

    FILE *f = fopen(tmp, "wb");
    if (!f) {
        ESP_LOGE(TAG, "%s: fopen('%s') failed (errno=%d)", sd->label, tmp, errno);
        return ESP_FAIL;
    }

    if (len > 0 && fwrite(data, 1, len, f) != len) {
        fclose(f);
        (void)unlink(tmp);
        return ESP_FAIL;
    }

    esp_err_t ret = flush_and_sync(f);
    if (fclose(f) != 0) {
        ret = ESP_FAIL;
    }
    if (ret != ESP_OK) {
        (void)unlink(tmp);
        return ret;
    }

    ret = fat_atomic_replace(tmp, dst, bak);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "%s: atomic replace failed for '%s'", sd->label, rel_path);
        return ret;
    }

    if (verify_crc) {
        FILE *vf = fopen(dst, "rb");
        if (!vf) {
            return ESP_FAIL;
        }
        uint8_t *rbuf = malloc(SD_MIRROR_COPY_BUF_SZ);
        if (!rbuf) {
            fclose(vf);
            return ESP_ERR_NO_MEM;
        }
        uint32_t crc = 0;
        size_t total = 0;
        size_t n = 0;
        while ((n = fread(rbuf, 1, SD_MIRROR_COPY_BUF_SZ, vf)) > 0) {
            crc = crc32_update(crc, rbuf, n);
            total += n;
        }
        bool io_err = (ferror(vf) != 0);
        fclose(vf);
        free(rbuf);

        if (io_err || total != len || crc != expected_crc) {
            ESP_LOGE(TAG, "%s: read-back verify FAILED for '%s' (size %u/%u, crc %08" PRIX32 "/%08" PRIX32 ")",
                     sd->label, rel_path,
                     (unsigned)total, (unsigned)len, crc, expected_crc);
            return ESP_ERR_INVALID_CRC;
        }
    }

    return ESP_OK;
}

static esp_err_t file_calc_size_crc(const char *full_path, uint32_t *out_size, uint32_t *out_crc)
{
    FILE *f = fopen(full_path, "rb");
    if (!f) {
        return ESP_FAIL;
    }
    uint8_t *buf = malloc(SD_MIRROR_COPY_BUF_SZ);
    if (!buf) {
        fclose(f);
        return ESP_ERR_NO_MEM;
    }

    uint32_t crc = 0;
    uint32_t total = 0;
    size_t n = 0;
    while ((n = fread(buf, 1, SD_MIRROR_COPY_BUF_SZ, f)) > 0) {
        crc = crc32_update(crc, buf, n);
        total += (uint32_t)n;
    }
    bool io_err = (ferror(f) != 0);
    fclose(f);
    free(buf);

    if (io_err) {
        return ESP_FAIL;
    }
    if (out_size) *out_size = total;
    if (out_crc) *out_crc = crc;
    return ESP_OK;
}

static esp_err_t idx_save_slot(const sdcard_t *sd, sd_mirror_idx_t *idx)
{
    idx->magic = SD_MIRROR_IDX_MAGIC;
    idx->version = SD_MIRROR_IDX_VERSION;
    idx->idx_crc = idx_compute_crc(idx);

    size_t payload_sz = (size_t)((uint8_t *)&idx->entries[idx->count] - (uint8_t *)idx);
    return write_file_atomic_slot(sd, SD_MIRROR_META_FILE, idx, payload_sz, true,
                                  crc32_update(0, idx, payload_sz));
}

/* Returns ESP_OK if valid (or brand-new empty card), ESP_ERR_INVALID_CRC if corrupt */
static esp_err_t idx_load_slot(const sdcard_t *sd, sd_mirror_idx_t *idx)
{
    memset(idx, 0, sizeof(*idx));
    idx->magic = SD_MIRROR_IDX_MAGIC;
    idx->version = SD_MIRROR_IDX_VERSION;

    char meta_path[SD_MIRROR_PATH_BUF_SZ];
    char bak_path[SD_MIRROR_PATH_BUF_SZ];
    if (!build_path(sd, SD_MIRROR_META_FILE, "", meta_path, sizeof(meta_path)) ||
        !build_path(sd, SD_MIRROR_META_FILE, ".bak", bak_path, sizeof(bak_path))) {
        return ESP_ERR_INVALID_SIZE;
    }

    struct stat st;
    const char *read_path = meta_path;
    bool using_bak = false;
    if (stat(meta_path, &st) != 0) {
        if (stat(bak_path, &st) == 0) {
            read_path = bak_path;
            using_bak = true;
            ESP_LOGW(TAG, "%s: recovering manifest from .bak", sd->label);
        } else {
            return ESP_OK; // Fresh card without manifest yet
        }
    }

    size_t header_sz = offsetof(sd_mirror_idx_t, entries);
    if ((size_t)st.st_size < header_sz || (size_t)st.st_size > sizeof(*idx)) {
        return ESP_ERR_INVALID_CRC;
    }

    FILE *f = fopen(read_path, "rb");
    if (!f) {
        return ESP_FAIL;
    }
    size_t n = fread(idx, 1, (size_t)st.st_size, f);
    fclose(f);

    if (n < header_sz ||
        idx->magic != SD_MIRROR_IDX_MAGIC ||
        idx->version != SD_MIRROR_IDX_VERSION ||
        idx->count > SD_MIRROR_MAX_FILES) {
        memset(idx, 0, sizeof(*idx));
        return ESP_ERR_INVALID_CRC;
    }

    size_t expected_sz = header_sz + (size_t)idx->count * sizeof(sd_mirror_entry_t);
    if (n != expected_sz || idx->idx_crc != idx_compute_crc(idx)) {
        memset(idx, 0, sizeof(*idx));
        return ESP_ERR_INVALID_CRC;
    }

    if (using_bak) {
        (void)rename(bak_path, meta_path);
    }
    return ESP_OK;
}

static void refresh_slot_space(sd_mirror_t *m, int slot)
{
    uint32_t total_mb = 0;
    uint32_t free_mb = 0;
    if (sdcard_is_mounted(&m->sd[slot]) &&
        sdcard_get_space(&m->sd[slot], &total_mb, &free_mb) == ESP_OK) {
        m->status.slots[slot].total_mb = total_mb;
        m->status.slots[slot].free_mb = free_mb;
    } else {
        m->status.slots[slot].total_mb = 0;
        m->status.slots[slot].free_mb = 0;
    }
}

static void set_reason(sd_mirror_status_t *st, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

static void set_reason(sd_mirror_status_t *st, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    vsnprintf(st->last_reason, sizeof(st->last_reason), fmt, args);
    va_end(args);
}

static bool status_changed(const sd_mirror_status_t *a, const sd_mirror_status_t *b)
{
    if (a->health != b->health || a->primary_slot != b->primary_slot) {
        return true;
    }
    for (int i = 0; i < (int)SD_MIRROR_SLOTS; ++i) {
        if (a->slots[i].state != b->slots[i].state ||
            a->slots[i].role != b->slots[i].role) {
            return true;
        }
    }
    return false;
}

static void update_health_locked(sd_mirror_t *m)
{
    int healthy = 0;
    int primary = -1;
    uint64_t best_seq = 0;

    for (int i = 0; i < (int)SD_MIRROR_SLOTS; ++i) {
        m->status.slots[i].seq = m->idx[i]->seq;
        m->status.slots[i].file_count = m->idx[i]->count;
        m->status.slots[i].role = SD_ROLE_NONE;
        if (m->status.slots[i].state == SD_SLOT_HEALTHY) {
            healthy++;
            if (primary < 0 || m->idx[i]->seq > best_seq) {
                primary = i;
                best_seq = m->idx[i]->seq;
            }
        }
    }

    if (primary < 0) {
        // Fallback: allow a DEGRADED mounted slot to serve reads/writes if it is the only card
        for (int i = 0; i < (int)SD_MIRROR_SLOTS; ++i) {
            if (m->status.slots[i].state == SD_SLOT_DEGRADED && sdcard_is_mounted(&m->sd[i])) {
                if (primary < 0 || m->idx[i]->seq > best_seq) {
                    primary = i;
                    best_seq = m->idx[i]->seq;
                }
            }
        }
    }

    if (primary >= 0) {
        m->status.slots[primary].role = SD_ROLE_PRIMARY;
        int other = primary ^ 1;
        if (sdcard_is_mounted(&m->sd[other]) &&
            (m->status.slots[other].state == SD_SLOT_HEALTHY ||
             m->status.slots[other].state == SD_SLOT_DEGRADED)) {
            m->status.slots[other].role = SD_ROLE_REPLICA;
        }
    }

    m->status.primary_slot = (int8_t)primary;
    if (healthy == (int)SD_MIRROR_SLOTS) {
        m->status.health = SD_MIRROR_OK;
        set_reason(&m->status, "Both cards healthy");
    } else if (primary >= 0) {
        m->status.health = SD_MIRROR_DEGRADED;
    } else {
        m->status.health = SD_MIRROR_CRITICAL;
        set_reason(&m->status, "No healthy SD card");
    }
}

static void notify_if_changed(sd_mirror_t *m, const sd_mirror_status_t *prev,
                              sd_mirror_status_t *snapshot, bool *should_notify)
{
    *should_notify = (m->cfg.status_cb != NULL) && status_changed(prev, &m->status);
    if (*should_notify) {
        *snapshot = m->status;
    }
}

static void mark_slot_failed_locked(sd_mirror_t *m, int slot, esp_err_t err, const char *reason)
{
    m->status.slots[slot].state = SD_SLOT_FAILED;
    m->status.slots[slot].last_err = err;
    m->last_probe_ms[slot] = now_ms();
    set_reason(&m->status, "%s %s", m->sd[slot].label, reason);
    ESP_LOGE(TAG, "Slot fault: %s %s (%s)", m->sd[slot].label, reason, esp_err_to_name(err));
    (void)sdcard_unmount(&m->sd[slot]);
    refresh_slot_space(m, slot);
    update_health_locked(m);
}

static esp_err_t copy_file_slot(const sdcard_t *src_sd, const sdcard_t *dst_sd,
                                const sd_mirror_entry_t *entry)
{
    char src_path[SD_MIRROR_PATH_BUF_SZ];
    char dst_path[SD_MIRROR_PATH_BUF_SZ];
    char tmp_path[SD_MIRROR_PATH_BUF_SZ];
    char bak_path[SD_MIRROR_PATH_BUF_SZ];
    if (!build_path(src_sd, entry->path, "", src_path, sizeof(src_path)) ||
        !build_path(dst_sd, entry->path, "", dst_path, sizeof(dst_path)) ||
        !build_path(dst_sd, entry->path, ".tmp", tmp_path, sizeof(tmp_path)) ||
        !build_path(dst_sd, entry->path, ".bak", bak_path, sizeof(bak_path))) {
        return ESP_ERR_INVALID_SIZE;
    }

    ensure_parent_dirs(dst_sd, dst_path);

    FILE *fin = fopen(src_path, "rb");
    if (!fin) {
        return ESP_FAIL;
    }
    FILE *fout = fopen(tmp_path, "wb");
    if (!fout) {
        fclose(fin);
        return ESP_FAIL;
    }

    uint8_t *buf = malloc(SD_MIRROR_COPY_BUF_SZ);
    if (!buf) {
        fclose(fin);
        fclose(fout);
        (void)unlink(tmp_path);
        return ESP_ERR_NO_MEM;
    }

    uint32_t crc = 0;
    uint32_t total = 0;
    size_t n = 0;
    esp_err_t ret = ESP_OK;

    while ((n = fread(buf, 1, SD_MIRROR_COPY_BUF_SZ, fin)) > 0) {
        if (fwrite(buf, 1, n, fout) != n) {
            ret = ESP_FAIL;
            break;
        }
        crc = crc32_update(crc, buf, n);
        total += (uint32_t)n;
    }
    if (ferror(fin)) {
        ret = ESP_FAIL;
    }
    free(buf);
    fclose(fin);

    if (ret == ESP_OK) {
        ret = flush_and_sync(fout);
    }
    if (fclose(fout) != 0) {
        ret = ESP_FAIL;
    }

    if (ret == ESP_OK && ((entry->flags & SD_ENTRY_FLAG_HAS_CRC) != 0)) {
        if (total != entry->size || crc != entry->crc32) {
            ret = ESP_ERR_INVALID_CRC;
        }
    }

    if (ret != ESP_OK) {
        (void)unlink(tmp_path);
        return ret;
    }

    return fat_atomic_replace(tmp_path, dst_path, bak_path);
}

static bool entry_matches_on_disk(const sdcard_t *dst_sd, const sd_mirror_idx_t *dst_idx,
                                  const sd_mirror_entry_t *e)
{
    int dpos = idx_find(dst_idx, e->path);
    if (dpos < 0) {
        return false;
    }
    const sd_mirror_entry_t *de = &dst_idx->entries[dpos];
    if (de->size != e->size || de->flags != e->flags || de->crc32 != e->crc32) {
        return false;
    }
    char dst_path[SD_MIRROR_PATH_BUF_SZ];
    struct stat st;
    if (!build_path(dst_sd, e->path, "", dst_path, sizeof(dst_path))) {
        return false;
    }
    return (stat(dst_path, &st) == 0) && ((uint32_t)st.st_size == e->size);
}

static esp_err_t sync_locked(sd_mirror_t *m)
{
    int s0_up = sdcard_is_mounted(&m->sd[0]);
    int s1_up = sdcard_is_mounted(&m->sd[1]);
    if (!s0_up || !s1_up) {
        return ESP_ERR_INVALID_STATE;
    }

    // Choose primary by highest valid seq; prefer already-HEALTHY slot on tie
    int src = 0;
    if (m->idx[1]->seq > m->idx[0]->seq) {
        src = 1;
    } else if (m->idx[0]->seq == m->idx[1]->seq &&
               m->status.slots[1].state == SD_SLOT_HEALTHY &&
               m->status.slots[0].state != SD_SLOT_HEALTHY) {
        src = 1;
    }
    int dst = src ^ 1;

    sd_mirror_idx_t *src_idx = m->idx[src];
    sd_mirror_idx_t *dst_idx = m->idx[dst];

    sd_mirror_event_t evt = {
        .type = SD_MIRROR_EVT_MISMATCH,
        .src_slot = (int8_t)src,
        .dst_slot = (int8_t)dst,
        .src_seq = src_idx->seq,
        .dst_seq = dst_idx->seq,
    };
    emit_progress(m, &evt);

    // Pre-count files that need copying for accurate progress reporting
    uint32_t to_copy = 0;
    for (uint16_t i = 0; i < src_idx->count; ++i) {
        if (!entry_matches_on_disk(&m->sd[dst], dst_idx, &src_idx->entries[i])) {
            to_copy++;
        }
    }

    ESP_LOGI(TAG, "Syncing %s (seq=%" PRIu64 ", %u files) -> %s (seq=%" PRIu64 ", %u files; %u to copy)",
             m->sd[src].label, src_idx->seq, src_idx->count,
             m->sd[dst].label, dst_idx->seq, dst_idx->count,
             (unsigned)to_copy);

    evt.type = SD_MIRROR_EVT_SYNC_START;
    evt.total = to_copy;
    evt.current = 0;
    evt.path = NULL;
    emit_progress(m, &evt);

    // 1. Delete files tracked in dst_idx that are no longer in src_idx
    for (uint16_t i = 0; i < dst_idx->count; ++i) {
        if (idx_find(src_idx, dst_idx->entries[i].path) < 0) {
            char old_path[SD_MIRROR_PATH_BUF_SZ];
            if (build_path(&m->sd[dst], dst_idx->entries[i].path, "", old_path, sizeof(old_path))) {
                (void)unlink(old_path);
            }
        }
    }

    // 2. Copy missing or mismatched files
    uint32_t copied = 0;
    for (uint16_t i = 0; i < src_idx->count; ++i) {
        const sd_mirror_entry_t *e = &src_idx->entries[i];
        if (entry_matches_on_disk(&m->sd[dst], dst_idx, e)) {
            continue;
        }

        evt.type = SD_MIRROR_EVT_SYNC_FILE;
        evt.current = copied + 1U;
        evt.total = to_copy;
        evt.path = e->path;
        emit_progress(m, &evt);

        esp_err_t ret = copy_file_slot(&m->sd[src], &m->sd[dst], e);
        if (ret == ESP_ERR_INVALID_CRC) {
            char sp[SD_MIRROR_PATH_BUF_SZ];
            uint32_t sz = 0, crc = 0;
            if (build_path(&m->sd[src], e->path, "", sp, sizeof(sp)) &&
                (file_calc_size_crc(sp, &sz, &crc) != ESP_OK || sz != e->size || crc != e->crc32)) {
                mark_slot_failed_locked(m, src, ESP_ERR_INVALID_CRC, "CRC error during sync");
            } else {
                mark_slot_failed_locked(m, dst, ESP_ERR_INVALID_CRC, "CRC error during sync");
            }
            return ret;
        }
        if (ret != ESP_OK) {
            mark_slot_failed_locked(m, dst, ret, "sync copy failed");
            return ret;
        }
        copied++;
    }

    // 3. Commit matching manifest to dst
    *dst_idx = *src_idx;
    esp_err_t ret = idx_save_slot(&m->sd[dst], dst_idx);
    if (ret != ESP_OK) {
        mark_slot_failed_locked(m, dst, ret, "manifest write failed");
        return ret;
    }

    m->status.slots[src].state = SD_SLOT_HEALTHY;
    m->status.slots[src].last_err = ESP_OK;
    m->status.slots[dst].state = SD_SLOT_HEALTHY;
    m->status.slots[dst].last_err = ESP_OK;
    refresh_slot_space(m, src);
    refresh_slot_space(m, dst);
    update_health_locked(m);

    evt.type = SD_MIRROR_EVT_SYNC_DONE;
    evt.current = copied;
    evt.total = copied;
    evt.src_seq = src_idx->seq;
    evt.dst_seq = dst_idx->seq;
    evt.path = NULL;
    emit_progress(m, &evt);

    ESP_LOGI(TAG, "Mirror sync complete (%u file(s) copied, seq=%" PRIu64 ")",
             (unsigned)copied, src_idx->seq);
    return ESP_OK;
}

typedef struct {
    sd_mirror_t *m;
    const sdcard_t *sd;
    int slot;
    sd_mirror_idx_t *new_idx;
} rescan_ctx_t;

static esp_err_t rescan_dir_recursive(rescan_ctx_t *ctx, const char *rel_prefix, uint8_t depth)
{
    if (depth > SD_MIRROR_MAX_DEPTH) {
        ESP_LOGW(TAG, "%s: max rescan depth reached at '%s'", ctx->sd->label, rel_prefix);
        return ESP_OK;
    }

    char dir_path[SD_MIRROR_PATH_BUF_SZ];
    int dn = (rel_prefix[0] == '\0')
        ? snprintf(dir_path, sizeof(dir_path), "%s", ctx->sd->mount_point)
        : snprintf(dir_path, sizeof(dir_path), "%s/%s", ctx->sd->mount_point, rel_prefix);
    if (dn <= 0 || (size_t)dn >= sizeof(dir_path)) {
        return ESP_ERR_INVALID_SIZE;
    }

    DIR *dir = opendir(dir_path);
    if (!dir) {
        ESP_LOGE(TAG, "%s: opendir('%s') failed (errno=%d)", ctx->sd->label, dir_path, errno);
        return ESP_FAIL;
    }

    esp_err_t ret = ESP_OK;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (is_ignored_name(ent->d_name)) {
            continue;
        }

        char child_rel[SD_MIRROR_MAX_PATH];
        int rn = (rel_prefix[0] == '\0')
            ? snprintf(child_rel, sizeof(child_rel), "%s", ent->d_name)
            : snprintf(child_rel, sizeof(child_rel), "%s/%s", rel_prefix, ent->d_name);
        if (rn <= 0 || (size_t)rn >= sizeof(child_rel)) {
            ESP_LOGW(TAG, "%s: skipping overly long path '%s/%s'",
                     ctx->sd->label, rel_prefix, ent->d_name);
            continue;
        }

        char full_path[SD_MIRROR_PATH_BUF_SZ];
        if (!build_path(ctx->sd, child_rel, "", full_path, sizeof(full_path))) {
            continue;
        }

        struct stat st;
        if (stat(full_path, &st) != 0) {
            continue;
        }

        if (S_ISDIR(st.st_mode)) {
            ret = rescan_dir_recursive(ctx, child_rel, (uint8_t)(depth + 1U));
            if (ret != ESP_OK) {
                break;
            }
        } else if (S_ISREG(st.st_mode)) {
            uint32_t size = 0;
            uint32_t crc = 0;
            ret = file_calc_size_crc(full_path, &size, &crc);
            if (ret != ESP_OK) {
                ESP_LOGE(TAG, "%s: failed hashing '%s'", ctx->sd->label, child_rel);
                break;
            }
            ret = idx_upsert(ctx->new_idx, child_rel, size, crc, SD_ENTRY_FLAG_HAS_CRC);
            if (ret != ESP_OK) {
                ESP_LOGE(TAG, "%s: manifest full (max=%u files)",
                         ctx->sd->label, (unsigned)SD_MIRROR_MAX_FILES);
                break;
            }

            sd_mirror_event_t evt = {
                .type = SD_MIRROR_EVT_RESCAN_FILE,
                .src_slot = (int8_t)ctx->slot,
                .dst_slot = -1,
                .current = ctx->new_idx->count,
                .total = 0,
                .path = child_rel,
            };
            emit_progress(ctx->m, &evt);
        }
    }

    closedir(dir);
    return ret;
}

static esp_err_t probe_and_load_slot_locked(sd_mirror_t *m, int slot)
{
    m->last_probe_ms[slot] = now_ms();
    esp_err_t ret = sdcard_mount(&m->sd[slot]);
    if (ret != ESP_OK) {
        m->status.slots[slot].state = SD_SLOT_OFFLINE;
        m->status.slots[slot].last_err = ret;
        refresh_slot_space(m, slot);
        return ret;
    }

    esp_err_t lret = idx_load_slot(&m->sd[slot], m->idx[slot]);
    if (lret == ESP_ERR_INVALID_CRC) {
        m->status.slots[slot].state = SD_SLOT_DEGRADED;
        m->status.slots[slot].last_err = lret;
        set_reason(&m->status, "%s manifest corrupt", m->sd[slot].label);
        ESP_LOGW(TAG, "%s manifest corrupt; marked DEGRADED", m->sd[slot].label);
    } else if (lret != ESP_OK) {
        mark_slot_failed_locked(m, slot, lret, "manifest read error");
        return lret;
    } else {
        m->status.slots[slot].state = SD_SLOT_HEALTHY;
        m->status.slots[slot].last_err = ESP_OK;
    }

    refresh_slot_space(m, slot);
    return ESP_OK;
}

esp_err_t sd_mirror_init(sd_mirror_t *m,
                         const sdcard_t *sd1,
                         const sdcard_t *sd2,
                         const sd_mirror_cfg_t *cfg)
{
    if (!m || !sd1 || !sd2) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(m, 0, sizeof(*m));
    m->sd[0] = *sd1;
    m->sd[1] = *sd2;
    m->sd[0].card = NULL;
    m->sd[0].mounted = false;
    m->sd[0].raw_attached = false;
    m->sd[0].raw_handle = -1;
    m->sd[1].card = NULL;
    m->sd[1].mounted = false;
    m->sd[1].raw_attached = false;
    m->sd[1].raw_handle = -1;

    if (cfg) {
        m->cfg = *cfg;
    } else {
        m->cfg.verify_after_write = true;
    }
    if (m->cfg.retry_interval_ms == 0) {
        m->cfg.retry_interval_ms = SD_MIRROR_DEFAULT_RETRY_MS;
    }

    m->lock = xSemaphoreCreateMutex();
    if (!m->lock) {
        return ESP_ERR_NO_MEM;
    }

    for (int i = 0; i < (int)SD_MIRROR_SLOTS; ++i) {
        m->idx[i] = calloc(1, sizeof(sd_mirror_idx_t));
        if (!m->idx[i]) {
            sd_mirror_deinit(m);
            return ESP_ERR_NO_MEM;
        }
        strlcpy(m->status.slots[i].label, m->sd[i].label, sizeof(m->status.slots[i].label));
        m->status.slots[i].state = SD_SLOT_OFFLINE;
        m->status.slots[i].role = SD_ROLE_NONE;
    }

    m->status.primary_slot = -1;
    m->status.health = SD_MIRROR_CRITICAL;
    set_reason(&m->status, "Not mounted");
    m->initialized = true;
    return ESP_OK;
}

void sd_mirror_deinit(sd_mirror_t *m)
{
    if (!m) {
        return;
    }
    if (m->initialized) {
        (void)sd_mirror_unmount(m);
    }
    for (int i = 0; i < (int)SD_MIRROR_SLOTS; ++i) {
        if (m->idx[i]) {
            free(m->idx[i]);
            m->idx[i] = NULL;
        }
    }
    if (m->lock) {
        vSemaphoreDelete(m->lock);
        m->lock = NULL;
    }
    m->initialized = false;
}

esp_err_t sd_mirror_mount(sd_mirror_t *m)
{
    if (!m || !m->initialized) {
        return ESP_ERR_INVALID_ARG;
    }

    sd_mirror_status_t snapshot;
    bool do_notify = false;
    esp_err_t ret = ESP_OK;

    xSemaphoreTake(m->lock, portMAX_DELAY);
    sd_mirror_status_t prev = m->status;

    for (int i = 0; i < (int)SD_MIRROR_SLOTS; ++i) {
        (void)probe_and_load_slot_locked(m, i);
    }

    bool s0_up = sdcard_is_mounted(&m->sd[0]);
    bool s1_up = sdcard_is_mounted(&m->sd[1]);

    if (s0_up && s1_up) {
        if (m->idx[0]->seq != m->idx[1]->seq ||
            m->idx[0]->count != m->idx[1]->count ||
            m->status.slots[0].state != SD_SLOT_HEALTHY ||
            m->status.slots[1].state != SD_SLOT_HEALTHY) {
            (void)sync_locked(m);
        }
    } else if (s0_up && !s1_up) {
        set_reason(&m->status, "%s missing", m->sd[1].label);
    } else if (!s0_up && s1_up) {
        set_reason(&m->status, "%s missing", m->sd[0].label);
    }

    update_health_locked(m);
    if (m->status.health == SD_MIRROR_CRITICAL) {
        ret = ESP_FAIL;
    }
    notify_if_changed(m, &prev, &snapshot, &do_notify);
    xSemaphoreGive(m->lock);

    if (do_notify) {
        m->cfg.status_cb(&snapshot, m->cfg.user_ctx);
    }
    return ret;
}

esp_err_t sd_mirror_unmount(sd_mirror_t *m)
{
    if (!m || !m->initialized) {
        return ESP_ERR_INVALID_ARG;
    }

    sd_mirror_status_t snapshot;
    bool do_notify = false;

    xSemaphoreTake(m->lock, portMAX_DELAY);
    sd_mirror_status_t prev = m->status;

    for (int i = 0; i < (int)SD_MIRROR_SLOTS; ++i) {
        (void)sdcard_unmount(&m->sd[i]);
        m->status.slots[i].state = SD_SLOT_OFFLINE;
        refresh_slot_space(m, i);
    }
    update_health_locked(m);
    set_reason(&m->status, "Unmounted");
    notify_if_changed(m, &prev, &snapshot, &do_notify);
    xSemaphoreGive(m->lock);

    if (do_notify) {
        m->cfg.status_cb(&snapshot, m->cfg.user_ctx);
    }
    return ESP_OK;
}

esp_err_t sd_mirror_poll(sd_mirror_t *m)
{
    if (!m || !m->initialized) {
        return ESP_ERR_INVALID_ARG;
    }

    sd_mirror_status_t snapshot;
    bool do_notify = false;
    bool need_sync = false;
    uint32_t t = now_ms();

    xSemaphoreTake(m->lock, portMAX_DELAY);
    sd_mirror_status_t prev = m->status;

    for (int i = 0; i < (int)SD_MIRROR_SLOTS; ++i) {
        if (m->status.slots[i].state == SD_SLOT_OFFLINE ||
            m->status.slots[i].state == SD_SLOT_FAILED) {
            if ((uint32_t)(t - m->last_probe_ms[i]) >= m->cfg.retry_interval_ms) {
                if (probe_and_load_slot_locked(m, i) == ESP_OK) {
                    need_sync = true;
                }
            }
        } else if (m->status.slots[i].state == SD_SLOT_DEGRADED) {
            need_sync = true;
        }
    }

    if (need_sync && sdcard_is_mounted(&m->sd[0]) && sdcard_is_mounted(&m->sd[1])) {
        (void)sync_locked(m);
    }

    update_health_locked(m);
    notify_if_changed(m, &prev, &snapshot, &do_notify);
    xSemaphoreGive(m->lock);

    if (do_notify) {
        m->cfg.status_cb(&snapshot, m->cfg.user_ctx);
    }
    return ESP_OK;
}

esp_err_t sd_mirror_sync(sd_mirror_t *m)
{
    if (!m || !m->initialized) {
        return ESP_ERR_INVALID_ARG;
    }

    sd_mirror_status_t snapshot;
    bool do_notify = false;

    xSemaphoreTake(m->lock, portMAX_DELAY);
    sd_mirror_status_t prev = m->status;
    esp_err_t ret = sync_locked(m);
    notify_if_changed(m, &prev, &snapshot, &do_notify);
    xSemaphoreGive(m->lock);

    if (do_notify) {
        m->cfg.status_cb(&snapshot, m->cfg.user_ctx);
    }
    return ret;
}

esp_err_t sd_mirror_rescan_slot(sd_mirror_t *m, int slot, bool auto_sync)
{
    if (!m || !m->initialized || slot < 0 || slot >= (int)SD_MIRROR_SLOTS) {
        return ESP_ERR_INVALID_ARG;
    }

    sd_mirror_status_t snapshot;
    bool do_notify = false;

    xSemaphoreTake(m->lock, portMAX_DELAY);
    if (!sdcard_is_mounted(&m->sd[slot])) {
        xSemaphoreGive(m->lock);
        return ESP_ERR_INVALID_STATE;
    }

    sd_mirror_status_t prev = m->status;
    sd_mirror_idx_t *new_idx = calloc(1, sizeof(sd_mirror_idx_t));
    if (!new_idx) {
        xSemaphoreGive(m->lock);
        return ESP_ERR_NO_MEM;
    }

    sd_mirror_event_t evt = {
        .type = SD_MIRROR_EVT_RESCAN_START,
        .src_slot = (int8_t)slot,
        .dst_slot = -1,
    };
    emit_progress(m, &evt);

    rescan_ctx_t ctx = {
        .m = m,
        .sd = &m->sd[slot],
        .slot = slot,
        .new_idx = new_idx,
    };

    esp_err_t ret = rescan_dir_recursive(&ctx, "", 0);
    if (ret == ESP_OK) {
        uint64_t next_seq = 0;
        for (int i = 0; i < (int)SD_MIRROR_SLOTS; ++i) {
            if (m->idx[i]->seq > next_seq) {
                next_seq = m->idx[i]->seq;
            }
        }
        new_idx->seq = next_seq + 1U;
        new_idx->magic = SD_MIRROR_IDX_MAGIC;
        new_idx->version = SD_MIRROR_IDX_VERSION;

        ret = idx_save_slot(&m->sd[slot], new_idx);
        if (ret == ESP_OK) {
            *m->idx[slot] = *new_idx;
            m->status.slots[slot].state = SD_SLOT_HEALTHY;
            m->status.slots[slot].last_err = ESP_OK;
            refresh_slot_space(m, slot);

            evt.type = SD_MIRROR_EVT_RESCAN_DONE;
            evt.total = new_idx->count;
            evt.src_seq = new_idx->seq;
            evt.path = NULL;
            emit_progress(m, &evt);

            ESP_LOGI(TAG, "%s rescan complete: %u file(s), new seq=%" PRIu64,
                     m->sd[slot].label, new_idx->count, new_idx->seq);

            if (auto_sync && sdcard_is_mounted(&m->sd[slot ^ 1])) {
                m->status.slots[slot ^ 1].state = SD_SLOT_DEGRADED;
                (void)sync_locked(m);
            }
        } else {
            mark_slot_failed_locked(m, slot, ret, "manifest write failed");
        }
    } else {
        ESP_LOGE(TAG, "%s rescan failed: %s", m->sd[slot].label, esp_err_to_name(ret));
    }

    free(new_idx);
    update_health_locked(m);
    notify_if_changed(m, &prev, &snapshot, &do_notify);
    xSemaphoreGive(m->lock);

    if (do_notify) {
        m->cfg.status_cb(&snapshot, m->cfg.user_ctx);
    }
    return ret;
}

esp_err_t sd_mirror_write_file(sd_mirror_t *m, const char *rel_path, const void *data, size_t len)
{
    if (!m || !m->initialized || (len > 0 && !data)) {
        return ESP_ERR_INVALID_ARG;
    }

    char clean_path[SD_MIRROR_MAX_PATH];
    if (!normalize_rel_path(rel_path, clean_path, sizeof(clean_path))) {
        return ESP_ERR_INVALID_ARG;
    }

    uint32_t crc = (len > 0) ? crc32_update(0, data, len) : 0;
    sd_mirror_status_t snapshot;
    bool do_notify = false;
    int successes = 0;

    xSemaphoreTake(m->lock, portMAX_DELAY);
    sd_mirror_status_t prev = m->status;

    if (m->status.primary_slot < 0) {
        xSemaphoreGive(m->lock);
        return ESP_ERR_INVALID_STATE;
    }

    int first = m->status.primary_slot;
    int order[SD_MIRROR_SLOTS] = { first, first ^ 1 };

    uint64_t next_seq = 0;
    for (int i = 0; i < (int)SD_MIRROR_SLOTS; ++i) {
        if (m->idx[i]->seq > next_seq) {
            next_seq = m->idx[i]->seq;
        }
    }
    next_seq++;

    for (int k = 0; k < (int)SD_MIRROR_SLOTS; ++k) {
        int slot = order[k];
        if (!sdcard_is_mounted(&m->sd[slot])) {
            continue;
        }

        esp_err_t wret = write_file_atomic_slot(&m->sd[slot], clean_path, data, len,
                                                m->cfg.verify_after_write, crc);
        if (wret != ESP_OK) {
            mark_slot_failed_locked(m, slot, wret, "write error");
            continue;
        }

        wret = idx_upsert(m->idx[slot], clean_path, (uint32_t)len, crc, SD_ENTRY_FLAG_HAS_CRC);
        if (wret != ESP_OK) {
            xSemaphoreGive(m->lock);
            return wret;
        }
        m->idx[slot]->seq = next_seq;
        wret = idx_save_slot(&m->sd[slot], m->idx[slot]);
        if (wret != ESP_OK) {
            mark_slot_failed_locked(m, slot, wret, "manifest commit error");
            continue;
        }

        m->status.slots[slot].last_err = ESP_OK;
        refresh_slot_space(m, slot);
        successes++;
    }

    update_health_locked(m);
    if (successes == 1) {
        int bad = sdcard_is_mounted(&m->sd[0]) ? 1 : 0;
        if (m->status.slots[bad].state == SD_SLOT_OFFLINE) {
            set_reason(&m->status, "%s offline (single-card write)", m->sd[bad].label);
        }
    }
    notify_if_changed(m, &prev, &snapshot, &do_notify);
    xSemaphoreGive(m->lock);

    if (do_notify) {
        m->cfg.status_cb(&snapshot, m->cfg.user_ctx);
    }
    return (successes > 0) ? ESP_OK : ESP_FAIL;
}

esp_err_t sd_mirror_read_file(sd_mirror_t *m, const char *rel_path, void *buf, size_t max_len, size_t *out_len)
{
    if (!m || !m->initialized || !buf) {
        return ESP_ERR_INVALID_ARG;
    }

    char clean_path[SD_MIRROR_MAX_PATH];
    if (!normalize_rel_path(rel_path, clean_path, sizeof(clean_path))) {
        return ESP_ERR_INVALID_ARG;
    }

    sd_mirror_status_t snapshot;
    bool do_notify = false;
    esp_err_t ret = ESP_ERR_NOT_FOUND;

    xSemaphoreTake(m->lock, portMAX_DELAY);
    sd_mirror_status_t prev = m->status;

    if (m->status.primary_slot < 0) {
        xSemaphoreGive(m->lock);
        return ESP_ERR_INVALID_STATE;
    }

    int first = m->status.primary_slot;
    int order[SD_MIRROR_SLOTS] = { first, first ^ 1 };

    for (int k = 0; k < (int)SD_MIRROR_SLOTS; ++k) {
        int slot = order[k];
        if (!sdcard_is_mounted(&m->sd[slot])) {
            continue;
        }

        char full[SD_MIRROR_PATH_BUF_SZ];
        char bak[SD_MIRROR_PATH_BUF_SZ];
        if (!build_path(&m->sd[slot], clean_path, "", full, sizeof(full)) ||
            !build_path(&m->sd[slot], clean_path, ".bak", bak, sizeof(bak))) {
            ret = ESP_ERR_INVALID_SIZE;
            break;
        }

        struct stat st;
        const char *read_path = full;
        if (stat(full, &st) != 0) {
            if (stat(bak, &st) == 0) {
                read_path = bak;
                ESP_LOGW(TAG, "%s: recovering '%s' from .bak", m->sd[slot].label, clean_path);
            } else {
                ret = ESP_ERR_NOT_FOUND;
                continue;
            }
        }

        if ((size_t)st.st_size > max_len) {
            ret = ESP_ERR_INVALID_SIZE;
            break;
        }

        FILE *f = fopen(read_path, "rb");
        if (!f) {
            mark_slot_failed_locked(m, slot, ESP_FAIL, "read open error");
            ret = ESP_FAIL;
            continue;
        }

        size_t n = fread(buf, 1, (size_t)st.st_size, f);
        bool io_err = (ferror(f) != 0);
        fclose(f);

        if (io_err || n != (size_t)st.st_size) {
            mark_slot_failed_locked(m, slot, ESP_FAIL, "read error");
            ret = ESP_FAIL;
            continue;
        }

        // Verify size & CRC32 against manifest if present
        int epos = idx_find(m->idx[slot], clean_path);
        if (epos >= 0) {
            const sd_mirror_entry_t *e = &m->idx[slot]->entries[epos];
            if ((uint32_t)n != e->size) {
                mark_slot_failed_locked(m, slot, ESP_ERR_INVALID_CRC, "file size mismatch");
                ret = ESP_ERR_INVALID_CRC;
                continue;
            }
            if ((e->flags & SD_ENTRY_FLAG_HAS_CRC) != 0) {
                uint32_t crc = (n > 0) ? crc32_update(0, buf, n) : 0;
                if (crc != e->crc32) {
                    mark_slot_failed_locked(m, slot, ESP_ERR_INVALID_CRC, "CRC32 mismatch");
                    ret = ESP_ERR_INVALID_CRC;
                    continue;
                }
            }
        }

        if (out_len) {
            *out_len = n;
        }
        ret = ESP_OK;
        break;
    }

    update_health_locked(m);
    notify_if_changed(m, &prev, &snapshot, &do_notify);
    xSemaphoreGive(m->lock);

    if (do_notify) {
        m->cfg.status_cb(&snapshot, m->cfg.user_ctx);
    }
    return ret;
}

esp_err_t sd_mirror_append_file(sd_mirror_t *m, const char *rel_path, const void *data, size_t len)
{
    if (!m || !m->initialized || !data || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    char clean_path[SD_MIRROR_MAX_PATH];
    if (!normalize_rel_path(rel_path, clean_path, sizeof(clean_path))) {
        return ESP_ERR_INVALID_ARG;
    }

    sd_mirror_status_t snapshot;
    bool do_notify = false;
    int successes = 0;

    xSemaphoreTake(m->lock, portMAX_DELAY);
    sd_mirror_status_t prev = m->status;

    if (m->status.primary_slot < 0) {
        xSemaphoreGive(m->lock);
        return ESP_ERR_INVALID_STATE;
    }

    int first = m->status.primary_slot;
    int order[SD_MIRROR_SLOTS] = { first, first ^ 1 };

    uint64_t next_seq = 0;
    for (int i = 0; i < (int)SD_MIRROR_SLOTS; ++i) {
        if (m->idx[i]->seq > next_seq) {
            next_seq = m->idx[i]->seq;
        }
    }
    next_seq++;

    for (int k = 0; k < (int)SD_MIRROR_SLOTS; ++k) {
        int slot = order[k];
        if (!sdcard_is_mounted(&m->sd[slot])) {
            continue;
        }

        char full[SD_MIRROR_PATH_BUF_SZ];
        if (!build_path(&m->sd[slot], clean_path, "", full, sizeof(full))) {
            xSemaphoreGive(m->lock);
            return ESP_ERR_INVALID_SIZE;
        }
        ensure_parent_dirs(&m->sd[slot], full);

        FILE *f = fopen(full, "ab");
        if (!f) {
            mark_slot_failed_locked(m, slot, ESP_FAIL, "append open error");
            continue;
        }
        esp_err_t aret = ESP_OK;
        if (fwrite(data, 1, len, f) != len) {
            aret = ESP_FAIL;
        } else {
            aret = flush_and_sync(f);
        }
        if (fclose(f) != 0) {
            aret = ESP_FAIL;
        }
        if (aret != ESP_OK) {
            mark_slot_failed_locked(m, slot, aret, "append write error");
            continue;
        }

        struct stat st;
        uint32_t new_size = (stat(full, &st) == 0) ? (uint32_t)st.st_size : 0;
        aret = idx_upsert(m->idx[slot], clean_path, new_size, 0, 0);
        if (aret != ESP_OK) {
            xSemaphoreGive(m->lock);
            return aret;
        }
        m->idx[slot]->seq = next_seq;
        aret = idx_save_slot(&m->sd[slot], m->idx[slot]);
        if (aret != ESP_OK) {
            mark_slot_failed_locked(m, slot, aret, "manifest commit error");
            continue;
        }

        refresh_slot_space(m, slot);
        successes++;
    }

    update_health_locked(m);
    notify_if_changed(m, &prev, &snapshot, &do_notify);
    xSemaphoreGive(m->lock);

    if (do_notify) {
        m->cfg.status_cb(&snapshot, m->cfg.user_ctx);
    }
    return (successes > 0) ? ESP_OK : ESP_FAIL;
}

esp_err_t sd_mirror_remove_file(sd_mirror_t *m, const char *rel_path)
{
    if (!m || !m->initialized) {
        return ESP_ERR_INVALID_ARG;
    }

    char clean_path[SD_MIRROR_MAX_PATH];
    if (!normalize_rel_path(rel_path, clean_path, sizeof(clean_path))) {
        return ESP_ERR_INVALID_ARG;
    }

    sd_mirror_status_t snapshot;
    bool do_notify = false;
    int successes = 0;

    xSemaphoreTake(m->lock, portMAX_DELAY);
    sd_mirror_status_t prev = m->status;

    if (m->status.primary_slot < 0) {
        xSemaphoreGive(m->lock);
        return ESP_ERR_INVALID_STATE;
    }

    uint64_t next_seq = 0;
    for (int i = 0; i < (int)SD_MIRROR_SLOTS; ++i) {
        if (m->idx[i]->seq > next_seq) {
            next_seq = m->idx[i]->seq;
        }
    }
    next_seq++;

    for (int slot = 0; slot < (int)SD_MIRROR_SLOTS; ++slot) {
        if (!sdcard_is_mounted(&m->sd[slot])) {
            continue;
        }

        char full[SD_MIRROR_PATH_BUF_SZ];
        if (!build_path(&m->sd[slot], clean_path, "", full, sizeof(full))) {
            continue;
        }

        if (unlink(full) != 0 && errno != ENOENT) {
            mark_slot_failed_locked(m, slot, ESP_FAIL, "remove error");
            continue;
        }

        idx_remove(m->idx[slot], clean_path);
        m->idx[slot]->seq = next_seq;
        esp_err_t ret = idx_save_slot(&m->sd[slot], m->idx[slot]);
        if (ret != ESP_OK) {
            mark_slot_failed_locked(m, slot, ret, "manifest commit error");
            continue;
        }

        refresh_slot_space(m, slot);
        successes++;
    }

    update_health_locked(m);
    notify_if_changed(m, &prev, &snapshot, &do_notify);
    xSemaphoreGive(m->lock);

    if (do_notify) {
        m->cfg.status_cb(&snapshot, m->cfg.user_ctx);
    }
    return (successes > 0) ? ESP_OK : ESP_FAIL;
}

esp_err_t sd_mirror_get_status(sd_mirror_t *m, sd_mirror_status_t *out_status)
{
    if (!m || !m->initialized || !out_status) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(m->lock, portMAX_DELAY);
    *out_status = m->status;
    xSemaphoreGive(m->lock);
    return ESP_OK;
}

const char *sd_mirror_health_str(sd_mirror_health_t health)
{
    switch (health) {
        case SD_MIRROR_OK:       return "OK";
        case SD_MIRROR_DEGRADED: return "DEGRADED";
        case SD_MIRROR_CRITICAL: return "CRITICAL";
        default:                 return "UNKNOWN";
    }
}

const char *sd_mirror_slot_state_str(sd_slot_state_t state)
{
    switch (state) {
        case SD_SLOT_OFFLINE:  return "OFF";
        case SD_SLOT_HEALTHY:  return "OK";
        case SD_SLOT_DEGRADED: return "DEG";
        case SD_SLOT_FAILED:   return "ERR";
        default:               return "?";
    }
}

const char *sd_mirror_role_str(sd_slot_role_t role)
{
    switch (role) {
        case SD_ROLE_PRIMARY: return "PRIMARY";
        case SD_ROLE_REPLICA: return "REPLICA";
        default:              return "NONE";
    }
}
