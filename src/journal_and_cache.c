#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "lci.h"

#include <ctype.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dirent.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

/* =========================================================================
 * Internal Safe String, Path, OS & Hashing Helpers
 * ========================================================================= */

static void jc_str_copy(char *dst, size_t dst_cap, const char *src) {
    if (!dst || dst_cap == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= dst_cap) {
        n = dst_cap - 1;
    }
    if (n > 0) {
        memcpy(dst, src, n);
    }
    dst[n] = '\0';
}

static bool jc_is_sep(char c) {
    return c == '/' || c == '\\';
}

static void jc_join_path(char *dst, size_t dst_cap, const char *base, const char *rel) {
    if (!dst || dst_cap == 0) {
        return;
    }
    if (!base || !base[0]) {
        jc_str_copy(dst, dst_cap, rel ? rel : "");
        return;
    }
    if (!rel || !rel[0]) {
        jc_str_copy(dst, dst_cap, base);
        return;
    }
    size_t blen = strlen(base);
    while (blen > 0 && jc_is_sep(base[blen - 1])) {
        blen--;
    }
    while (*rel && jc_is_sep(*rel)) {
        rel++;
    }
    if (blen == 0) {
        snprintf(dst, dst_cap, "/%s", rel);
    } else {
        snprintf(dst, dst_cap, "%.*s/%s", (int)blen, base, rel);
    }
}

static bool jc_is_abs_path(const char *p) {
    if (!p || !p[0]) {
        return false;
    }
    if (jc_is_sep(p[0])) {
        return true;
    }
    if (isalpha((unsigned char)p[0]) && p[1] == ':') {
        return true;
    }
    return false;
}

static const char *jc_shared_dir(const lci_project_t *proj) {
    if (!proj) {
        return "";
    }
    if (proj->state_shared_dir[0]) {
        return proj->state_shared_dir;
    }
    return proj->state_local_dir;
}

static const char *jc_local_dir(const lci_project_t *proj) {
    if (!proj) {
        return "";
    }
    if (proj->state_local_dir[0]) {
        return proj->state_local_dir;
    }
    return proj->state_shared_dir;
}

static uint64_t jc_epoch_ms(void) {
#ifdef _WIN32
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t t100ns = ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
    const uint64_t epoch_diff = 116444736000000000ULL;
    if (t100ns >= epoch_diff) {
        return (t100ns - epoch_diff) / 10000ULL;
    }
    int64_t s = lci_epoch_sec();
    return s > 0 ? (uint64_t)s * 1000ULL : 0ULL;
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) == 0 && ts.tv_sec >= 0) {
        return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
    }
    int64_t s = lci_epoch_sec();
    return s > 0 ? (uint64_t)s * 1000ULL : 0ULL;
#endif
}

static unsigned long jc_get_pid(void) {
#ifdef _WIN32
    return (unsigned long)GetCurrentProcessId();
#else
    return (unsigned long)getpid();
#endif
}

#ifdef _WIN32
static bool jc_utf8_to_wide(const char *u8, wchar_t *out, int cap) {
    if (!u8 || !out || cap <= 0) {
        return false;
    }
    size_t ulen = strlen(u8);
    if (ulen >= 220u && ulen + 6u < 2048u &&
        isalpha((unsigned char)u8[0]) && u8[1] == ':' && (u8[2] == '/' || u8[2] == '\\') &&
        strncmp(u8, "\\\\?\\", 4u) != 0) {
        char ext[2048];
        memcpy(ext, "\\\\?\\", 4u);
        for (size_t i = 0; i < ulen; i++) ext[4u + i] = (u8[i] == '/') ? '\\' : u8[i];
        ext[4u + ulen] = '\0';
        return MultiByteToWideChar(CP_UTF8, 0, ext, -1, out, cap) > 0;
    }
    return MultiByteToWideChar(CP_UTF8, 0, u8, -1, out, cap) > 0;
}
#endif

static bool jc_unlink_file(const char *path) {
    if (!path || !path[0]) {
        return false;
    }
#ifdef _WIN32
    wchar_t wp[1024];
    if (!jc_utf8_to_wide(path, wp, 1024)) {
        return false;
    }
    return DeleteFileW(wp) != 0;
#else
    return unlink(path) == 0;
#endif
}

static bool jc_rename_replace(const char *old_path, const char *new_path) {
    if (!old_path || !new_path) {
        return false;
    }
#ifdef _WIN32
    wchar_t wold[1024];
    wchar_t wnew[1024];
    if (!jc_utf8_to_wide(old_path, wold, 1024) || !jc_utf8_to_wide(new_path, wnew, 1024)) {
        return false;
    }
    return MoveFileExW(wold, wnew, MOVEFILE_REPLACE_EXISTING) != 0;
#else
    return rename(old_path, new_path) == 0;
#endif
}

static bool jc_file_size(const char *path, uint64_t *out_size) {
    if (!path || !path[0]) {
        return false;
    }
#ifdef _WIN32
    wchar_t wp[1024];
    if (!jc_utf8_to_wide(path, wp, 1024)) {
        return false;
    }
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExW(wp, GetFileExInfoStandard, &fad)) {
        return false;
    }
    if ((fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return false;
    }
    if (out_size) {
        *out_size = ((uint64_t)fad.nFileSizeHigh << 32) | (uint64_t)fad.nFileSizeLow;
    }
    return true;
#else
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
        return false;
    }
    if (out_size) {
        *out_size = (uint64_t)st.st_size;
    }
    return true;
#endif
}

static bool jc_ends_with(const char *s, const char *suffix) {
    if (!s || !suffix) {
        return false;
    }
    size_t slen = strlen(s);
    size_t xlen = strlen(suffix);
    if (slen < xlen) {
        return false;
    }
    return memcmp(s + slen - xlen, suffix, xlen) == 0;
}

/* Directory walker callback */
typedef void (*jc_walk_cb_t)(const char *full_path, const char *name, uint64_t size_bytes, void *userdata);

static void jc_walk_dir(const char *dir_path, bool recursive, jc_walk_cb_t cb, void *userdata) {
    if (!dir_path || !dir_path[0] || !cb) {
        return;
    }
#ifdef _WIN32
    char pattern[1024];
    jc_join_path(pattern, sizeof(pattern), dir_path, "*");
    wchar_t wpat[1024];
    if (!jc_utf8_to_wide(pattern, wpat, 1024)) {
        return;
    }
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(wpat, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        return;
    }
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) {
            continue;
        }
        char cname[512];
        if (WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, cname, (int)sizeof(cname), NULL, NULL) <= 0) {
            continue;
        }
        char child[1024];
        jc_join_path(child, sizeof(child), dir_path, cname);
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            if (recursive) {
                jc_walk_dir(child, true, cb, userdata);
            }
        } else {
            uint64_t sz = ((uint64_t)fd.nFileSizeHigh << 32) | (uint64_t)fd.nFileSizeLow;
            cb(child, cname, sz, userdata);
        }
    } while (FindNextFileW(h, &fd) != 0);
    FindClose(h);
#else
    DIR *d = opendir(dir_path);
    if (!d) {
        return;
    }
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        char child[1024];
        jc_join_path(child, sizeof(child), dir_path, ent->d_name);
        struct stat st;
        if (stat(child, &st) != 0) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            if (recursive) {
                jc_walk_dir(child, true, cb, userdata);
            }
        } else if (S_ISREG(st.st_mode)) {
            cb(child, ent->d_name, (uint64_t)st.st_size, userdata);
        }
    }
    closedir(d);
#endif
}

/* =========================================================================
 * CRC32 Footer Verification & Escaping
 * ========================================================================= */

static bool jc_verify_crc32_footer(const char *data, size_t len, size_t *out_payload_len) {
    if (!data || len < 15) {
        return false;
    }
    if (data[len - 1] != '\n') {
        return false;
    }
    size_t end = len - 1;
    if (end > 0 && data[end - 1] == '\r') {
        end--;
    }
    size_t line_start = end;
    while (line_start > 0 && data[line_start - 1] != '\n') {
        line_start--;
    }
    size_t line_len = end - line_start;
    if (line_len != 14) {
        return false;
    }
    if (memcmp(data + line_start, "CRC32=", 6) != 0) {
        return false;
    }
    uint32_t expected_crc = 0;
    for (size_t i = 0; i < 8; i++) {
        char c = data[line_start + 6 + i];
        uint32_t nib = 0;
        if (c >= '0' && c <= '9') {
            nib = (uint32_t)(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            nib = (uint32_t)(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            nib = (uint32_t)(c - 'A' + 10);
        } else {
            return false;
        }
        expected_crc = (expected_crc << 4) | nib;
    }
    uint32_t actual_crc = lci_crc32(data, line_start);
    if (actual_crc != expected_crc) {
        return false;
    }
    if (out_payload_len) {
        *out_payload_len = line_start;
    }
    return true;
}

static void jc_append_crc32_footer(lci_buf_t *b) {
    uint32_t crc = lci_crc32(b->data ? b->data : "", b->len);
    lci_buf_append_fmt(b, "CRC32=%08X\n", (unsigned int)crc);
}

static void jc_append_tsv_escaped(lci_buf_t *b, const char *s) {
    if (!s) {
        return;
    }
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        if (c == '\\') {
            lci_buf_append_str(b, "\\\\");
        } else if (c == '\t') {
            lci_buf_append_str(b, "\\t");
        } else if (c == '\n') {
            lci_buf_append_str(b, "\\n");
        } else if (c == '\r') {
            lci_buf_append_str(b, "\\r");
        } else {
            lci_buf_append_char(b, (char)c);
        }
    }
}

static const char *jc_unescape_tsv_arena(lci_arena_t *a, const char *s) {
    if (!s || !s[0]) {
        return NULL;
    }
    size_t slen = strlen(s);
    char *out = (char *)lci_arena_alloc(a, slen + 1);
    size_t j = 0;
    for (size_t i = 0; i < slen; i++) {
        if (s[i] == '\\' && i + 1 < slen) {
            char nxt = s[i + 1];
            if (nxt == '\\') {
                out[j++] = '\\';
                i++;
            } else if (nxt == 't') {
                out[j++] = '\t';
                i++;
            } else if (nxt == 'n') {
                out[j++] = '\n';
                i++;
            } else if (nxt == 'r') {
                out[j++] = '\r';
                i++;
            } else {
                out[j++] = s[i];
            }
        } else {
            out[j++] = s[i];
        }
    }
    out[j] = '\0';
    return j > 0 ? out : NULL;
}

static size_t jc_split_tabs(char *line, char **fields, size_t max_fields) {
    size_t count = 0;
    if (!line || max_fields == 0) {
        return 0;
    }
    char *p = line;
    fields[count++] = p;
    while (*p && count < max_fields) {
        if (*p == '\t') {
            *p = '\0';
            fields[count++] = p + 1;
        }
        p++;
    }
    return count;
}

/* =========================================================================
 * Hash Tables for Fast Journal Folding & Event Deduplication
 * ========================================================================= */

static uint64_t jc_fnv1a(const char *s) {
    uint64_t h = 14695981039346656037ULL;
    if (!s) {
        return h;
    }
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        h ^= (uint64_t)(*p);
        h *= 1099511628211ULL;
    }
    return h;
}

typedef struct {
    char *key; /* heap-copied or arena string */
    size_t val;
    bool occupied;
} jc_task_slot_t;

typedef struct {
    jc_task_slot_t *slots;
    size_t cap;
    size_t count;
} jc_task_map_t;

static void jc_task_map_init(jc_task_map_t *m, size_t init_cap) {
    m->cap = init_cap < 64 ? 64 : init_cap;
    m->count = 0;
    m->slots = (jc_task_slot_t *)calloc(m->cap, sizeof(jc_task_slot_t));
}

static void jc_task_map_free(jc_task_map_t *m) {
    if (m->slots) {
        free(m->slots);
        m->slots = NULL;
    }
    m->cap = 0;
    m->count = 0;
}

static void jc_task_map_rehash(jc_task_map_t *m, size_t new_cap) {
    jc_task_slot_t *old = m->slots;
    size_t old_cap = m->cap;
    jc_task_slot_t *ns = (jc_task_slot_t *)calloc(new_cap, sizeof(jc_task_slot_t));
    if (!ns) {
        return;
    }
    m->slots = ns;
    m->cap = new_cap;
    m->count = 0;
    for (size_t i = 0; i < old_cap; i++) {
        if (old[i].occupied) {
            size_t idx = (size_t)(jc_fnv1a(old[i].key) & (uint64_t)(new_cap - 1));
            while (ns[idx].occupied) {
                idx = (idx + 1) & (new_cap - 1);
            }
            ns[idx] = old[i];
            m->count++;
        }
    }
    free(old);
}

static bool jc_task_map_find(const jc_task_map_t *m, const char *key, size_t *out_val) {
    if (!m->slots || m->cap == 0 || !key) {
        return false;
    }
    size_t idx = (size_t)(jc_fnv1a(key) & (uint64_t)(m->cap - 1));
    while (m->slots[idx].occupied) {
        if (strcmp(m->slots[idx].key, key) == 0) {
            if (out_val) {
                *out_val = m->slots[idx].val;
            }
            return true;
        }
        idx = (idx + 1) & (m->cap - 1);
    }
    return false;
}

static void jc_task_map_put(jc_task_map_t *m, char *key, size_t val) {
    if (!m->slots) {
        jc_task_map_init(m, 128);
    }
    if ((m->count + 1) * 2 >= m->cap) {
        jc_task_map_rehash(m, m->cap * 2);
    }
    size_t idx = (size_t)(jc_fnv1a(key) & (uint64_t)(m->cap - 1));
    while (m->slots[idx].occupied) {
        if (strcmp(m->slots[idx].key, key) == 0) {
            m->slots[idx].val = val;
            return;
        }
        idx = (idx + 1) & (m->cap - 1);
    }
    m->slots[idx].key = key;
    m->slots[idx].val = val;
    m->slots[idx].occupied = true;
    m->count++;
}

typedef struct {
    char id[65];
    bool occupied;
} jc_ev_slot_t;

typedef struct {
    jc_ev_slot_t *slots;
    size_t cap;
    size_t count;
    char **order_list; /* pointers or flat ring? store indices or strings for rollup */
    size_t order_cap;
    size_t order_count;
} jc_ev_set_t;

static void jc_ev_set_init(jc_ev_set_t *s, size_t init_cap) {
    s->cap = init_cap < 128 ? 128 : init_cap;
    s->count = 0;
    s->slots = (jc_ev_slot_t *)calloc(s->cap, sizeof(jc_ev_slot_t));
    s->order_cap = 256;
    s->order_count = 0;
    s->order_list = (char **)calloc(s->order_cap, sizeof(char *));
}

static void jc_ev_set_free(jc_ev_set_t *s) {
    if (s->slots) {
        free(s->slots);
        s->slots = NULL;
    }
    if (s->order_list) {
        for (size_t i = 0; i < s->order_count; i++) {
            free(s->order_list[i]);
        }
        free(s->order_list);
        s->order_list = NULL;
    }
    s->cap = 0;
    s->count = 0;
    s->order_cap = 0;
    s->order_count = 0;
}

static void jc_ev_set_rehash(jc_ev_set_t *s, size_t new_cap) {
    jc_ev_slot_t *old = s->slots;
    size_t old_cap = s->cap;
    jc_ev_slot_t *ns = (jc_ev_slot_t *)calloc(new_cap, sizeof(jc_ev_slot_t));
    if (!ns) {
        return;
    }
    s->slots = ns;
    s->cap = new_cap;
    s->count = 0;
    for (size_t i = 0; i < old_cap; i++) {
        if (old[i].occupied) {
            size_t idx = (size_t)(jc_fnv1a(old[i].id) & (uint64_t)(new_cap - 1));
            while (ns[idx].occupied) {
                idx = (idx + 1) & (new_cap - 1);
            }
            ns[idx] = old[i];
            s->count++;
        }
    }
    free(old);
}

/* Returns true if newly inserted, false if duplicate or invalid */
static bool jc_ev_set_insert(jc_ev_set_t *s, const char *ev_id) {
    if (!ev_id || !ev_id[0]) {
        return false;
    }
    if (!s->slots) {
        jc_ev_set_init(s, 256);
    }
    if ((s->count + 1) * 2 >= s->cap) {
        jc_ev_set_rehash(s, s->cap * 2);
    }
    size_t idx = (size_t)(jc_fnv1a(ev_id) & (uint64_t)(s->cap - 1));
    while (s->slots[idx].occupied) {
        if (strcmp(s->slots[idx].id, ev_id) == 0) {
            return false;
        }
        idx = (idx + 1) & (s->cap - 1);
    }
    jc_str_copy(s->slots[idx].id, sizeof(s->slots[idx].id), ev_id);
    s->slots[idx].occupied = true;
    s->count++;

    if (s->order_list) {
        if (s->order_count >= s->order_cap) {
            size_t ncap = s->order_cap * 2;
            char **nl = (char **)realloc(s->order_list, ncap * sizeof(char *));
            if (nl) {
                s->order_list = nl;
                s->order_cap = ncap;
            }
        }
        if (s->order_count < s->order_cap) {
            size_t len = strlen(ev_id);
            char *cp = (char *)malloc(len + 1);
            if (cp) {
                memcpy(cp, ev_id, len + 1);
                s->order_list[s->order_count++] = cp;
            }
        }
    }
    return true;
}

/* =========================================================================
 * Journal Loading, Folding, Rollup Compaction, and Listener Commit
 * ========================================================================= */

typedef struct {
    lci_task_hist_t *items;
    size_t count;
    size_t cap;
    jc_task_map_t map;
} jc_hist_vec_t;

static void jc_hist_vec_init(jc_hist_vec_t *v) {
    v->cap = 64;
    v->count = 0;
    v->items = (lci_task_hist_t *)calloc(v->cap, sizeof(lci_task_hist_t));
    jc_task_map_init(&v->map, 128);
}

static void jc_hist_vec_free(jc_hist_vec_t *v) {
    if (v->items) {
        free(v->items);
        v->items = NULL;
    }
    v->count = 0;
    v->cap = 0;
    jc_task_map_free(&v->map);
}

static lci_task_hist_t *jc_hist_vec_get_or_add(lci_arena_t *a, jc_hist_vec_t *v, const char *task_id) {
    size_t idx = 0;
    if (jc_task_map_find(&v->map, task_id, &idx)) {
        return &v->items[idx];
    }
    if (v->count >= v->cap) {
        size_t ncap = v->cap * 2;
        lci_task_hist_t *ni = (lci_task_hist_t *)realloc(v->items, ncap * sizeof(lci_task_hist_t));
        if (!ni) {
            return NULL;
        }
        v->items = ni;
        v->cap = ncap;
    }
    idx = v->count++;
    lci_task_hist_t *h = &v->items[idx];
    memset(h, 0, sizeof(*h));
    char *dup_id = lci_arena_strdup(a, task_id);
    h->task_id = dup_id;
    jc_task_map_put(&v->map, dup_id, idx);
    return h;
}

static lci_status_t jc_parse_status(const char *s) {
    if (!s || !s[0]) {
        return LCI_STATUS_UNKNOWN;
    }
    lci_status_t st = lci_status_from_str(s);
    if (st != LCI_STATUS_UNKNOWN) {
        return st;
    }
    if (strcmp(s, "pass") == 0) {
        return LCI_STATUS_PASSED;
    }
    if (strcmp(s, "fail") == 0) {
        return LCI_STATUS_FAILED;
    }
    if (strcmp(s, "timeout") == 0) {
        return LCI_STATUS_TIMED_OUT;
    }
    return LCI_STATUS_UNKNOWN;
}

static void jc_fold_event(
    lci_arena_t *a,
    jc_hist_vec_t *vec,
    const char *task_id,
    lci_status_t status,
    double wall_ms,
    double cpu_ms,
    double peak_ram_mb,
    const char *input_hash,
    const char *head_sha,
    int64_t epoch_s,
    const char *failure_reason,
    lci_journal_t *out
) {
    if (!task_id || !task_id[0]) {
        return;
    }
    lci_task_hist_t *h = jc_hist_vec_get_or_add(a, vec, task_id);
    if (!h) {
        return;
    }

    bool curr_passed = (status == LCI_STATUS_PASSED);
    bool curr_failed = (status == LCI_STATUS_FAILED || status == LCI_STATUS_TIMED_OUT);
    bool outcome_known = (curr_passed || curr_failed);

    if (outcome_known && h->runs > 0 &&
        h->last_input_hash[0] != '\0' &&
        input_hash && input_hash[0] != '\0' &&
        strcmp(h->last_input_hash, input_hash) == 0) {
        bool prev_failed = (h->consecutive_failures > 0) || ((h->ring_64 & 1ULL) == 0ULL && h->failures > 0);
        if (prev_failed != curr_failed) {
            h->same_hash_flips++;
        }
    }

    h->runs++;
    if (curr_failed) {
        h->failures++;
        h->consecutive_failures++;
        if (failure_reason && failure_reason[0]) {
            h->last_failure_reason = lci_arena_strdup(a, failure_reason);
        }
    } else if (curr_passed) {
        h->consecutive_failures = 0;
    }

    if (outcome_known) {
        h->ring_64 = (h->ring_64 << 1) | (curr_passed ? 1ULL : 0ULL);
    }

    if (h->runs == 1) {
        h->ewma_wall_ms = wall_ms;
        h->ewma_cpu_ms = cpu_ms;
    } else {
        h->ewma_wall_ms = 0.3 * wall_ms + 0.7 * h->ewma_wall_ms;
        h->ewma_cpu_ms = 0.3 * cpu_ms + 0.7 * h->ewma_cpu_ms;
    }
    if (peak_ram_mb > h->max_ram_mb) {
        h->max_ram_mb = peak_ram_mb;
    }

    h->flaky_candidate = (h->same_hash_flips >= 1 && h->failures >= 1 && h->failures < h->runs);

    if (outcome_known && input_hash && input_hash[0]) {
        jc_str_copy(h->last_input_hash, sizeof(h->last_input_hash), input_hash);
    }
    if (head_sha && head_sha[0]) {
        jc_str_copy(h->last_head_sha, sizeof(h->last_head_sha), head_sha);
        jc_str_copy(out->last_journal_head_sha, sizeof(out->last_journal_head_sha), head_sha);
    }
    if (epoch_s > h->last_epoch_s) {
        h->last_epoch_s = epoch_s;
    }
    if (epoch_s > out->last_journal_epoch_s) {
        out->last_journal_epoch_s = epoch_s;
    }
}

typedef struct {
    char *name;
    char *full_path;
    uint64_t size_bytes;
} jc_seg_file_t;

typedef struct {
    jc_seg_file_t *items;
    size_t count;
    size_t cap;
    uint64_t total_bytes;
} jc_seg_list_t;

static void jc_seg_collect_cb(const char *full_path, const char *name, uint64_t size_bytes, void *userdata) {
    jc_seg_list_t *list = (jc_seg_list_t *)userdata;
    if (!jc_ends_with(name, ".jseg")) {
        return;
    }
    if (list->count >= list->cap) {
        size_t ncap = list->cap == 0 ? 32 : list->cap * 2;
        jc_seg_file_t *ni = (jc_seg_file_t *)realloc(list->items, ncap * sizeof(jc_seg_file_t));
        if (!ni) {
            return;
        }
        list->items = ni;
        list->cap = ncap;
    }
    size_t nlen = strlen(name);
    size_t plen = strlen(full_path);
    char *nc = (char *)malloc(nlen + 1);
    char *pc = (char *)malloc(plen + 1);
    if (!nc || !pc) {
        free(nc);
        free(pc);
        return;
    }
    memcpy(nc, name, nlen + 1);
    memcpy(pc, full_path, plen + 1);
    list->items[list->count].name = nc;
    list->items[list->count].full_path = pc;
    list->items[list->count].size_bytes = size_bytes;
    list->count++;
    list->total_bytes += size_bytes;
}

static void jc_seg_list_free(jc_seg_list_t *list) {
    for (size_t i = 0; i < list->count; i++) {
        free(list->items[i].name);
        free(list->items[i].full_path);
    }
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
    list->total_bytes = 0;
}

static int jc_seg_cmp(const void *pa, const void *pb) {
    const jc_seg_file_t *sa = (const jc_seg_file_t *)pa;
    const jc_seg_file_t *sb = (const jc_seg_file_t *)pb;
    return strcmp(sa->name, sb->name);
}

static bool jc_parse_rollup_snap(
    lci_arena_t *a,
    const char *snap_path,
    jc_hist_vec_t *vec,
    jc_ev_set_t *ev_set,
    lci_journal_t *out
) {
    size_t len = 0;
    char *data = lci_read_file_arena(a, snap_path, &len);
    if (!data) {
        return false;
    }
    size_t payload_len = 0;
    if (!jc_verify_crc32_footer(data, len, &payload_len)) {
        return false;
    }
    data[payload_len] = '\0';

    bool header_ok = false;
    char *p = data;
    while (p < data + payload_len) {
        char *nl = strchr(p, '\n');
        char *next = nl ? (nl + 1) : (data + payload_len);
        if (nl) {
            *nl = '\0';
            if (nl > p && nl[-1] == '\r') {
                nl[-1] = '\0';
            }
        }
        if (p[0] == '\0') {
            p = next;
            continue;
        }
        char *fields[16];
        size_t nf = jc_split_tabs(p, fields, 16);
        if (!header_ok) {
            if (nf < 4 || strcmp(fields[0], "rollup_v1") != 0) {
                return false;
            }
            out->compacted_runs = (uint32_t)strtoul(fields[1], NULL, 10);
            out->last_journal_epoch_s = (int64_t)strtoll(fields[2], NULL, 10);
            jc_str_copy(out->last_journal_head_sha, sizeof(out->last_journal_head_sha), fields[3]);
            header_ok = true;
        } else if (strcmp(fields[0], "T") == 0 && nf >= 15) {
            const char *tid = jc_unescape_tsv_arena(a, fields[1]);
            if (tid && tid[0]) {
                lci_task_hist_t *h = jc_hist_vec_get_or_add(a, vec, tid);
                if (h) {
                    h->runs = (uint32_t)strtoul(fields[2], NULL, 10);
                    h->failures = (uint32_t)strtoul(fields[3], NULL, 10);
                    h->ring_64 = (uint64_t)strtoull(fields[4], NULL, 16);
                    h->ewma_wall_ms = strtod(fields[5], NULL);
                    h->ewma_cpu_ms = strtod(fields[6], NULL);
                    h->max_ram_mb = strtod(fields[7], NULL);
                    h->last_epoch_s = (int64_t)strtoll(fields[8], NULL, 10);
                    jc_str_copy(h->last_head_sha, sizeof(h->last_head_sha), fields[9]);
                    jc_str_copy(h->last_input_hash, sizeof(h->last_input_hash), fields[10]);
                    h->same_hash_flips = (uint32_t)strtoul(fields[11], NULL, 10);
                    h->consecutive_failures = (uint32_t)strtoul(fields[12], NULL, 10);
                    h->flaky_candidate = (fields[13][0] == '1');
                    h->last_failure_reason = jc_unescape_tsv_arena(a, fields[14]);
                }
            }
        } else if (strcmp(fields[0], "E") == 0 && nf >= 2) {
            jc_ev_set_insert(ev_set, fields[1]);
        }
        p = next;
    }
    return header_ok;
}

static bool jc_write_rollup_snap(
    const char *snap_path,
    uint32_t compacted_runs,
    const lci_journal_t *j,
    const jc_ev_set_t *ev_set,
    uint64_t max_journal_bytes
) {
    lci_buf_t buf;
    lci_buf_init(&buf, 4096);
    lci_buf_append_fmt(
        &buf,
        "rollup_v1\t%u\t%" PRId64 "\t%s\n",
        (unsigned int)compacted_runs,
        j->last_journal_epoch_s,
        j->last_journal_head_sha
    );

    for (size_t i = 0; i < j->count; i++) {
        const lci_task_hist_t *h = &j->entries[i];
        lci_buf_append_str(&buf, "T\t");
        jc_append_tsv_escaped(&buf, h->task_id);
        lci_buf_append_fmt(
            &buf,
            "\t%u\t%u\t%016" PRIx64 "\t%.3f\t%.3f\t%.3f\t%" PRId64 "\t%s\t%s\t%u\t%u\t%d\t",
            (unsigned int)h->runs,
            (unsigned int)h->failures,
            h->ring_64,
            h->ewma_wall_ms,
            h->ewma_cpu_ms,
            h->max_ram_mb,
            h->last_epoch_s,
            h->last_head_sha,
            h->last_input_hash,
            (unsigned int)h->same_hash_flips,
            (unsigned int)h->consecutive_failures,
            h->flaky_candidate ? 1 : 0
        );
        jc_append_tsv_escaped(&buf, h->last_failure_reason);
        lci_buf_append_char(&buf, '\n');
    }

    /* Keep bounded recent event_ids (at most 2048 and respecting max_journal_bytes) */
    if (ev_set && ev_set->order_count > 0) {
        size_t max_keep = 2048;
        size_t start = ev_set->order_count > max_keep ? (ev_set->order_count - max_keep) : 0;
        for (size_t i = start; i < ev_set->order_count; i++) {
            if (max_journal_bytes > 0 && buf.len + 96 >= max_journal_bytes) {
                break;
            }
            lci_buf_append_fmt(&buf, "E\t%s\n", ev_set->order_list[i]);
        }
    }

    jc_append_crc32_footer(&buf);
    bool ok = lci_atomic_write_file(snap_path, buf.data, buf.len);
    lci_buf_free(&buf);
    return ok;
}

static void jc_quarantine_file(const char *path) {
    char corrupt_path[1024];
    snprintf(corrupt_path, sizeof(corrupt_path), "%s.corrupt", path);
    if (!jc_rename_replace(path, corrupt_path)) {
        jc_unlink_file(path);
    }
}

static bool jc_parse_jseg_file(
    lci_arena_t *a,
    const char *seg_path,
    jc_hist_vec_t *vec,
    jc_ev_set_t *ev_set,
    lci_journal_t *out
) {
    size_t len = 0;
    char *data = lci_read_file_arena(a, seg_path, &len);
    if (!data) {
        return false;
    }
    size_t payload_len = 0;
    if (!jc_verify_crc32_footer(data, len, &payload_len)) {
        return false;
    }
    data[payload_len] = '\0';

    bool header_ok = false;
    char *p = data;
    while (p < data + payload_len) {
        char *nl = strchr(p, '\n');
        char *next = nl ? (nl + 1) : (data + payload_len);
        if (nl) {
            *nl = '\0';
            if (nl > p && nl[-1] == '\r') {
                nl[-1] = '\0';
            }
        }
        if (p[0] == '\0') {
            p = next;
            continue;
        }
        char *fields[16];
        size_t nf = jc_split_tabs(p, fields, 16);
        if (!header_ok) {
            if (nf < 4 || strcmp(fields[0], "jseg_v1") != 0) {
                return false;
            }
            int64_t seg_epoch = (int64_t)strtoll(fields[1], NULL, 10);
            if (seg_epoch > out->last_journal_epoch_s) {
                out->last_journal_epoch_s = seg_epoch;
            }
            if (fields[3][0]) {
                jc_str_copy(out->last_journal_head_sha, sizeof(out->last_journal_head_sha), fields[3]);
            }
            header_ok = true;
        } else if (strcmp(fields[0], "E") == 0 && nf >= 12) {
            const char *ev_id = fields[1];
            if (jc_ev_set_insert(ev_set, ev_id)) {
                const char *tid = jc_unescape_tsv_arena(a, fields[2]);
                lci_status_t st = jc_parse_status(fields[3]);
                double wall_ms = strtod(fields[4], NULL);
                double cpu_ms = strtod(fields[5], NULL);
                double peak_ram = strtod(fields[6], NULL);
                const char *ihash = fields[8];
                const char *hsha = fields[9];
                int64_t ev_epoch = (int64_t)strtoll(fields[10], NULL, 10);
                const char *freason = jc_unescape_tsv_arena(a, fields[11]);
                jc_fold_event(a, vec, tid, st, wall_ms, cpu_ms, peak_ram, ihash, hsha, ev_epoch, freason, out);
            }
        }
        p = next;
    }
    return header_ok;
}

static bool jc_journal_load_internal(
    lci_arena_t *a,
    const lci_project_t *proj,
    const char *current_head_sha,
    lci_journal_t *out,
    bool force_compact,
    uint64_t override_max_journal_mb,
    uint64_t *out_compacted_bytes,
    size_t *out_corrupted_count
) {
    if (!a || !proj || !out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->freshness_state = "cold_empty";

    const char *shared = jc_shared_dir(proj);
    const char *local = jc_local_dir(proj);
    if (!shared[0] && !local[0]) {
        return false;
    }

    char journal_dir[1024];
    char seg_dir[1024];
    char snap_path[1024];
    char lock_path[1024];
    jc_join_path(journal_dir, sizeof(journal_dir), shared, "journal");
    jc_join_path(seg_dir, sizeof(seg_dir), journal_dir, "segments");
    jc_join_path(snap_path, sizeof(snap_path), journal_dir, "rollup.snap");
    jc_join_path(lock_path, sizeof(lock_path), journal_dir, "rollup.lock");

    jc_hist_vec_t vec;
    jc_hist_vec_init(&vec);
    jc_ev_set_t ev_set;
    jc_ev_set_init(&ev_set, 256);

    if (lci_file_exists(snap_path)) {
        if (!jc_parse_rollup_snap(a, snap_path, &vec, &ev_set, out)) {
            /* Corrupted or truncated snapshot: reset and rebuild from segments */
            jc_hist_vec_free(&vec);
            jc_hist_vec_init(&vec);
            jc_ev_set_free(&ev_set);
            jc_ev_set_init(&ev_set, 256);
            memset(out, 0, sizeof(*out));
            out->freshness_state = "cold_empty";
            if (out_corrupted_count) {
                (*out_corrupted_count)++;
            }
        }
    }

    jc_seg_list_t segs = {0};
    jc_walk_dir(seg_dir, false, jc_seg_collect_cb, &segs);
    if (segs.count > 1) {
        qsort(segs.items, segs.count, sizeof(jc_seg_file_t), jc_seg_cmp);
    }

    bool *seg_valid = NULL;
    if (segs.count > 0) {
        seg_valid = (bool *)calloc(segs.count, sizeof(bool));
    }

    uint32_t valid_seg_count = 0;
    for (size_t i = 0; i < segs.count; i++) {
        if (jc_parse_jseg_file(a, segs.items[i].full_path, &vec, &ev_set, out)) {
            valid_seg_count++;
            if (seg_valid) {
                seg_valid[i] = true;
            }
        } else {
            jc_quarantine_file(segs.items[i].full_path);
            if (out_corrupted_count) {
                (*out_corrupted_count)++;
            }
        }
    }
    out->segments_folded_now = valid_seg_count;

    /* Materialize final entries array into arena & O(1) FNV-1a index */
    out->count = vec.count;
    memset(&out->hist_index, 0, sizeof(out->hist_index));
    if (vec.count > 0) {
        out->entries = (lci_task_hist_t *)lci_arena_alloc(a, vec.count * sizeof(lci_task_hist_t));
        memcpy(out->entries, vec.items, vec.count * sizeof(lci_task_hist_t));
        size_t bcap = 16u;
        while (bcap < vec.count * 2u + 8u) bcap *= 2u;
        size_t *bkt = (size_t *)lci_arena_alloc(a, bcap * sizeof(size_t));
        if (bkt) {
            for (size_t bi = 0; bi < bcap; bi++) bkt[bi] = SIZE_MAX;
            uint64_t mask = (uint64_t)(bcap - 1u);
            for (size_t i = 0; i < vec.count; i++) {
                const char *tid = out->entries[i].task_id;
                if (!tid) continue;
                size_t slot = (size_t)(lci_fnv1a_str(tid) & mask);
                while (bkt[slot] != SIZE_MAX) {
                    slot = (slot + 1u) & (size_t)mask;
                }
                bkt[slot] = i;
            }
            out->hist_index.buckets = bkt;
            out->hist_index.bucket_cap = bcap;
        }
    } else {
        out->entries = NULL;
    }

    /* Determine freshness_state */
    if (out->count == 0) {
        out->freshness_state = "cold_empty";
    } else if (current_head_sha && current_head_sha[0] &&
               out->last_journal_head_sha[0] &&
               strcmp(current_head_sha, out->last_journal_head_sha) != 0) {
        out->freshness_state = "stale_commit_drift";
    } else if (out->last_journal_epoch_s > 0 &&
               (lci_epoch_sec() - out->last_journal_epoch_s) > 86400) {
        out->freshness_state = "stale_age";
    } else {
        out->freshness_state = "fresh";
    }

    /* Auto-Compaction check */
    uint64_t max_j_mb = override_max_journal_mb > 0
                            ? override_max_journal_mb
                            : (proj->budgets.max_journal_mb > 0 ? proj->budgets.max_journal_mb : 16);
    uint64_t max_j_bytes = max_j_mb * 1024ULL * 1024ULL;
    uint64_t compact_byte_thresh = max_j_bytes / 2ULL;

    bool should_compact = (valid_seg_count >= 32) || (segs.total_bytes > compact_byte_thresh) ||
                          (force_compact && valid_seg_count > 0);
    if (should_compact && lci_mkdir_p(journal_dir)) {
        lci_file_lock_t lk;
        memset(&lk, 0, sizeof(lk));
        if (lci_lock_acquire(&lk, lock_path, 50)) {
            /* Re-read latest snapshot + currently present segments under lock so concurrent
               worktrees cannot overwrite a peer's concurrent rollup compaction */
            lci_arena_t lk_a;
            lci_arena_init(&lk_a, 32768);
            jc_hist_vec_t lk_vec;
            jc_hist_vec_init(&lk_vec);
            jc_ev_set_t lk_ev;
            jc_ev_set_init(&lk_ev, 256);
            lci_journal_t lk_j;
            memset(&lk_j, 0, sizeof(lk_j));
            if (lci_file_exists(snap_path)) {
                if (!jc_parse_rollup_snap(&lk_a, snap_path, &lk_vec, &lk_ev, &lk_j)) {
                    jc_hist_vec_free(&lk_vec);
                    jc_hist_vec_init(&lk_vec);
                    jc_ev_set_free(&lk_ev);
                    jc_ev_set_init(&lk_ev, 256);
                    memset(&lk_j, 0, sizeof(lk_j));
                }
            }
            jc_seg_list_t lk_segs = {0};
            jc_walk_dir(seg_dir, false, jc_seg_collect_cb, &lk_segs);
            if (lk_segs.count > 1) {
                qsort(lk_segs.items, lk_segs.count, sizeof(jc_seg_file_t), jc_seg_cmp);
            }
            bool *lk_valid = lk_segs.count > 0 ? (bool *)calloc(lk_segs.count, sizeof(bool)) : NULL;
            uint32_t lk_valid_cnt = 0;
            for (size_t i = 0; i < lk_segs.count; i++) {
                if (jc_parse_jseg_file(&lk_a, lk_segs.items[i].full_path, &lk_vec, &lk_ev, &lk_j)) {
                    lk_valid_cnt++;
                    if (lk_valid) lk_valid[i] = true;
                }
            }
            if (lk_valid_cnt > 0) {
                lk_j.count = lk_vec.count;
                lk_j.entries = lk_vec.items;
                uint32_t new_compacted = lk_j.compacted_runs + lk_valid_cnt;
                if (jc_write_rollup_snap(snap_path, new_compacted, &lk_j, &lk_ev, max_j_bytes)) {
                    for (size_t i = 0; i < lk_segs.count; i++) {
                        if (lk_valid && lk_valid[i]) {
                            if (jc_unlink_file(lk_segs.items[i].full_path)) {
                                if (out_compacted_bytes) {
                                    *out_compacted_bytes += lk_segs.items[i].size_bytes;
                                }
                            }
                        }
                    }
                }
            }
            free(lk_valid);
            jc_seg_list_free(&lk_segs);
            jc_ev_set_free(&lk_ev);
            jc_hist_vec_free(&lk_vec);
            lci_arena_destroy(&lk_a);
            lci_lock_release(&lk);
        }
    }

    free(seg_valid);
    jc_seg_list_free(&segs);
    jc_ev_set_free(&ev_set);
    jc_hist_vec_free(&vec);
    return true;
}

bool lci_journal_load(lci_arena_t *a, const lci_project_t *proj, const char *current_head_sha, lci_journal_t *out) {
    return jc_journal_load_internal(a, proj, current_head_sha, out, false, 0, NULL, NULL);
}

const lci_task_hist_t *lci_journal_find(const lci_journal_t *j, const char *task_id) {
    if (!j || !task_id || !j->entries || j->count == 0) {
        return NULL;
    }
    if (j->hist_index.buckets && j->hist_index.bucket_cap > 0) {
        uint64_t mask = (uint64_t)(j->hist_index.bucket_cap - 1u);
        size_t slot = (size_t)(lci_fnv1a_str(task_id) & mask);
        for (;;) {
            size_t idx = j->hist_index.buckets[slot];
            if (idx == SIZE_MAX) return NULL;
            if (idx < j->count && j->entries[idx].task_id &&
                strcmp(j->entries[idx].task_id, task_id) == 0) {
                return &j->entries[idx];
            }
            slot = (slot + 1u) & (size_t)mask;
        }
    }
    for (size_t i = 0; i < j->count; i++) {
        if (j->entries[i].task_id && strcmp(j->entries[i].task_id, task_id) == 0) {
            return &j->entries[i];
        }
    }
    return NULL;
}

bool lci_listener_commit_run(lci_arena_t *a, const lci_project_t *proj, const lci_delta_t *delta, const lci_plan_t *plan) {
    (void)a;
    if (!proj || !plan) {
        return false;
    }
    const char *shared = jc_shared_dir(proj);
    if (!shared[0]) {
        return false;
    }

    size_t exec_count = 0;
    for (size_t i = 0; i < plan->item_count; i++) {
        const lci_plan_item_t *it = &plan->items[i];
        if (!it->def || !it->def->id) {
            continue;
        }
        if (it->status == LCI_STATUS_PASSED ||
            it->status == LCI_STATUS_FAILED ||
            it->status == LCI_STATUS_TIMED_OUT ||
            it->status == LCI_STATUS_CANCELLED) {
            exec_count++;
        }
    }
    if (exec_count == 0) {
        return true;
    }

    char seg_dir[1024];
    jc_join_path(seg_dir, sizeof(seg_dir), shared, "journal/segments");
    if (!lci_mkdir_p(seg_dir)) {
        return false;
    }

    static uint32_t g_jseg_seq = 0;
    uint32_t seq = __atomic_add_fetch(&g_jseg_seq, 1u, __ATOMIC_RELAXED);
    unsigned long pid = jc_get_pid();
    uint64_t ts_ms = jc_epoch_ms();
    int64_t epoch_s = lci_epoch_sec();
    const char *head_sha = (delta && delta->head_sha[0]) ? delta->head_sha : "";

    lci_buf_t buf;
    lci_buf_init(&buf, 2048);
    lci_buf_append_fmt(&buf, "jseg_v1\t%" PRId64 "\t%llu\t%s\n", epoch_s, (unsigned long long)ts_ms, head_sha);

    char ts_str[48];
    snprintf(ts_str, sizeof(ts_str), "%llu_%lu_%u", (unsigned long long)ts_ms, pid, (unsigned int)seq);

    for (size_t i = 0; i < plan->item_count; i++) {
        const lci_plan_item_t *it = &plan->items[i];
        if (!it->def || !it->def->id) {
            continue;
        }
        if (it->status != LCI_STATUS_PASSED &&
            it->status != LCI_STATUS_FAILED &&
            it->status != LCI_STATUS_TIMED_OUT &&
            it->status != LCI_STATUS_CANCELLED) {
            continue;
        }

        /* event_id = SHA-256(head_sha + task_id + timestamp_ms) */
        lci_sha256_ctx_t sctx;
        uint8_t digest[32];
        char event_id[65];
        lci_sha256_init(&sctx);
        lci_sha256_update(&sctx, head_sha, strlen(head_sha));
        lci_sha256_update(&sctx, "\0", 1);
        lci_sha256_update(&sctx, it->def->id, strlen(it->def->id));
        lci_sha256_update(&sctx, "\0", 1);
        lci_sha256_update(&sctx, ts_str, strlen(ts_str));
        lci_sha256_final(&sctx, digest);
        lci_sha256_to_hex(digest, event_id);

        lci_buf_append_fmt(&buf, "E\t%s\t", event_id);
        jc_append_tsv_escaped(&buf, it->def->id);
        lci_buf_append_fmt(
            &buf,
            "\t%s\t%.3f\t%.3f\t%.3f\t%d\t%s\t%s\t%" PRId64 "\t",
            lci_status_str(it->status),
            it->wall_ms,
            it->cpu_ms,
            it->peak_ram_mb,
            it->exit_code,
            it->task_input_hash,
            head_sha,
            epoch_s
        );
        jc_append_tsv_escaped(&buf, it->failure_reason);
        lci_buf_append_char(&buf, '\n');
    }

    jc_append_crc32_footer(&buf);

    char seg_name[128];
    snprintf(seg_name, sizeof(seg_name), "%015llu_%lu_%06u.jseg",
             (unsigned long long)ts_ms, jc_get_pid(), (unsigned int)seq);
    char seg_path[1024];
    jc_join_path(seg_path, sizeof(seg_path), seg_dir, seg_name);

    bool ok = lci_atomic_write_file(seg_path, buf.data, buf.len);
    lci_buf_free(&buf);
    return ok;
}

/* =========================================================================
 * 12-Component Verifying-Trace Cache
 * ========================================================================= */

static void jc_sha_feed(lci_sha256_ctx_t *ctx, const char *s) {
    if (s && s[0]) {
        lci_sha256_update(ctx, s, strlen(s));
    }
    lci_sha256_update(ctx, "\0", 1);
}

static int jc_str_ptr_cmp(const void *pa, const void *pb) {
    const char *sa = *(const char *const *)pa;
    const char *sb = *(const char *const *)pb;
    if (!sa && !sb) return 0;
    if (!sa) return -1;
    if (!sb) return 1;
    return strcmp(sa, sb);
}

static void jc_hash_file_list(const lci_project_t *proj, const char **paths, size_t count, char out_hex[65]) {
    lci_sha256_ctx_t ctx;
    lci_sha256_init(&ctx);

    if (paths && count > 0) {
        const char *stk[16];
        const char **sorted = (count <= 16u) ? stk : (const char **)malloc(count * sizeof(const char *));
        if (sorted) {
            memcpy(sorted, paths, count * sizeof(const char *));
            if (count > 1u) {
                qsort(sorted, count, sizeof(const char *), jc_str_ptr_cmp);
            }
            for (size_t i = 0; i < count; i++) {
                const char *rel = sorted[i];
                if (!rel || !rel[0]) {
                    continue;
                }
                char full[1024];
                if (jc_is_abs_path(rel)) {
                    jc_str_copy(full, sizeof(full), rel);
                } else {
                    jc_join_path(full, sizeof(full), proj->repo_root, rel);
                }
                char fhex[65];
                uint64_t fsz = 0;
                jc_sha_feed(&ctx, rel);
                if (lci_sha256_file_hex(full, fhex, &fsz)) {
                    jc_sha_feed(&ctx, fhex);
                } else {
                    jc_sha_feed(&ctx, "<MISSING>");
                }
            }
            if (sorted != stk) free(sorted);
        }
    }

    uint8_t digest[32];
    lci_sha256_final(&ctx, digest);
    lci_sha256_to_hex(digest, out_hex);
}

void lci_cache_compute_key(
    lci_arena_t *a,
    lci_project_t *proj,
    const lci_host_info_t *host,
    size_t task_idx,
    const char *dep_keys_joined,
    char out_input_hash[65],
    char out_cache_key[65]
) {
    if (out_input_hash) {
        out_input_hash[0] = '\0';
    }
    if (out_cache_key) {
        out_cache_key[0] = '\0';
    }
    if (!proj || task_idx >= proj->task_count) {
        return;
    }

    const lci_task_def_t *def = &proj->tasks[task_idx];
    lci_module_t *mod = NULL;
    if (def->module_id && def->module_id[0]) {
        int midx = (def->resolved_mod_idx >= 0 && (size_t)def->resolved_mod_idx < proj->module_count)
            ? def->resolved_mod_idx
            : lci_project_find_module(proj, def->module_id);
        if (midx >= 0 && (size_t)midx < proj->module_count) {
            if (!proj->modules[midx].tree_hash_ready) {
                if (a) {
                    lci_project_compute_module_hash(a, proj, (size_t)midx);
                } else {
                    lci_arena_t tmp_a;
                    lci_arena_init(&tmp_a, 32768);
                    lci_project_compute_module_hash(&tmp_a, proj, (size_t)midx);
                    lci_arena_destroy(&tmp_a);
                }
            }
            mod = &proj->modules[midx];
        }
    }

    const char *tree_sha = (mod && mod->tree_hash_ready) ? mod->tree_sha256 : "";
    const char *deps_str = dep_keys_joined ? dep_keys_joined : "";

    char lock_digest[65];
    char build_digest[65];
    char mod_deps_digest[65];
    mod_deps_digest[0] = '\0';
    if (mod) {
        if (!mod->meta_hashes_ready) {
            jc_hash_file_list(proj, mod->lockfiles, mod->lockfile_count, mod->lockfiles_sha256);
            jc_hash_file_list(proj, mod->build_files, mod->build_file_count, mod->build_files_sha256);
            mod->meta_hashes_ready = true;
        }
        memcpy(lock_digest, mod->lockfiles_sha256, 65);
        memcpy(build_digest, mod->build_files_sha256, 65);

        /* Compute transitive forward module dependency digest so changes in upstream module B
           invalidate downstream module A tasks even without explicit task-level deps */
        if ((mod->dep_count > 0 || mod->inferred_dep_count > 0) && proj->module_count > 0) {
            size_t self_idx = (size_t)(mod - proj->modules);
            bool stk_vis[64];
            size_t stk_q[64];
            bool *vis = (proj->module_count <= 64u)
                ? stk_vis
                : (bool *)calloc(proj->module_count, sizeof(bool));
            size_t *bfs_q = (proj->module_count <= 64u)
                ? stk_q
                : (size_t *)malloc(proj->module_count * sizeof(size_t));
            if (vis && bfs_q) {
                if (proj->module_count <= 64u) {
                    memset(vis, 0, proj->module_count * sizeof(bool));
                }
                size_t qh = 0, qt = 0;
                vis[self_idx] = true;
                bfs_q[qt++] = self_idx;
                while (qh < qt) {
                    size_t u = bfs_q[qh++];
                    const lci_module_t *um = &proj->modules[u];
                    for (size_t d = 0; d < um->dep_count; d++) {
                        int v = lci_project_find_module(proj, um->deps[d]);
                        if (v >= 0 && (size_t)v < proj->module_count && !vis[(size_t)v]) {
                            vis[(size_t)v] = true;
                            bfs_q[qt++] = (size_t)v;
                        }
                    }
                    for (size_t d = 0; d < um->inferred_dep_count; d++) {
                        int v = lci_project_find_module(proj, um->inferred_deps[d]);
                        if (v >= 0 && (size_t)v < proj->module_count && !vis[(size_t)v]) {
                            vis[(size_t)v] = true;
                            bfs_q[qt++] = (size_t)v;
                        }
                    }
                }
                lci_sha256_ctx_t md_ctx;
                uint8_t md_raw[32];
                lci_sha256_init(&md_ctx);
                for (size_t m = 0; m < proj->module_count; m++) {
                    if (m == self_idx || !vis[m]) continue;
                    lci_module_t *dm = &proj->modules[m];
                    if (!dm->tree_hash_ready) {
                        if (a) {
                            lci_project_compute_module_hash(a, proj, m);
                        } else {
                            lci_arena_t tmp_a;
                            lci_arena_init(&tmp_a, 32768);
                            lci_project_compute_module_hash(&tmp_a, proj, m);
                            lci_arena_destroy(&tmp_a);
                        }
                    }
                    if (!dm->meta_hashes_ready) {
                        jc_hash_file_list(proj, dm->lockfiles, dm->lockfile_count, dm->lockfiles_sha256);
                        jc_hash_file_list(proj, dm->build_files, dm->build_file_count, dm->build_files_sha256);
                        dm->meta_hashes_ready = true;
                    }
                    jc_sha_feed(&md_ctx, dm->id ? dm->id : "");
                    jc_sha_feed(&md_ctx, dm->tree_hash_ready ? dm->tree_sha256 : "");
                    jc_sha_feed(&md_ctx, dm->lockfiles_sha256);
                    jc_sha_feed(&md_ctx, dm->build_files_sha256);
                }
                lci_sha256_final(&md_ctx, md_raw);
                lci_sha256_to_hex(md_raw, mod_deps_digest);
            }
            if (vis != stk_vis) free(vis);
            if (bfs_q != stk_q) free(bfs_q);
        }
    } else {
        jc_hash_file_list(proj, NULL, 0, lock_digest);
        jc_hash_file_list(proj, NULL, 0, build_digest);
    }

    if (out_input_hash) {
        lci_sha256_ctx_t ictx;
        uint8_t idig[32];
        lci_sha256_init(&ictx);
        jc_sha_feed(&ictx, tree_sha);
        jc_sha_feed(&ictx, deps_str);
        jc_sha_feed(&ictx, lock_digest);
        jc_sha_feed(&ictx, build_digest);
        lci_sha256_final(&ictx, idig);
        lci_sha256_to_hex(idig, out_input_hash);
    }

    if (out_cache_key) {
        lci_sha256_ctx_t kctx;
        uint8_t kdig[32];
        lci_sha256_init(&kctx);

        /* 1. def->id */
        jc_sha_feed(&kctx, def->id);
        /* 2. module_tree_sha256 + transitive module deps digest */
        jc_sha_feed(&kctx, tree_sha);
        jc_sha_feed(&kctx, mod_deps_digest);
        /* 3. dep_keys_joined */
        jc_sha_feed(&kctx, deps_str);
        /* 4. lockfiles digests */
        jc_sha_feed(&kctx, lock_digest);
        /* 5. build_files digests */
        jc_sha_feed(&kctx, build_digest);
        /* 6. task config fields (category, tier, mandatory) */
        char cfg_buf[128];
        snprintf(cfg_buf, sizeof(cfg_buf), "%s|%d|%d",
                 def->category ? def->category : "",
                 def->tier,
                 def->mandatory ? 1 : 0);
        jc_sha_feed(&kctx, cfg_buf);
        /* 7. def->command + def->workdir */
        jc_sha_feed(&kctx, def->command);
        jc_sha_feed(&kctx, def->workdir);
        /* 8. proj->toolchain_fingerprint */
        jc_sha_feed(&kctx, proj->toolchain_fingerprint);
        /* 9. host->os_name */
        jc_sha_feed(&kctx, host ? host->os_name : "");
        /* 10. host->arch_name */
        jc_sha_feed(&kctx, host ? host->arch_name : "");

        /* 11. sorted def->env_inputs NAME=VAL (redacting secrets) */
        if (def->env_inputs && def->env_input_count > 0) {
            const char *stk_env[16];
            const char **sorted_env = (def->env_input_count <= 16u)
                ? stk_env
                : (const char **)malloc(def->env_input_count * sizeof(const char *));
            if (sorted_env) {
                memcpy(sorted_env, def->env_inputs, def->env_input_count * sizeof(const char *));
                if (def->env_input_count > 1u) {
                    qsort(sorted_env, def->env_input_count, sizeof(const char *), jc_str_ptr_cmp);
                }
                for (size_t i = 0; i < def->env_input_count; i++) {
                    const char *entry = sorted_env[i];
                    if (!entry || !entry[0]) {
                        continue;
                    }
                    const char *eq = strchr(entry, '=');
                    char name_buf[256];
                    if (eq) {
                        size_t nlen = (size_t)(eq - entry);
                        if (nlen >= sizeof(name_buf)) nlen = sizeof(name_buf) - 1;
                        memcpy(name_buf, entry, nlen);
                        name_buf[nlen] = '\0';
                    } else {
                        jc_str_copy(name_buf, sizeof(name_buf), entry);
                    }

                    if (lci_is_secret_env_name(name_buf)) {
                        /* Hash secret value via domain-separated one-way SHA-256 so secret
                           rotations invalidate cache_key while zero secret literal is stored */
                        const char *sval = eq ? (eq + 1) : getenv(name_buf);
                        lci_sha256_ctx_t sctx;
                        uint8_t sdig[32];
                        char shex[65];
                        lci_sha256_init(&sctx);
                        lci_sha256_update(&sctx, "lci-sec-env-v1", 15u);
                        lci_sha256_update(&sctx, name_buf, strlen(name_buf) + 1u);
                        if (sval) {
                            lci_sha256_update(&sctx, "1", 1u);
                            lci_sha256_update(&sctx, sval, strlen(sval));
                        } else {
                            lci_sha256_update(&sctx, "0<UNSET>", 8u);
                        }
                        lci_sha256_final(&sctx, sdig);
                        lci_sha256_to_hex(sdig, shex);
                        lci_sha256_update(&kctx, name_buf, strlen(name_buf));
                        lci_sha256_update(&kctx, "=<SECRET_SHA256:", 16u);
                        jc_sha_feed(&kctx, shex);
                    } else if (eq) {
                        jc_sha_feed(&kctx, entry);
                    } else {
                        const char *val = getenv(name_buf);
                        lci_sha256_update(&kctx, name_buf, strlen(name_buf));
                        lci_sha256_update(&kctx, "=", 1);
                        jc_sha_feed(&kctx, val ? val : "<UNSET>");
                    }
                }
                if (sorted_env != stk_env) free(sorted_env);
            }
        } else {
            jc_sha_feed(&kctx, "");
        }

        /* 12. LCI_POLICY_VERSION */
        jc_sha_feed(&kctx, LCI_POLICY_VERSION);

        lci_sha256_final(&kctx, kdig);
        lci_sha256_to_hex(kdig, out_cache_key);
    }
}

static bool jc_valid_cache_key(const char *key) {
    if (!key) {
        return false;
    }
    size_t len = strlen(key);
    if (len < 4 || len > 128) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        if (!isxdigit((unsigned char)key[i])) {
            return false;
        }
    }
    return true;
}

static void jc_vrc_path(const lci_project_t *proj, const char *cache_key, char *out_path, size_t cap) {
    const char *shared = jc_shared_dir(proj);
    char prefix[3] = {cache_key[0], cache_key[1], '\0'};
    char rel[256];
    snprintf(rel, sizeof(rel), "cache/vrc/%s/%s.vrc", prefix, cache_key);
    jc_join_path(out_path, cap, shared, rel);
}

typedef struct {
    char task_id[256];
    char cache_key[129];
    int64_t created_epoch_s;
    uint64_t created_epoch_ms;
    int64_t last_hit_epoch_s;
    uint64_t hit_count;
    double saved_wall_ms;
} jc_vrc_record_t;

static void jc_unescape_tsv_buf(const char *src, char *dst, size_t dst_cap) {
    if (!dst || dst_cap == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t w = 0;
    for (size_t i = 0; src[i] != '\0' && w + 1u < dst_cap; i++) {
        if (src[i] == '\\' && src[i + 1] != '\0') {
            char nx = src[++i];
            if (nx == 't') dst[w++] = '\t';
            else if (nx == 'n') dst[w++] = '\n';
            else if (nx == 'r') dst[w++] = '\r';
            else dst[w++] = nx;
        } else {
            dst[w++] = src[i];
        }
    }
    dst[w] = '\0';
}

/* Zero-malloc stack-buffered VRC reader & CRC32 verifier:
 * Directly opens the .vrc file in a single kernel call (returning 0=missing, -1=corrupt, 1=valid). */
static int jc_read_and_verify_vrc_fast(const char *path, jc_vrc_record_t *out_rec) {
    char stack_buf[4096];
    size_t len = 0;

#ifdef _WIN32
    wchar_t wpath[2048];
    if (!jc_utf8_to_wide(path, wpath, 2048)) return 0;
    HANDLE hFile = CreateFileW(
        wpath,
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL,
        OPEN_EXISTING,
        FILE_FLAG_SEQUENTIAL_SCAN,
        NULL
    );
    if (hFile == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
            return 0;
        }
        return -1;
    }
    DWORD got = 0;
    BOOL rok = ReadFile(hFile, stack_buf, (DWORD)(sizeof(stack_buf) - 1u), &got, NULL);
    DWORD extra_got = 0;
    char extra_byte = 0;
    BOOL has_more = (rok && got == (DWORD)(sizeof(stack_buf) - 1u) &&
                     ReadFile(hFile, &extra_byte, 1u, &extra_got, NULL) && extra_got > 0);
    CloseHandle(hFile);
    if (!rok || has_more || got == 0) return -1;
    len = (size_t)got;
#else
    FILE *fp = fopen(path, "rb");
    if (!fp) return 0;
    len = fread(stack_buf, 1u, sizeof(stack_buf) - 1u, fp);
    int c_more = fgetc(fp);
    bool ferr = (ferror(fp) != 0);
    fclose(fp);
    if (ferr || c_more != EOF || len == 0) return -1;
#endif
    stack_buf[len] = '\0';

    size_t payload_len = 0;
    if (!jc_verify_crc32_footer(stack_buf, len, &payload_len)) {
        return -1;
    }
    stack_buf[payload_len] = '\0';

    jc_vrc_record_t rec;
    memset(&rec, 0, sizeof(rec));
    bool has_header = false;
    bool has_key = false;
    bool has_created_ms = false;

    char *p = stack_buf;
    char *end = stack_buf + payload_len;
    while (p < end) {
        char *nl = strchr(p, '\n');
        char *next = nl ? (nl + 1) : end;
        if (nl) {
            *nl = '\0';
            if (nl > p && nl[-1] == '\r') {
                nl[-1] = '\0';
            }
        }
        if (strcmp(p, "vrc_v1") == 0) {
            has_header = true;
        } else if (strncmp(p, "task_id=", 8) == 0) {
            jc_unescape_tsv_buf(p + 8, rec.task_id, sizeof(rec.task_id));
        } else if (strncmp(p, "cache_key=", 10) == 0) {
            jc_str_copy(rec.cache_key, sizeof(rec.cache_key), p + 10);
            has_key = (rec.cache_key[0] != '\0');
        } else if (strncmp(p, "created_epoch_ms=", 17) == 0) {
            rec.created_epoch_ms = (uint64_t)strtoull(p + 17, NULL, 10);
            has_created_ms = true;
        } else if (strncmp(p, "created_epoch_s=", 16) == 0) {
            rec.created_epoch_s = (int64_t)strtoll(p + 16, NULL, 10);
        } else if (strncmp(p, "last_hit_epoch_s=", 17) == 0) {
            rec.last_hit_epoch_s = (int64_t)strtoll(p + 17, NULL, 10);
        } else if (strncmp(p, "hit_count=", 10) == 0) {
            rec.hit_count = (uint64_t)strtoull(p + 10, NULL, 10);
        } else if (strncmp(p, "saved_wall_ms=", 14) == 0) {
            rec.saved_wall_ms = strtod(p + 14, NULL);
        }
        p = next;
    }

    if (!has_header || !has_key) {
        return -1;
    }
    if (!has_created_ms && rec.created_epoch_s > 0) {
        rec.created_epoch_ms = (uint64_t)rec.created_epoch_s * 1000ULL;
    }
    if (out_rec) {
        *out_rec = rec;
    }
    return 1;
}

static bool jc_read_and_verify_vrc(const char *path, jc_vrc_record_t *out_rec) {
    return jc_read_and_verify_vrc_fast(path, out_rec) == 1;
}

static bool jc_write_vrc(const char *path, const jc_vrc_record_t *rec, bool write_through) {
    lci_buf_t buf;
    lci_buf_init(&buf, 512);
    lci_buf_append_str(&buf, "vrc_v1\n");
    lci_buf_append_str(&buf, "task_id=");
    jc_append_tsv_escaped(&buf, rec->task_id);
    lci_buf_append_fmt(
        &buf,
        "\ncache_key=%s\ncreated_epoch_s=%" PRId64 "\ncreated_epoch_ms=%llu\nlast_hit_epoch_s=%" PRId64 "\nhit_count=%llu\nsaved_wall_ms=%.3f\n",
        rec->cache_key,
        rec->created_epoch_s,
        (unsigned long long)rec->created_epoch_ms,
        rec->last_hit_epoch_s,
        (unsigned long long)rec->hit_count,
        rec->saved_wall_ms
    );
    jc_append_crc32_footer(&buf);
    bool ok = lci_atomic_write_file_ex(path, buf.data, buf.len, write_through);
    lci_buf_free(&buf);
    return ok;
}

static int64_t jc_get_vrc_touch_interval_s(void) {
    return 120;
}

bool lci_cache_lookup_ex(const lci_project_t *proj, const char *cache_key, uint32_t ttl_seconds, bool allow_touch, double *out_saved_ms) {
    if (out_saved_ms) {
        *out_saved_ms = 0.0;
    }
    if (!proj || !jc_valid_cache_key(cache_key) || !jc_shared_dir(proj)[0]) {
        return false;
    }

    char vrc_path[1024];
    jc_vrc_path(proj, cache_key, vrc_path, sizeof(vrc_path));

    jc_vrc_record_t rec;
    int st = jc_read_and_verify_vrc_fast(vrc_path, &rec);
    if (st == 0) {
        return false;
    }
    if (st < 0 || strcmp(rec.cache_key, cache_key) != 0) {
        if (allow_touch) {
            jc_unlink_file(vrc_path);
        }
        return false;
    }

    uint64_t now_ms = lci_epoch_ms();
    int64_t now_s = (int64_t)(now_ms / 1000ULL);
    uint64_t created_ms = rec.created_epoch_ms > 0
        ? rec.created_epoch_ms
        : (rec.created_epoch_s > 0 ? (uint64_t)rec.created_epoch_s * 1000ULL : 0ULL);
    if (ttl_seconds > 0 &&
        (created_ms == 0ULL || now_ms < created_ms || (now_ms - created_ms) >= (uint64_t)ttl_seconds * 1000ULL)) {
        if (allow_touch) {
            jc_unlink_file(vrc_path);
        }
        return false;
    }

    if (out_saved_ms) {
        *out_saved_ms = rec.saved_wall_ms;
    }

    if (allow_touch) {
        int64_t touch_iv = jc_get_vrc_touch_interval_s();
        if (rec.hit_count == 0 || now_s < rec.last_hit_epoch_s || (now_s - rec.last_hit_epoch_s) >= touch_iv) {
            rec.hit_count++;
            rec.last_hit_epoch_s = now_s;
            (void)jc_write_vrc(vrc_path, &rec, false);
        }
    }
    return true;
}

typedef struct {
    const lci_project_t *proj;
    const size_t *cands;
    size_t cand_count;
    bool allow_touch;
    lci_plan_t *plan;
#ifdef _WIN32
    volatile LONG next_idx;
#else
    size_t next_idx;
    pthread_mutex_t mtx;
#endif
} jc_vrc_batch_pool_t;

static void jc_vrc_lookup_one_item(const lci_project_t *proj, bool allow_touch, lci_plan_t *plan, size_t tidx) {
    lci_plan_item_t *item = &plan->items[tidx];
    const lci_task_def_t *def = &proj->tasks[tidx];
    double saved_ms = 0.0;
    if (lci_cache_lookup_ex(proj, item->cache_key, def->ttl_seconds, allow_touch, &saved_ms)) {
        item->status = LCI_STATUS_CACHED;
        item->selection_reason = "verifying_trace_cache_hit";
        item->omission_reason = "verifying_trace_cache_hit";
        item->wall_ms = 0.0;
    }
}

#ifdef _WIN32
static DWORD WINAPI jc_vrc_lookup_worker_win32(LPVOID param) {
    jc_vrc_batch_pool_t *pool = (jc_vrc_batch_pool_t *)param;
    for (;;) {
        LONG k = InterlockedIncrement(&pool->next_idx) - 1;
        if (k < 0 || (size_t)k >= pool->cand_count) break;
        jc_vrc_lookup_one_item(pool->proj, pool->allow_touch, pool->plan, pool->cands[(size_t)k]);
    }
    return 0;
}
#else
static void *jc_vrc_lookup_worker_posix(void *param) {
    jc_vrc_batch_pool_t *pool = (jc_vrc_batch_pool_t *)param;
    for (;;) {
        pthread_mutex_lock(&pool->mtx);
        size_t k = pool->next_idx++;
        pthread_mutex_unlock(&pool->mtx);
        if (k >= pool->cand_count) break;
        jc_vrc_lookup_one_item(pool->proj, pool->allow_touch, pool->plan, pool->cands[k]);
    }
    return NULL;
}
#endif

void lci_cache_lookup_batch_parallel(
    const lci_host_info_t *host,
    const lci_project_t *proj,
    const size_t *cand_task_indices,
    size_t cand_count,
    bool allow_touch,
    lci_plan_t *plan
) {
    if (!proj || !cand_task_indices || !plan || cand_count == 0) return;
    int n_threads = (host && host->cpu_cores > 0) ? host->cpu_cores : 4;
    if (n_threads > 8) n_threads = 8;
    if (cand_count < 16u || n_threads <= 1) {
        for (size_t k = 0; k < cand_count; k++) {
            jc_vrc_lookup_one_item(proj, allow_touch, plan, cand_task_indices[k]);
        }
        return;
    }

    jc_vrc_batch_pool_t pool;
    memset(&pool, 0, sizeof(pool));
    pool.proj = proj;
    pool.cands = cand_task_indices;
    pool.cand_count = cand_count;
    pool.allow_touch = allow_touch;
    pool.plan = plan;

#ifdef _WIN32
    HANDLE th[8];
    int spawned = 0;
    for (int t = 0; t < n_threads && t < 8; t++) {
        HANDLE h = CreateThread(NULL, 0, jc_vrc_lookup_worker_win32, &pool, 0, NULL);
        if (h) th[spawned++] = h;
    }
    if (spawned == 0) {
        jc_vrc_lookup_worker_win32(&pool);
    } else {
        WaitForMultipleObjects((DWORD)spawned, th, TRUE, INFINITE);
        for (int t = 0; t < spawned; t++) CloseHandle(th[t]);
    }
#else
    pthread_mutex_init(&pool.mtx, NULL);
    pthread_t th[8];
    int spawned = 0;
    for (int t = 0; t < n_threads && t < 8; t++) {
        if (pthread_create(&th[spawned], NULL, jc_vrc_lookup_worker_posix, &pool) == 0) spawned++;
    }
    if (spawned == 0) {
        jc_vrc_lookup_worker_posix(&pool);
    } else {
        for (int t = 0; t < spawned; t++) pthread_join(th[t], NULL);
    }
    pthread_mutex_destroy(&pool.mtx);
#endif
}

bool lci_cache_lookup(const lci_project_t *proj, const char *cache_key, uint32_t ttl_seconds, double *out_saved_ms) {
    return lci_cache_lookup_ex(proj, cache_key, ttl_seconds, true, out_saved_ms);
}

void lci_cache_enforce_budget(const lci_project_t *proj) {
    if (!proj) return;
    const char *shared = jc_shared_dir(proj);
    if (!shared[0]) return;
    char cache_root[1024];
    jc_join_path(cache_root, sizeof(cache_root), shared, "cache");
    uint64_t max_cache_mb = proj->budgets.max_cache_mb > 0 ? proj->budgets.max_cache_mb : 64;
    uint64_t cache_bytes = lci_dir_total_bytes(cache_root, NULL);
    if (cache_bytes > max_cache_mb * 1024ULL * 1024ULL) {
        lci_arena_t gc_arena;
        lci_arena_init(&gc_arena, 65536);
        lci_storage_stats_t dummy;
        (void)lci_storage_run_gc(&gc_arena, proj, max_cache_mb, proj->budgets.max_journal_mb, false, &dummy);
        lci_arena_destroy(&gc_arena);
    }
}

bool lci_cache_store_ex(const lci_project_t *proj, const char *task_id, const char *cache_key, double saved_wall_ms, bool defer_budget_check) {
    if (!proj || !task_id || !jc_valid_cache_key(cache_key)) {
        return false;
    }
    const char *shared = jc_shared_dir(proj);
    if (!shared[0]) {
        return false;
    }

    char dir_path[1024];
    char sub_rel[64];
    snprintf(sub_rel, sizeof(sub_rel), "cache/vrc/%c%c", cache_key[0], cache_key[1]);
    jc_join_path(dir_path, sizeof(dir_path), shared, sub_rel);
    if (!lci_mkdir_p(dir_path)) {
        return false;
    }

    char vrc_path[1024];
    jc_vrc_path(proj, cache_key, vrc_path, sizeof(vrc_path));

    uint64_t now_ms = lci_epoch_ms();
    int64_t now_s = (int64_t)(now_ms / 1000ULL);
    jc_vrc_record_t rec;
    memset(&rec, 0, sizeof(rec));
    jc_str_copy(rec.task_id, sizeof(rec.task_id), task_id);
    jc_str_copy(rec.cache_key, sizeof(rec.cache_key), cache_key);
    rec.created_epoch_s = now_s;
    rec.created_epoch_ms = now_ms;
    rec.last_hit_epoch_s = now_s;
    rec.hit_count = 0;
    rec.saved_wall_ms = saved_wall_ms > 0.0 ? saved_wall_ms : 0.0;

    if (!jc_write_vrc(vrc_path, &rec, false)) {
        return false;
    }

    if (!defer_budget_check) {
        static uint32_t g_store_cnt = 0;
        g_store_cnt++;
        uint64_t max_cache_mb = proj->budgets.max_cache_mb > 0 ? proj->budgets.max_cache_mb : 64;
        if (max_cache_mb <= 2 || (g_store_cnt % 64u) == 0u) {
            lci_cache_enforce_budget(proj);
        }
    }

    return true;
}

bool lci_cache_store(const lci_project_t *proj, const char *task_id, const char *cache_key, double saved_wall_ms) {
    return lci_cache_store_ex(proj, task_id, cache_key, saved_wall_ms, false);
}

typedef struct {
    const lci_project_t *proj;
    const lci_plan_t *plan;
    const size_t *indices;
    size_t count;
    uint64_t now_ms;
    int64_t now_s;
#ifdef _WIN32
    volatile LONG next_idx;
#else
    size_t next_idx;
    pthread_mutex_t mtx;
#endif
} jc_vrc_store_pool_t;

static void jc_vrc_store_precreated_one(const jc_vrc_store_pool_t *pool, size_t tidx) {
    const lci_plan_item_t *item = &pool->plan->items[tidx];
    const lci_task_def_t *def = &pool->proj->tasks[tidx];
    char vrc_path[1024];
    jc_vrc_path(pool->proj, item->cache_key, vrc_path, sizeof(vrc_path));

    jc_vrc_record_t rec;
    memset(&rec, 0, sizeof(rec));
    jc_str_copy(rec.task_id, sizeof(rec.task_id), def->id ? def->id : "");
    jc_str_copy(rec.cache_key, sizeof(rec.cache_key), item->cache_key);
    rec.created_epoch_s = pool->now_s;
    rec.created_epoch_ms = pool->now_ms;
    rec.last_hit_epoch_s = pool->now_s;
    rec.hit_count = 0;
    rec.saved_wall_ms = item->wall_ms > 0.0 ? item->wall_ms : 0.0;
    (void)jc_write_vrc(vrc_path, &rec, false);
}

#ifdef _WIN32
static DWORD WINAPI jc_vrc_store_worker_win32(LPVOID param) {
    jc_vrc_store_pool_t *pool = (jc_vrc_store_pool_t *)param;
    for (;;) {
        LONG k = InterlockedIncrement(&pool->next_idx) - 1;
        if (k < 0 || (size_t)k >= pool->count) break;
        jc_vrc_store_precreated_one(pool, pool->indices[(size_t)k]);
    }
    return 0;
}
#else
static void *jc_vrc_store_worker_posix(void *param) {
    jc_vrc_store_pool_t *pool = (jc_vrc_store_pool_t *)param;
    for (;;) {
        pthread_mutex_lock(&pool->mtx);
        size_t k = pool->next_idx++;
        pthread_mutex_unlock(&pool->mtx);
        if (k >= pool->count) break;
        jc_vrc_store_precreated_one(pool, pool->indices[k]);
    }
    return NULL;
}
#endif

static int jc_hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

void lci_cache_store_batch_parallel(
    const lci_host_info_t *host,
    const lci_project_t *proj,
    const lci_plan_t *plan
) {
    if (!proj || !plan || plan->item_count == 0) return;
    const char *shared = jc_shared_dir(proj);
    if (!shared[0]) return;

    size_t *to_store = (size_t *)malloc(plan->item_count * sizeof(size_t));
    if (!to_store) return;
    size_t scnt = 0;
    bool bucket_created[256] = {false};

    for (size_t i = 0; i < plan->item_count; i++) {
        const lci_plan_item_t *item = &plan->items[i];
        const lci_task_def_t *def = &proj->tasks[i];
        if (item->selected &&
            item->status == LCI_STATUS_PASSED &&
            !item->sub_package_filter &&
            def->cache_policy != LCI_CACHE_NEVER &&
            !(def->cache_policy == LCI_CACHE_CONDITIONAL_TTL && def->ttl_seconds == 0) &&
            !item->flaky_candidate &&
            jc_valid_cache_key(item->cache_key)) {
            int h0 = jc_hex_nibble(item->cache_key[0]);
            int h1 = jc_hex_nibble(item->cache_key[1]);
            if (h0 >= 0 && h1 >= 0) {
                int bidx = (h0 << 4) | h1;
                if (!bucket_created[bidx]) {
                    char dir_path[1024];
                    char sub_rel[64];
                    snprintf(sub_rel, sizeof(sub_rel), "cache/vrc/%c%c", item->cache_key[0], item->cache_key[1]);
                    jc_join_path(dir_path, sizeof(dir_path), shared, sub_rel);
                    (void)lci_mkdir_p(dir_path);
                    bucket_created[bidx] = true;
                }
            }
            to_store[scnt++] = i;
        }
    }

    if (scnt == 0) {
        free(to_store);
        return;
    }

    jc_vrc_store_pool_t pool;
    memset(&pool, 0, sizeof(pool));
    pool.proj = proj;
    pool.plan = plan;
    pool.indices = to_store;
    pool.count = scnt;
    pool.now_ms = lci_epoch_ms();
    pool.now_s = (int64_t)(pool.now_ms / 1000ULL);

    int n_threads = (host && host->cpu_cores > 0) ? host->cpu_cores : 4;
    if (n_threads > 8) n_threads = 8;

    if (scnt < 16u || n_threads <= 1) {
        for (size_t k = 0; k < scnt; k++) {
            jc_vrc_store_precreated_one(&pool, to_store[k]);
        }
    } else {
#ifdef _WIN32
        HANDLE th[8];
        int spawned = 0;
        for (int t = 0; t < n_threads && t < 8; t++) {
            HANDLE h = CreateThread(NULL, 0, jc_vrc_store_worker_win32, &pool, 0, NULL);
            if (h) th[spawned++] = h;
        }
        if (spawned == 0) {
            jc_vrc_store_worker_win32(&pool);
        } else {
            WaitForMultipleObjects((DWORD)spawned, th, TRUE, INFINITE);
            for (int t = 0; t < spawned; t++) CloseHandle(th[t]);
        }
#else
        pthread_mutex_init(&pool.mtx, NULL);
        pthread_t th[8];
        int spawned = 0;
        for (int t = 0; t < n_threads && t < 8; t++) {
            if (pthread_create(&th[spawned], NULL, jc_vrc_store_worker_posix, &pool) == 0) spawned++;
        }
        if (spawned == 0) {
            jc_vrc_store_worker_posix(&pool);
        } else {
            for (int t = 0; t < spawned; t++) pthread_join(th[t], NULL);
        }
        pthread_mutex_destroy(&pool.mtx);
#endif
    }

    free(to_store);
    /* Only walk all 256 VRC subdirectories immediately when cache budget is small (<= 8 MB)
     * or when storing a large batch (>= 256 entries) or periodically via marker counter */
    uint64_t max_cache_mb = proj->budgets.max_cache_mb > 0 ? proj->budgets.max_cache_mb : 64;
    bool need_scan = (max_cache_mb <= 8) || (scnt >= 256);
    if (!need_scan) {
        char cnt_path[1024];
        jc_join_path(cnt_path, sizeof(cnt_path), shared, "cache/.store_counter");
        uint64_t acc = scnt;
        FILE *cfp = lci_fopen_utf8(cnt_path, "rb");
        if (cfp) {
            unsigned long long prev = 0;
            if (fscanf(cfp, "%llu", &prev) == 1) acc += (uint64_t)prev;
            fclose(cfp);
        }
        if (acc >= 512ULL) {
            need_scan = true;
            acc = 0;
        }
        char cbuf[32];
        int clen = snprintf(cbuf, sizeof(cbuf), "%llu\n", (unsigned long long)acc);
        if (clen > 0) (void)lci_atomic_write_file_ex(cnt_path, cbuf, (size_t)clen, false);
    }
    if (need_scan) {
        lci_cache_enforce_budget(proj);
    }
}

/* =========================================================================
 * 5-Category Storage Stats, Integrity Verification & Cost-Weighted LRU GC
 * ========================================================================= */

typedef struct {
    lci_storage_stats_t *stats;
} jc_stats_ctx_t;

static void jc_vrc_stats_cb(const char *full_path, const char *name, uint64_t size_bytes, void *userdata) {
    (void)size_bytes;
    jc_stats_ctx_t *ctx = (jc_stats_ctx_t *)userdata;
    if (!jc_ends_with(name, ".vrc")) {
        return;
    }
    ctx->stats->vrc_entry_count++;
    jc_vrc_record_t rec;
    if (jc_read_and_verify_vrc(full_path, &rec)) {
        uint64_t mult = rec.hit_count > 0 ? rec.hit_count : 1;
        ctx->stats->total_saved_ms += (uint64_t)(rec.saved_wall_ms * (double)mult);
    }
}

static void jc_jseg_count_cb(const char *full_path, const char *name, uint64_t size_bytes, void *userdata) {
    (void)full_path;
    (void)size_bytes;
    lci_storage_stats_t *st = (lci_storage_stats_t *)userdata;
    if (jc_ends_with(name, ".jseg")) {
        st->journal_segment_count++;
    }
}

void lci_storage_collect_stats(const lci_project_t *proj, const char *self_exe_path, lci_storage_stats_t *out) {
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (!proj) {
        return;
    }

    if (self_exe_path && self_exe_path[0]) {
        uint64_t exe_sz = 0;
        if (jc_file_size(self_exe_path, &exe_sz)) {
            out->cat1_engine_binary_bytes = exe_sz;
        }
#ifdef _WIN32
        else {
            char exe_with_ext[1024];
            snprintf(exe_with_ext, sizeof(exe_with_ext), "%s.exe", self_exe_path);
            if (jc_file_size(exe_with_ext, &exe_sz)) {
                out->cat1_engine_binary_bytes = exe_sz;
            }
        }
#endif
    }

    /* CAT-4: Read-only observation of target project build artifacts */
    if (proj->repo_root[0]) {
        static const char *const cat4_dirs[] = {
            "target", "node_modules", "build", "dist", ".pytest_cache"
        };
        for (size_t i = 0; i < sizeof(cat4_dirs) / sizeof(cat4_dirs[0]); i++) {
            char d[1024];
            jc_join_path(d, sizeof(d), proj->repo_root, cat4_dirs[i]);
            if (lci_dir_exists(d)) {
                out->cat4_target_artifacts_bytes += lci_dir_total_bytes(d, NULL);
            }
        }
    }

    const char *shared = jc_shared_dir(proj);
    const char *local = jc_local_dir(proj);

    if (shared[0]) {
        char cache_dir[1024];
        char vrc_dir[1024];
        char journal_dir[1024];
        char seg_dir[1024];
        jc_join_path(cache_dir, sizeof(cache_dir), shared, "cache");
        jc_join_path(vrc_dir, sizeof(vrc_dir), cache_dir, "vrc");
        jc_join_path(journal_dir, sizeof(journal_dir), shared, "journal");
        jc_join_path(seg_dir, sizeof(seg_dir), journal_dir, "segments");

        if (lci_dir_exists(cache_dir)) {
            out->cat5_cache_bytes += lci_dir_total_bytes(cache_dir, NULL);
        }
        if (lci_dir_exists(vrc_dir)) {
            jc_stats_ctx_t sctx = {out};
            jc_walk_dir(vrc_dir, true, jc_vrc_stats_cb, &sctx);
        }
        if (lci_dir_exists(journal_dir)) {
            out->cat5_journal_bytes += lci_dir_total_bytes(journal_dir, NULL);
        }
        if (lci_dir_exists(seg_dir)) {
            jc_walk_dir(seg_dir, false, jc_jseg_count_cb, out);
        }
    }

    if (local[0]) {
        char idx_dir[1024];
        char runs_dir[1024];
        jc_join_path(idx_dir, sizeof(idx_dir), local, "index");
        jc_join_path(runs_dir, sizeof(runs_dir), local, "runs");
        if (lci_dir_exists(idx_dir)) {
            out->cat5_index_and_runs_bytes += lci_dir_total_bytes(idx_dir, NULL);
        }
        if (lci_dir_exists(runs_dir)) {
            out->cat5_index_and_runs_bytes += lci_dir_total_bytes(runs_dir, NULL);
        }
        if (strcmp(local, shared) != 0) {
            char lcache[1024];
            char ljournal[1024];
            jc_join_path(lcache, sizeof(lcache), local, "cache");
            jc_join_path(ljournal, sizeof(ljournal), local, "journal");
            if (lci_dir_exists(lcache)) {
                out->cat5_cache_bytes += lci_dir_total_bytes(lcache, NULL);
            }
            if (lci_dir_exists(ljournal)) {
                out->cat5_journal_bytes += lci_dir_total_bytes(ljournal, NULL);
            }
        }
    }
}

typedef struct {
    bool repair;
    size_t corrupted_found;
    size_t corrupted_purged;
    uint64_t reclaimed_bytes;
    bool all_ok;
} jc_verify_ctx_t;

static void jc_verify_vrc_cb(const char *full_path, const char *name, uint64_t size_bytes, void *userdata) {
    jc_verify_ctx_t *ctx = (jc_verify_ctx_t *)userdata;
    if (jc_ends_with(name, ".tmp") || jc_ends_with(name, ".corrupt")) {
        if (ctx->repair) {
            if (jc_unlink_file(full_path)) {
                ctx->corrupted_purged++;
                ctx->reclaimed_bytes += size_bytes;
            } else {
                ctx->all_ok = false;
            }
        }
        return;
    }
    if (!jc_ends_with(name, ".vrc")) {
        return;
    }
    if (!jc_read_and_verify_vrc(full_path, NULL)) {
        ctx->corrupted_found++;
        if (ctx->repair) {
            if (jc_unlink_file(full_path)) {
                ctx->corrupted_purged++;
                ctx->reclaimed_bytes += size_bytes;
            } else {
                ctx->all_ok = false;
            }
        }
    }
}

static bool jc_verify_file_crc_only(const char *path, const char *expected_magic_prefix) {
    lci_arena_t a;
    lci_arena_init(&a, 16384);
    size_t len = 0;
    char *data = lci_read_file_arena(&a, path, &len);
    if (!data) {
        lci_arena_destroy(&a);
        return false;
    }
    size_t payload_len = 0;
    bool ok = jc_verify_crc32_footer(data, len, &payload_len);
    if (ok && expected_magic_prefix) {
        size_t mlen = strlen(expected_magic_prefix);
        if (payload_len < mlen || memcmp(data, expected_magic_prefix, mlen) != 0) {
            ok = false;
        }
    }
    lci_arena_destroy(&a);
    return ok;
}

static void jc_verify_jseg_cb(const char *full_path, const char *name, uint64_t size_bytes, void *userdata) {
    jc_verify_ctx_t *ctx = (jc_verify_ctx_t *)userdata;
    if (jc_ends_with(name, ".tmp") || jc_ends_with(name, ".corrupt")) {
        if (ctx->repair) {
            if (jc_unlink_file(full_path)) {
                ctx->corrupted_purged++;
                ctx->reclaimed_bytes += size_bytes;
            } else {
                ctx->all_ok = false;
            }
        }
        return;
    }
    if (!jc_ends_with(name, ".jseg")) {
        return;
    }
    if (!jc_verify_file_crc_only(full_path, "jseg_v1\t")) {
        ctx->corrupted_found++;
        if (ctx->repair) {
            if (jc_unlink_file(full_path)) {
                ctx->corrupted_purged++;
                ctx->reclaimed_bytes += size_bytes;
            } else {
                ctx->all_ok = false;
            }
        }
    }
}

bool lci_cache_verify_integrity(const lci_project_t *proj, bool repair, lci_storage_stats_t *out) {
    double t0 = lci_now_ms();
    if (!proj) {
        return false;
    }
    const char *shared = jc_shared_dir(proj);
    if (!shared[0]) {
        return false;
    }

    jc_verify_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.repair = repair;
    ctx.all_ok = true;

    char vrc_dir[1024];
    char journal_dir[1024];
    char seg_dir[1024];
    char snap_path[1024];
    jc_join_path(vrc_dir, sizeof(vrc_dir), shared, "cache/vrc");
    jc_join_path(journal_dir, sizeof(journal_dir), shared, "journal");
    jc_join_path(seg_dir, sizeof(seg_dir), journal_dir, "segments");
    jc_join_path(snap_path, sizeof(snap_path), journal_dir, "rollup.snap");

    if (lci_dir_exists(vrc_dir)) {
        jc_walk_dir(vrc_dir, true, jc_verify_vrc_cb, &ctx);
    }

    if (lci_file_exists(snap_path)) {
        if (!jc_verify_file_crc_only(snap_path, "rollup_v1\t")) {
            ctx.corrupted_found++;
            if (repair) {
                uint64_t sz = 0;
                (void)jc_file_size(snap_path, &sz);
                if (jc_unlink_file(snap_path)) {
                    ctx.corrupted_purged++;
                    ctx.reclaimed_bytes += sz;
                } else {
                    ctx.all_ok = false;
                }
            }
        }
    }

    if (lci_dir_exists(seg_dir)) {
        jc_walk_dir(seg_dir, false, jc_verify_jseg_cb, &ctx);
    }

    if (out) {
        lci_storage_collect_stats(proj, NULL, out);
        out->corrupted_purged = ctx.corrupted_purged;
        out->reclaimed_bytes = ctx.reclaimed_bytes;
        double dt = lci_now_ms() - t0;
        out->gc_wall_ms = dt >= 0.0 ? dt : 0.0;
    }

    if (!repair && ctx.corrupted_found > 0) {
        return false;
    }
    return ctx.all_ok;
}

typedef struct {
    char *path;
    uint64_t size_bytes;
    int64_t last_hit_epoch_s;
    double score;
} jc_vrc_evict_item_t;

typedef struct {
    jc_vrc_evict_item_t *items;
    size_t count;
    size_t cap;
    int64_t now_s;
    size_t corrupted_purged;
    uint64_t reclaimed_bytes;
} jc_vrc_evict_list_t;

static void jc_gc_vrc_collect_cb(const char *full_path, const char *name, uint64_t size_bytes, void *userdata) {
    jc_vrc_evict_list_t *list = (jc_vrc_evict_list_t *)userdata;
    if (jc_ends_with(name, ".tmp") || jc_ends_with(name, ".corrupt")) {
        if (jc_unlink_file(full_path)) {
            list->corrupted_purged++;
            list->reclaimed_bytes += size_bytes;
        }
        return;
    }
    if (!jc_ends_with(name, ".vrc")) {
        return;
    }
    jc_vrc_record_t rec;
    if (!jc_read_and_verify_vrc(full_path, &rec)) {
        if (jc_unlink_file(full_path)) {
            list->corrupted_purged++;
            list->reclaimed_bytes += size_bytes;
        }
        return;
    }

    if (list->count >= list->cap) {
        size_t ncap = list->cap == 0 ? 64 : list->cap * 2;
        jc_vrc_evict_item_t *ni = (jc_vrc_evict_item_t *)realloc(list->items, ncap * sizeof(jc_vrc_evict_item_t));
        if (!ni) {
            return;
        }
        list->items = ni;
        list->cap = ncap;
    }
    size_t plen = strlen(full_path);
    char *pdup = (char *)malloc(plen + 1);
    if (!pdup) {
        return;
    }
    memcpy(pdup, full_path, plen + 1);

    double age_s = (list->now_s > rec.last_hit_epoch_s) ? (double)(list->now_s - rec.last_hit_epoch_s) : 0.0;
    double score = (rec.saved_wall_ms * (1.0 + (double)rec.hit_count)) / (1.0 + age_s / 3600.0);

    list->items[list->count].path = pdup;
    list->items[list->count].size_bytes = size_bytes;
    list->items[list->count].last_hit_epoch_s = rec.last_hit_epoch_s;
    list->items[list->count].score = score;
    list->count++;
}

static int jc_evict_cmp(const void *pa, const void *pb) {
    const jc_vrc_evict_item_t *ea = (const jc_vrc_evict_item_t *)pa;
    const jc_vrc_evict_item_t *eb = (const jc_vrc_evict_item_t *)pb;
    if (ea->score < eb->score) return -1;
    if (ea->score > eb->score) return 1;
    if (ea->last_hit_epoch_s < eb->last_hit_epoch_s) return -1;
    if (ea->last_hit_epoch_s > eb->last_hit_epoch_s) return 1;
    return strcmp(ea->path, eb->path);
}

static void jc_clean_junk_cb(const char *full_path, const char *name, uint64_t size_bytes, void *userdata) {
    jc_vrc_evict_list_t *list = (jc_vrc_evict_list_t *)userdata;
    if (jc_ends_with(name, ".tmp") || jc_ends_with(name, ".corrupt")) {
        if (jc_unlink_file(full_path)) {
            list->corrupted_purged++;
            list->reclaimed_bytes += size_bytes;
        }
    }
}

bool lci_storage_run_gc(
    lci_arena_t *a,
    const lci_project_t *proj,
    uint64_t max_cache_mb,
    uint64_t max_journal_mb,
    bool aggressive,
    lci_storage_stats_t *out
) {
    double t0 = lci_now_ms();
    if (!proj) {
        return false;
    }
    const char *shared = jc_shared_dir(proj);
    if (!shared[0]) {
        return false;
    }

    bool owns_arena = (a == NULL);
    lci_arena_t local_a;
    if (owns_arena) {
        lci_arena_init(&local_a, 65536);
        a = &local_a;
    }

    uint64_t journal_reclaimed = 0;
    size_t journal_corrupted = 0;
    lci_journal_t j;
    (void)jc_journal_load_internal(
        a,
        proj,
        NULL,
        &j,
        true,
        max_journal_mb,
        &journal_reclaimed,
        &journal_corrupted
    );

    char cache_dir[1024];
    char vrc_dir[1024];
    char journal_dir[1024];
    jc_join_path(cache_dir, sizeof(cache_dir), shared, "cache");
    jc_join_path(vrc_dir, sizeof(vrc_dir), cache_dir, "vrc");
    jc_join_path(journal_dir, sizeof(journal_dir), shared, "journal");

    jc_vrc_evict_list_t ev = {0};
    ev.now_s = lci_epoch_sec();
    ev.corrupted_purged = journal_corrupted;
    ev.reclaimed_bytes = journal_reclaimed;

    if (lci_dir_exists(journal_dir)) {
        jc_walk_dir(journal_dir, true, jc_clean_junk_cb, &ev);
    }
    if (lci_dir_exists(vrc_dir)) {
        jc_walk_dir(vrc_dir, true, jc_gc_vrc_collect_cb, &ev);
    }

    uint64_t current_cache_bytes = lci_dir_exists(cache_dir) ? lci_dir_total_bytes(cache_dir, NULL) : 0;
    uint64_t target_bytes = aggressive ? 0ULL : ((max_cache_mb * 1024ULL * 1024ULL * 3ULL) / 4ULL);
    size_t evicted_count = 0;

    if (current_cache_bytes > target_bytes && ev.count > 0) {
        qsort(ev.items, ev.count, sizeof(jc_vrc_evict_item_t), jc_evict_cmp);
        for (size_t i = 0; i < ev.count && current_cache_bytes > target_bytes; i++) {
            if (jc_unlink_file(ev.items[i].path)) {
                evicted_count++;
                ev.reclaimed_bytes += ev.items[i].size_bytes;
                if (current_cache_bytes >= ev.items[i].size_bytes) {
                    current_cache_bytes -= ev.items[i].size_bytes;
                } else {
                    current_cache_bytes = 0;
                }
            }
        }
    }

    for (size_t i = 0; i < ev.count; i++) {
        free(ev.items[i].path);
    }
    free(ev.items);

    if (out) {
        lci_storage_collect_stats(proj, NULL, out);
        out->corrupted_purged = ev.corrupted_purged;
        out->evicted_count = evicted_count;
        out->reclaimed_bytes = ev.reclaimed_bytes;
        double dt = lci_now_ms() - t0;
        out->gc_wall_ms = dt >= 0.0 ? dt : 0.0;
    }

    if (owns_arena) {
        lci_arena_destroy(&local_a);
    }
    return true;
}
