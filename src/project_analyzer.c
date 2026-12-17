#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#else
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif
#define _XOPEN_SOURCE 700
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
    char *rp = realpath(in_path, NULL);
    if (rp != NULL) {
        snprintf(out_buf, out_cap, "%.*s", (int)(out_cap - 1u), rp);
        free(rp);
    } else {
        if (is_abs_path(in_path)) {
            snprintf(out_buf, out_cap, "%.*s", (int)(out_cap - 1u), in_path);
        } else {
            char cwd[512];
            if (getcwd(cwd, sizeof(cwd)) != NULL) {
                char joined[1536];
                snprintf(joined, sizeof(joined), "%s/%s", cwd, in_path);
                snprintf(out_buf, out_cap, "%.*s", (int)(out_cap - 1u), joined);
            } else {
                snprintf(out_buf, out_cap, "%.*s", (int)(out_cap - 1u), in_path);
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
        snprintf(proj->git_dir, sizeof(proj->git_dir), "%.*s", (int)(sizeof(proj->git_dir) - 1u), dot_git);
        snprintf(proj->git_common_dir, sizeof(proj->git_common_dir), "%.*s", (int)(sizeof(proj->git_common_dir) - 1u), dot_git);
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

    char persist_line[256];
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

    /* Merge dynamically observed cross-module file-access edges (.lci/index/observed_deps.tsv) */
    if (proj->module_count > 0 && proj->state_local_dir[0]) {
        char obs_path[560];
        join_path(obs_path, sizeof(obs_path), proj->state_local_dir, "index/observed_deps.tsv");
        size_t obs_len = 0;
        char *obs_text = lci_read_file_arena(a, obs_path, &obs_len);
        if (obs_text && obs_len > 0) {
            char *p = obs_text;
            char *end = obs_text + obs_len;
            while (p < end) {
                char *nl = strchr(p, '\n');
                size_t ll = nl ? (size_t)(nl - p) : (size_t)(end - p);
                while (ll > 0 && p[ll - 1u] == '\r') ll--;
                p[ll] = '\0';
                char *tab = strchr(p, '\t');
                if (tab && tab > p && tab[1] != '\0' && p[0] != '#') {
                    *tab = '\0';
                    const char *src_mod = p;
                    const char *dep_mod = tab + 1;
                    int sm = lci_project_find_module(proj, src_mod);
                    int dm = lci_project_find_module(proj, dep_mod);
                    if (sm >= 0 && dm >= 0 && sm != dm) {
                        lci_module_t *m = &proj->modules[sm];
                        if (!str_in_list(m->deps, m->dep_count, dep_mod) &&
                            !str_in_list(m->inferred_deps, m->inferred_dep_count, dep_mod)) {
                            const char **nd = (const char **)lci_arena_alloc(a, (m->inferred_dep_count + 1u) * sizeof(const char *));
                            for (size_t k = 0; k < m->inferred_dep_count; k++) nd[k] = m->inferred_deps[k];
                            nd[m->inferred_dep_count++] = lci_arena_strdup(a, dep_mod);
                            m->inferred_deps = nd;
                        }
                    }
                }
                p = nl ? (nl + 1) : end;
            }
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
 * 5. Deterministic Auto-Detection (No lci.json) + Workspace Analyzers
 * ========================================================================= */

enum {
    LCI_AUTO_MAX_MODS = 128,
    LCI_AUTO_MAX_TASKS = 256
};

typedef struct {
    lci_module_t mods[LCI_AUTO_MAX_MODS];
    size_t mod_count;
    const char *mod_pkg_names[LCI_AUTO_MAX_MODS]; /* Cargo crate / npm pkg / Go module import path */
    lci_task_def_t tasks[LCI_AUTO_MAX_TASKS];
    size_t task_count;
    lci_sha256_ctx_t manifest_ctx;
} auto_detect_acc_t;

static int auto_find_mod_by_id(const auto_detect_acc_t *acc, const char *id) {
    if (!acc || !id || !id[0]) return -1;
    for (size_t i = 0; i < acc->mod_count; i++) {
        if (acc->mods[i].id && strcmp(acc->mods[i].id, id) == 0) return (int)i;
    }
    return -1;
}

static int auto_find_mod_by_path(const auto_detect_acc_t *acc, const char *rel_path) {
    if (!acc || !rel_path || !rel_path[0]) return -1;
    for (size_t i = 0; i < acc->mod_count; i++) {
        if (acc->mods[i].path && strcmp(acc->mods[i].path, rel_path) == 0) return (int)i;
    }
    return -1;
}

static int auto_find_mod_by_pkg(const auto_detect_acc_t *acc, const char *pkg_name) {
    if (!acc || !pkg_name || !pkg_name[0]) return -1;
    for (size_t i = 0; i < acc->mod_count; i++) {
        if (acc->mod_pkg_names[i] && strcmp(acc->mod_pkg_names[i], pkg_name) == 0) return (int)i;
    }
    return -1;
}

static int auto_ensure_module(
    lci_arena_t *a,
    auto_detect_acc_t *acc,
    const char *id,
    const char *rel_path,
    const char *lang,
    const char *lockfile,
    const char *build_file,
    lci_confidence_t conf,
    const char *pkg_name
) {
    int existing = auto_find_mod_by_id(acc, id);
    if (existing >= 0) {
        if (pkg_name && pkg_name[0] && !acc->mod_pkg_names[existing]) {
            acc->mod_pkg_names[existing] = lci_arena_strdup(a, pkg_name);
        }
        return existing;
    }
    if (acc->mod_count >= LCI_AUTO_MAX_MODS) return -1;
    size_t idx = acc->mod_count++;
    lci_module_t *m = &acc->mods[idx];
    memset(m, 0, sizeof(*m));
    m->id = lci_arena_strdup(a, id);
    m->path = lci_arena_strdup(a, rel_path);
    m->language = lci_arena_strdup(a, lang);
    m->dep_confidence = conf;
    acc->mod_pkg_names[idx] = (pkg_name && pkg_name[0]) ? lci_arena_strdup(a, pkg_name) : NULL;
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
    return (int)idx;
}

static void auto_add_module_dep(lci_arena_t *a, auto_detect_acc_t *acc, int mod_idx, const char *dep_id) {
    if (!acc || mod_idx < 0 || (size_t)mod_idx >= acc->mod_count || !dep_id || !dep_id[0]) return;
    lci_module_t *m = &acc->mods[mod_idx];
    if (m->id && strcmp(m->id, dep_id) == 0) return;
    for (size_t i = 0; i < m->dep_count; i++) {
        if (m->deps[i] && strcmp(m->deps[i], dep_id) == 0) return;
    }
    const char **nd = (const char **)lci_arena_alloc(a, (m->dep_count + 1u) * sizeof(const char *));
    for (size_t i = 0; i < m->dep_count; i++) nd[i] = m->deps[i];
    nd[m->dep_count++] = lci_arena_strdup(a, dep_id);
    m->deps = nd;
}

static void add_auto_task_only(
    lci_arena_t *a,
    auto_detect_acc_t *acc,
    const char *id,
    const char *workdir,
    const char *lang,
    const char *task_suffix,
    const char *category,
    const char *command,
    const char *excl_res,
    uint32_t est_ms
) {
    if (acc->task_count >= LCI_AUTO_MAX_TASKS) return;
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
    t->workdir = lci_arena_strdup(a, workdir ? workdir : ".");
    t->mandatory = true;
    t->tier = 1;
    t->cache_policy = LCI_CACHE_HERMETIC;
    t->exclusive_resource = excl_res ? lci_arena_strdup(a, excl_res) : NULL;
    t->est_ms = est_ms;
    t->est_ram_mb = 128u;
}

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
    if (auto_ensure_module(a, acc, id, rel_path, lang, lockfile, build_file, LCI_CONF_ESTIMATED, NULL) < 0) return;
    add_auto_task_only(a, acc, id, rel_path, lang, task_suffix, category, command, excl_res, est_ms);
}

static void auto_hash_manifest(auto_detect_acc_t *acc, const char *abs_path) {
    char hex[65];
    if (lci_sha256_file_hex(abs_path, hex, NULL)) {
        lci_sha256_update(&acc->manifest_ctx, abs_path, strlen(abs_path));
        lci_sha256_update(&acc->manifest_ctx, hex, 64u);
    }
}

static void auto_sanitize_mod_id(const char *raw, char *out, size_t cap) {
    if (!raw || !out || cap < 2u) return;
    size_t w = 0;
    for (size_t i = 0; raw[i] != '\0' && w + 1u < cap; i++) {
        unsigned char c = (unsigned char)raw[i];
        if (isalnum(c) || c == '_' || c == '-' || c == '.') {
            out[w++] = (char)c;
        } else if (c == '/' || c == '\\') {
            if (w > 0 && out[w - 1u] != '-') out[w++] = '-';
        }
    }
    while (w > 0 && (out[w - 1u] == '-' || out[w - 1u] == '.')) w--;
    if (w == 0) {
        snprintf(out, cap, "mod");
    } else {
        out[w] = '\0';
    }
}

static void auto_resolve_rel_dir(const char *base_rel, const char *rel_target, char *out, size_t cap) {
    char combined[512];
    if (!base_rel || !base_rel[0] || strcmp(base_rel, ".") == 0) {
        snprintf(combined, sizeof(combined), "%s", rel_target ? rel_target : ".");
    } else {
        snprintf(combined, sizeof(combined), "%s/%s", base_rel, rel_target ? rel_target : "");
    }
    const char *segs[64];
    size_t seg_lens[64];
    size_t sc = 0;
    const char *p = combined;
    while (*p) {
        while (*p == '/' || *p == '\\') p++;
        if (!*p) break;
        const char *start = p;
        while (*p && *p != '/' && *p != '\\') p++;
        size_t len = (size_t)(p - start);
        if (len == 1u && start[0] == '.') continue;
        if (len == 2u && start[0] == '.' && start[1] == '.') {
            if (sc > 0) sc--;
            continue;
        }
        if (sc < 64u) {
            segs[sc] = start;
            seg_lens[sc] = len;
            sc++;
        }
    }
    if (sc == 0) {
        snprintf(out, cap, ".");
        return;
    }
    size_t w = 0;
    for (size_t i = 0; i < sc && w + 2u < cap; i++) {
        if (i > 0) out[w++] = '/';
        size_t take = seg_lens[i];
        if (w + take >= cap) take = cap - 1u - w;
        memcpy(out + w, segs[i], take);
        w += take;
    }
    out[w] = '\0';
}

static bool auto_glob_match_simple(const char *pat, const char *str) {
    if (!pat || !str) return false;
    const char *star = strchr(pat, '*');
    if (!star) return strcmp(pat, str) == 0;
    size_t pre = (size_t)(star - pat);
    const char *suf = star + 1;
    while (*suf == '*') suf++;
    size_t slen = strlen(str);
    size_t suflen = strlen(suf);
    if (slen < pre + suflen) return false;
    if (pre > 0 && strncmp(pat, str, pre) != 0) return false;
    if (suflen > 0 && strcmp(str + slen - suflen, suf) != 0) return false;
    return true;
}

typedef struct {
    char **items;
    size_t count;
    size_t cap;
} auto_str_list_t;

static void auto_str_list_push_unique(auto_str_list_t *list, const char *s) {
    if (!list || !s || !s[0]) return;
    for (size_t i = 0; i < list->count; i++) {
        if (strcmp(list->items[i], s) == 0) return;
    }
    if (list->count >= list->cap) {
        size_t ncap = list->cap > 0 ? list->cap * 2u : 16u;
        char **ni = (char **)realloc(list->items, ncap * sizeof(char *));
        if (!ni) return;
        list->items = ni;
        list->cap = ncap;
    }
    size_t n = strlen(s);
    char *cp = (char *)malloc(n + 1u);
    if (!cp) return;
    memcpy(cp, s, n + 1u);
    list->items[list->count++] = cp;
}

static void auto_str_list_free(auto_str_list_t *list) {
    if (!list) return;
    for (size_t i = 0; i < list->count; i++) free(list->items[i]);
    free(list->items);
    memset(list, 0, sizeof(*list));
}

static void auto_expand_dir_glob(const char *repo_root, const char *raw_pat, auto_str_list_t *out) {
    if (!repo_root || !raw_pat || !raw_pat[0]) return;
    char pat[256];
    snprintf(pat, sizeof(pat), "%s", raw_pat);
    for (size_t i = 0; pat[i]; i++) if (pat[i] == '\\') pat[i] = '/';
    const char *p = pat;
    while (p[0] == '.' && p[1] == '/') p += 2;
    size_t plen = strlen(p);
    while (plen > 1u && p[plen - 1u] == '/') plen--;
    char clean[256];
    if (plen >= sizeof(clean)) plen = sizeof(clean) - 1u;
    memcpy(clean, p, plen);
    clean[plen] = '\0';

    const char *star = strchr(clean, '*');
    if (!star) {
        char abs_p[640];
        join_path(abs_p, sizeof(abs_p), repo_root, clean);
        if (lci_dir_exists(abs_p)) {
            auto_str_list_push_unique(out, clean);
        }
        return;
    }

    /* Split at first segment containing '*' -> prefix_dir / seg_pat / tail_suffix */
    const char *seg_start = star;
    while (seg_start > clean && seg_start[-1] != '/') seg_start--;
    const char *seg_end = strchr(star, '/');
    char prefix[256];
    if (seg_start > clean) {
        size_t pre_len = (size_t)(seg_start - clean - 1);
        if (pre_len >= sizeof(prefix)) pre_len = sizeof(prefix) - 1u;
        memcpy(prefix, clean, pre_len);
        prefix[pre_len] = '\0';
    } else {
        snprintf(prefix, sizeof(prefix), ".");
    }
    char seg_pat[128];
    size_t slen = seg_end ? (size_t)(seg_end - seg_start) : strlen(seg_start);
    if (slen >= sizeof(seg_pat)) slen = sizeof(seg_pat) - 1u;
    memcpy(seg_pat, seg_start, slen);
    seg_pat[slen] = '\0';
    const char *tail = (seg_end && seg_end[1]) ? (seg_end + 1) : NULL;

    char abs_pre[640];
    join_path(abs_pre, sizeof(abs_pre), repo_root, prefix);
    if (!lci_dir_exists(abs_pre)) return;

#ifdef _WIN32
    char search[680];
    snprintf(search, sizeof(search), "%s/*", abs_pre);
    wchar_t wsearch[680];
    if (MultiByteToWideChar(CP_UTF8, 0, search, -1, wsearch, 680) <= 0) return;
    WIN32_FIND_DATAW ffd;
    HANDLE h = FindFirstFileW(wsearch, &ffd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        char name[256];
        if (WideCharToMultiByte(CP_UTF8, 0, ffd.cFileName, -1, name, (int)sizeof(name), NULL, NULL) <= 0) continue;
        if (is_skip_dir_name(name)) continue;
        if (!auto_glob_match_simple(seg_pat, name)) continue;
        char next_rel[540];
        if (strcmp(prefix, ".") == 0) snprintf(next_rel, sizeof(next_rel), "%s", name);
        else snprintf(next_rel, sizeof(next_rel), "%s/%s", prefix, name);
        if (tail) {
            char next_pat[768];
            snprintf(next_pat, sizeof(next_pat), "%s/%s", next_rel, tail);
            auto_expand_dir_glob(repo_root, next_pat, out);
        } else {
            auto_str_list_push_unique(out, next_rel);
        }
    } while (FindNextFileW(h, &ffd));
    FindClose(h);
#else
    DIR *dp = opendir(abs_pre);
    if (!dp) return;
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (is_skip_dir_name(de->d_name)) continue;
        if (!auto_glob_match_simple(seg_pat, de->d_name)) continue;
        char sub_abs[680];
        join_path(sub_abs, sizeof(sub_abs), abs_pre, de->d_name);
        struct stat st;
        if (lstat(sub_abs, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        char next_rel[540];
        if (strcmp(prefix, ".") == 0) snprintf(next_rel, sizeof(next_rel), "%s", de->d_name);
        else snprintf(next_rel, sizeof(next_rel), "%s/%s", prefix, de->d_name);
        if (tail) {
            char next_pat[768];
            snprintf(next_pat, sizeof(next_pat), "%s/%s", next_rel, tail);
            auto_expand_dir_glob(repo_root, next_pat, out);
        } else {
            auto_str_list_push_unique(out, next_rel);
        }
    }
    closedir(dp);
#endif
}

static bool auto_is_excluded(const char *rel, const auto_str_list_t *excl) {
    if (!excl || excl->count == 0) return false;
    for (size_t i = 0; i < excl->count; i++) {
        if (auto_glob_match_simple(excl->items[i], rel)) return true;
    }
    return false;
}

/* Parse TOML quoted strings from a key = ["a", "b"] array inside a specific [section] */
static bool toml_extract_section_string_array(const char *text, const char *section, const char *key, auto_str_list_t *out) {
    if (!text || !section || !key || !out) return false;
    bool in_sec = false;
    bool in_arr = false;
    bool found_any = false;
    size_t klen = strlen(key);
    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t llen = nl ? (size_t)(nl - p) : strlen(p);
        while (llen > 0 && (p[llen - 1u] == '\r' || p[llen - 1u] == ' ' || p[llen - 1u] == '\t')) llen--;
        const char *s = p;
        while (llen > 0 && (*s == ' ' || *s == '\t')) { s++; llen--; }
        if (llen > 0 && s[0] != '#') {
            if (!in_arr && s[0] == '[') {
                const char *rb = memchr(s, ']', llen);
                if (rb) {
                    size_t slen = (size_t)(rb - s - 1);
                    in_sec = (slen == strlen(section) && strncmp(s + 1, section, slen) == 0);
                }
            } else if (in_sec) {
                const char *scan = NULL;
                size_t scan_len = 0;
                if (!in_arr) {
                    if (llen > klen && strncmp(s, key, klen) == 0) {
                        const char *eq = s + klen;
                        while (eq < s + llen && (*eq == ' ' || *eq == '\t')) eq++;
                        if (eq < s + llen && *eq == '=') {
                            const char *lb = memchr(eq, '[', (size_t)((s + llen) - eq));
                            if (lb) {
                                in_arr = true;
                                scan = lb + 1;
                                scan_len = (size_t)((s + llen) - scan);
                            }
                        }
                    }
                } else {
                    scan = s;
                    scan_len = llen;
                }
                if (in_arr && scan) {
                    for (size_t i = 0; i < scan_len; i++) {
                        if (scan[i] == '#') break;
                        if (scan[i] == ']') { in_arr = false; break; }
                        if (scan[i] == '"' || scan[i] == '\'') {
                            char q = scan[i++];
                            size_t start = i;
                            while (i < scan_len && scan[i] != q) i++;
                            if (i > start && i < scan_len) {
                                char val[256];
                                size_t vl = i - start;
                                if (vl >= sizeof(val)) vl = sizeof(val) - 1u;
                                memcpy(val, scan + start, vl);
                                val[vl] = '\0';
                                auto_str_list_push_unique(out, val);
                                found_any = true;
                            }
                        }
                    }
                }
            }
        }
        p = nl ? (nl + 1) : (p + llen);
        if (!nl) break;
    }
    return found_any;
}

static bool toml_has_section(const char *text, const char *section) {
    if (!text || !section) return false;
    size_t slen = strlen(section);
    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t llen = nl ? (size_t)(nl - p) : strlen(p);
        const char *s = p;
        while (llen > 0 && (*s == ' ' || *s == '\t')) { s++; llen--; }
        if (llen >= slen + 2u && s[0] == '[' && strncmp(s + 1, section, slen) == 0 && s[1 + slen] == ']') {
            return true;
        }
        if (!nl) break;
        p = nl + 1;
    }
    return false;
}

static bool toml_extract_section_string_val(const char *text, const char *section, const char *key, char *out, size_t cap) {
    if (!text || !section || !key || !out || cap < 2u) return false;
    bool in_sec = false;
    size_t klen = strlen(key);
    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t llen = nl ? (size_t)(nl - p) : strlen(p);
        const char *s = p;
        while (llen > 0 && (*s == ' ' || *s == '\t')) { s++; llen--; }
        if (llen > 0 && s[0] == '[') {
            const char *rb = memchr(s, ']', llen);
            if (rb) {
                size_t slen = (size_t)(rb - s - 1);
                in_sec = (slen == strlen(section) && strncmp(s + 1, section, slen) == 0);
            }
        } else if (in_sec && llen > klen && strncmp(s, key, klen) == 0) {
            const char *eq = s + klen;
            while (eq < s + llen && (*eq == ' ' || *eq == '\t')) eq++;
            if (eq < s + llen && *eq == '=') {
                eq++;
                while (eq < s + llen && (*eq == ' ' || *eq == '\t')) eq++;
                if (eq < s + llen && (*eq == '"' || *eq == '\'')) {
                    char q = *eq++;
                    const char *endq = memchr(eq, q, (size_t)((s + llen) - eq));
                    if (endq) {
                        size_t vl = (size_t)(endq - eq);
                        if (vl >= cap) vl = cap - 1u;
                        memcpy(out, eq, vl);
                        out[vl] = '\0';
                        return true;
                    }
                }
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    return false;
}

/* 5a. Cargo Workspace Analyzer (virtual & mixed workspaces, glob members, path/workspace deps) */
static bool analyze_cargo_workspace(lci_arena_t *a, const char *repo_root, auto_detect_acc_t *acc) {
    char root_toml[640];
    join_path(root_toml, sizeof(root_toml), repo_root, "Cargo.toml");
    if (!lci_file_exists(root_toml)) return false;

    size_t tlen = 0;
    char *text = lci_read_file_arena(a, root_toml, &tlen);
    if (!text || !toml_has_section(text, "workspace")) return false;

    auto_str_list_t raw_members = {0};
    auto_str_list_t raw_excludes = {0};
    toml_extract_section_string_array(text, "workspace", "members", &raw_members);
    toml_extract_section_string_array(text, "workspace", "exclude", &raw_excludes);
    if (raw_members.count == 0) {
        auto_str_list_free(&raw_members);
        auto_str_list_free(&raw_excludes);
        return false;
    }

    auto_hash_manifest(acc, root_toml);
    char root_lock[640];
    join_path(root_lock, sizeof(root_lock), repo_root, "Cargo.lock");
    const char *lock_rel = lci_file_exists(root_lock) ? "Cargo.lock" : "";

    auto_str_list_t member_dirs = {0};
    for (size_t i = 0; i < raw_members.count; i++) {
        auto_expand_dir_glob(repo_root, raw_members.items[i], &member_dirs);
    }

    bool has_root_pkg = toml_has_section(text, "package");
    if (has_root_pkg) {
        auto_str_list_push_unique(&member_dirs, ".");
    }

    /* Pass 1: register all workspace member crates */
    int member_mod_indices[LCI_AUTO_MAX_MODS];
    size_t m_added = 0;
    for (size_t i = 0; i < member_dirs.count && m_added < LCI_AUTO_MAX_MODS; i++) {
        const char *mdir = member_dirs.items[i];
        if (auto_is_excluded(mdir, &raw_excludes)) continue;
        char mtoml[640];
        if (strcmp(mdir, ".") == 0) snprintf(mtoml, sizeof(mtoml), "%s", root_toml);
        else {
            char mabs[600];
            join_path(mabs, sizeof(mabs), repo_root, mdir);
            join_path(mtoml, sizeof(mtoml), mabs, "Cargo.toml");
        }
        if (!lci_file_exists(mtoml)) continue;
        auto_hash_manifest(acc, mtoml);
        size_t mlen = 0;
        char *mtext = lci_read_file_arena(a, mtoml, &mlen);
        char pkg_name[128] = {0};
        if (!mtext || !toml_extract_section_string_val(mtext, "package", "name", pkg_name, sizeof(pkg_name))) {
            auto_sanitize_mod_id(path_basename_ptr(mdir), pkg_name, sizeof(pkg_name));
        }
        char mod_id[128];
        auto_sanitize_mod_id(pkg_name, mod_id, sizeof(mod_id));
        char build_rel[256];
        if (strcmp(mdir, ".") == 0) snprintf(build_rel, sizeof(build_rel), "Cargo.toml");
        else snprintf(build_rel, sizeof(build_rel), "%s/Cargo.toml", mdir);

        int midx = auto_ensure_module(a, acc, mod_id, mdir, "rust", lock_rel, build_rel, LCI_CONF_KNOWN, pkg_name);
        if (midx >= 0) {
            char cmd_check[256];
            char cmd_test[256];
            snprintf(cmd_check, sizeof(cmd_check), "cargo check -p %s", pkg_name);
            snprintf(cmd_test, sizeof(cmd_test), "cargo test -p %s", pkg_name);
            add_auto_task_only(a, acc, mod_id, ".", "rust", "check", "build", cmd_check, "cargo_target", 1200u);
            add_auto_task_only(a, acc, mod_id, ".", "rust", "unit", "unit", cmd_test, "cargo_target", 1500u);
            member_mod_indices[m_added++] = midx;
        }
    }

    /* Pass 2: parse [dependencies] / [dev-dependencies] / [build-dependencies] for inter-crate edges */
    for (size_t k = 0; k < m_added; k++) {
        int midx = member_mod_indices[k];
        const lci_module_t *m = &acc->mods[midx];
        char mtoml[640];
        join_path(mtoml, sizeof(mtoml), repo_root, m->build_files[0]);
        size_t mlen = 0;
        char *mtext = lci_read_file_arena(a, mtoml, &mlen);
        if (!mtext) continue;

        bool in_dep_sec = false;
        const char *p = mtext;
        while (*p) {
            const char *nl = strchr(p, '\n');
            size_t llen = nl ? (size_t)(nl - p) : strlen(p);
            const char *s = p;
            while (llen > 0 && (*s == ' ' || *s == '\t')) { s++; llen--; }
            if (llen > 0 && s[0] != '#') {
                if (s[0] == '[') {
                    in_dep_sec = (strstr(s, "dependencies]") != NULL && (size_t)(strstr(s, "dependencies]") - s) < llen);
                } else if (in_dep_sec) {
                    const char *eq = memchr(s, '=', llen);
                    if (eq && eq > s) {
                        char dep_key[128];
                        size_t kl = (size_t)(eq - s);
                        while (kl > 0 && (s[kl - 1u] == ' ' || s[kl - 1u] == '\t')) kl--;
                        if (kl >= sizeof(dep_key)) kl = sizeof(dep_key) - 1u;
                        memcpy(dep_key, s, kl);
                        dep_key[kl] = '\0';

                        /* Check explicit path = "..." first */
                        const char *pstr = strstr(eq, "path");
                        bool resolved = false;
                        if (pstr && pstr < s + llen) {
                            const char *q1 = memchr(pstr, '"', (size_t)((s + llen) - pstr));
                            if (q1) {
                                const char *q2 = memchr(q1 + 1, '"', (size_t)((s + llen) - (q1 + 1)));
                                if (q2) {
                                    char rel_p[256];
                                    size_t rl = (size_t)(q2 - (q1 + 1));
                                    if (rl >= sizeof(rel_p)) rl = sizeof(rel_p) - 1u;
                                    memcpy(rel_p, q1 + 1, rl);
                                    rel_p[rl] = '\0';
                                    char norm_dir[256];
                                    auto_resolve_rel_dir(m->path, rel_p, norm_dir, sizeof(norm_dir));
                                    int target_idx = auto_find_mod_by_path(acc, norm_dir);
                                    if (target_idx >= 0) {
                                        auto_add_module_dep(a, acc, midx, acc->mods[target_idx].id);
                                        resolved = true;
                                    }
                                }
                            }
                        }
                        if (!resolved) {
                            int target_idx = auto_find_mod_by_pkg(acc, dep_key);
                            if (target_idx >= 0) {
                                auto_add_module_dep(a, acc, midx, acc->mods[target_idx].id);
                            }
                        }
                    }
                }
            }
            if (!nl) break;
            p = nl + 1;
        }
    }

    auto_str_list_free(&member_dirs);
    auto_str_list_free(&raw_members);
    auto_str_list_free(&raw_excludes);
    return m_added > 0;
}

/* 5b. pnpm / npm / yarn Workspace Analyzer */
static bool analyze_js_workspace(lci_arena_t *a, const char *repo_root, auto_detect_acc_t *acc) {
    char pnpm_ws[640];
    char root_pkg[640];
    join_path(pnpm_ws, sizeof(pnpm_ws), repo_root, "pnpm-workspace.yaml");
    join_path(root_pkg, sizeof(root_pkg), repo_root, "package.json");

    auto_str_list_t raw_pats = {0};
    auto_str_list_t raw_excl = {0};
    bool is_pnpm = false;

    if (lci_file_exists(pnpm_ws)) {
        is_pnpm = true;
        auto_hash_manifest(acc, pnpm_ws);
        size_t plen = 0;
        char *ptext = lci_read_file_arena(a, pnpm_ws, &plen);
        if (ptext) {
            bool in_pkgs = false;
            const char *p = ptext;
            while (*p) {
                const char *nl = strchr(p, '\n');
                size_t llen = nl ? (size_t)(nl - p) : strlen(p);
                while (llen > 0 && (p[llen - 1u] == '\r' || p[llen - 1u] == ' ' || p[llen - 1u] == '\t')) llen--;
                const char *s = p;
                size_t indent = 0;
                while (llen > 0 && (*s == ' ' || *s == '\t')) { s++; llen--; indent++; }
                if (llen > 0 && s[0] != '#') {
                    if (indent == 0 && strncmp(s, "packages:", 9u) == 0) {
                        in_pkgs = true;
                    } else if (indent == 0 && strchr(s, ':') != NULL) {
                        in_pkgs = false;
                    } else if (in_pkgs && s[0] == '-') {
                        const char *v = s + 1;
                        size_t vl = llen - 1u;
                        while (vl > 0 && (*v == ' ' || *v == '\t')) { v++; vl--; }
                        if (vl >= 2u && ((v[0] == '\'' && v[vl - 1u] == '\'') || (v[0] == '"' && v[vl - 1u] == '"'))) {
                            v++; vl -= 2u;
                        }
                        if (vl > 0) {
                            char val[256];
                            if (vl >= sizeof(val)) vl = sizeof(val) - 1u;
                            memcpy(val, v, vl);
                            val[vl] = '\0';
                            if (val[0] == '!') auto_str_list_push_unique(&raw_excl, val + 1);
                            else auto_str_list_push_unique(&raw_pats, val);
                        }
                    }
                }
                if (!nl) break;
                p = nl + 1;
            }
        }
    }

    if (raw_pats.count == 0 && lci_file_exists(root_pkg)) {
        size_t jlen = 0;
        char *jtext = lci_read_file_arena(a, root_pkg, &jlen);
        const char *jerr = NULL;
        lci_json_val_t *root = jtext ? lci_json_parse(a, jtext, jlen, &jerr) : NULL;
        lci_json_val_t *ws = root ? lci_json_obj_get(root, "workspaces") : NULL;
        lci_json_val_t *arr = NULL;
        if (ws && ws->type == LCI_JSON_ARRAY) arr = ws;
        else if (ws && ws->type == LCI_JSON_OBJECT) arr = lci_json_obj_get(ws, "packages");
        if (arr && arr->type == LCI_JSON_ARRAY) {
            auto_hash_manifest(acc, root_pkg);
            for (size_t i = 0; i < arr->u.arr.count; i++) {
                lci_json_val_t *it = arr->u.arr.items[i];
                if (it && it->type == LCI_JSON_STRING && it->u.str[0]) {
                    if (it->u.str[0] == '!') auto_str_list_push_unique(&raw_excl, it->u.str + 1);
                    else auto_str_list_push_unique(&raw_pats, it->u.str);
                }
            }
        }
    }

    if (raw_pats.count == 0) {
        auto_str_list_free(&raw_pats);
        auto_str_list_free(&raw_excl);
        return false;
    }

    const char *pm = "npm";
    const char *lock_rel = "";
    char lp[640];
    join_path(lp, sizeof(lp), repo_root, "pnpm-lock.yaml");
    if (is_pnpm || lci_file_exists(lp)) {
        pm = "pnpm";
        if (lci_file_exists(lp)) lock_rel = "pnpm-lock.yaml";
    } else {
        join_path(lp, sizeof(lp), repo_root, "yarn.lock");
        if (lci_file_exists(lp)) {
            pm = "yarn";
            lock_rel = "yarn.lock";
        } else {
            join_path(lp, sizeof(lp), repo_root, "package-lock.json");
            if (lci_file_exists(lp)) lock_rel = "package-lock.json";
        }
    }

    auto_str_list_t pkg_dirs = {0};
    for (size_t i = 0; i < raw_pats.count; i++) {
        auto_expand_dir_glob(repo_root, raw_pats.items[i], &pkg_dirs);
    }

    int mod_indices[LCI_AUTO_MAX_MODS];
    lci_json_val_t *pkg_docs[LCI_AUTO_MAX_MODS];
    size_t added = 0;

    for (size_t i = 0; i < pkg_dirs.count && added < LCI_AUTO_MAX_MODS; i++) {
        const char *pdir = pkg_dirs.items[i];
        if (auto_is_excluded(pdir, &raw_excl)) continue;
        char pjson[640];
        char pabs[600];
        join_path(pabs, sizeof(pabs), repo_root, pdir);
        join_path(pjson, sizeof(pjson), pabs, "package.json");
        if (!lci_file_exists(pjson)) continue;
        auto_hash_manifest(acc, pjson);
        size_t flen = 0;
        char *ftext = lci_read_file_arena(a, pjson, &flen);
        const char *ferr = NULL;
        lci_json_val_t *doc = ftext ? lci_json_parse(a, ftext, flen, &ferr) : NULL;
        if (!doc || doc->type != LCI_JSON_OBJECT) continue;

        const char *pkg_name = lci_json_obj_str(doc, "name", path_basename_ptr(pdir));
        char mod_id[128];
        auto_sanitize_mod_id(pkg_name, mod_id, sizeof(mod_id));
        char build_rel[256];
        snprintf(build_rel, sizeof(build_rel), "%s/package.json", pdir);
        char tsconfig[640];
        join_path(tsconfig, sizeof(tsconfig), pabs, "tsconfig.json");
        const char *lang = lci_file_exists(tsconfig) ? "typescript" : "javascript";

        int midx = auto_ensure_module(a, acc, mod_id, pdir, lang, lock_rel, build_rel, LCI_CONF_KNOWN, pkg_name);
        if (midx >= 0) {
            lci_json_val_t *scripts = lci_json_obj_get(doc, "scripts");
            bool any_task = false;
            if (scripts && scripts->type == LCI_JSON_OBJECT) {
                char cmd[128];
                if (lci_json_obj_get(scripts, "build")) {
                    snprintf(cmd, sizeof(cmd), "%s run build", pm);
                    add_auto_task_only(a, acc, mod_id, pdir, lang, "build", "build", cmd, NULL, 800u);
                    any_task = true;
                }
                if (lci_json_obj_get(scripts, "typecheck")) {
                    snprintf(cmd, sizeof(cmd), "%s run typecheck", pm);
                    add_auto_task_only(a, acc, mod_id, pdir, lang, "typecheck", "typecheck", cmd, NULL, 600u);
                    any_task = true;
                }
                if (lci_json_obj_get(scripts, "lint")) {
                    snprintf(cmd, sizeof(cmd), "%s run lint", pm);
                    add_auto_task_only(a, acc, mod_id, pdir, lang, "lint", "lint", cmd, NULL, 400u);
                    any_task = true;
                }
                if (lci_json_obj_get(scripts, "test")) {
                    snprintf(cmd, sizeof(cmd), "%s test", pm);
                    add_auto_task_only(a, acc, mod_id, pdir, lang, "unit", "unit", cmd, NULL, 600u);
                    any_task = true;
                }
            }
            if (!any_task) {
                char cmd[128];
                snprintf(cmd, sizeof(cmd), "%s test", pm);
                add_auto_task_only(a, acc, mod_id, pdir, lang, "unit", "unit", cmd, NULL, 600u);
            }
            mod_indices[added] = midx;
            pkg_docs[added] = doc;
            added++;
        }
    }

    /* Wire inter-workspace deps from dependencies / devDependencies / peerDependencies */
    const char *dep_fields[3] = { "dependencies", "devDependencies", "peerDependencies" };
    for (size_t i = 0; i < added; i++) {
        int midx = mod_indices[i];
        lci_json_val_t *doc = pkg_docs[i];
        for (int df = 0; df < 3; df++) {
            lci_json_val_t *dobj = lci_json_obj_get(doc, dep_fields[df]);
            if (!dobj || dobj->type != LCI_JSON_OBJECT) continue;
            for (size_t p = 0; p < dobj->u.obj.count; p++) {
                const char *dep_pkg = dobj->u.obj.pairs[p].key;
                int target = auto_find_mod_by_pkg(acc, dep_pkg);
                if (target >= 0) {
                    auto_add_module_dep(a, acc, midx, acc->mods[target].id);
                }
            }
        }
    }

    auto_str_list_free(&pkg_dirs);
    auto_str_list_free(&raw_pats);
    auto_str_list_free(&raw_excl);
    return added > 0;
}

/* 5c. Go Workspace Analyzer (go.work + go.mod module/require/replace graph) */
static bool analyze_go_workspace(lci_arena_t *a, const char *repo_root, auto_detect_acc_t *acc) {
    char gowork[640];
    join_path(gowork, sizeof(gowork), repo_root, "go.work");
    if (!lci_file_exists(gowork)) return false;

    auto_hash_manifest(acc, gowork);
    size_t wlen = 0;
    char *wtext = lci_read_file_arena(a, gowork, &wlen);
    if (!wtext) return false;

    auto_str_list_t use_dirs = {0};
    bool in_use_block = false;
    const char *p = wtext;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t llen = nl ? (size_t)(nl - p) : strlen(p);
        const char *s = p;
        while (llen > 0 && (*s == ' ' || *s == '\t')) { s++; llen--; }
        while (llen > 0 && (s[llen - 1u] == '\r' || s[llen - 1u] == ' ' || s[llen - 1u] == '\t')) llen--;
        if (llen > 0 && !(llen >= 2u && s[0] == '/' && s[1] == '/')) {
            if (!in_use_block && strncmp(s, "use", 3u) == 0 && (llen == 3u || s[3] == ' ' || s[3] == '\t' || s[3] == '(')) {
                const char *rest = s + 3;
                size_t rlen = llen - 3u;
                while (rlen > 0 && (*rest == ' ' || *rest == '\t')) { rest++; rlen--; }
                if (rlen > 0 && rest[0] == '(') {
                    in_use_block = true;
                } else if (rlen > 0) {
                    char dir[256];
                    if (rlen >= sizeof(dir)) rlen = sizeof(dir) - 1u;
                    memcpy(dir, rest, rlen);
                    dir[rlen] = '\0';
                    char norm[256];
                    auto_resolve_rel_dir(".", dir, norm, sizeof(norm));
                    auto_str_list_push_unique(&use_dirs, norm);
                }
            } else if (in_use_block) {
                if (s[0] == ')') {
                    in_use_block = false;
                } else {
                    const char *end = s;
                    while (end < s + llen && *end != ' ' && *end != '\t' && *end != '/') end++;
                    /* Full path token up to whitespace or comment */
                    end = s;
                    while (end < s + llen && *end != ' ' && *end != '\t') {
                        if (end + 1 < s + llen && end[0] == '/' && end[1] == '/') break;
                        end++;
                    }
                    if (end > s) {
                        char dir[256];
                        size_t dl = (size_t)(end - s);
                        if (dl >= sizeof(dir)) dl = sizeof(dir) - 1u;
                        memcpy(dir, s, dl);
                        dir[dl] = '\0';
                        char norm[256];
                        auto_resolve_rel_dir(".", dir, norm, sizeof(norm));
                        auto_str_list_push_unique(&use_dirs, norm);
                    }
                }
            }
        }
        if (!nl) break;
        p = nl + 1;
    }

    int mod_indices[LCI_AUTO_MAX_MODS];
    size_t added = 0;
    for (size_t i = 0; i < use_dirs.count && added < LCI_AUTO_MAX_MODS; i++) {
        const char *mdir = use_dirs.items[i];
        char mabs[600];
        join_path(mabs, sizeof(mabs), repo_root, mdir);
        char gomod[640];
        join_path(gomod, sizeof(gomod), mabs, "go.mod");
        if (!lci_file_exists(gomod)) continue;
        auto_hash_manifest(acc, gomod);
        size_t mlen = 0;
        char *mtext = lci_read_file_arena(a, gomod, &mlen);
        char mod_import[256] = {0};
        if (mtext) {
            const char *mp = mtext;
            while (*mp) {
                const char *nl = strchr(mp, '\n');
                size_t ll = nl ? (size_t)(nl - mp) : strlen(mp);
                if (ll > 7u && strncmp(mp, "module ", 7u) == 0) {
                    const char *v = mp + 7;
                    size_t vl = ll - 7u;
                    while (vl > 0 && (*v == ' ' || *v == '\t')) { v++; vl--; }
                    while (vl > 0 && (v[vl - 1u] == '\r' || v[vl - 1u] == ' ' || v[vl - 1u] == '\t')) vl--;
                    if (vl >= sizeof(mod_import)) vl = sizeof(mod_import) - 1u;
                    memcpy(mod_import, v, vl);
                    mod_import[vl] = '\0';
                    break;
                }
                if (!nl) break;
                mp = nl + 1;
            }
        }
        char mod_id[128];
        auto_sanitize_mod_id(strcmp(mdir, ".") == 0 ? "root" : path_basename_ptr(mdir), mod_id, sizeof(mod_id));
        char build_rel[256];
        char lock_rel[256] = {0};
        if (strcmp(mdir, ".") == 0) snprintf(build_rel, sizeof(build_rel), "go.mod");
        else snprintf(build_rel, sizeof(build_rel), "%s/go.mod", mdir);
        char gosum[640];
        join_path(gosum, sizeof(gosum), mabs, "go.sum");
        if (lci_file_exists(gosum)) {
            if (strcmp(mdir, ".") == 0) snprintf(lock_rel, sizeof(lock_rel), "go.sum");
            else snprintf(lock_rel, sizeof(lock_rel), "%s/go.sum", mdir);
        }
        int midx = auto_ensure_module(a, acc, mod_id, mdir, "go", lock_rel, build_rel, LCI_CONF_KNOWN, mod_import);
        if (midx >= 0) {
            add_auto_task_only(a, acc, mod_id, mdir, "go", "vet", "lint", "go vet ./...", NULL, 400u);
            add_auto_task_only(a, acc, mod_id, mdir, "go", "unit", "unit", "go test ./...", NULL, 600u);
            mod_indices[added++] = midx;
        }
    }

    /* Resolve inter-module deps from require / replace lines in each go.mod */
    for (size_t i = 0; i < added; i++) {
        int midx = mod_indices[i];
        const lci_module_t *m = &acc->mods[midx];
        char gomod[640];
        join_path(gomod, sizeof(gomod), repo_root, m->build_files[0]);
        size_t mlen = 0;
        char *mtext = lci_read_file_arena(a, gomod, &mlen);
        if (!mtext) continue;
        for (size_t j = 0; j < added; j++) {
            if (j == i) continue;
            int oidx = mod_indices[j];
            const char *oimp = acc->mod_pkg_names[oidx];
            if (oimp && oimp[0] && strstr(mtext, oimp) != NULL) {
                auto_add_module_dep(a, acc, midx, acc->mods[oidx].id);
            }
        }
    }

    auto_str_list_free(&use_dirs);
    return added > 0;
}

/* 5d. Python / uv Workspace Analyzer */
static bool analyze_python_workspace(lci_arena_t *a, const char *repo_root, auto_detect_acc_t *acc) {
    char root_pyp[640];
    join_path(root_pyp, sizeof(root_pyp), repo_root, "pyproject.toml");
    if (!lci_file_exists(root_pyp)) return false;

    size_t tlen = 0;
    char *text = lci_read_file_arena(a, root_pyp, &tlen);
    if (!text) return false;

    auto_str_list_t raw_members = {0};
    auto_str_list_t raw_excl = {0};
    toml_extract_section_string_array(text, "tool.uv.workspace", "members", &raw_members);
    toml_extract_section_string_array(text, "tool.uv.workspace", "exclude", &raw_excl);
    if (raw_members.count == 0) {
        auto_str_list_free(&raw_members);
        auto_str_list_free(&raw_excl);
        return false;
    }

    auto_hash_manifest(acc, root_pyp);
    char uv_lock[640];
    join_path(uv_lock, sizeof(uv_lock), repo_root, "uv.lock");
    bool has_uv_lock = lci_file_exists(uv_lock);
    const char *lock_rel = has_uv_lock ? "uv.lock" : "";
    const char *pytest_cmd = has_uv_lock ? "uv run pytest" : "python -m pytest";

    auto_str_list_t mdirs = {0};
    for (size_t i = 0; i < raw_members.count; i++) {
        auto_expand_dir_glob(repo_root, raw_members.items[i], &mdirs);
    }

    int mod_indices[LCI_AUTO_MAX_MODS];
    size_t added = 0;
    for (size_t i = 0; i < mdirs.count && added < LCI_AUTO_MAX_MODS; i++) {
        const char *mdir = mdirs.items[i];
        if (auto_is_excluded(mdir, &raw_excl)) continue;
        char mabs[600];
        join_path(mabs, sizeof(mabs), repo_root, mdir);
        char mpyp[640];
        join_path(mpyp, sizeof(mpyp), mabs, "pyproject.toml");
        if (!lci_file_exists(mpyp)) continue;
        auto_hash_manifest(acc, mpyp);
        size_t mlen = 0;
        char *mtext = lci_read_file_arena(a, mpyp, &mlen);
        char pkg_name[128] = {0};
        if (!mtext || !toml_extract_section_string_val(mtext, "project", "name", pkg_name, sizeof(pkg_name))) {
            auto_sanitize_mod_id(path_basename_ptr(mdir), pkg_name, sizeof(pkg_name));
        }
        char mod_id[128];
        auto_sanitize_mod_id(pkg_name, mod_id, sizeof(mod_id));
        char build_rel[256];
        snprintf(build_rel, sizeof(build_rel), "%s/pyproject.toml", mdir);
        int midx = auto_ensure_module(a, acc, mod_id, mdir, "python", lock_rel, build_rel, LCI_CONF_KNOWN, pkg_name);
        if (midx >= 0) {
            add_auto_task_only(a, acc, mod_id, mdir, "python", "unit", "unit", pytest_cmd, NULL, 500u);
            mod_indices[added++] = midx;
        }
    }

    /* Wire inter-package dependencies declared in [project] dependencies */
    for (size_t i = 0; i < added; i++) {
        int midx = mod_indices[i];
        const lci_module_t *m = &acc->mods[midx];
        char mpyp[640];
        join_path(mpyp, sizeof(mpyp), repo_root, m->build_files[0]);
        size_t mlen = 0;
        char *mtext = lci_read_file_arena(a, mpyp, &mlen);
        if (!mtext) continue;
        auto_str_list_t deps = {0};
        toml_extract_section_string_array(mtext, "project", "dependencies", &deps);
        for (size_t d = 0; d < deps.count; d++) {
            char dep_pkg[128];
            size_t k = 0;
            const char *ds = deps.items[d];
            while (ds[k] && (isalnum((unsigned char)ds[k]) || ds[k] == '-' || ds[k] == '_' || ds[k] == '.') && k + 1u < sizeof(dep_pkg)) {
                dep_pkg[k] = ds[k];
                k++;
            }
            dep_pkg[k] = '\0';
            int target = auto_find_mod_by_pkg(acc, dep_pkg);
            if (target >= 0) {
                auto_add_module_dep(a, acc, midx, acc->mods[target].id);
            }
        }
        auto_str_list_free(&deps);
    }

    auto_str_list_free(&mdirs);
    auto_str_list_free(&raw_members);
    auto_str_list_free(&raw_excl);
    return added > 0;
}

static bool makefile_has_target(const char *path, const char *target) {
    FILE *fp = lci_fopen_utf8(path, "rb");
    if (!fp) return false;
    size_t tlen = strlen(target);
    char line[512];
    bool found = false;
    while (fgets(line, (int)sizeof(line), fp)) {
        if (line[0] == '\t' || line[0] == '#' || line[0] == '.') continue;
        if (strncmp(line, target, tlen) == 0) {
            const char *rest = line + tlen;
            while (*rest == ' ' || *rest == '\t') rest++;
            if (*rest == ':' && rest[1] != '=') {
                found = true;
                break;
            }
        }
    }
    fclose(fp);
    return found;
}

static bool cmake_has_testing(const char *path) {
    FILE *fp = lci_fopen_utf8(path, "rb");
    if (!fp) return false;
    char line[512];
    bool found = false;
    while (fgets(line, (int)sizeof(line), fp)) {
        if (strstr(line, "enable_testing") != NULL || strstr(line, "add_test") != NULL) {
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
                snprintf(out_name, cap, "%.*s", (int)(cap - 1u), de->d_name);
                found = true;
                break;
            }
        }
        closedir(dp);
    }
#endif
    return found;
}

static void inspect_dir_manifests(
    lci_arena_t *a,
    const char *repo_root,
    const char *rel_dir,
    const char *mod_id,
    auto_detect_acc_t *acc,
    bool skip_cargo,
    bool skip_js,
    bool skip_go,
    bool skip_py
) {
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

    if (!skip_cargo) {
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
    }

    if (!skip_go) {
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
        if (cmake_has_testing(p)) {
            add_auto_module_and_task(a, acc, mod_id, rel_dir, "c", NULL, build_rel, "unit", "unit", "ctest --test-dir build --output-on-failure", NULL, 600u);
        }
    }

    join_path(p, sizeof(p), abs_dir, "Makefile");
    if (!has_cmake && lci_file_exists(p)) {
        if (lci_sha256_file_hex(p, hex, NULL)) {
            lci_sha256_update(&acc->manifest_ctx, p, strlen(p));
            lci_sha256_update(&acc->manifest_ctx, hex, 64u);
        }
        REL_JOIN(build_rel, "Makefile");
        bool added_mk = false;
        if (makefile_has_target(p, "all") || makefile_has_target(p, "build")) {
            const char *bcmd = makefile_has_target(p, "build") ? "make build" : "make";
            add_auto_module_and_task(a, acc, mod_id, rel_dir, "c", NULL, build_rel, "build", "build", bcmd, NULL, 500u);
            added_mk = true;
        }
        if (makefile_has_target(p, "test")) {
            add_auto_module_and_task(a, acc, mod_id, rel_dir, "c", NULL, build_rel, "unit", "unit", "make test", NULL, 500u);
            added_mk = true;
        } else if (makefile_has_target(p, "check")) {
            add_auto_module_and_task(a, acc, mod_id, rel_dir, "c", NULL, build_rel, "unit", "unit", "make check", NULL, 500u);
            added_mk = true;
        }
        if (makefile_has_target(p, "lint")) {
            add_auto_module_and_task(a, acc, mod_id, rel_dir, "c", NULL, build_rel, "lint", "lint", "make lint", NULL, 300u);
            added_mk = true;
        }
        if (!added_mk) {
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

    char p2[640];
    if (!skip_py) {
        join_path(p, sizeof(p), abs_dir, "pyproject.toml");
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
            join_path(lp, sizeof(lp), abs_dir, "uv.lock");
            const char *py_cmd = "python -m pytest";
            if (lci_file_exists(lp)) {
                REL_JOIN(lock_rel, "uv.lock");
                py_cmd = "uv run pytest";
            } else {
                join_path(lp, sizeof(lp), abs_dir, "requirements.lock");
                if (lci_file_exists(lp)) REL_JOIN(lock_rel, "requirements.lock");
                else lock_rel[0] = '\0';
            }
            add_auto_module_and_task(a, acc, mod_id, rel_dir, "python", lock_rel, build_rel, "unit", "unit", py_cmd, NULL, 500u);
        }
    }

    if (!skip_js) {
        join_path(p, sizeof(p), abs_dir, "package.json");
        if (lci_file_exists(p)) {
            if (lci_sha256_file_hex(p, hex, NULL)) {
                lci_sha256_update(&acc->manifest_ctx, p, strlen(p));
                lci_sha256_update(&acc->manifest_ctx, hex, 64u);
            }
            REL_JOIN(build_rel, "package.json");
            const char *pm = "npm";
            char lp[640];
            join_path(lp, sizeof(lp), abs_dir, "pnpm-lock.yaml");
            if (lci_file_exists(lp)) { REL_JOIN(lock_rel, "pnpm-lock.yaml"); pm = "pnpm"; }
            else {
                join_path(lp, sizeof(lp), abs_dir, "yarn.lock");
                if (lci_file_exists(lp)) { REL_JOIN(lock_rel, "yarn.lock"); pm = "yarn"; }
                else {
                    join_path(lp, sizeof(lp), abs_dir, "package-lock.json");
                    if (lci_file_exists(lp)) REL_JOIN(lock_rel, "package-lock.json");
                    else lock_rel[0] = '\0';
                }
            }
            char tsconfig[640];
            join_path(tsconfig, sizeof(tsconfig), abs_dir, "tsconfig.json");
            const char *js_lang = lci_file_exists(tsconfig) ? "typescript" : "javascript";
            size_t pjlen = 0;
            char *pjtext = lci_read_file_arena(a, p, &pjlen);
            const char *pjerr = NULL;
            lci_json_val_t *pjdoc = pjtext ? lci_json_parse(a, pjtext, pjlen, &pjerr) : NULL;
            lci_json_val_t *scripts = (pjdoc && pjdoc->type == LCI_JSON_OBJECT) ? lci_json_obj_get(pjdoc, "scripts") : NULL;
            bool any_js = false;
            if (scripts && scripts->type == LCI_JSON_OBJECT) {
                char cmd[128];
                if (lci_json_obj_get(scripts, "build")) {
                    snprintf(cmd, sizeof(cmd), "%s run build", pm);
                    add_auto_module_and_task(a, acc, mod_id, rel_dir, js_lang, lock_rel, build_rel, "build", "build", cmd, NULL, 700u);
                    any_js = true;
                }
                if (lci_json_obj_get(scripts, "typecheck")) {
                    snprintf(cmd, sizeof(cmd), "%s run typecheck", pm);
                    add_auto_module_and_task(a, acc, mod_id, rel_dir, js_lang, lock_rel, build_rel, "typecheck", "typecheck", cmd, NULL, 500u);
                    any_js = true;
                }
                if (lci_json_obj_get(scripts, "test")) {
                    snprintf(cmd, sizeof(cmd), "%s test", pm);
                    add_auto_module_and_task(a, acc, mod_id, rel_dir, js_lang, lock_rel, build_rel, "unit", "unit", cmd, NULL, 500u);
                    any_js = true;
                }
            }
            if (!any_js) {
                char cmd[128];
                snprintf(cmd, sizeof(cmd), "%s test", pm);
                add_auto_module_and_task(a, acc, mod_id, rel_dir, js_lang, lock_rel, build_rel, "unit", "unit", cmd, NULL, 500u);
            }
        }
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

    /* First run dedicated deterministic workspace parsers (Cargo, pnpm/npm/yarn, Go, uv/Python) */
    bool ws_cargo = analyze_cargo_workspace(a, proj->repo_root, acc);
    bool ws_js = analyze_js_workspace(a, proj->repo_root, acc);
    bool ws_go = analyze_go_workspace(a, proj->repo_root, acc);
    bool ws_py = analyze_python_workspace(a, proj->repo_root, acc);

    inspect_dir_manifests(a, proj->repo_root, ".", "root", acc, ws_cargo, ws_js, ws_go, ws_py);

    /* Check immediate subdirectories for remaining polyglot / non-workspace layouts */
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
                if (auto_find_mod_by_path(acc, name) >= 0) continue;
                inspect_dir_manifests(a, proj->repo_root, name, name, acc, ws_cargo, ws_js, ws_go, ws_py);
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
            if (auto_find_mod_by_path(acc, de->d_name) >= 0) continue;
            char sub[600];
            join_path(sub, sizeof(sub), proj->repo_root, de->d_name);
            if (lci_dir_exists(sub)) {
                inspect_dir_manifests(a, proj->repo_root, de->d_name, de->d_name, acc, ws_cargo, ws_js, ws_go, ws_py);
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
