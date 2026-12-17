#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#else
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "lci.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Path & String Helpers
 * ========================================================================= */

static void normalize_abs_slashes(char *p) {
    if (!p) return;
    for (size_t i = 0; p[i] != '\0'; i++) {
        if (p[i] == '\\') p[i] = '/';
    }
    size_t len = strlen(p);
    while (len > 1u && p[len - 1u] == '/') {
        if (len == 3u && isalpha((unsigned char)p[0]) && p[1] == ':') break;
        p[--len] = '\0';
    }
}

static bool is_abs_path(const char *p) {
    if (!p || !p[0]) return false;
    if (p[0] == '/' || p[0] == '\\') return true;
    if (isalpha((unsigned char)p[0]) && p[1] == ':' && (p[2] == '/' || p[2] == '\\')) return true;
    return false;
}

static bool resolve_abs_path(const char *in_path, char *out_buf, size_t out_cap) {
    if (!in_path || !in_path[0] || !out_buf || out_cap == 0) return false;
#ifdef _WIN32
    wchar_t win_in[1024];
    wchar_t win_full[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, in_path, -1, win_in, 1024) > 0 &&
        _wfullpath(win_full, win_in, 1024) != NULL) {
        if (WideCharToMultiByte(CP_UTF8, 0, win_full, -1, out_buf, (int)out_cap, NULL, NULL) <= 0) {
            snprintf(out_buf, out_cap, "%s", in_path);
        }
    } else {
        snprintf(out_buf, out_cap, "%s", in_path);
    }
#else
    char tmp[1024];
    if (realpath(in_path, tmp) != NULL) {
        snprintf(out_buf, out_cap, "%s", tmp);
    } else {
        if (is_abs_path(in_path)) {
            snprintf(out_buf, out_cap, "%s", in_path);
        } else {
            char cwd[512];
            if (getcwd(cwd, sizeof(cwd)) != NULL) {
                snprintf(out_buf, out_cap, "%s/%s", cwd, in_path);
            } else {
                snprintf(out_buf, out_cap, "%s", in_path);
            }
        }
    }
#endif
    normalize_abs_slashes(out_buf);
    return true;
}

static void join_path(char *out, size_t cap, const char *base, const char *rel) {
    if (!rel || !rel[0] || strcmp(rel, ".") == 0) {
        snprintf(out, cap, "%s", base);
        normalize_abs_slashes(out);
        return;
    }
    size_t blen = strlen(base);
    if (blen > 0 && (base[blen - 1u] == '/' || base[blen - 1u] == '\\')) {
        snprintf(out, cap, "%s%s", base, rel);
    } else {
        snprintf(out, cap, "%s/%s", base, rel);
    }
    normalize_abs_slashes(out);
}

static const char *path_basename_ptr(const char *p) {
    if (!p) return "project";
    const char *s1 = strrchr(p, '/');
    const char *s2 = strrchr(p, '\\');
    const char *s = s1;
    if (s2 && (!s || s2 > s)) s = s2;
    return (s && s[1] != '\0') ? (s + 1) : p;
}

static bool read_small_trimmed_file(const char *path, char *out, size_t out_cap) {
    FILE *fp = lci_fopen_utf8(path, "rb");
    if (!fp) return false;
    size_t n = fread(out, 1u, out_cap - 1u, fp);
    fclose(fp);
    out[n] = '\0';
    while (n > 0 && (out[n - 1u] == '\n' || out[n - 1u] == '\r' ||
                     out[n - 1u] == ' '  || out[n - 1u] == '\t')) {
        out[--n] = '\0';
    }
    return n > 0;
}

static void set_err(char *err_buf, size_t err_cap, const char *msg) {
    if (err_buf && err_cap > 0) {
        snprintf(err_buf, err_cap, "%s", msg ? msg : "unknown error");
    }
}

/* =========================================================================
 * 1. Fast Repository & Worktree Path Discovery (< 0.2 ms, zero git spawn)
 * ========================================================================= */

bool lci_project_discover_paths(const char *repo_arg, const char *config_arg, const char *shared_arg, lci_project_t *proj) {
    if (!proj) return false;
    memset(proj, 0, sizeof(*proj));

    char start_dir[512];
    if (repo_arg && repo_arg[0]) {
        resolve_abs_path(repo_arg, start_dir, sizeof(start_dir));
    } else {
        char cwd[512];
#ifdef _WIN32
        wchar_t wcwd[1024];
        if (_wgetcwd(wcwd, 1024) == NULL ||
            WideCharToMultiByte(CP_UTF8, 0, wcwd, -1, cwd, (int)sizeof(cwd), NULL, NULL) <= 0) {
            snprintf(cwd, sizeof(cwd), ".");
        }
#else
        if (getcwd(cwd, sizeof(cwd)) == NULL) {
            snprintf(cwd, sizeof(cwd), ".");
        }
#endif
        resolve_abs_path(cwd, start_dir, sizeof(start_dir));
    }

    /* Walk up looking for lci.json or .git */
    char cur[512];
    snprintf(cur, sizeof(cur), "%s", start_dir);
    bool found_root = false;

    for (;;) {
        char cand_cfg[560];
        char cand_git[560];
        join_path(cand_cfg, sizeof(cand_cfg), cur, "lci.json");
        join_path(cand_git, sizeof(cand_git), cur, ".git");
        if (lci_file_exists(cand_cfg) || lci_dir_exists(cand_git) || lci_file_exists(cand_git)) {
            snprintf(proj->repo_root, sizeof(proj->repo_root), "%s", cur);
            found_root = true;
            break;
        }
        /* Move to parent */
        char *slash = strrchr(cur, '/');
        if (!slash) break;
        if (slash == cur) {
            if (cur[1] == '\0') break;
            cur[1] = '\0';
        } else if (slash == cur + 2 && isalpha((unsigned char)cur[0]) && cur[1] == ':') {
            if (cur[3] == '\0') break;
            cur[3] = '\0';
        } else {
            *slash = '\0';
        }
    }

    if (!found_root) {
        snprintf(proj->repo_root, sizeof(proj->repo_root), "%s", start_dir);
    }
    normalize_abs_slashes(proj->repo_root);

    /* Inspect .git (directory vs worktree pointer file) */
    char dot_git[560];
    join_path(dot_git, sizeof(dot_git), proj->repo_root, ".git");
    if (lci_dir_exists(dot_git)) {
        proj->has_git = true;
        proj->is_worktree = false;
        snprintf(proj->git_dir, sizeof(proj->git_dir), "%s", dot_git);
        snprintf(proj->git_common_dir, sizeof(proj->git_common_dir), "%s", dot_git);
    } else if (lci_file_exists(dot_git)) {
        char line[600];
        if (read_small_trimmed_file(dot_git, line, sizeof(line))) {
            const char *prefix = "gitdir:";
            if (strncmp(line, prefix, strlen(prefix)) == 0) {
                const char *gpath = line + strlen(prefix);
                while (*gpath == ' ' || *gpath == '\t') gpath++;
                char raw_gd[600];
                if (is_abs_path(gpath)) {
                    snprintf(raw_gd, sizeof(raw_gd), "%s", gpath);
                } else {
                    join_path(raw_gd, sizeof(raw_gd), proj->repo_root, gpath);
                }
                resolve_abs_path(raw_gd, proj->git_dir, sizeof(proj->git_dir));
                proj->has_git = true;

                char common_file[560];
                join_path(common_file, sizeof(common_file), proj->git_dir, "commondir");
                char cdir_rel[512];
                if (lci_file_exists(common_file) && read_small_trimmed_file(common_file, cdir_rel, sizeof(cdir_rel))) {
                    char raw_cd[1024];
                    if (is_abs_path(cdir_rel)) {
                        snprintf(raw_cd, sizeof(raw_cd), "%s", cdir_rel);
                    } else {
                        join_path(raw_cd, sizeof(raw_cd), proj->git_dir, cdir_rel);
                    }
                    resolve_abs_path(raw_cd, proj->git_common_dir, sizeof(proj->git_common_dir));
                    proj->is_worktree = (strcmp(proj->git_common_dir, proj->git_dir) != 0);
                } else {
                    /* Fallback: check if git_dir looks like .../.git/worktrees/<name> */
                    const char *wt_marker = strstr(proj->git_dir, "/.git/worktrees/");
                    if (wt_marker) {
                        size_t prefix_len = (size_t)(wt_marker - proj->git_dir) + 5u;
                        if (prefix_len < sizeof(proj->git_common_dir)) {
                            memcpy(proj->git_common_dir, proj->git_dir, prefix_len);
                            proj->git_common_dir[prefix_len] = '\0';
                            proj->is_worktree = true;
                        }
                    }
                    if (!proj->git_common_dir[0]) {
                        snprintf(proj->git_common_dir, sizeof(proj->git_common_dir), "%s", proj->git_dir);
                        proj->is_worktree = false;
                    }
                }
            }
        }
    }

    /* State directories */
    join_path(proj->state_local_dir, sizeof(proj->state_local_dir), proj->repo_root, ".lci");
    if (shared_arg && shared_arg[0]) {
        resolve_abs_path(shared_arg, proj->state_shared_dir, sizeof(proj->state_shared_dir));
    } else if (proj->is_worktree && proj->git_common_dir[0]) {
        join_path(proj->state_shared_dir, sizeof(proj->state_shared_dir), proj->git_common_dir, "lci-shared");
    } else {
        snprintf(proj->state_shared_dir, sizeof(proj->state_shared_dir), "%s", proj->state_local_dir);
    }

    /* Config path */
    if (config_arg && config_arg[0]) {
        proj->explicit_config_requested = true;
        if (is_abs_path(config_arg) || lci_file_exists(config_arg)) {
            resolve_abs_path(config_arg, proj->config_path, sizeof(proj->config_path));
        } else {
            char combined[560];
            join_path(combined, sizeof(combined), proj->repo_root, config_arg);
            resolve_abs_path(combined, proj->config_path, sizeof(proj->config_path));
        }
    } else {
        proj->explicit_config_requested = false;
        join_path(proj->config_path, sizeof(proj->config_path), proj->repo_root, "lci.json");
    }

    return proj->repo_root[0] != '\0';
}

/* =========================================================================
 * 2. Fast Cached Toolchain Fingerprint
 * ========================================================================= */

static void compute_or_load_toolchain_fp(const lci_project_t *proj, char out_fp[128]) {
    char fp_path[560];
    join_path(fp_path, sizeof(fp_path), proj->state_local_dir, "index/toolchain_fp.txt");

    const char *path_env = getenv("PATH");
    char path_sha[65] = {0};
    lci_sha256_bytes_hex(path_env ? path_env : "", path_env ? strlen(path_env) : 0u, path_sha);
    path_sha[16] = '\0';

    char cached_line[192];
    if (read_small_trimmed_file(fp_path, cached_line, sizeof(cached_line))) {
        const char *colon = strchr(cached_line, ':');
        if (colon && (size_t)(colon - cached_line) == 16u &&
            strncmp(cached_line, path_sha, 16u) == 0 && colon[1] != '\0') {
            snprintf(out_fp, 128u, "%s", colon + 1);
            return;
        }
    }

    static const char *const tools[] = { "gcc", "go", "rustc", "python", "node" };
    lci_sha256_ctx_t ctx;
    lci_sha256_init(&ctx);
    bool found_any = false;

    if (path_env && path_env[0]) {
#ifdef _WIN32
        for (size_t t = 0; t < sizeof(tools) / sizeof(tools[0]); t++) {
            wchar_t wtool[64];
            wchar_t wfound[1024];
            if (MultiByteToWideChar(CP_UTF8, 0, tools[t], -1, wtool, 64) > 0) {
                DWORD n = SearchPathW(NULL, wtool, L".exe", 1024, wfound, NULL);
                if (n > 0 && n < 1024) {
                    WIN32_FILE_ATTRIBUTE_DATA fad;
                    if (GetFileAttributesExW(wfound, GetFileExInfoStandard, &fad) &&
                        !(fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                        lci_sha256_update(&ctx, tools[t], strlen(tools[t]));
                        lci_sha256_update(&ctx, &fad.nFileSizeLow, sizeof(fad.nFileSizeLow));
                        lci_sha256_update(&ctx, &fad.nFileSizeHigh, sizeof(fad.nFileSizeHigh));
                        lci_sha256_update(&ctx, &fad.ftLastWriteTime, sizeof(fad.ftLastWriteTime));
                        found_any = true;
                    }
                }
            }
        }
#else
        const char sep = ':';
        for (size_t t = 0; t < sizeof(tools) / sizeof(tools[0]); t++) {
            const char *p = path_env;
            while (*p) {
                const char *next = strchr(p, sep);
                size_t dlen = next ? (size_t)(next - p) : strlen(p);
                if (dlen > 0 && dlen < 440u) {
                    char dir[450];
                    memcpy(dir, p, dlen);
                    dir[dlen] = '\0';
                    char cand[512];
                    snprintf(cand, sizeof(cand), "%s/%s", dir, tools[t]);
                    struct stat st;
                    if (stat(cand, &st) == 0 && S_ISREG(st.st_mode)) {
                        uint64_t sz = (uint64_t)st.st_size;
                        uint64_t mt = (uint64_t)st.st_mtime;
                        lci_sha256_update(&ctx, tools[t], strlen(tools[t]));
                        lci_sha256_update(&ctx, &sz, sizeof(sz));
                        lci_sha256_update(&ctx, &mt, sizeof(mt));
                        found_any = true;
                        break;
                    }
                }
                if (!next) break;
                p = next + 1;
            }
        }
#endif
    }

    if (found_any) {
        uint8_t dig[32];
        char hex[65];
        lci_sha256_final(&ctx, dig);
        lci_sha256_to_hex(dig, hex);
        snprintf(out_fp, 128u, "tc-%.16s", hex);
    } else {
        snprintf(out_fp, 128u, "host-default-v1");
    }

    char persist_line[192];
    snprintf(persist_line, sizeof(persist_line), "%s:%s", path_sha, out_fp);
    (void)lci_atomic_write_file_ex(fp_path, persist_line, strlen(persist_line), false);
}

/* =========================================================================
 * 3. JSON Parsing Helpers for lci.json & auto_project.json
 * ========================================================================= */

static const char **parse_str_array_arena(lci_arena_t *a, const lci_json_val_t *arr_val, bool normalize_paths, size_t *out_count) {
    *out_count = 0;
    if (!arr_val || arr_val->type != LCI_JSON_ARRAY || arr_val->u.arr.count == 0) {
        return NULL;
    }
    size_t cnt = arr_val->u.arr.count;
    const char **out = (const char **)lci_arena_alloc(a, cnt * sizeof(const char *));
    size_t w = 0;
    for (size_t i = 0; i < cnt; i++) {
        const lci_json_val_t *item = arr_val->u.arr.items[i];
        if (item && item->type == LCI_JSON_STRING && item->u.str) {
            char *s = lci_arena_strdup(a, item->u.str);
            if (normalize_paths) lci_normalize_rel_path(s);
            out[w++] = s;
        }
    }
    *out_count = w;
    return out;
}

static lci_confidence_t confidence_from_str(const char *s) {
    if (!s) return LCI_CONF_KNOWN;
    if (strcmp(s, "known") == 0) return LCI_CONF_KNOWN;
    if (strcmp(s, "estimated") == 0) return LCI_CONF_ESTIMATED;
    if (strcmp(s, "unknown") == 0) return LCI_CONF_UNKNOWN;
    return LCI_CONF_UNKNOWN;
}

static lci_cache_policy_t cache_policy_from_str(const char *s) {
    if (!s) return LCI_CACHE_HERMETIC;
    if (strcmp(s, "hermetic_deterministic") == 0) return LCI_CACHE_HERMETIC;
    if (strcmp(s, "conditional_ttl") == 0) return LCI_CACHE_CONDITIONAL_TTL;
    if (strcmp(s, "non_deterministic_or_external") == 0 || strcmp(s, "never") == 0) {
        return LCI_CACHE_NEVER;
    }
    return LCI_CACHE_HERMETIC;
}

static const char *cache_policy_to_str(lci_cache_policy_t p) {
    switch (p) {
        case LCI_CACHE_HERMETIC:        return "hermetic_deterministic";
        case LCI_CACHE_CONDITIONAL_TTL: return "conditional_ttl";
        case LCI_CACHE_NEVER:           return "non_deterministic_or_external";
        default:                        return "hermetic_deterministic";
    }
}

static bool is_valid_category_str(const char *s) {
    if (!s || !s[0]) return false;
    static const char *const cats[] = {
        "format", "lint", "typecheck", "build", "unit", "integration",
        "contract", "e2e", "dep_check", "package", "differential", "custom"
    };
    for (size_t i = 0; i < sizeof(cats) / sizeof(cats[0]); i++) {
        if (strcmp(s, cats[i]) == 0) return true;
    }
    return false;
}

static bool is_valid_confidence_str(const char *s) {
    if (!s) return false;
    return strcmp(s, "known") == 0 || strcmp(s, "estimated") == 0 || strcmp(s, "unknown") == 0;
}

static bool is_valid_cache_policy_str(const char *s) {
    if (!s) return false;
    return strcmp(s, "hermetic_deterministic") == 0 ||
           strcmp(s, "conditional_ttl") == 0 ||
           strcmp(s, "non_deterministic_or_external") == 0;
}

static bool check_json_int_field(const lci_json_val_t *obj, const char *key, int64_t min_v, int64_t max_v, bool *present, int64_t *out_v) {
    const lci_json_val_t *v = lci_json_obj_get(obj, key);
    if (!v) {
        if (present) *present = false;
        return true;
    }
    if (present) *present = true;
    if (v->type != LCI_JSON_NUMBER) return false;
    double d = v->u.num;
    int64_t iv = (int64_t)d;
    if ((double)iv != d) return false;
    if (iv < min_v || iv > max_v) return false;
    if (out_v) *out_v = iv;
    return true;
}

static bool check_str_array_field(const lci_json_val_t *obj, const char *key) {
    const lci_json_val_t *v = lci_json_obj_get(obj, key);
    if (!v) return true;
    if (v->type != LCI_JSON_ARRAY) return false;
    for (size_t i = 0; i < v->u.arr.count; i++) {
        const lci_json_val_t *it = v->u.arr.items[i];
        if (!it || it->type != LCI_JSON_STRING || !it->u.str) return false;
    }
    return true;
}

static bool check_allowed_keys(
    const lci_json_val_t *obj,
    const char *const *allowed,
    size_t allowed_cnt,
    const char *ctx_name,
    char *err_buf,
    size_t err_cap
) {
    if (!obj || obj->type != LCI_JSON_OBJECT) return true;
    for (size_t i = 0; i < obj->u.obj.count; i++) {
        const char *k = obj->u.obj.pairs[i].key;
        if (!k) continue;
        bool ok = false;
        for (size_t j = 0; j < allowed_cnt; j++) {
            if (strcmp(k, allowed[j]) == 0) {
                ok = true;
                break;
            }
        }
        if (!ok) {
            char msg[256];
            snprintf(msg, sizeof(msg), "unknown property '%s' in %s", k, ctx_name);
            set_err(err_buf, err_cap, msg);
            return false;
        }
    }
    return true;
}

static bool parse_project_from_json(lci_arena_t *a, const lci_json_val_t *root, lci_project_t *proj, char *err_buf, size_t err_cap) {
    if (!root || root->type != LCI_JSON_OBJECT) {
        set_err(err_buf, err_cap, "lci.json root must be a JSON object");
        return false;
    }

    static const char *const root_keys[] = {
        "$schema", "schema_version", "manifest_bundle_sha256", "project_name",
        "trusted", "budgets", "global_invalidate_paths", "modules", "tasks"
    };
    if (!check_allowed_keys(root, root_keys, sizeof(root_keys) / sizeof(root_keys[0]), "lci.json root", err_buf, err_cap)) {
        return false;
    }

    lci_json_val_t *sv = lci_json_obj_get(root, "schema_version");
    if (sv == NULL || sv->type != LCI_JSON_NUMBER || sv->u.num != 1.0) {
        set_err(err_buf, err_cap, "missing or unsupported schema_version in lci.json (expected integer 1)");
        return false;
    }

    lci_json_val_t *pn = lci_json_obj_get(root, "project_name");
    if (!pn || pn->type != LCI_JSON_STRING || !pn->u.str || pn->u.str[0] == '\0') {
        set_err(err_buf, err_cap, "missing or invalid 'project_name' in lci.json");
        return false;
    }
    /* The JSON tree belongs to the parser. Retain only project data. */
    proj->project_name = lci_arena_strdup(a, pn->u.str);

    lci_json_val_t *trv = lci_json_obj_get(root, "trusted");
    if (trv != NULL && trv->type != LCI_JSON_BOOL) {
        set_err(err_buf, err_cap, "'trusted' in lci.json must be a boolean");
        return false;
    }
    proj->trusted = lci_json_obj_bool(root, "trusted", false);

    lci_json_val_t *bval = lci_json_obj_get(root, "budgets");
    if (bval != NULL) {
        if (bval->type != LCI_JSON_OBJECT) {
            set_err(err_buf, err_cap, "'budgets' in lci.json must be an object");
            return false;
        }
        static const char *const budget_keys[] = {
            "max_parallel_jobs", "max_ram_mb", "min_free_disk_mb",
            "max_cache_mb", "max_journal_mb", "default_timeout_ms"
        };
        if (!check_allowed_keys(bval, budget_keys, sizeof(budget_keys) / sizeof(budget_keys[0]), "budgets", err_buf, err_cap)) {
            return false;
        }
        int64_t mpj = proj->budgets.max_parallel_jobs;
        int64_t mram = (int64_t)proj->budgets.max_ram_mb;
        int64_t mdisk = (int64_t)proj->budgets.min_free_disk_mb;
        int64_t mcache = (int64_t)proj->budgets.max_cache_mb;
        int64_t mjrn = (int64_t)proj->budgets.max_journal_mb;
        int64_t dtout = (int64_t)proj->budgets.default_timeout_ms;
        if (!check_json_int_field(bval, "max_parallel_jobs", 0, 256, NULL, &mpj) ||
            !check_json_int_field(bval, "max_ram_mb", 16, (1LL << 50), NULL, &mram) ||
            !check_json_int_field(bval, "min_free_disk_mb", 0, (1LL << 50), NULL, &mdisk) ||
            !check_json_int_field(bval, "max_cache_mb", 1, (1LL << 50), NULL, &mcache) ||
            !check_json_int_field(bval, "max_journal_mb", 1, (1LL << 50), NULL, &mjrn) ||
            !check_json_int_field(bval, "default_timeout_ms", 50, 86400000, NULL, &dtout)) {
            set_err(err_buf, err_cap, "budgets value out of valid schema type/bounds");
            return false;
        }
        proj->budgets.max_parallel_jobs = (int)mpj;
        proj->budgets.max_ram_mb = (uint64_t)mram;
        proj->budgets.min_free_disk_mb = (uint64_t)mdisk;
        proj->budgets.max_cache_mb = (uint64_t)mcache;
        proj->budgets.max_journal_mb = (uint64_t)mjrn;
        proj->budgets.default_timeout_ms = (uint32_t)dtout;
    }

    if (!check_str_array_field(root, "global_invalidate_paths")) {
        set_err(err_buf, err_cap, "'global_invalidate_paths' in lci.json must be an array of strings");
        return false;
    }
    lci_json_val_t *gip = lci_json_obj_get(root, "global_invalidate_paths");
    if (gip && gip->type == LCI_JSON_ARRAY) {
        proj->global_invalidate_paths = parse_str_array_arena(a, gip, true, &proj->global_invalidate_count);
    }

    lci_json_val_t *marr = lci_json_obj_get(root, "modules");
    if (!marr || marr->type != LCI_JSON_ARRAY) {
        set_err(err_buf, err_cap, "missing or invalid 'modules' array in lci.json");
        return false;
    }
    if (marr->u.arr.count > 0) {
        size_t mc = marr->u.arr.count;
        proj->modules = (lci_module_t *)lci_arena_alloc(a, mc * sizeof(lci_module_t));
        size_t mbcap = 16u;
        while (mbcap < mc * 2u + 8u) mbcap *= 2u;
        proj->mod_index.buckets = (size_t *)lci_arena_alloc(a, mbcap * sizeof(size_t));
        proj->mod_index.bucket_cap = mbcap;
        for (size_t bi = 0; bi < mbcap; bi++) proj->mod_index.buckets[bi] = SIZE_MAX;
        uint64_t mmask = (uint64_t)(mbcap - 1u);

        size_t mw = 0;
        static const char *const mod_keys[] = {
            "id", "path", "language", "deps", "dep_confidence",
            "has_dynamic_reflection_or_unknown_deps", "has_unknown_dynamic_deps",
            "lockfiles", "build_files"
        };
        for (size_t i = 0; i < mc; i++) {
            const lci_json_val_t *mj = marr->u.arr.items[i];
            if (!mj || mj->type != LCI_JSON_OBJECT) {
                set_err(err_buf, err_cap, "each entry in 'modules' must be an object");
                return false;
            }
            if (!check_allowed_keys(mj, mod_keys, sizeof(mod_keys) / sizeof(mod_keys[0]), "modules[*]", err_buf, err_cap)) {
                return false;
            }
            const lci_json_val_t *idv = lci_json_obj_get(mj, "id");
            const lci_json_val_t *pv = lci_json_obj_get(mj, "path");
            if (!idv || idv->type != LCI_JSON_STRING || !idv->u.str || !idv->u.str[0] ||
                !pv || pv->type != LCI_JSON_STRING || !pv->u.str || !pv->u.str[0]) {
                set_err(err_buf, err_cap, "module object missing valid 'id' or 'path'");
                return false;
            }
            const char *mid = idv->u.str;
            size_t mslot = (size_t)(lci_fnv1a_str(mid) & mmask);
            while (proj->mod_index.buckets[mslot] != SIZE_MAX) {
                size_t ex = proj->mod_index.buckets[mslot];
                if (strcmp(proj->modules[ex].id, mid) == 0) {
                    set_err(err_buf, err_cap, "duplicate module 'id' in lci.json");
                    return false;
                }
                mslot = (mslot + 1u) & (size_t)mmask;
            }
            const lci_json_val_t *dcv = lci_json_obj_get(mj, "dep_confidence");
            if (dcv != NULL && (dcv->type != LCI_JSON_STRING || !is_valid_confidence_str(dcv->u.str))) {
                set_err(err_buf, err_cap, "invalid module 'dep_confidence' in lci.json");
                return false;
            }
            const lci_json_val_t *drv1 = lci_json_obj_get(mj, "has_dynamic_reflection_or_unknown_deps");
            const lci_json_val_t *drv2 = lci_json_obj_get(mj, "has_unknown_dynamic_deps");
            if ((drv1 && drv1->type != LCI_JSON_BOOL) || (drv2 && drv2->type != LCI_JSON_BOOL) ||
                !check_str_array_field(mj, "deps") ||
                !check_str_array_field(mj, "lockfiles") ||
                !check_str_array_field(mj, "build_files")) {
                set_err(err_buf, err_cap, "invalid field type in module definition");
                return false;
            }
            lci_module_t *m = &proj->modules[mw];
            proj->mod_index.buckets[mslot] = mw;
            mw++;
            m->id = lci_arena_strdup(a, mid);
            char *mpath = lci_arena_strdup(a, pv->u.str);
            lci_normalize_rel_path(mpath);
            if (!mpath[0]) mpath = lci_arena_strdup(a, ".");
            m->path = mpath;
            m->language = lci_arena_strdup(a, lci_json_obj_str(mj, "language", "unknown"));
            m->deps = parse_str_array_arena(a, lci_json_obj_get(mj, "deps"), false, &m->dep_count);
            m->dep_confidence = confidence_from_str(lci_json_obj_str(mj, "dep_confidence", "known"));
            bool dyn_refl = lci_json_obj_bool(mj, "has_dynamic_reflection_or_unknown_deps", false) ||
                            lci_json_obj_bool(mj, "has_unknown_dynamic_deps", false);
            if (dyn_refl) {
                m->has_unknown_dynamic_deps = true;
                m->dep_confidence = LCI_CONF_UNKNOWN;
            }
            m->lockfiles = parse_str_array_arena(a, lci_json_obj_get(mj, "lockfiles"), true, &m->lockfile_count);
            m->build_files = parse_str_array_arena(a, lci_json_obj_get(mj, "build_files"), true, &m->build_file_count);
        }
        proj->module_count = mw;
    }

    lci_json_val_t *tarr = lci_json_obj_get(root, "tasks");
    if (!tarr || tarr->type != LCI_JSON_ARRAY) {
        set_err(err_buf, err_cap, "missing or invalid 'tasks' array in lci.json");
        return false;
    }
    if (tarr->u.arr.count > 0) {
        size_t tc = tarr->u.arr.count;
        proj->tasks = (lci_task_def_t *)lci_arena_alloc(a, tc * sizeof(lci_task_def_t));
        size_t tbcap = 16u;
        while (tbcap < tc * 2u + 8u) tbcap *= 2u;
        proj->task_index.buckets = (size_t *)lci_arena_alloc(a, tbcap * sizeof(size_t));
        proj->task_index.bucket_cap = tbcap;
        for (size_t bi = 0; bi < tbcap; bi++) proj->task_index.buckets[bi] = SIZE_MAX;
        uint64_t tmask = (uint64_t)(tbcap - 1u);

        size_t tw = 0;
        static const char *const task_keys[] = {
            "id", "module", "module_id", "category", "command", "workdir",
            "deps", "mandatory", "tier", "cache_policy", "ttl_seconds",
            "exclusive_resource", "supported_os", "supported_arch",
            "est_ms", "est_ram_mb", "timeout_ms", "timeout_ms_override", "env_inputs"
        };
        for (size_t i = 0; i < tc; i++) {
            const lci_json_val_t *tj = tarr->u.arr.items[i];
            if (!tj || tj->type != LCI_JSON_OBJECT) {
                set_err(err_buf, err_cap, "each entry in 'tasks' must be an object");
                return false;
            }
            if (!check_allowed_keys(tj, task_keys, sizeof(task_keys) / sizeof(task_keys[0]), "tasks[*]", err_buf, err_cap)) {
                return false;
            }
            const lci_json_val_t *tidv = lci_json_obj_get(tj, "id");
            const lci_json_val_t *tcatv = lci_json_obj_get(tj, "category");
            const lci_json_val_t *tcmdv = lci_json_obj_get(tj, "command");
            if (!tidv || tidv->type != LCI_JSON_STRING || !tidv->u.str || !tidv->u.str[0] ||
                !tcatv || tcatv->type != LCI_JSON_STRING || !is_valid_category_str(tcatv->u.str) ||
                !tcmdv || tcmdv->type != LCI_JSON_STRING || !tcmdv->u.str || !tcmdv->u.str[0]) {
                set_err(err_buf, err_cap, "task object missing valid 'id', 'category', or 'command'");
                return false;
            }
            const char *tid = tidv->u.str;
            const char *tcmd = tcmdv->u.str;
            size_t tslot = (size_t)(lci_fnv1a_str(tid) & tmask);
            while (proj->task_index.buckets[tslot] != SIZE_MAX) {
                size_t ex = proj->task_index.buckets[tslot];
                if (strcmp(proj->tasks[ex].id, tid) == 0) {
                    set_err(err_buf, err_cap, "duplicate task 'id' in lci.json");
                    return false;
                }
                tslot = (tslot + 1u) & (size_t)tmask;
            }
            int64_t tier_i = 1;
            int64_t ttl_i = 0;
            int64_t ems = 500;
            int64_t eram = 64;
            int64_t tov1 = 0, tov2 = 0;
            bool has_tov1 = false, has_tov2 = false;
            if (!check_json_int_field(tj, "tier", 0, 4, NULL, &tier_i) ||
                !check_json_int_field(tj, "ttl_seconds", 0, 315360000, NULL, &ttl_i) ||
                !check_json_int_field(tj, "est_ms", 1, 86400000, NULL, &ems) ||
                !check_json_int_field(tj, "est_ram_mb", 1, 1048576, NULL, &eram) ||
                !check_json_int_field(tj, "timeout_ms_override", 50, 86400000, &has_tov1, &tov1) ||
                !check_json_int_field(tj, "timeout_ms", 50, 86400000, &has_tov2, &tov2)) {
                set_err(err_buf, err_cap, "task numeric field out of valid schema bounds");
                return false;
            }
            const lci_json_val_t *mandv = lci_json_obj_get(tj, "mandatory");
            const lci_json_val_t *cpv = lci_json_obj_get(tj, "cache_policy");
            if ((mandv && mandv->type != LCI_JSON_BOOL) ||
                (cpv && (cpv->type != LCI_JSON_STRING || !is_valid_cache_policy_str(cpv->u.str))) ||
                !check_str_array_field(tj, "deps") ||
                !check_str_array_field(tj, "supported_os") ||
                !check_str_array_field(tj, "supported_arch") ||
                !check_str_array_field(tj, "env_inputs")) {
                set_err(err_buf, err_cap, "invalid field type or enum in task definition");
                return false;
            }
            const lci_json_val_t *m1v = lci_json_obj_get(tj, "module");
            const lci_json_val_t *m2v = lci_json_obj_get(tj, "module_id");
            if ((m1v && m1v->type != LCI_JSON_STRING) || (m2v && m2v->type != LCI_JSON_STRING)) {
                set_err(err_buf, err_cap, "task 'module'/'module_id' must be a string");
                return false;
            }
            if (m1v && m2v && m1v->u.str && m2v->u.str && strcmp(m1v->u.str, m2v->u.str) != 0) {
                set_err(err_buf, err_cap, "conflicting 'module' and 'module_id' in task definition");
                return false;
            }
            lci_task_def_t *t = &proj->tasks[tw];
            proj->task_index.buckets[tslot] = tw;
            tw++;
            t->resolved_mod_idx = -1;
            t->id = lci_arena_strdup(a, tid);
            const char *mod_ref = (m1v && m1v->u.str) ? m1v->u.str : ((m2v && m2v->u.str) ? m2v->u.str : "");
            t->module_id = lci_arena_strdup(a, mod_ref);
            t->category = lci_arena_strdup(a, tcatv->u.str);
            t->command = lci_arena_strdup(a, tcmd);
            char *wd = lci_arena_strdup(a, lci_json_obj_str(tj, "workdir", "."));
            lci_normalize_rel_path(wd);
            if (!wd[0]) wd = lci_arena_strdup(a, ".");
            t->workdir = wd;
            t->deps = parse_str_array_arena(a, lci_json_obj_get(tj, "deps"), false, &t->dep_count);
            t->mandatory = lci_json_obj_bool(tj, "mandatory", true);
            t->tier = (int)tier_i;
            t->cache_policy = cache_policy_from_str(lci_json_obj_str(tj, "cache_policy", "hermetic_deterministic"));
            t->ttl_seconds = (uint32_t)ttl_i;
            t->exclusive_resource = lci_arena_strdup(a, lci_json_obj_str(tj, "exclusive_resource", NULL));
            t->supported_os = parse_str_array_arena(a, lci_json_obj_get(tj, "supported_os"), false, &t->supported_os_count);
            t->supported_arch = parse_str_array_arena(a, lci_json_obj_get(tj, "supported_arch"), false, &t->supported_arch_count);
            t->est_ms = (uint32_t)ems;
            t->est_ram_mb = (uint32_t)eram;
            int64_t tov = has_tov1 ? tov1 : (has_tov2 ? tov2 : 0);
            t->timeout_ms_override = tov > 0 ? (uint32_t)tov : 0u;
            t->env_inputs = parse_str_array_arena(a, lci_json_obj_get(tj, "env_inputs"), false, &t->env_input_count);
        }
        proj->task_count = tw;
    }

    /* Referential integrity validation + pre-resolve module/task dependency indices in O(1) */
    for (size_t m = 0; m < proj->module_count; m++) {
        const lci_module_t *mod = &proj->modules[m];
        for (size_t d = 0; d < mod->dep_count; d++) {
            const char *dep_mod = mod->deps[d];
            if (!dep_mod || lci_project_find_module(proj, dep_mod) < 0) {
                char msg[256];
                snprintf(msg, sizeof(msg), "module '%s' references undefined dependency '%s'",
                         mod->id ? mod->id : "", dep_mod ? dep_mod : "");
                set_err(err_buf, err_cap, msg);
                return false;
            }
        }
    }
    for (size_t i = 0; i < proj->task_count; i++) {
        lci_task_def_t *t = &proj->tasks[i];
        t->resolved_mod_idx = -1;
        if (t->module_id && t->module_id[0] != '\0') {
            int midx = lci_project_find_module(proj, t->module_id);
            if (midx < 0) {
                char msg[256];
                snprintf(msg, sizeof(msg), "task '%s' references undefined module '%s'", t->id, t->module_id);
                set_err(err_buf, err_cap, msg);
                return false;
            }
            t->resolved_mod_idx = midx;
        }
        if (t->dep_count > 0) {
            t->resolved_dep_indices = (int *)lci_arena_alloc(a, t->dep_count * sizeof(int));
        }
        for (size_t d = 0; d < t->dep_count; d++) {
            const char *dep_id = t->deps[d];
            int didx = dep_id ? lci_project_find_task(proj, dep_id) : -1;
            if (didx < 0) {
                char msg[256];
                snprintf(msg, sizeof(msg), "task '%s' references undefined dependency '%s'", t->id, dep_id ? dep_id : "");
                set_err(err_buf, err_cap, msg);
                return false;
            }
            t->resolved_dep_indices[d] = didx;
        }
    }

    return true;
}

/* =========================================================================
 * 4. Inferred Dependency Edge Scanner (#include / import / from) & Advisories
 * ========================================================================= */

static bool str_in_list(const char **arr, size_t n, const char *s) {
    if (!arr || !s) return false;
    for (size_t i = 0; i < n; i++) {
        if (arr[i] && strcmp(arr[i], s) == 0) return true;
    }
    return false;
}

static bool has_source_ext(const char *name) {
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    return strcmp(dot, ".c") == 0 || strcmp(dot, ".h") == 0 ||
           strcmp(dot, ".cc") == 0 || strcmp(dot, ".cpp") == 0 ||
           strcmp(dot, ".py") == 0 || strcmp(dot, ".js") == 0 ||
           strcmp(dot, ".ts") == 0 || strcmp(dot, ".go") == 0 ||
           strcmp(dot, ".rs") == 0 || strcmp(dot, ".zig") == 0;
}

static bool is_skip_dir_name(const char *name) {
    return strcmp(name, ".") == 0 || strcmp(name, "..") == 0 ||
           strcmp(name, ".git") == 0 || strcmp(name, ".lci") == 0 ||
           strcmp(name, "node_modules") == 0 || strcmp(name, "target") == 0 ||
           strcmp(name, "build") == 0 || strcmp(name, "bin") == 0 ||
           strcmp(name, "__pycache__") == 0;
}

static void scan_file_for_inferred_deps(
    lci_arena_t *a,
    const char *file_path,
    const lci_project_t *proj,
    size_t self_idx,
    const char **buf_deps,
    size_t *buf_cnt,
    size_t buf_cap
) {
    FILE *fp = lci_fopen_utf8(file_path, "rb");
    if (!fp) return;
    char sample[4096];
    size_t n = fread(sample, 1u, sizeof(sample) - 1u, fp);
    fclose(fp);
    sample[n] = '\0';

    const char *line = sample;
    while (line && *line) {
        const char *nl = strchr(line, '\n');
        size_t llen = nl ? (size_t)(nl - line) : strlen(line);
        while (llen > 0 && (*line == ' ' || *line == '\t')) {
            line++;
            llen--;
        }
        bool is_ref_line = false;
        if (llen > 8 && strncmp(line, "#include", 8) == 0 && strchr(line, '"') != NULL) {
            is_ref_line = true;
        } else if ((llen > 7 && strncmp(line, "import ", 7) == 0) ||
                   (llen > 5 && strncmp(line, "from ", 5) == 0) ||
                   strstr(line, "require(") != NULL) {
            is_ref_line = true;
        }
        if (is_ref_line) {
            for (size_t k = 0; k < proj->module_count && *buf_cnt < buf_cap; k++) {
                if (k == self_idx) continue;
                const lci_module_t *other = &proj->modules[k];
                if (str_in_list(proj->modules[self_idx].deps, proj->modules[self_idx].dep_count, other->id)) continue;
                if (str_in_list(buf_deps, *buf_cnt, other->id)) continue;

                /* Check if line mentions other->id or other->path (non-dot) */
                bool matched = false;
                if (other->id && strlen(other->id) >= 3u) {
                    const char *hit = strstr(line, other->id);
                    if (hit && hit < line + llen) matched = true;
                }
                if (!matched && other->path && strcmp(other->path, ".") != 0 && strlen(other->path) >= 3u) {
                    const char *hit = strstr(line, other->path);
                    if (hit && hit < line + llen) matched = true;
                }
                if (matched) {
                    buf_deps[(*buf_cnt)++] = lci_arena_strdup(a, other->id);
                }
            }
        }
        line = nl ? (nl + 1) : NULL;
    }
}

static void collect_module_inferred_deps(
    lci_arena_t *a,
    const char *dir_path,
    const lci_project_t *proj,
    size_t self_idx,
    const char **buf_deps,
    size_t *buf_cnt,
    size_t buf_cap,
    int *files_scanned,
    int max_files
) {
    if (*files_scanned >= max_files || *buf_cnt >= buf_cap) return;
#ifdef _WIN32
    char pat[600];
    snprintf(pat, sizeof(pat), "%s/*", dir_path);
    wchar_t wpat[600];
    if (MultiByteToWideChar(CP_UTF8, 0, pat, -1, wpat, 600) <= 0) return;
    WIN32_FIND_DATAW ffd;
    HANDLE hFind = FindFirstFileW(wpat, &ffd);
    if (hFind == INVALID_HANDLE_VALUE) return;
    do {
        if (*files_scanned >= max_files || *buf_cnt >= buf_cap) break;
        char name[260];
        if (WideCharToMultiByte(CP_UTF8, 0, ffd.cFileName, -1, name, (int)sizeof(name), NULL, NULL) <= 0) continue;
        if (is_skip_dir_name(name)) continue;
        if (ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        char sub[640];
        join_path(sub, sizeof(sub), dir_path, name);
        if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            collect_module_inferred_deps(a, sub, proj, self_idx, buf_deps, buf_cnt, buf_cap, files_scanned, max_files);
        } else if (has_source_ext(name)) {
            (*files_scanned)++;
            scan_file_for_inferred_deps(a, sub, proj, self_idx, buf_deps, buf_cnt, buf_cap);
        }
    } while (FindNextFileW(hFind, &ffd));
    FindClose(hFind);
#else
    DIR *dp = opendir(dir_path);
    if (!dp) return;
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (*files_scanned >= max_files || *buf_cnt >= buf_cap) break;
        if (is_skip_dir_name(de->d_name)) continue;
        char sub[640];
        join_path(sub, sizeof(sub), dir_path, de->d_name);
        struct stat st;
        if (lstat(sub, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                collect_module_inferred_deps(a, sub, proj, self_idx, buf_deps, buf_cnt, buf_cap, files_scanned, max_files);
            } else if (S_ISREG(st.st_mode) && has_source_ext(de->d_name)) {
                (*files_scanned)++;
                scan_file_for_inferred_deps(a, sub, proj, self_idx, buf_deps, buf_cnt, buf_cap);
            }
        }
    }
    closedir(dp);
#endif
}

static void pa_stat_basic(const char *path, uint64_t *out_sz, uint64_t *out_mt) {
    *out_sz = 0;
    *out_mt = 0;
    if (!path || !path[0]) return;
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA fad;
    wchar_t wc[600];
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wc, 600) > 0 &&
        GetFileAttributesExW(wc, GetFileExInfoStandard, &fad)) {
        *out_sz = ((uint64_t)fad.nFileSizeHigh << 32) | (uint64_t)fad.nFileSizeLow;
        *out_mt = ((uint64_t)fad.ftLastWriteTime.dwHighDateTime << 32) | (uint64_t)fad.ftLastWriteTime.dwLowDateTime;
    }
#else
    struct stat st;
    if (stat(path, &st) == 0) {
        *out_sz = (uint64_t)st.st_size;
        *out_mt = (uint64_t)st.st_mtime;
    }
#endif
}

static void populate_inferred_deps_and_langs(lci_arena_t *a, lci_project_t *proj) {
    /* Unique detected languages */
    if (proj->module_count > 0) {
        const char **langs = (const char **)lci_arena_alloc(a, proj->module_count * sizeof(const char *));
        size_t lcnt = 0;
        for (size_t i = 0; i < proj->module_count; i++) {
            const char *lg = proj->modules[i].language;
            if (lg && lg[0] && strcmp(lg, "unknown") != 0 && !str_in_list(langs, lcnt, lg)) {
                langs[lcnt++] = lg;
            }
        }
        proj->detected_languages = langs;
        proj->detected_language_count = lcnt;
    }

    /* Infer static #include/import edges for non-KNOWN modules, cached in .lci/index/inferred_deps.tsv */
    bool any_non_known = false;
    for (size_t i = 0; i < proj->module_count; i++) {
        if (proj->modules[i].dep_confidence != LCI_CONF_KNOWN) {
            any_non_known = true;
            break;
        }
    }

    if (any_non_known) {
        uint64_t cfg_sz = 0, idx_sz = 0, cfg_mt = 0, idx_mt = 0;
        if (proj->config_path[0]) {
            pa_stat_basic(proj->config_path, &cfg_sz, &cfg_mt);
        }
        if (proj->has_git && proj->git_dir[0]) {
            char gidx[560];
            join_path(gidx, sizeof(gidx), proj->git_dir, "index");
            pa_stat_basic(gidx, &idx_sz, &idx_mt);
        }
        char sig_line[192];
        snprintf(sig_line, sizeof(sig_line), "# sig %llu:%llu:%llu:%llu:%zu",
                 (unsigned long long)cfg_sz, (unsigned long long)cfg_mt,
                 (unsigned long long)idx_sz, (unsigned long long)idx_mt,
                 proj->module_count);

        char inf_cache_path[560];
        join_path(inf_cache_path, sizeof(inf_cache_path), proj->state_local_dir, "index/inferred_deps.tsv");
        bool loaded_inf_cache = false;
        size_t ic_len = 0;
        char *ic_text = lci_read_file_arena(a, inf_cache_path, &ic_len);
        if (ic_text && ic_len > 0) {
            char *nl0 = strchr(ic_text, '\n');
            size_t l0 = nl0 ? (size_t)(nl0 - ic_text) : ic_len;
            while (l0 > 0 && ic_text[l0 - 1u] == '\r') l0--;
            if (l0 == strlen(sig_line) && strncmp(ic_text, sig_line, l0) == 0) {
                loaded_inf_cache = true;
                char *p = nl0 ? (nl0 + 1) : (ic_text + ic_len);
                char *end = ic_text + ic_len;
                while (p < end) {
                    char *nl = strchr(p, '\n');
                    size_t ll = nl ? (size_t)(nl - p) : (size_t)(end - p);
                    while (ll > 0 && p[ll - 1u] == '\r') ll--;
                    p[ll] = '\0';
                    char *tab = strchr(p, '\t');
                    if (tab && tab[1] != '\0') {
                        *tab = '\0';
                        size_t midx = (size_t)strtoull(p, NULL, 10);
                        if (midx < proj->module_count) {
                            const char *tmp_d[32];
                            size_t dc = 0;
                            char *tok = tab + 1;
                            while (tok && *tok && dc < 32u) {
                                char *cm = strchr(tok, ',');
                                if (cm) *cm = '\0';
                                if (*tok) tmp_d[dc++] = tok;
                                tok = cm ? (cm + 1) : NULL;
                            }
                            if (dc > 0) {
                                proj->modules[midx].inferred_deps = (const char **)lci_arena_alloc(a, dc * sizeof(const char *));
                                memcpy(proj->modules[midx].inferred_deps, tmp_d, dc * sizeof(const char *));
                                proj->modules[midx].inferred_dep_count = dc;
                            }
                        }
                    }
                    p = nl ? (nl + 1) : end;
                }
            }
        }

        if (!loaded_inf_cache) {
            lci_buf_t ib;
            lci_buf_init(&ib, 512u);
            lci_buf_append_fmt(&ib, "%s\n", sig_line);
            for (size_t i = 0; i < proj->module_count; i++) {
                lci_module_t *m = &proj->modules[i];
                if (m->dep_confidence == LCI_CONF_KNOWN) {
                    continue;
                }
                const char *tmp_deps[32];
                size_t cnt = 0;
                int scanned = 0;
                char mdir[560];
                join_path(mdir, sizeof(mdir), proj->repo_root, m->path);
                if (lci_dir_exists(mdir)) {
                    collect_module_inferred_deps(a, mdir, proj, i, tmp_deps, &cnt, 32u, &scanned, 12);
                }
                if (cnt > 0) {
                    m->inferred_deps = (const char **)lci_arena_alloc(a, cnt * sizeof(const char *));
                    memcpy(m->inferred_deps, tmp_deps, cnt * sizeof(const char *));
                    m->inferred_dep_count = cnt;
                    lci_buf_append_fmt(&ib, "%zu\t", i);
                    for (size_t d = 0; d < cnt; d++) {
                        if (d > 0) lci_buf_append_char(&ib, ',');
                        lci_buf_append_str(&ib, tmp_deps[d]);
                    }
                    lci_buf_append_char(&ib, '\n');
                }
            }
            (void)lci_atomic_write_file(inf_cache_path, ib.data, ib.len);
            lci_buf_free(&ib);
        }
    }

    /* Advisory check: multi-worktree Rust Cargo.toml without CARGO_TARGET_DIR */
    bool has_rust = false;
    char root_cargo[560];
    join_path(root_cargo, sizeof(root_cargo), proj->repo_root, "Cargo.toml");
    if (lci_file_exists(root_cargo)) has_rust = true;
    for (size_t i = 0; i < proj->module_count && !has_rust; i++) {
        if (proj->modules[i].language && strcmp(proj->modules[i].language, "rust") == 0) {
            has_rust = true;
        }
        for (size_t j = 0; j < proj->modules[i].build_file_count && !has_rust; j++) {
            if (strstr(proj->modules[i].build_files[j], "Cargo.toml") != NULL) {
                has_rust = true;
            }
        }
    }
    if (has_rust && proj->is_worktree) {
        const char *ctd = getenv("CARGO_TARGET_DIR");
        if (!ctd || !ctd[0]) {
            const char **adv = (const char **)lci_arena_alloc(a, (proj->advisory_count + 1u) * sizeof(const char *));
            for (size_t i = 0; i < proj->advisory_count; i++) adv[i] = proj->advisories[i];
            adv[proj->advisory_count++] = lci_arena_strdup(
                a,
                "Multi-worktree Rust Cargo.toml detected without CARGO_TARGET_DIR; per-worktree target/ directories remain isolated and will not share compiled artifacts."
            );
            proj->advisories = adv;
        }
    }
}

/* =========================================================================
 * 5. Deterministic Auto-Detection (No lci.json) + Cached Layout
 * ========================================================================= */

typedef struct {
    lci_module_t mods[64];
    size_t mod_count;
    lci_task_def_t tasks[128];
    size_t task_count;
    lci_sha256_ctx_t manifest_ctx;
} auto_detect_acc_t;

static void add_auto_module_and_task(
    lci_arena_t *a,
    auto_detect_acc_t *acc,
    const char *id,
    const char *rel_path,
    const char *lang,
    const char *lockfile,
    const char *build_file,
    const char *task_suffix,
    const char *category,
    const char *command,
    const char *excl_res,
    uint32_t est_ms
) {
    if (acc->mod_count >= 64u || acc->task_count >= 128u) return;

    int existing_mod = -1;
    for (size_t i = 0; i < acc->mod_count; i++) {
        if (strcmp(acc->mods[i].id, id) == 0) {
            existing_mod = (int)i;
            break;
        }
    }
    if (existing_mod < 0) {
        lci_module_t *m = &acc->mods[acc->mod_count++];
        memset(m, 0, sizeof(*m));
        m->id = lci_arena_strdup(a, id);
        m->path = lci_arena_strdup(a, rel_path);
        m->language = lci_arena_strdup(a, lang);
        m->dep_confidence = LCI_CONF_ESTIMATED;
        if (lockfile && lockfile[0]) {
            m->lockfiles = (const char **)lci_arena_alloc(a, sizeof(const char *));
            m->lockfiles[0] = lci_arena_strdup(a, lockfile);
            m->lockfile_count = 1u;
        }
        if (build_file && build_file[0]) {
            m->build_files = (const char **)lci_arena_alloc(a, sizeof(const char *));
            m->build_files[0] = lci_arena_strdup(a, build_file);
            m->build_file_count = 1u;
        }
    }

    lci_task_def_t *t = &acc->tasks[acc->task_count++];
    memset(t, 0, sizeof(*t));
    char tid[160];
    snprintf(tid, sizeof(tid), "%s:%s", id, task_suffix);
    bool dup_tid = false;
    for (size_t i = 0; i + 1u < acc->task_count; i++) {
        if (acc->tasks[i].id && strcmp(acc->tasks[i].id, tid) == 0) {
            dup_tid = true;
            break;
        }
    }
    if (dup_tid && lang && lang[0]) {
        snprintf(tid, sizeof(tid), "%s:%s_%s", id, task_suffix, lang);
        for (unsigned seq = 2; seq < 32u; seq++) {
            bool still_dup = false;
            for (size_t i = 0; i + 1u < acc->task_count; i++) {
                if (acc->tasks[i].id && strcmp(acc->tasks[i].id, tid) == 0) {
                    still_dup = true;
                    break;
                }
            }
            if (!still_dup) break;
            snprintf(tid, sizeof(tid), "%s:%s_%s_%u", id, task_suffix, lang, seq);
        }
    }
    t->id = lci_arena_strdup(a, tid);
    t->module_id = lci_arena_strdup(a, id);
    t->category = lci_arena_strdup(a, category);
    t->command = lci_arena_strdup(a, command);
    t->workdir = lci_arena_strdup(a, rel_path);
    t->mandatory = true;
    t->tier = 1;
    t->cache_policy = LCI_CACHE_HERMETIC;
    t->exclusive_resource = excl_res ? lci_arena_strdup(a, excl_res) : NULL;
    t->est_ms = est_ms;
    t->est_ram_mb = 128u;
}

static bool makefile_has_target(const char *path, const char *target) {
    FILE *fp = lci_fopen_utf8(path, "rb");
    if (!fp) return false;
    size_t tlen = strlen(target);
    char line[512];
    bool found = false;
    while (fgets(line, (int)sizeof(line), fp)) {
        if (strncmp(line, target, tlen) == 0 && line[tlen] == ':') {
            found = true;
            break;
        }
    }
    fclose(fp);
    return found;
}

static bool dir_has_csproj(const char *dir_path, char *out_name, size_t cap) {
    bool found = false;
#ifdef _WIN32
    char pat[600];
    snprintf(pat, sizeof(pat), "%s/*.csproj", dir_path);
    wchar_t wpat[600];
    if (MultiByteToWideChar(CP_UTF8, 0, pat, -1, wpat, 600) > 0) {
        WIN32_FIND_DATAW ffd;
        HANDLE h = FindFirstFileW(wpat, &ffd);
        if (h != INVALID_HANDLE_VALUE) {
            if (WideCharToMultiByte(CP_UTF8, 0, ffd.cFileName, -1, out_name, (int)cap, NULL, NULL) > 0) {
                found = true;
            }
            FindClose(h);
        }
    }
#else
    DIR *dp = opendir(dir_path);
    if (dp) {
        struct dirent *de;
        while ((de = readdir(dp)) != NULL) {
            size_t len = strlen(de->d_name);
            if (len > 7u && strcmp(de->d_name + len - 7u, ".csproj") == 0) {
                snprintf(out_name, cap, "%s", de->d_name);
                found = true;
                break;
            }
        }
        closedir(dp);
    }
#endif
    return found;
}

static void inspect_dir_manifests(lci_arena_t *a, const char *repo_root, const char *rel_dir, const char *mod_id, auto_detect_acc_t *acc) {
    char abs_dir[600];
    join_path(abs_dir, sizeof(abs_dir), repo_root, rel_dir);

    char p[640];
    char hex[65];
    char lock_rel[256];
    char build_rel[256];

    #define REL_JOIN(dst, fn) do { \
        if (strcmp(rel_dir, ".") == 0) snprintf(dst, sizeof(dst), "%s", fn); \
        else snprintf(dst, sizeof(dst), "%s/%s", rel_dir, fn); \
    } while (0)

    join_path(p, sizeof(p), abs_dir, "Cargo.toml");
    if (lci_file_exists(p)) {
        if (lci_sha256_file_hex(p, hex, NULL)) {
            lci_sha256_update(&acc->manifest_ctx, p, strlen(p));
            lci_sha256_update(&acc->manifest_ctx, hex, 64u);
        }
        REL_JOIN(build_rel, "Cargo.toml");
        char lp[640];
        join_path(lp, sizeof(lp), abs_dir, "Cargo.lock");
        if (lci_file_exists(lp)) REL_JOIN(lock_rel, "Cargo.lock");
        else lock_rel[0] = '\0';
        add_auto_module_and_task(a, acc, mod_id, rel_dir, "rust", lock_rel, build_rel, "check", "build", "cargo check", "cargo_target", 1200u);
        add_auto_module_and_task(a, acc, mod_id, rel_dir, "rust", lock_rel, build_rel, "unit", "unit", "cargo test", "cargo_target", 1500u);
    }

    join_path(p, sizeof(p), abs_dir, "go.mod");
    if (lci_file_exists(p)) {
        if (lci_sha256_file_hex(p, hex, NULL)) {
            lci_sha256_update(&acc->manifest_ctx, p, strlen(p));
            lci_sha256_update(&acc->manifest_ctx, hex, 64u);
        }
        REL_JOIN(build_rel, "go.mod");
        char lp[640];
        join_path(lp, sizeof(lp), abs_dir, "go.sum");
        if (lci_file_exists(lp)) REL_JOIN(lock_rel, "go.sum");
        else lock_rel[0] = '\0';
        add_auto_module_and_task(a, acc, mod_id, rel_dir, "go", lock_rel, build_rel, "vet", "lint", "go vet ./...", NULL, 400u);
        add_auto_module_and_task(a, acc, mod_id, rel_dir, "go", lock_rel, build_rel, "unit", "unit", "go test ./...", NULL, 600u);
    }

    join_path(p, sizeof(p), abs_dir, "CMakeLists.txt");
    bool has_cmake = lci_file_exists(p);
    if (has_cmake) {
        if (lci_sha256_file_hex(p, hex, NULL)) {
            lci_sha256_update(&acc->manifest_ctx, p, strlen(p));
            lci_sha256_update(&acc->manifest_ctx, hex, 64u);
        }
        REL_JOIN(build_rel, "CMakeLists.txt");
        add_auto_module_and_task(a, acc, mod_id, rel_dir, "c", NULL, build_rel, "build", "build", "cmake --build build", NULL, 1000u);
        add_auto_module_and_task(a, acc, mod_id, rel_dir, "c", NULL, build_rel, "unit", "unit", "ctest --test-dir build --output-on-failure", NULL, 600u);
    }

    join_path(p, sizeof(p), abs_dir, "Makefile");
    if (!has_cmake && lci_file_exists(p)) {
        if (lci_sha256_file_hex(p, hex, NULL)) {
            lci_sha256_update(&acc->manifest_ctx, p, strlen(p));
            lci_sha256_update(&acc->manifest_ctx, hex, 64u);
        }
        REL_JOIN(build_rel, "Makefile");
        if (makefile_has_target(p, "test")) {
            add_auto_module_and_task(a, acc, mod_id, rel_dir, "c", NULL, build_rel, "unit", "unit", "make test", NULL, 500u);
        } else {
            add_auto_module_and_task(a, acc, mod_id, rel_dir, "c", NULL, build_rel, "build", "build", "make", NULL, 500u);
        }
    }

    join_path(p, sizeof(p), abs_dir, "build.zig");
    if (lci_file_exists(p)) {
        if (lci_sha256_file_hex(p, hex, NULL)) {
            lci_sha256_update(&acc->manifest_ctx, p, strlen(p));
            lci_sha256_update(&acc->manifest_ctx, hex, 64u);
        }
        REL_JOIN(build_rel, "build.zig");
        add_auto_module_and_task(a, acc, mod_id, rel_dir, "zig", NULL, build_rel, "unit", "unit", "zig build test", NULL, 800u);
    }

    join_path(p, sizeof(p), abs_dir, "pyproject.toml");
    char p2[640];
    join_path(p2, sizeof(p2), abs_dir, "pytest.ini");
    if (lci_file_exists(p) || lci_file_exists(p2)) {
        const char *bf = lci_file_exists(p) ? "pyproject.toml" : "pytest.ini";
        const char *bp = lci_file_exists(p) ? p : p2;
        if (lci_sha256_file_hex(bp, hex, NULL)) {
            lci_sha256_update(&acc->manifest_ctx, bp, strlen(bp));
            lci_sha256_update(&acc->manifest_ctx, hex, 64u);
        }
        REL_JOIN(build_rel, bf);
        char lp[640];
        join_path(lp, sizeof(lp), abs_dir, "requirements.lock");
        if (lci_file_exists(lp)) REL_JOIN(lock_rel, "requirements.lock");
        else lock_rel[0] = '\0';
        add_auto_module_and_task(a, acc, mod_id, rel_dir, "python", lock_rel, build_rel, "unit", "unit", "python -m pytest", NULL, 500u);
    }

    join_path(p, sizeof(p), abs_dir, "package.json");
    if (lci_file_exists(p)) {
        if (lci_sha256_file_hex(p, hex, NULL)) {
            lci_sha256_update(&acc->manifest_ctx, p, strlen(p));
            lci_sha256_update(&acc->manifest_ctx, hex, 64u);
        }
        REL_JOIN(build_rel, "package.json");
        char lp[640];
        join_path(lp, sizeof(lp), abs_dir, "package-lock.json");
        if (lci_file_exists(lp)) REL_JOIN(lock_rel, "package-lock.json");
        else lock_rel[0] = '\0';
        add_auto_module_and_task(a, acc, mod_id, rel_dir, "javascript", lock_rel, build_rel, "unit", "unit", "npm test", NULL, 500u);
    }

    char csproj_name[128];
    if (dir_has_csproj(abs_dir, csproj_name, sizeof(csproj_name))) {
        join_path(p, sizeof(p), abs_dir, csproj_name);
        if (lci_sha256_file_hex(p, hex, NULL)) {
            lci_sha256_update(&acc->manifest_ctx, p, strlen(p));
            lci_sha256_update(&acc->manifest_ctx, hex, 64u);
        }
        REL_JOIN(build_rel, csproj_name);
        add_auto_module_and_task(a, acc, mod_id, rel_dir, "csharp", NULL, build_rel, "unit", "unit", "dotnet test", NULL, 1200u);
    }

    join_path(p, sizeof(p), abs_dir, "pom.xml");
    if (lci_file_exists(p)) {
        if (lci_sha256_file_hex(p, hex, NULL)) {
            lci_sha256_update(&acc->manifest_ctx, p, strlen(p));
            lci_sha256_update(&acc->manifest_ctx, hex, 64u);
        }
        REL_JOIN(build_rel, "pom.xml");
        add_auto_module_and_task(a, acc, mod_id, rel_dir, "java", NULL, build_rel, "unit", "unit", "mvn test", NULL, 1800u);
    } else {
        join_path(p, sizeof(p), abs_dir, "build.gradle");
        join_path(p2, sizeof(p2), abs_dir, "build.gradle.kts");
        if (lci_file_exists(p) || lci_file_exists(p2)) {
            const char *bf = lci_file_exists(p) ? "build.gradle" : "build.gradle.kts";
            const char *bp = lci_file_exists(p) ? p : p2;
            if (lci_sha256_file_hex(bp, hex, NULL)) {
                lci_sha256_update(&acc->manifest_ctx, bp, strlen(bp));
                lci_sha256_update(&acc->manifest_ctx, hex, 64u);
            }
            REL_JOIN(build_rel, bf);
            add_auto_module_and_task(a, acc, mod_id, rel_dir, "java", NULL, build_rel, "unit", "unit", "./gradlew test", NULL, 1800u);
        }
    }

    #undef REL_JOIN
}

static void serialize_project_to_buf(const lci_project_t *proj, bool trusted_val, const char *manifest_sha, lci_buf_t *b) {
    lci_buf_append_str(b, "{\n  \"schema_version\": 1,\n");
    if (manifest_sha && manifest_sha[0]) {
        lci_buf_append_str(b, "  \"manifest_bundle_sha256\": ");
        lci_buf_append_json_str(b, manifest_sha);
        lci_buf_append_str(b, ",\n");
    }
    lci_buf_append_str(b, "  \"project_name\": ");
    lci_buf_append_json_str(b, proj->project_name ? proj->project_name : "project");
    lci_buf_append_str(b, ",\n");
    lci_buf_append_fmt(b, "  \"trusted\": %s,\n", trusted_val ? "true" : "false");

    lci_buf_append_str(b, "  \"budgets\": {\n");
    lci_buf_append_fmt(b, "    \"max_parallel_jobs\": %d,\n", proj->budgets.max_parallel_jobs);
    lci_buf_append_fmt(b, "    \"max_ram_mb\": %llu,\n", (unsigned long long)proj->budgets.max_ram_mb);
    lci_buf_append_fmt(b, "    \"min_free_disk_mb\": %llu,\n", (unsigned long long)proj->budgets.min_free_disk_mb);
    lci_buf_append_fmt(b, "    \"max_cache_mb\": %llu,\n", (unsigned long long)proj->budgets.max_cache_mb);
    lci_buf_append_fmt(b, "    \"max_journal_mb\": %llu,\n", (unsigned long long)proj->budgets.max_journal_mb);
    lci_buf_append_fmt(b, "    \"default_timeout_ms\": %u\n", proj->budgets.default_timeout_ms);
    lci_buf_append_str(b, "  },\n");

    lci_buf_append_str(b, "  \"global_invalidate_paths\": [");
    for (size_t i = 0; i < proj->global_invalidate_count; i++) {
        if (i > 0) lci_buf_append_str(b, ", ");
        lci_buf_append_json_str(b, proj->global_invalidate_paths[i]);
    }
    lci_buf_append_str(b, "],\n");

    lci_buf_append_str(b, "  \"modules\": [\n");
    for (size_t i = 0; i < proj->module_count; i++) {
        const lci_module_t *m = &proj->modules[i];
        lci_buf_append_str(b, "    {\n");
        lci_buf_append_str(b, "      \"id\": ");
        lci_buf_append_json_str(b, m->id);
        lci_buf_append_str(b, ",\n      \"path\": ");
        lci_buf_append_json_str(b, m->path);
        lci_buf_append_str(b, ",\n      \"language\": ");
        lci_buf_append_json_str(b, m->language);
        lci_buf_append_str(b, ",\n      \"deps\": [");
        for (size_t j = 0; j < m->dep_count; j++) {
            if (j > 0) lci_buf_append_str(b, ", ");
            lci_buf_append_json_str(b, m->deps[j]);
        }
        lci_buf_append_str(b, "],\n      \"dep_confidence\": ");
        lci_buf_append_json_str(b, lci_confidence_str(m->dep_confidence));
        lci_buf_append_fmt(b, ",\n      \"has_dynamic_reflection_or_unknown_deps\": %s", m->has_unknown_dynamic_deps ? "true" : "false");
        lci_buf_append_str(b, ",\n      \"lockfiles\": [");
        for (size_t j = 0; j < m->lockfile_count; j++) {
            if (j > 0) lci_buf_append_str(b, ", ");
            lci_buf_append_json_str(b, m->lockfiles[j]);
        }
        lci_buf_append_str(b, "],\n      \"build_files\": [");
        for (size_t j = 0; j < m->build_file_count; j++) {
            if (j > 0) lci_buf_append_str(b, ", ");
            lci_buf_append_json_str(b, m->build_files[j]);
        }
        lci_buf_append_str(b, "]\n    }");
        if (i + 1u < proj->module_count) lci_buf_append_char(b, ',');
        lci_buf_append_char(b, '\n');
    }
    lci_buf_append_str(b, "  ],\n");

    lci_buf_append_str(b, "  \"tasks\": [\n");
    for (size_t i = 0; i < proj->task_count; i++) {
        const lci_task_def_t *t = &proj->tasks[i];
        lci_buf_append_str(b, "    {\n");
        lci_buf_append_str(b, "      \"id\": ");
        lci_buf_append_json_str(b, t->id);
        lci_buf_append_str(b, ",\n      \"module\": ");
        lci_buf_append_json_str(b, t->module_id ? t->module_id : "");
        lci_buf_append_str(b, ",\n      \"category\": ");
        lci_buf_append_json_str(b, t->category ? t->category : "unit");
        lci_buf_append_str(b, ",\n      \"command\": ");
        lci_buf_append_json_str(b, t->command);
        lci_buf_append_str(b, ",\n      \"workdir\": ");
        lci_buf_append_json_str(b, t->workdir ? t->workdir : ".");
        lci_buf_append_str(b, ",\n      \"deps\": [");
        for (size_t j = 0; j < t->dep_count; j++) {
            if (j > 0) lci_buf_append_str(b, ", ");
            lci_buf_append_json_str(b, t->deps[j]);
        }
        lci_buf_append_str(b, "],\n");
        lci_buf_append_fmt(b, "      \"mandatory\": %s,\n", t->mandatory ? "true" : "false");
        lci_buf_append_fmt(b, "      \"tier\": %d,\n", t->tier);
        lci_buf_append_str(b, "      \"cache_policy\": ");
        lci_buf_append_json_str(b, cache_policy_to_str(t->cache_policy));
        if (t->ttl_seconds > 0) {
            lci_buf_append_fmt(b, ",\n      \"ttl_seconds\": %u", t->ttl_seconds);
        }
        if (t->exclusive_resource && t->exclusive_resource[0]) {
            lci_buf_append_str(b, ",\n      \"exclusive_resource\": ");
            lci_buf_append_json_str(b, t->exclusive_resource);
        }
        if (t->supported_os_count > 0) {
            lci_buf_append_str(b, ",\n      \"supported_os\": [");
            for (size_t j = 0; j < t->supported_os_count; j++) {
                if (j > 0) lci_buf_append_str(b, ", ");
                lci_buf_append_json_str(b, t->supported_os[j]);
            }
            lci_buf_append_char(b, ']');
        }
        if (t->supported_arch_count > 0) {
            lci_buf_append_str(b, ",\n      \"supported_arch\": [");
            for (size_t j = 0; j < t->supported_arch_count; j++) {
                if (j > 0) lci_buf_append_str(b, ", ");
                lci_buf_append_json_str(b, t->supported_arch[j]);
            }
            lci_buf_append_char(b, ']');
        }
        lci_buf_append_fmt(b, ",\n      \"est_ms\": %u,\n", t->est_ms);
        lci_buf_append_fmt(b, "      \"est_ram_mb\": %u", t->est_ram_mb);
        if (t->timeout_ms_override > 0) {
            lci_buf_append_fmt(b, ",\n      \"timeout_ms\": %u", t->timeout_ms_override);
        }
        if (t->env_input_count > 0) {
            lci_buf_append_str(b, ",\n      \"env_inputs\": [");
            for (size_t j = 0; j < t->env_input_count; j++) {
                if (j > 0) lci_buf_append_str(b, ", ");
                lci_buf_append_json_str(b, t->env_inputs[j]);
            }
            lci_buf_append_char(b, ']');
        }
        lci_buf_append_str(b, "\n    }");
        if (i + 1u < proj->task_count) lci_buf_append_char(b, ',');
        lci_buf_append_char(b, '\n');
    }
    lci_buf_append_str(b, "  ]\n}\n");
}

bool lci_project_load_or_analyze(lci_arena_t *a, lci_project_t *proj, bool allow_auto_detect, char *err_buf, size_t err_cap) {
    if (!a || !proj) {
        set_err(err_buf, err_cap, "invalid arguments to lci_project_load_or_analyze");
        return false;
    }

    /* Default resource budgets */
    proj->budgets.max_parallel_jobs = 0;
    proj->budgets.max_ram_mb = 4096u;
    proj->budgets.min_free_disk_mb = 512u;
    proj->budgets.max_cache_mb = 64u;
    proj->budgets.max_journal_mb = 16u;
    proj->budgets.default_timeout_ms = 120000u;

    compute_or_load_toolchain_fp(proj, proj->toolchain_fingerprint);

    if (lci_file_exists(proj->config_path)) {
        lci_arena_t parsing;
        lci_arena_init(&parsing, 65536u);
        size_t len = 0;
        char *text = lci_read_file_arena(&parsing, proj->config_path, &len);
        if (!text) {
            set_err(err_buf, err_cap, "failed to read lci.json");
            lci_arena_destroy(&parsing);
            return false;
        }
        const char *perr = NULL;
        lci_json_val_t *root = lci_json_parse(&parsing, text, len, &perr);
        if (!root) {
            set_err(err_buf, err_cap, perr ? perr : "invalid JSON in lci.json");
            lci_arena_destroy(&parsing);
            return false;
        }
        proj->config_loaded_from_file = true;
        bool parsed = parse_project_from_json(a, root, proj, err_buf, err_cap);
        lci_arena_destroy(&parsing);
        if (!parsed) return false;
        populate_inferred_deps_and_langs(a, proj);
        return true;
    }

    proj->config_loaded_from_file = false;
    proj->trusted = false;
    if (proj->explicit_config_requested) {
        set_err(err_buf, err_cap, "explicit --config file not found");
        return false;
    }
    if (!allow_auto_detect) {
        set_err(err_buf, err_cap, "lci.json not found");
        return false;
    }

    proj->project_name = lci_arena_strdup(a, path_basename_ptr(proj->repo_root));
    const char **gip = (const char **)lci_arena_alloc(a, sizeof(const char *));
    gip[0] = lci_arena_strdup(a, "lci.json");
    proj->global_invalidate_paths = gip;
    proj->global_invalidate_count = 1u;

    auto_detect_acc_t *acc = (auto_detect_acc_t *)calloc(1u, sizeof(auto_detect_acc_t));
    if (!acc) return false;
    lci_sha256_init(&acc->manifest_ctx);

    inspect_dir_manifests(a, proj->repo_root, ".", "root", acc);

    /* Check immediate subdirectories for monorepo layouts */
#ifdef _WIN32
    char pat[600];
    snprintf(pat, sizeof(pat), "%s/*", proj->repo_root);
    wchar_t wpat[600];
    if (MultiByteToWideChar(CP_UTF8, 0, pat, -1, wpat, 600) > 0) {
        WIN32_FIND_DATAW ffd;
        HANDLE hFind = FindFirstFileW(wpat, &ffd);
        if (hFind != INVALID_HANDLE_VALUE) {
            do {
                if (!(ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                if (ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
                char name[256];
                if (WideCharToMultiByte(CP_UTF8, 0, ffd.cFileName, -1, name, (int)sizeof(name), NULL, NULL) <= 0) continue;
                if (is_skip_dir_name(name)) continue;
                inspect_dir_manifests(a, proj->repo_root, name, name, acc);
            } while (FindNextFileW(hFind, &ffd));
            FindClose(hFind);
        }
    }
#else
    DIR *dp = opendir(proj->repo_root);
    if (dp) {
        struct dirent *de;
        while ((de = readdir(dp)) != NULL) {
            if (is_skip_dir_name(de->d_name)) continue;
            char sub[600];
            join_path(sub, sizeof(sub), proj->repo_root, de->d_name);
            if (lci_dir_exists(sub)) {
                inspect_dir_manifests(a, proj->repo_root, de->d_name, de->d_name, acc);
            }
        }
        closedir(dp);
    }
#endif

    uint8_t m_dig[32];
    char m_hex[65];
    lci_sha256_final(&acc->manifest_ctx, m_dig);
    lci_sha256_to_hex(m_dig, m_hex);

    /* Check cached auto_project.json keyed by manifest SHA-256s */
    char auto_cache_path[560];
    join_path(auto_cache_path, sizeof(auto_cache_path), proj->state_local_dir, "index/auto_project.json");
    bool loaded_cache = false;
    if (lci_file_exists(auto_cache_path)) {
        size_t clen = 0;
        char *ctext = lci_read_file_arena(a, auto_cache_path, &clen);
        if (ctext) {
            const char *cerr = NULL;
            lci_json_val_t *croot = lci_json_parse(a, ctext, clen, &cerr);
            if (croot && croot->type == LCI_JSON_OBJECT) {
                const char *cached_sha = lci_json_obj_str(croot, "manifest_bundle_sha256", "");
                if (strcmp(cached_sha, m_hex) == 0) {
                    if (parse_project_from_json(a, croot, proj, err_buf, err_cap)) {
                        proj->trusted = false;
                        loaded_cache = true;
                    }
                }
            }
        }
    }

    if (!loaded_cache) {
        if (acc->mod_count > 0) {
            proj->modules = (lci_module_t *)lci_arena_alloc(a, acc->mod_count * sizeof(lci_module_t));
            memcpy(proj->modules, acc->mods, acc->mod_count * sizeof(lci_module_t));
            proj->module_count = acc->mod_count;
            size_t mbcap = 16u;
            while (mbcap < proj->module_count * 2u + 8u) mbcap *= 2u;
            proj->mod_index.buckets = (size_t *)lci_arena_alloc(a, mbcap * sizeof(size_t));
            proj->mod_index.bucket_cap = mbcap;
            for (size_t bi = 0; bi < mbcap; bi++) proj->mod_index.buckets[bi] = SIZE_MAX;
            uint64_t mmask = (uint64_t)(mbcap - 1u);
            for (size_t mi = 0; mi < proj->module_count; mi++) {
                if (!proj->modules[mi].id) continue;
                size_t mslot = (size_t)(lci_fnv1a_str(proj->modules[mi].id) & mmask);
                while (proj->mod_index.buckets[mslot] != SIZE_MAX) mslot = (mslot + 1u) & (size_t)mmask;
                proj->mod_index.buckets[mslot] = mi;
            }
        }
        if (acc->task_count > 0) {
            proj->tasks = (lci_task_def_t *)lci_arena_alloc(a, acc->task_count * sizeof(lci_task_def_t));
            memcpy(proj->tasks, acc->tasks, acc->task_count * sizeof(lci_task_def_t));
            proj->task_count = acc->task_count;
            size_t tbcap = 16u;
            while (tbcap < proj->task_count * 2u + 8u) tbcap *= 2u;
            proj->task_index.buckets = (size_t *)lci_arena_alloc(a, tbcap * sizeof(size_t));
            proj->task_index.bucket_cap = tbcap;
            for (size_t bi = 0; bi < tbcap; bi++) proj->task_index.buckets[bi] = SIZE_MAX;
            uint64_t tmask = (uint64_t)(tbcap - 1u);
            for (size_t ti = 0; ti < proj->task_count; ti++) {
                if (!proj->tasks[ti].id) continue;
                size_t tslot = (size_t)(lci_fnv1a_str(proj->tasks[ti].id) & tmask);
                while (proj->task_index.buckets[tslot] != SIZE_MAX) tslot = (tslot + 1u) & (size_t)tmask;
                proj->task_index.buckets[tslot] = ti;
            }
            for (size_t ti = 0; ti < proj->task_count; ti++) {
                lci_task_def_t *t = &proj->tasks[ti];
                t->resolved_mod_idx = (t->module_id && t->module_id[0]) ? lci_project_find_module(proj, t->module_id) : -1;
                if (t->dep_count > 0) {
                    t->resolved_dep_indices = (int *)lci_arena_alloc(a, t->dep_count * sizeof(int));
                    for (size_t d = 0; d < t->dep_count; d++) {
                        t->resolved_dep_indices[d] = t->deps[d] ? lci_project_find_task(proj, t->deps[d]) : -1;
                    }
                }
            }
        }

        lci_buf_t cb;
        lci_buf_init(&cb, 1024u);
        serialize_project_to_buf(proj, false, m_hex, &cb);
        (void)lci_atomic_write_file(auto_cache_path, cb.data, cb.len);
        lci_buf_free(&cb);
    }

    free(acc);
    populate_inferred_deps_and_langs(a, proj);
    return true;
}

bool lci_project_write_init_config(const lci_project_t *proj, bool mark_trusted, bool force, char *err_buf, size_t err_cap) {
    if (!proj || !proj->config_path[0]) {
        set_err(err_buf, err_cap, "invalid project configuration path");
        return false;
    }
    if (lci_file_exists(proj->config_path) && !force) {
        set_err(err_buf, err_cap, "lci.json already exists (pass --force to overwrite)");
        return false;
    }
    lci_buf_t b;
    lci_buf_init(&b, 2048u);
    serialize_project_to_buf(proj, mark_trusted, NULL, &b);
    bool ok = lci_atomic_write_file(proj->config_path, b.data, b.len);
    lci_buf_free(&b);
    if (!ok) {
        set_err(err_buf, err_cap, "failed to write lci.json atomically");
    }
    return ok;
}

/* =========================================================================
 * 6. Lookup & Module Tree SHA-256 Computation
 * ========================================================================= */

int lci_project_find_module(const lci_project_t *proj, const char *mod_id) {
    if (!proj || !mod_id || proj->module_count == 0) return -1;
    if (proj->mod_index.buckets && proj->mod_index.bucket_cap > 0) {
        uint64_t mask = (uint64_t)(proj->mod_index.bucket_cap - 1u);
        size_t slot = (size_t)(lci_fnv1a_str(mod_id) & mask);
        for (;;) {
            size_t idx = proj->mod_index.buckets[slot];
            if (idx == SIZE_MAX) return -1;
            if (idx < proj->module_count && proj->modules[idx].id &&
                strcmp(proj->modules[idx].id, mod_id) == 0) {
                return (int)idx;
            }
            slot = (slot + 1u) & (size_t)mask;
        }
    }
    for (size_t i = 0; i < proj->module_count; i++) {
        if (proj->modules[i].id && strcmp(proj->modules[i].id, mod_id) == 0) {
            return (int)i;
        }
    }
    return -1;
}

int lci_project_find_task(const lci_project_t *proj, const char *task_id) {
    if (!proj || !task_id || proj->task_count == 0) return -1;
    if (proj->task_index.buckets && proj->task_index.bucket_cap > 0) {
        uint64_t mask = (uint64_t)(proj->task_index.bucket_cap - 1u);
        size_t slot = (size_t)(lci_fnv1a_str(task_id) & mask);
        for (;;) {
            size_t idx = proj->task_index.buckets[slot];
            if (idx == SIZE_MAX) return -1;
            if (idx < proj->task_count && proj->tasks[idx].id &&
                strcmp(proj->tasks[idx].id, task_id) == 0) {
                return (int)idx;
            }
            slot = (slot + 1u) & (size_t)mask;
        }
    }
    for (size_t i = 0; i < proj->task_count; i++) {
        if (proj->tasks[i].id && strcmp(proj->tasks[i].id, task_id) == 0) {
            return (int)i;
        }
    }
    return -1;
}

typedef struct {
    size_t *offsets;
    size_t count;
    size_t cap;
    char *slab;
    size_t slab_used;
    size_t slab_cap;
} path_vec_t;

static void path_vec_push(path_vec_t *v, const char *rel) {
    if (v->count >= v->cap) {
        v->cap = v->cap > 0 ? v->cap * 2u : 64u;
        size_t *np = (size_t *)realloc(v->offsets, v->cap * sizeof(size_t));
        if (!np) exit(3);
        v->offsets = np;
    }
    size_t n = strlen(rel) + 1u;
    if (v->slab_used + n > v->slab_cap) {
        size_t ncap = v->slab_cap > 0 ? v->slab_cap * 2u : 4096u;
        while (ncap < v->slab_used + n) ncap *= 2u;
        char *ns = (char *)realloc(v->slab, ncap);
        if (!ns) exit(3);
        v->slab = ns;
        v->slab_cap = ncap;
    }
    v->offsets[v->count++] = v->slab_used;
    memcpy(v->slab + v->slab_used, rel, n);
    v->slab_used += n;
}

static bool pa_is_artifact_file(const char *name) {
    size_t n = strlen(name);
    const char *exts[] = {".exe", ".dll", ".so", ".dylib", ".o", ".obj", ".a", ".lib", ".pdb", ".ilk", ".exp", ".pyc", ".pyo"};
    for (size_t i = 0; i < sizeof(exts) / sizeof(exts[0]); i++) {
        size_t el = strlen(exts[i]);
        if (n >= el && strcmp(name + n - el, exts[i]) == 0) return true;
    }
    return false;
}

#ifdef _WIN32
static bool pa_utf8_to_wide_long(const char *u8, wchar_t *wbuf, int wcap) {
    if (!u8 || !wbuf || wcap <= 0) return false;
    size_t ulen = strlen(u8);
    if (ulen >= 220u &&
        isalpha((unsigned char)u8[0]) && u8[1] == ':' && (u8[2] == '/' || u8[2] == '\\') &&
        strncmp(u8, "\\\\?\\", 4u) != 0) {
        char *ext = (char *)malloc(ulen + 8u);
        if (!ext) return false;
        memcpy(ext, "\\\\?\\", 4u);
        for (size_t i = 0; i < ulen; i++) ext[4u + i] = (u8[i] == '/') ? '\\' : u8[i];
        ext[4u + ulen] = '\0';
        int n = MultiByteToWideChar(CP_UTF8, 0, ext, -1, wbuf, wcap);
        if (n <= 0) n = MultiByteToWideChar(CP_ACP, 0, ext, -1, wbuf, wcap);
        free(ext);
        return n > 0;
    }
    int n = MultiByteToWideChar(CP_UTF8, 0, u8, -1, wbuf, wcap);
    if (n > 0) return true;
    return MultiByteToWideChar(CP_ACP, 0, u8, -1, wbuf, wcap) > 0;
}
#endif

static void collect_tree_files(const char *abs_dir, const char *rel_prefix, path_vec_t *vec) {
#ifdef _WIN32
    char pat[1024];
    snprintf(pat, sizeof(pat), "%s/*", abs_dir);
    wchar_t wpat[2048];
    if (!pa_utf8_to_wide_long(pat, wpat, 2048)) return;
    WIN32_FIND_DATAW ffd;
    HANDLE hFind = FindFirstFileExW(
        wpat,
        FindExInfoBasic,
        &ffd,
        FindExSearchNameMatch,
        NULL,
        FIND_FIRST_EX_LARGE_FETCH
    );
    if (hFind == INVALID_HANDLE_VALUE) {
        hFind = FindFirstFileW(wpat, &ffd);
    }
    if (hFind == INVALID_HANDLE_VALUE) return;
    do {
        if (ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        char name[512];
        if (WideCharToMultiByte(CP_UTF8, 0, ffd.cFileName, -1, name, (int)sizeof(name), NULL, NULL) <= 0) continue;
        if (is_skip_dir_name(name)) continue;

        char sub_abs[1024];
        join_path(sub_abs, sizeof(sub_abs), abs_dir, name);
        char sub_rel[1024];
        if (rel_prefix[0]) snprintf(sub_rel, sizeof(sub_rel), "%s/%s", rel_prefix, name);
        else snprintf(sub_rel, sizeof(sub_rel), "%s", name);

        if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            collect_tree_files(sub_abs, sub_rel, vec);
        } else if (!pa_is_artifact_file(name)) {
            path_vec_push(vec, sub_rel);
        }
    } while (FindNextFileW(hFind, &ffd));
    FindClose(hFind);
#else
    DIR *dp = opendir(abs_dir);
    if (!dp) return;
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (is_skip_dir_name(de->d_name)) continue;
        char sub_abs[1024];
        join_path(sub_abs, sizeof(sub_abs), abs_dir, de->d_name);
        char sub_rel[1024];
        if (rel_prefix[0]) snprintf(sub_rel, sizeof(sub_rel), "%s/%s", rel_prefix, de->d_name);
        else snprintf(sub_rel, sizeof(sub_rel), "%s", de->d_name);
        struct stat st;
        if (lstat(sub_abs, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                collect_tree_files(sub_abs, sub_rel, vec);
            } else if (S_ISREG(st.st_mode) && !pa_is_artifact_file(de->d_name)) {
                path_vec_push(vec, sub_rel);
            }
        }
    }
    closedir(dp);
#endif
}

static int cmp_str_ptr(const void *a, const void *b) {
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    return strcmp(sa, sb);
}

static void pa_compute_module_tree_sha256_raw(const char *repo_root, const char *mod_path, char out_hex[65]) {
    char mod_root[1024];
    join_path(mod_root, sizeof(mod_root), repo_root, mod_path ? mod_path : ".");

    path_vec_t vec = { NULL, 0, 0, NULL, 0, 0 };
    collect_tree_files(mod_root, "", &vec);

    const char **ptrs = NULL;
    if (vec.count > 0) {
        ptrs = (const char **)malloc(vec.count * sizeof(const char *));
        if (!ptrs) exit(3);
        for (size_t i = 0; i < vec.count; i++) {
            ptrs[i] = vec.slab + vec.offsets[i];
        }
        if (vec.count > 1u) {
            qsort(ptrs, vec.count, sizeof(const char *), cmp_str_ptr);
        }
    }

    lci_sha256_ctx_t ctx;
    lci_sha256_init(&ctx);
    uint8_t buf[65536];
    for (size_t i = 0; i < vec.count; i++) {
        const char *rel = ptrs[i];
        lci_sha256_update(&ctx, rel, strlen(rel) + 1u);

        char full[1024];
        join_path(full, sizeof(full), mod_root, rel);
#ifdef _WIN32
        wchar_t wfull[2048];
        if (pa_utf8_to_wide_long(full, wfull, 2048)) {
            HANDLE hFile = CreateFileW(
                wfull,
                GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                NULL,
                OPEN_EXISTING,
                FILE_FLAG_SEQUENTIAL_SCAN,
                NULL
            );
            if (hFile != INVALID_HANDLE_VALUE) {
                for (;;) {
                    DWORD got = 0;
                    if (!ReadFile(hFile, buf, (DWORD)sizeof(buf), &got, NULL) || got == 0) break;
                    lci_sha256_update(&ctx, buf, (size_t)got);
                }
                CloseHandle(hFile);
            }
        }
#else
        FILE *fp = lci_fopen_utf8(full, "rb");
        if (fp) {
            for (;;) {
                size_t nr = fread(buf, 1u, sizeof(buf), fp);
                if (nr > 0) lci_sha256_update(&ctx, buf, nr);
                if (nr < sizeof(buf)) break;
            }
            fclose(fp);
        }
#endif
    }
    free(ptrs);
    free(vec.offsets);
    free(vec.slab);

    uint8_t dig[32];
    lci_sha256_final(&ctx, dig);
    lci_sha256_to_hex(dig, out_hex);
}

void lci_project_compute_module_hash(lci_arena_t *a, lci_project_t *proj, size_t mod_idx) {
    (void)a;
    if (!proj || mod_idx >= proj->module_count) return;
    lci_module_t *m = &proj->modules[mod_idx];
    if (m->tree_hash_ready) return;
    pa_compute_module_tree_sha256_raw(proj->repo_root, m->path, m->tree_sha256);
    m->tree_hash_ready = true;
}

typedef struct {
    const lci_project_t *proj;
    lci_project_t *mut_proj;
    const size_t *work_mods;
    size_t work_count;
    char (*out_hashes)[65];
#ifdef _WIN32
    volatile LONG next_idx;
#else
    size_t next_idx;
    pthread_mutex_t mtx;
#endif
} pa_hash_pool_t;

#ifdef _WIN32
static DWORD WINAPI pa_hash_worker_win32(LPVOID param) {
    pa_hash_pool_t *pool = (pa_hash_pool_t *)param;
    for (;;) {
        LONG k = InterlockedIncrement(&pool->next_idx) - 1;
        if (k < 0 || (size_t)k >= pool->work_count) break;
        size_t m = pool->work_mods[k];
        if (pool->out_hashes) {
            pa_compute_module_tree_sha256_raw(pool->proj->repo_root, pool->proj->modules[m].path, pool->out_hashes[m]);
        } else if (pool->mut_proj) {
            pa_compute_module_tree_sha256_raw(pool->mut_proj->repo_root, pool->mut_proj->modules[m].path, pool->mut_proj->modules[m].tree_sha256);
            pool->mut_proj->modules[m].tree_hash_ready = true;
        }
    }
    return 0;
}
#else
static void *pa_hash_worker_posix(void *param) {
    pa_hash_pool_t *pool = (pa_hash_pool_t *)param;
    for (;;) {
        pthread_mutex_lock(&pool->mtx);
        size_t k = pool->next_idx++;
        pthread_mutex_unlock(&pool->mtx);
        if (k >= pool->work_count) break;
        size_t m = pool->work_mods[k];
        if (pool->out_hashes) {
            pa_compute_module_tree_sha256_raw(pool->proj->repo_root, pool->proj->modules[m].path, pool->out_hashes[m]);
        } else if (pool->mut_proj) {
            pa_compute_module_tree_sha256_raw(pool->mut_proj->repo_root, pool->mut_proj->modules[m].path, pool->mut_proj->modules[m].tree_sha256);
            pool->mut_proj->modules[m].tree_hash_ready = true;
        }
    }
    return NULL;
}
#endif

static int pa_choose_hash_threads(const lci_host_info_t *host, size_t work_count) {
    int max_t = (host && host->cpu_cores > 0) ? host->cpu_cores : 4;
    if (max_t > 8) max_t = 8;
    if ((size_t)max_t > work_count) max_t = (int)work_count;
    return max_t < 1 ? 1 : max_t;
}

static void pa_dispatch_module_hashes(
    const lci_host_info_t *host,
    const lci_project_t *proj,
    lci_project_t *mut_proj,
    const size_t *work_mods,
    size_t work_count,
    char (*out_hashes)[65]
) {
    if (work_count == 0) return;
    int n_threads = pa_choose_hash_threads(host, work_count);
    if (work_count < 4u || n_threads <= 1) {
        for (size_t k = 0; k < work_count; k++) {
            size_t m = work_mods[k];
            if (out_hashes) {
                pa_compute_module_tree_sha256_raw(proj->repo_root, proj->modules[m].path, out_hashes[m]);
            } else if (mut_proj) {
                pa_compute_module_tree_sha256_raw(mut_proj->repo_root, mut_proj->modules[m].path, mut_proj->modules[m].tree_sha256);
                mut_proj->modules[m].tree_hash_ready = true;
            }
        }
        return;
    }

    pa_hash_pool_t pool;
    memset(&pool, 0, sizeof(pool));
    pool.proj = proj;
    pool.mut_proj = mut_proj;
    pool.work_mods = work_mods;
    pool.work_count = work_count;
    pool.out_hashes = out_hashes;

#ifdef _WIN32
    HANDLE th[16];
    int spawned = 0;
    for (int t = 0; t < n_threads && t < 16; t++) {
        HANDLE h = CreateThread(NULL, 0, pa_hash_worker_win32, &pool, 0, NULL);
        if (h) {
            th[spawned++] = h;
        }
    }
    if (spawned == 0) {
        pa_hash_worker_win32(&pool);
    } else {
        WaitForMultipleObjects((DWORD)spawned, th, TRUE, INFINITE);
        for (int t = 0; t < spawned; t++) CloseHandle(th[t]);
    }
#else
    pthread_mutex_init(&pool.mtx, NULL);
    pthread_t th[16];
    int spawned = 0;
    for (int t = 0; t < n_threads && t < 16; t++) {
        if (pthread_create(&th[spawned], NULL, pa_hash_worker_posix, &pool) == 0) {
            spawned++;
        }
    }
    if (spawned == 0) {
        pa_hash_worker_posix(&pool);
    } else {
        for (int t = 0; t < spawned; t++) pthread_join(th[t], NULL);
    }
    pthread_mutex_destroy(&pool.mtx);
#endif
}

void lci_project_compute_module_hashes_parallel(const lci_host_info_t *host, lci_project_t *proj, const bool *need_mods) {
    if (!proj || proj->module_count == 0) return;
    size_t *work = (size_t *)malloc(proj->module_count * sizeof(size_t));
    if (!work) return;
    size_t wcnt = 0;
    for (size_t m = 0; m < proj->module_count; m++) {
        if ((!need_mods || need_mods[m]) && !proj->modules[m].tree_hash_ready) {
            work[wcnt++] = m;
        }
    }
    pa_dispatch_module_hashes(host, proj, proj, work, wcnt, NULL);
    free(work);
}

void lci_project_compute_module_hashes_fresh_parallel(const lci_host_info_t *host, const lci_project_t *proj, const bool *need_mods, char (*out_hashes)[65]) {
    if (!proj || !out_hashes || proj->module_count == 0) return;
    size_t *work = (size_t *)malloc(proj->module_count * sizeof(size_t));
    if (!work) return;
    size_t wcnt = 0;
    for (size_t m = 0; m < proj->module_count; m++) {
        out_hashes[m][0] = '\0';
        if (!need_mods || need_mods[m]) {
            work[wcnt++] = m;
        }
    }
    pa_dispatch_module_hashes(host, proj, NULL, work, wcnt, out_hashes);
    free(work);
}
